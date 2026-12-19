/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "player.h"
#include "player/player_int.h"
#include "core/fsafe.h"
#include "core/lat.h"
#include "core/clock.h"
#include "core/hash.h"
#include "core/thread.h"

#include <pthread.h>
#include "library/cue.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "core/rng.h"
#include "shuffle/shuffle.h"

#define SEAM 30
#define EARLY_SKIP_MS 30000
#define RESTART_MS 3000
#define SLEEP_FADE_MS 10000
#define LONG_FILE_MS (20 * 60 * 1000)   /* files this long remember where they were left */
#define LONG_FILE_EDGE_MS 30000         /* ...unless that's within 30 s of either end */

static int64_t now_s(void) { return (int64_t)time(NULL); }

player_t *player_new(library_t *lib, engine_t *eng)
{
    player_t *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->lib = lib;
    p->eng = eng;
    eng_status_t st;                   /* (an engine that played before: what's past isn't ours) */
    engine_status(eng, &st);
    p->eng_seq = st.seq;
    p->eng_stop = st.stop_seq;
    p->sprefs = (player_shuffle_prefs_t){.freshness = 1, .skip_interludes = 1};   /* the defaults */
    return p;
}

static void shuf_job_drop(player_t *p);

void player_free(player_t *p)
{
    if (!p) return;
    player_save_flush();                 /* (nothing of its queue still being written) */
    shuf_job_drop(p);
    waver_free(p->waver);
    free(p->ctx);
    free(p->order);
    free(p->rst);
    free(p);
}

static int grow(void **v, int *cap, int need, size_t elem)
{
    if (need <= *cap) return 0;
    int nc = *cap ? *cap : 64;
    while (nc < need) nc *= 2;
    void *nv = realloc(*v, (size_t)nc * elem);
    if (!nv) return -1;
    *v = nv;
    *cap = nc;
    return 0;
}

static void set_ctx(player_t *p, const int64_t *ids, int n)
{
    QCHANGED(p);
    p->n = 0;
    p->n_ahead = 0;                     /* (positions in the old order) */
    if (grow((void **)&p->ctx, &p->cap_ctx, n ? n : 1, sizeof *p->ctx)) return;
    memcpy(p->ctx, ids, (size_t)n * sizeof *p->ctx);
    p->n = p->n_base = n;
    p->ctx_chosen = p->ctx_albums = p->ctx_all = 0;
}

/* How an order is shuffled besides its songs: the settings and what the
 * context was (a Shuffle all's worker takes a copy) */
typedef struct {
    player_shuffle_prefs_t sp;
    int ctx_chosen, ctx_albums, ctx_all;
} order_how_t;

static order_how_t order_how(const player_t *p)
{
    return (order_how_t){.sp = p->sprefs, .ctx_chosen = p->ctx_chosen, .ctx_albums = p->ctx_albums, .ctx_all = p->ctx_all};
}

/* The shuffled order of the n songs ctx names, read through lib, into out
 * (room for n): ctx indexes, how many (0: none made). Index `first` (or -1)
 * plays first and the songs in `tail` (ids that ended the previous cycle)
 * stay away from the start. On any thread, given a connection of its own. */
static long shuffle_order(library_t *lib, const int64_t *ctx, int n, const order_how_t *h, int first,
                          const uint32_t *tail, size_t tail_n, uint32_t *out, int (*gone)(void *), void *gone_arg)
{
    int64_t us0 = clock_us(), us1, us2;
    shuf_track_t *t = NULL;
    /* A few songs of a big library (an album, a playlist, an artist): theirs
     * alone are read, by id. Every song's rows were read and sorted to look
     * these up: over a second on the H2 with 50,000 songs, to shuffle twelve. */
    if (n < 4000 && (int64_t)n * 8 < library_top_track(lib)) {
        if (!(t = malloc((size_t)n * sizeof *t))) return 0;
        if (library_shuffle_tracks_for(lib, ctx, n, t) != n) {
            free(t);
            t = NULL;
        }
    }
    if (t) us1 = us2 = clock_us();
    else {
        /* every song's row, then the context's put in its order in the same
         * array: a second array of them (Shuffle all: every song's row twice)
         * was 1.6 MB more at the peak with 50,000 songs */
        int room = n;
        int na = library_shuffle_tracks_room(lib, &t, &room);
        us1 = clock_us();
        if (na < 0) {                                /* (the songs couldn't be read: n of nothing known) */
            free(t);
            na = 0;
            room = n;
            if (!(t = malloc((size_t)(n > 0 ? n : 1) * sizeof *t))) return 0;
        }
        if (library_shuffle_in_order(t, na, room, ctx, n) != n) { free(t); return 0; }
        if (room > n + 1024) {                       /* (a big playlist's: the rest of the library's rows back) */
            shuf_track_t *less = realloc(t, (size_t)(n > 0 ? n : 1) * sizeof *t);
            if (less) t = less;
        }
        us2 = clock_us();
    }
    if (gone && gone(gone_arg)) { free(t); return 0; }   /* (a worker's order no longer wanted) */

    shuf_opts_t o;
    shuf_default_opts(&o, now_s());
    o.first = first;
    o.mode = h->ctx_albums ? SHUF_MODE_ALBUMS : SHUF_MODE_SONGS;
    o.freshness = h->sp.freshness;
    o.skip_interludes = h->sp.skip_interludes && !h->ctx_all;
    o.exclude_spoken = h->sp.exclude_spoken && !h->ctx_chosen;
    o.keep_units = h->sp.keep_works;
    long c = shuf_build(t, (size_t)n, &o, rng_os_seed(), tail, tail_n, out);
    int64_t us3 = clock_us();
    if (us3 - us0 >= 200000)                         /* (a big library: where a slow shuffle's time goes) */
        fprintf(stderr, "player: shuffle of %d: %ld ms (songs read %ld, matched %ld, ordered %ld)\n", n,
                (long)((us3 - us0) / 1000), (long)((us1 - us0) / 1000), (long)((us2 - us1) / 1000), (long)((us3 - us2) / 1000));
    free(t);
    return c > 0 ? c : 0;
}

/* The context made whole again before an order is built over it: songs
 * taken out of Up next (0) go, and a song queued by hand that the context
 * has already (Play next on one of its own songs) is there once. Neither
 * came back, nor played twice in a row, at the next cycle or when Shuffle
 * was turned on or off. What was queued by hand is part of the context from
 * then on. Returns where ctx index `keep` is now (-1: none). */
static int ctx_compact(player_t *p, int keep)
{
    int any = p->n > p->n_base;
    for (int i = 0; i < p->n && !any; i++) any = p->ctx[i] <= 0;
    if (!any) return keep;
    unsigned char *drop = calloc((size_t)p->n, 1);
    if (!drop) return keep;                          /* (no memory: as it was) */
    for (int i = 0; i < p->n; i++) drop[i] = p->ctx[i] <= 0 && i != keep;
    /* (each song queued by hand against those before it: bounded, a few hundred queued in 50,000) */
    if ((int64_t)(p->n - p->n_base) * p->n <= 20000000)
        for (int i = p->n_base; i < p->n; i++) {
            if (drop[i]) continue;
            for (int j = 0; j < i; j++)
                if (!drop[j] && p->ctx[j] == p->ctx[i]) {
                    if (i == keep) drop[j] = 1;      /* (the one playing stays: the other goes) */
                    else drop[i] = 1;
                    break;
                }
        }
    int w = 0, kept = -1;
    for (int i = 0; i < p->n; i++) {
        if (drop[i]) continue;
        if (i == keep) kept = w;
        p->ctx[w++] = p->ctx[i];
    }
    free(drop);
    p->n = p->n_base = w;
    return kept;
}

/* Build the play order over the whole context (shuffled: see shuffle_order),
 * ctx index `first` first (or -1). Returns where that song is in ctx now
 * (ctx_compact). An order is never empty while the context isn't: a shuffle
 * that leaves out every song but the one asked for (all short, all spoken
 * word) takes them all, and one that can't be made (no memory) is the
 * context in order from `first`; unshuffled, the context in order. (Empty, Next said "End of queue" over the
 * song still playing, and Play next went past the order's end.) */
static int build_order(player_t *p, int first, const uint32_t *tail, size_t tail_n)
{
    QCHANGED(p);
    first = ctx_compact(p, first);
    p->n_order = 0;
    if (p->n == 0 || grow((void **)&p->order, &p->cap_order, p->n, sizeof *p->order)) return first;
    long c = 0;
    uint32_t *out = p->shuffle ? malloc((size_t)p->n * sizeof *out) : NULL;
    if (out) {
        order_how_t h = order_how(p);
        c = shuffle_order(p->lib, p->ctx, p->n, &h, first, tail, tail_n, out, NULL, NULL);
        if (c <= (first >= 0) && c < p->n && !(p->ctx_all && p->ctx_chosen)) {
            p->ctx_all = p->ctx_chosen = 1;          /* (kept: the next cycle takes them all too) */
            h = order_how(p);
            c = shuffle_order(p->lib, p->ctx, p->n, &h, first, tail, tail_n, out, NULL, NULL);
        }
        for (long i = 0; i < c; i++) p->order[p->n_order++] = (int)out[i];
        free(out);
    }
    if (p->n_order == 0) {
        int from = p->shuffle && first >= 0 ? first : 0;   /* (unshuffled: the context as it is) */
        for (int i = 0; i < p->n; i++) p->order[p->n_order++] = (from + i) % p->n;
    }
    return first;
}

/* A new queue: these songs, in order (shuffled: ctx index `first` first, or
 * -1), with nothing queued by hand. */
static void new_queue(player_t *p, const int64_t *ids, int n, int first)
{
    set_ctx(p, ids, n);
    build_order(p, first, NULL, 0);
    p->user_start = p->user_end = 0;
}

static int64_t id_at(const player_t *p, int order_pos)
{
    return (order_pos >= 0 && order_pos < p->n_order) ? p->ctx[p->order[order_pos]] : -1;
}

/* Volume levelling (ReplayGain): the factor to play a track at. */
static float track_gain(player_t *p, int64_t id)
{
    return p->levelling == LEVEL_OFF ? 1.0f : library_rg_gain(p->lib, id, p->levelling == LEVEL_ALBUM);
}

/* The order position that plays after `pos` by itself, or -1. */
static int after(const player_t *p, int pos)
{
    if (p->stop_after) return -1;
    if (p->repeat == REPEAT_ONE) return pos;
    if (pos + 1 < p->n_order) return pos + 1;
    if (p->repeat == REPEAT_ALL && !p->shuffle && p->n_order > 0) return 0;   /* wrap */
    return -1;
}

/* Line up what plays after the current track, for gapless playback: the next
 * one, and more after it while they add up to less than AHEAD_MS. The engine
 * goes on through them by itself, so a run of very short tracks stays gapless
 * however late the UI's tick comes to line up more (a busy H2: a scan). */
#define AHEAD_MS 30000
static void catch_up(player_t *p);
static void queue_next(player_t *p)
{
    if (p->radio || p->pod) return;    /* the queue waits for the radio (or an episode) to be left */
    engine_track_t q[ENGINE_AHEAD];
    char path[ENGINE_AHEAD][sizeof ((lib_track_t *)0)->path];
    int n = 0;
    uint32_t ms = 0;
    int looked = 0;
    for (int was = p->pos, np = after(p, p->pos);
         np >= 0 && n < ENGINE_AHEAD && ms < AHEAD_MS && looked++ < p->n_order + ENGINE_AHEAD;
         was = np, np = after(p, np)) {
        lib_track_t t;
        /* one a scan has removed since the queue was made: passed over (it
         * stopped the lining up there, and playback with it) */
        if (library_track(p->lib, id_at(p, np), &t) != 0) continue;
        /* sleep timer, end of album: the next is another album, or the same
         * one again (repeat one, or all on one album: it would never end) */
        if (p->sleep_album && (t.album_id != p->sleep_album || np <= was)) break;
        if (!++p->last_tag) p->last_tag = 1;   /* (0 is engine_play's) */
        snprintf(path[n], sizeof path[n], "%s", t.path);
        q[n] = (engine_track_t){path[n], t.id, track_gain(p, t.id), p->last_tag};
        p->ahead[n].pos = np;
        p->ahead[n].tag = p->last_tag;
        ms += t.duration_ms;
        n++;
    }
    p->n_ahead = n;
    p->next_id = n ? q[0].id : -1;
    snprintf(p->next_path, sizeof p->next_path, "%s", n ? path[0] : "");
    engine_queue_ahead(p->eng, q, n);
}

/* ---------- the next track's file, read ahead ----------
 * The engine first touches the next track's file when the current one ends,
 * with about 200 ms of audio queued: on a card that has to be read for it (the
 * folder, the FAT, the file's first blocks) that is most of the margin of a
 * gapless join. So the kernel is asked for the file's start beforehand: 512 KB
 * once the current track has under 10 s left, and 128 KB as each track starts,
 * so that Next starts from memory too. Only asked (an open and an advisory
 * call: the kernel reads in its own time, this thread reads nothing), once
 * for each track and successor; files on the card only, never a stream. */
#define WARM_END_MS 10000
#define WARM_END_BYTES (512 * 1024)
#define WARM_START_BYTES (128 * 1024)

static void (*warm_hook)(const char *file, long bytes);

void player_set_warm_hook(void (*hook)(const char *file, long bytes)) { warm_hook = hook; }

/* A track's file: a CUE track's is the file it's a part of. */
static const char *track_file(const char *path, char *buf, size_t cap)
{
    const char *file = cue_part_file(path, buf, cap);
    return file ? file : path;
}

#ifdef POSIX_FADV_WILLNEED
typedef struct { char file[sizeof ((lib_track_t *)0)->path]; long bytes; } warm_t;

static void *warm_thread(void *arg)
{
    warm_t *w = arg;
    uint32_t t0 = clock_ms32();
    int fd = open(w->file, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        /* (in pieces: the kernel reads at most max(read-ahead, the card's largest
         * request) for one WILLNEED -- 256 KB since S02sysctl set max_sectors_kb,
         * so one call for 512 KB brought in half) */
        for (off_t at = 0; at < (off_t)w->bytes; at += 128 * 1024)
            posix_fadvise(fd, at, 128 * 1024, POSIX_FADV_WILLNEED);
        close(fd);
    }
    LAT("player: next file asked for ahead, %ld KB in %u ms: %s", w->bytes / 1024, clock_ms32() - t0, w->file);
    free(w);
    return NULL;
}
#endif

static void warm_file(const char *file, long bytes)
{
    if (file[0] != '/' || strstr(file, "://")) return;   /* (a file on the card: nothing is fetched for this) */
    if (warm_hook) warm_hook(file, bytes);
#ifdef POSIX_FADV_WILLNEED
    /* On a thread of its own: finding the file in its folder and asking for
     * it took 5 to 125 ms on the H2, on the UI's thread, at a song's start
     * and again near its end (2026-11-25). Nothing waits for it. */
    warm_t *w = malloc(sizeof *w);
    if (!w) return;
    snprintf(w->file, sizeof w->file, "%s", file);
    w->bytes = bytes;
    if (thread_detached(warm_thread, w, 0)) free(w);
#endif
}

/* From the tick, the engine playing the current track: the successor's file
 * asked for, a little at the start and more near the end. */
static void warm_next(player_t *p, const eng_status_t *st)
{
    if (!p->n_ahead || !p->next_path[0] || !p->have_cur) return;
    if (st->state != ENG_PLAYING || st->starting || st->track_id != p->cur.id) return;
    int level = st->len_ms && st->pos_ms + WARM_END_MS >= st->len_ms ? 2 : 1;
    if (p->warm_seq == st->seq && p->warm_id == p->next_id && p->warm_level >= level) return;
    p->warm_seq = st->seq;
    p->warm_id = p->next_id;
    p->warm_level = level;
    char nf[sizeof p->next_path], cf[sizeof p->cur.path];
    const char *next = track_file(p->next_path, nf, sizeof nf), *cur = track_file(p->cur.path, cf, sizeof cf);
    if (!strcmp(next, cur)) return;     /* (the same file: repeat one, the next part of a CUE album) */
    warm_file(next, level == 2 ? WARM_END_BYTES : WARM_START_BYTES);
}

/* The songs queued by hand, after the place moved or the order changed: the
 * ones played aren't to come any more, and with none left "Add to queue" is
 * right after the current song again. (user_end was only ever raised: after
 * Previous, or repeat all starting the queue over, it stayed where the
 * player had been, and a song added to the queue went there, any number of
 * songs away.) */
static void user_norm(player_t *p)
{
    int next = p->pos + 1;
    if (p->user_start < next) p->user_start = next;
    if (p->user_end <= p->user_start) p->user_start = p->user_end = next;
}

static void set_pos(player_t *p, int order_pos)
{
    p->pos = order_pos;
    user_norm(p);
}

/* Leaving a long file: keep its position for next time (st: the engine's
 * status, if the caller has it: asked for here only for a long file). */
static void remember_position_st(player_t *p, const eng_status_t *st)
{
    if (!p->have_cur || p->cur.duration_ms < LONG_FILE_MS) return;
    eng_status_t mine;
    if (!st) {
        engine_status(p->eng, &mine);
        st = &mine;
    }
    uint32_t at;
    if (st->state != ENG_STOPPED && st->track_id == p->cur.id) at = st->pos_ms;
    /* cued, not started (a restored queue: switched off in an audiobook): its
     * place was only in resume_ms, lost when something else was played */
    else if (st->state == ENG_STOPPED && p->resume_ms && !p->radio && !p->pod) at = p->resume_ms;
    else return;
    if (at < LONG_FILE_EDGE_MS || at + LONG_FILE_EDGE_MS > p->cur.duration_ms) at = 0;
    library_set_resume(p->lib, p->cur.id, at);
}

static void remember_position(player_t *p) { remember_position_st(p, NULL); }

/* The radio or an episode takes over from the queue's track: the queue is
 * kept, cued where it was (saved queues too), and nothing of it stays lined
 * up in the engine. */
void queue_park(player_t *p, int was_on)
{
    if (was_on) {
        eng_status_t es;
        engine_status(p->eng, &es);
        remember_position_st(p, &es);
        if (es.state != ENG_STOPPED && es.track_id == p->cur.id) p->resume_ms = es.pos_ms;
    }
    engine_queue_next(p->eng, NULL, -1);
    p->n_ahead = 0;
}

/* Start the track at order_pos; a long file resumes where it was left (if `resume`). */

/* The radio or an episode, if one is on, stopped and left (the queue is to be changed under it) */
void stream_stop(player_t *p)
{
    if (p->radio) { engine_stop(p->eng); radio_leave(p); }
    if (p->pod) { engine_stop(p->eng); pod_leave(p); }
}

/* How a track is gone to: started, started paused, or only cued (the engine
 * left stopped, as after a restart: Play starts it). */
enum { GO_PLAY, GO_PAUSED, GO_CUE };

/* resume: a long file from where it was left (library_resume); at: from there (ms; 0 none).
 * Returns 1 when it went to a track, 0 when there was none to go to. */
static int go_to(player_t *p, int order_pos, int resume, uint32_t at, int how)
{
    if (order_pos < 0 || order_pos >= p->n_order) return 0;
    radio_leave(p);
    pod_leave(p);
    /* a track a scan has removed since: the next one still there (none:
     * left as it was, rather than an empty Now Playing that Play can't start) */
    lib_track_t t;
    while (order_pos < p->n_order && library_track(p->lib, id_at(p, order_pos), &t) != 0) order_pos++;
    if (order_pos >= p->n_order) return 0;
    remember_position(p);
    p->fails = 0;
    set_pos(p, order_pos);
    p->cur = t;
    p->have_cur = 1;
    p->resume_ms = 0;
    p->own_start = 1;
    /* end of album, set for one and another chosen: the end of this one (the
     * old one's id would stop it after its first track) */
    if (p->sleep_album && p->cur.album_id) p->sleep_album = p->cur.album_id;
    if (how == GO_CUE) {                /* (a long file's place: start_cued looks it up) */
        if (!resume && p->cur.duration_ms >= LONG_FILE_MS) library_set_resume(p->lib, p->cur.id, 0);
        p->own_start = 0;
        p->resume_ms = at;
        p->seq++;
        return 1;
    }
    if (!at && resume && p->cur.duration_ms >= LONG_FILE_MS) at = library_resume(p->lib, p->cur.id);
    /* from there: nothing before it heard; paused: nothing of it at all until
     * the resume (said with the play: a pause after it came too late) */
    engine_play_at(p->eng, p->cur.path, p->cur.id, track_gain(p, p->cur.id), at, how == GO_PAUSED);
    p->seq++;
    queue_next(p);
    return 1;
}

static void start_at_opt(player_t *p, int order_pos, int resume, uint32_t at)
{
    go_to(p, order_pos, resume, at, GO_PLAY);
}

static void start_at(player_t *p, int order_pos) { start_at_opt(p, order_pos, 1, 0); }

void player_play(player_t *p, const int64_t *ids, int n, int start)
{
    p->all_pending = 0;
    new_queue(p, ids, n, p->shuffle ? start : -1);
    start_at(p, p->shuffle ? 0 : start);   /* shuffled: the chosen track is first */
}

static void cue_queue(player_t *p, const int64_t *ids, int n, int start);

void player_cue(player_t *p, const int64_t *ids, int n, int start)
{
    stream_stop(p);
    cue_queue(p, ids, n, start);
}

/* A queue, cued (whatever streams, the radio or a podcast, plays on over it) */
static void cue_queue(player_t *p, const int64_t *ids, int n, int start)
{
    p->all_pending = 0;
    new_queue(p, ids, n, p->shuffle ? start : -1);
    set_pos(p, p->shuffle ? 0 : start);
    p->resume_ms = 0;                   /* (from its top: not where a track cued before it was) */
    if (library_track(p->lib, id_at(p, p->pos), &p->cur) == 0) {
        p->have_cur = 1;
        p->seq++;
    }
}

/* ---- Shuffle all on a big library: a song at once, the order after ----
 * Every song is listed, read and put in order before the first one could
 * start: 2.6 s on the H2 with 50,000 songs, in silence, on Home. Instead a
 * first song is picked from a dozen taken at random (one the order could
 * start with: not an interlude or spoken word where those are left out, the
 * longest unheard of them when freshness counts, its album's first track
 * when whole albums are shuffled) and started as a queue of one; the whole
 * order is built around it at the next tick (shuffle_all_rest), the way
 * turning shuffle on rebuilds around the playing track. Anything that looks
 * at the queue before then builds it first. */
#define SHUFFLE_SOON_MIN 5000   /* (songs: below, the whole build is a fraction of a second) */
static int64_t shuffle_soon_min = SHUFFLE_SOON_MIN;

void player_test_shuffle_soon(int min_songs) { shuffle_soon_min = min_songs > 0 ? min_songs : SHUFFLE_SOON_MIN; }

static int64_t shuffle_first(player_t *p, int albums)
{
    int64_t top = library_top_track(p->lib);
    if (top < shuffle_soon_min) return 0;
    enum { TRIES = 12 };
    int64_t ids[TRIES];
    shuf_track_t t[TRIES];
    int n = 0;
    uint64_t r = rng_os_seed() | 1;
    for (int i = 0; i < TRIES; i++) {
        /* An id drawn that is a song's: each song as likely. (The first song from
         * the id drawn on, taken at once, made a song after a gap of g deleted
         * ids g + 1 times as likely.) A few draws, then the next song as before. */
        int64_t id = 0;
        for (int d = 0; d < 8; d++) {
            r ^= r << 13; r ^= r >> 7; r ^= r << 17;  /* (xorshift: which dozen, nothing more) */
            int64_t want = 1 + (int64_t)(r % (uint64_t)top);
            id = library_track_from(p->lib, want);
            if (id == want) break;
        }
        if (id > 0) ids[n++] = id;
    }
    if (n == 0 || library_shuffle_tracks_for(p->lib, ids, n, t) != n) return 0;
    shuf_opts_t o;
    shuf_default_opts(&o, now_s());
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (!t[i].duration_ms) continue;                                        /* (gone, or nothing known of it) */
        if (p->sprefs.exclude_spoken && (t[i].flags & SHUF_F_SPOKEN)) continue;
        if (p->sprefs.skip_interludes && t[i].duration_ms < o.interlude_ms) continue;
        if (best < 0 || (p->sprefs.freshness && t[i].last_played < t[best].last_played)) best = i;
    }
    if (best < 0) return 0;
    int64_t id = ids[best];
    if (albums) {                                      /* whole albums: from its first track */
        lib_list_t al;
        if (library_list(p->lib, LIB_ALBUM_TRACKS, t[best].album, &al) > 0) id = al.ids[0];
        library_list_free(&al);
    }
    return id;
}

/* The rest of a Shuffle all that started on one song (all_pending), built
 * on a thread of its own with a connection of its own: on the UI's thread it
 * was 2.6 s with 50,000 songs on the H2, a frozen screen and keys unanswered
 * just after the slide to Now Playing. Below the UI's priority, so it takes
 * what the screen leaves. The tick takes the order when it's made
 * (shuffle_all_rest_soon); anything that needs the whole queue before then
 * waits for it (shuffle_all_rest). */
typedef struct shuf_job {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int done, abandoned;   /* (under mu) */
    library_t *lib;        /* the worker's reader */
    int64_t cur;           /* the song playing: first */
    order_how_t how;
    lib_list_t songs;      /* made: every song, */
    uint32_t *out;         /* ...their order (indexes in songs) */
    long c;
} shuf_job_t;

/* Where id is in ids[0..n) (the first, if it is there twice), or -1 */
static int index_of(const int64_t *ids, int n, int64_t id)
{
    for (int i = 0; i < n; i++)
        if (ids[i] == id) return i;
    return -1;
}

static void shuf_job_free(shuf_job_t *j)
{
    library_list_free(&j->songs);
    free(j->out);
    pthread_cond_destroy(&j->cv);
    pthread_mutex_destroy(&j->mu);
    free(j);
}

/* (a worker dropped: it stops at its next step) */
static int shuf_job_gone(void *arg)
{
    shuf_job_t *j = arg;
    pthread_mutex_lock(&j->mu);
    int gone = j->abandoned;
    pthread_mutex_unlock(&j->mu);
    return gone;
}

/* One worker at a time: with 50,000 songs one holds 7 to 8 MB at its peak,
 * and Shuffle all pressed again starts another (the first, dropped, stops
 * at its next step: this waits for it) */
static pthread_mutex_t g_shuf_one = PTHREAD_MUTEX_INITIALIZER;
static volatile int shuf_hold;   /* (tests: the worker waits before it starts, as a busy H2's does) */

void player_test_shuffle_hold(int on) { __atomic_store_n(&shuf_hold, on, __ATOMIC_SEQ_CST); }

static void *shuf_job_run(void *arg)
{
    shuf_job_t *j = arg;
    thread_nice(10);   /* (this thread alone: below the UI's) */
    while (__atomic_load_n(&shuf_hold, __ATOMIC_SEQ_CST) && !shuf_job_gone(j)) usleep(5000);
    pthread_mutex_lock(&g_shuf_one);
    if (!shuf_job_gone(j) && library_list(j->lib, LIB_SONGS, 0, &j->songs) > 0 && !shuf_job_gone(j)) {
        int at = index_of(j->songs.ids, j->songs.n, j->cur);
        if (at >= 0 && (j->out = malloc((size_t)j->songs.n * sizeof *j->out)))   /* (removed meanwhile: none) */
            j->c = shuffle_order(j->lib, j->songs.ids, j->songs.n, &j->how, at, NULL, 0, j->out, shuf_job_gone, j);
        if (j->c > 0 && j->out[0] != (uint32_t)at) j->c = 0;
    }
    if (shuf_job_gone(j)) {                            /* (what it made goes now, not when it's freed) */
        library_list_free(&j->songs);
        free(j->out);
        j->out = NULL;
        j->c = 0;
    }
    pthread_mutex_unlock(&g_shuf_one);
    library_close(j->lib);
    j->lib = NULL;
    pthread_mutex_lock(&j->mu);
    j->done = 1;
    int gone = j->abandoned;
    pthread_cond_broadcast(&j->cv);
    pthread_mutex_unlock(&j->mu);
    if (gone) shuf_job_free(j);
    return NULL;
}

/* The worker's order no longer wanted: it goes, now or when it's made */
static void shuf_job_drop(player_t *p)
{
    shuf_job_t *j = p->job;
    if (!j) return;
    p->job = NULL;
    pthread_mutex_lock(&j->mu);
    int done = j->done;
    j->abandoned = 1;
    pthread_mutex_unlock(&j->mu);
    if (done) shuf_job_free(j);
}

/* The rest built on the UI's thread, as before the worker (it couldn't
 * start); 0 if the queue of one stays */
static int shuffle_all_rest_here(player_t *p)
{
    int64_t cur = p->ctx[0];
    lib_list_t l;
    if (library_list(p->lib, LIB_SONGS, 0, &l) <= 0) return 0;
    int at = index_of(l.ids, l.n, cur);
    if (at < 0) { library_list_free(&l); return 0; }  /* (removed meanwhile: the queue of one stays) */
    int albums = p->ctx_albums;                        /* (set_ctx forgets it: Shuffle all albums') */
    set_ctx(p, l.ids, l.n);
    p->ctx_albums = albums;
    library_list_free(&l);
    build_order(p, at, NULL, 0);
    if (p->n_order == 0 || p->order[0] != at) {        /* (no order made, no memory: the one song again) */
        set_ctx(p, &cur, 1);
        p->ctx_albums = albums;
        build_order(p, 0, NULL, 0);
    }
    return 1;
}

/* The queue's arrays, which only grow, back to a small size: a queue of one
 * after a big one (a restored 50,000: 0.6 MB, held while the worker makes
 * the order that replaces it) */
static void queue_shrink(player_t *p)
{
    enum { SMALL = 64 };
    if (p->n > SMALL || p->n_order > SMALL) return;
    if (p->cap_ctx > SMALL) {
        int64_t *c = realloc(p->ctx, SMALL * sizeof *c);
        if (c) { p->ctx = c; p->cap_ctx = SMALL; }
    }
    if (p->cap_order > SMALL) {
        int *o = realloc(p->order, SMALL * sizeof *o);
        if (o) { p->order = o; p->cap_order = SMALL; }
    }
}

/* Started with the one song (player_shuffle_all) */
static void shuffle_all_begin(player_t *p)
{
    shuf_job_drop(p);
    p->all_pending = 1;
    queue_shrink(p);
    shuf_job_t *j = calloc(1, sizeof *j);
    if (!j) return;                                    /* (no worker: built at the next tick, here) */
    j->cur = p->ctx[0];
    j->how = order_how(p);
    library_release_memory(p->lib);                    /* (the main connection's cache back: the worker's comes on top) */
    j->lib = library_open_reader(p->lib);
    pthread_mutex_init(&j->mu, NULL);
    pthread_cond_init(&j->cv, NULL);
    if (!j->lib || thread_detached(shuf_job_run, j, 0)) {
        library_close(j->lib);
        j->lib = NULL;
        shuf_job_free(j);
    } else p->job = j;
}

/* The whole order in place of the queue of one: wait for the worker's (or,
 * with none, build it here); with !wait, only if it's made */
static void shuffle_all_take(player_t *p, int wait)
{
    if (!p->all_pending) { shuf_job_drop(p); return; }   /* (something else was started since) */
    shuf_job_t *j = p->job;
    if (j) {
        pthread_mutex_lock(&j->mu);
        if (!j->done && !wait) { pthread_mutex_unlock(&j->mu); return; }
        while (!j->done) pthread_cond_wait(&j->cv, &j->mu);
        pthread_mutex_unlock(&j->mu);
        p->job = NULL;
    }
    p->all_pending = 0;
    int still = !p->radio && !p->pod && p->shuffle && p->n == 1 && p->n_order == 1;
    if (still && j && j->c > 0 && j->songs.ids[j->out[0]] == p->ctx[0] &&
        !grow((void **)&p->order, &p->cap_order, j->songs.n, sizeof *p->order)) {
        p->n_ahead = 0;                                /* (as set_ctx, but the worker's list of songs is taken, not copied) */
        QCHANGED(p);
        p->ctx_chosen = p->ctx_all = 0;
        p->ctx_albums = j->how.ctx_albums;             /* (Shuffle all albums: still whole albums at the next cycle) */
        free(p->ctx);
        p->ctx = j->songs.ids;
        p->n = p->n_base = p->cap_ctx = j->songs.n;
        j->songs.ids = NULL;
        j->songs.n = 0;
        for (long i = 0; i < j->c; i++) p->order[i] = (int)j->out[i];
        p->n_order = (int)j->c;
    } else if (still) {
        /* no worker, or it made nothing (no memory then, perhaps not now: what
         * it held is given back first): here. Removed meanwhile: the queue of
         * one stays. (It stopped after its one song, without a word.) */
        if (j) { shuf_job_free(j); j = NULL; }
        still = shuffle_all_rest_here(p);
    }
    if (j) shuf_job_free(j);
    if (!still) return;
    p->pos = 0;
    p->user_start = p->user_end = 0;
    p->seq++;
    queue_next(p);
}

void shuffle_all_rest(player_t *p) { if (p->all_pending || p->job) shuffle_all_take(p, 1); }
void shuffle_all_rest_soon(player_t *p) { if (p->all_pending || p->job) shuffle_all_take(p, 0); }

void player_shuffle_all(player_t *p, int albums)
{
    p->all_pending = 0;
    int64_t first = shuffle_first(p, albums);
    if (first > 0) {
        p->shuffle = 1;
        set_ctx(p, &first, 1);
        p->ctx_albums = albums;
        build_order(p, 0, NULL, 0);
        if (p->n_order == 1) {
            p->user_start = p->user_end = 0;
            start_at(p, 0);
            shuffle_all_begin(p);
            return;
        }
    }
    lib_list_t l;
    if (library_list(p->lib, LIB_SONGS, 0, &l) <= 0) return;
    p->shuffle = 1;
    set_ctx(p, l.ids, l.n);
    p->ctx_albums = albums;
    library_list_free(&l);
    build_order(p, -1, NULL, 0);
    p->user_start = p->user_end = 0;
    start_at(p, 0);
}

int player_shuffle_these(player_t *p, const int64_t *ids, int n, int albums)
{
    p->all_pending = 0;
    if (n <= 0) return 0;
    /* these alone are shuffled: the Shuffle setting stays as it was (it was
     * turned on, and every album after played shuffled) */
    int was = p->shuffle;
    p->shuffle = 1;
    set_ctx(p, ids, n);
    p->ctx_chosen = 1;
    p->ctx_albums = albums;
    build_order(p, -1, NULL, 0);                /* (only interludes: those, then) */
    p->shuffle = was;
    if (p->n_order == 0) return 0;
    p->user_start = p->user_end = 0;
    start_at(p, 0);
    return p->n_order;
}

/* Start the cued track (from where a restored queue left off). */
static void start_cued(player_t *p)
{
    start_at_opt(p, p->pos, 1, p->resume_ms);
}

/* A track or an episode (not the radio) paused or played on as asked, the
 * engine's status in hand: about to start, it starts paused or not; stopped
 * and asked to play, what is cued starts (an episode from where it was left,
 * or its start). */
static void pause_as(player_t *p, const eng_status_t *st, int on)
{
    if (st->starting) engine_pause(p->eng, on);
    else if (on && st->state == ENG_PLAYING) engine_pause(p->eng, 1);
    else if (!on && st->state == ENG_PAUSED) engine_pause(p->eng, 0);
    else if (!on && st->state == ENG_STOPPED) {
        if (p->pod) pod_start(p);
        else if (p->have_cur) start_cued(p);
    }
}

void player_toggle_pause(player_t *p)
{
    if (p->radio) { player_pause(p, p->r_want); return; }
    eng_status_t st;
    engine_status(p->eng, &st);
    pause_as(p, &st, st.starting ? !st.start_paused : st.state == ENG_PLAYING);   /* (about to start: flip how) */
}

void player_pause(player_t *p, int on)
{
    if (p->radio) {                     /* live: stop, and connect again to go on */
        if (on && p->r_want) {
            p->r_want = 0;
            p->r_retry_at = 0;
            engine_stop(p->eng);
        } else if (!on && !p->r_want) {
            p->r_tries = 0;
            radio_asked(p, 1);
            radio_connect(p);
        }
        return;
    }
    eng_status_t st;
    engine_status(p->eng, &st);
    pause_as(p, &st, on);
}

/* The current track is being left: record it as played or as an early skip.
 * In two halves for a skip: what it was taken before the next track starts,
 * and written (the database, on the card) once the engine has it, so the
 * next track doesn't wait for the write.
 * A skip counts only for a track the engine is on: one that is only cued
 * (after "stop after this track" or a sleep timer's end, after a restart),
 * one still starting, or the last of the queue after it ended (its play is
 * counted already) was never heard, and the engine's position is the track
 * before's: it made a play, or an early skip, of a song nobody listened to. */
typedef struct { int64_t id, heard_ms; int early, valid; } played_t;   /* (heard_ms: for scrobbling) */

static played_t record_take(player_t *p, int skipped_by_user)
{
    played_t r = {0};
    if (!p->have_cur || p->radio || p->pod) return r;
    if (skipped_by_user) {              /* (only then is the engine asked: a track that ended needs nothing of it) */
        eng_status_t st;
        engine_status(p->eng, &st);
        if (st.state == ENG_STOPPED || st.starting || st.track_id != p->cur.id) return r;
        r.early = st.pos_ms < EARLY_SKIP_MS;
        r.heard_ms = st.pos_ms;         /* (where it was left: a seek counts as heard, as other players have it) */
    } else {
        r.heard_ms = p->cur.duration_ms;   /* (played to its end) */
    }
    r.id = p->cur.id;
    r.valid = 1;
    return r;
}

static void record_put(player_t *p, const played_t *r)
{
    /* (written by the library's own thread: on this one, the UI's, it held the screen at every song's end) */
    if (r->valid) library_played_heard(p->lib, r->id, r->early, now_s(), r->heard_ms);
}

static void record(player_t *p, int skipped_by_user)
{
    played_t r = record_take(p, skipped_by_user);
    record_put(p, &r);
}

/* Start a new shuffle cycle after the last one ran out (repeat all). */
static int new_cycle(player_t *p)
{
    if (!p->shuffle || p->n_order == 0) return -1;
    uint32_t tail[SEAM];
    size_t tn = 0;
    for (int i = p->n_order - SEAM < 0 ? 0 : p->n_order - SEAM; i < p->n_order; i++)
        tail[tn++] = (uint32_t)id_at(p, i);
    build_order(p, -1, tail, tn);
    p->user_start = p->user_end = 0;
    return 0;
}

/* How Next and Prev go to a track: playing on if it was playing, and paused
 * if it was paused (a press in a pocket starts nothing), or only cued if
 * nothing was started (as after a restart, or the queue at its end). */
static int skip_how(player_t *p)
{
    eng_status_t st;
    engine_status(p->eng, &st);
    if (st.starting) return st.start_paused ? GO_PAUSED : GO_PLAY;
    if (st.state == ENG_PAUSED) return GO_PAUSED;
    if (st.state == ENG_STOPPED) return GO_CUE;
    return GO_PLAY;
}

int player_next(player_t *p)
{
    shuffle_all_rest(p);
    if (p->radio) { radio_skip(p, 1); return 1; }
    if (p->pod) { player_seek_by(p, PLAYER_SKIP_FWD_MS); return 1; }
    if (!p->have_cur) return 1;
    catch_up(p);
    int how = skip_how(p);
    played_t was = record_take(p, 1);
    int went = 0, more = p->pos + 1 < p->n_order || p->repeat == REPEAT_ALL;
    if (p->pos + 1 < p->n_order) went = go_to(p, p->pos + 1, 1, 0, how);
    else if (p->repeat == REPEAT_ALL) {
        new_cycle(p);                   /* (shuffled: a fresh order; not: the same again) */
        went = go_to(p, 0, 1, 0, how);
    }
    if (went) record_put(p, &was);      /* (the end of the queue, repeat off: nothing was left) */
    return more;
}

void player_prev(player_t *p)
{
    shuffle_all_rest(p);
    if (p->radio) { radio_skip(p, -1); return; }
    if (p->pod) { player_seek_by(p, -PLAYER_SKIP_BACK_MS); return; }
    if (!p->have_cur) return;
    catch_up(p);
    int how = skip_how(p);
    eng_status_t st;
    engine_status(p->eng, &st);
    /* (a track still being opened, just after Next: where it will start, not
     * where the one before it had got to, which read as "well into this one:
     * back to its top") */
    uint32_t in = how == GO_CUE ? p->resume_ms : st.starting ? st.start_ms : st.pos_ms;
    if (in <= RESTART_MS && p->pos > 0) { go_to(p, p->pos - 1, 1, 0, how); return; }
    /* the first song with Repeat all: round to the last one (of the play
     * order: shuffled, this cycle's last), as Next goes round from the last
     * to the first; one a scan has removed since: this one restarted */
    if (in <= RESTART_MS && p->repeat == REPEAT_ALL && p->n_order > 1 && go_to(p, p->n_order - 1, 1, 0, how)) return;
    go_to(p, p->pos, 0, 0, how);        /* restart: from the top */
}

/* Where a jump of delta_ms from `from` lands in something len_ms long: not
 * before its start, nor in its last half second */
static uint32_t seek_target(uint32_t from, int delta_ms, uint32_t len_ms)
{
    int64_t to = (int64_t)from + delta_ms;
    if (to > (int64_t)len_ms - 500) to = (int64_t)len_ms - 500;
    return to < 0 ? 0 : (uint32_t)to;
}

/* A seek on what is only cued (the engine stopped: after a restart, after
 * "stop after this track"): there is no sound to move, so the place Play will
 * start it from moves, and it stays cued. (Now Playing shows it as paused, the
 * marker moved with the wheel, and Play did nothing.) */
static void seek_cued(player_t *p, int delta_ms)
{
    uint32_t *at, len;
    if (p->pod) {
        at = &p->ep_pos;
        len = p->ep.len_ms;
    } else {
        if (!p->have_cur) return;
        at = &p->resume_ms;
        len = p->cur.duration_ms;
    }
    if (!len) return;
    uint32_t to = seek_target(*at, delta_ms, len);
    *at = to;
    /* a long file taken back to its start: its remembered place goes too
     * (start_cued looks that up when it is given no place) */
    if (!p->pod && !to && p->cur.duration_ms >= LONG_FILE_MS) library_set_resume(p->lib, p->cur.id, 0);
}

void player_seek_by(player_t *p, int delta_ms)
{
    if (p->radio) return;
    eng_status_t st;
    engine_status(p->eng, &st);
    if (st.starting) return;            /* (the position and length are still the last track's: no jump worked out from those) */
    if (st.state == ENG_STOPPED) { seek_cued(p, delta_ms); return; }
    /* (a streamed episode too, its server asked for the file from there: its
     * length is the feed's, the stream says none) */
    uint32_t len = st.len_ms ? st.len_ms : p->pod ? p->ep.len_ms : 0;
    if (!len) return;
    engine_seek_ms(p->eng, seek_target(st.pos_ms, delta_ms, len));
}

void player_set_shuffle_prefs(player_t *p, const player_shuffle_prefs_t *prefs)
{
    if (p && prefs) p->sprefs = *prefs;
}

void player_set_shuffle(player_t *p, int on)
{
    shuffle_all_rest(p);
    if (p->shuffle == on) return;
    catch_up(p);
    p->shuffle = on;
    QCHANGED(p);
    if (!p->have_cur || p->n == 0 || p->pos >= p->n_order) return;
    /* keep the current track playing; rebuild the order around it */
    int cur_ctx = build_order(p, p->order[p->pos], NULL, 0);   /* (off: `first` is only kept track of) */
    p->pos = 0;
    if (!on)
        for (int i = 0; i < p->n_order; i++)
            if (p->order[i] == cur_ctx) { p->pos = i; break; }
    p->user_start = p->user_end = p->pos + 1;   /* what was queued by hand is now part of the order */
    queue_next(p);
}

int player_shuffle(const player_t *p) { return p->shuffle; }

void player_set_repeat(player_t *p, repeat_t r)
{
    shuffle_all_rest(p);
    catch_up(p);
    p->repeat = r;
    QCHANGED(p);
    if (p->have_cur) queue_next(p);
}

repeat_t player_repeat(const player_t *p) { return p->repeat; }

void player_set_stop_after(player_t *p, int on)
{
    catch_up(p);                        /* ("this track" is the one playing) */
    p->stop_after = !!on;
    if (p->have_cur) queue_next(p);
}

int player_stop_after(const player_t *p) { return p->stop_after; }

void player_set_sleep(player_t *p, int minutes)
{
    catch_up(p);
    int was_album = p->sleep_album != 0;
    p->sleep_album = 0;
    if (minutes == PLAYER_SLEEP_END_ALBUM && p->have_cur && p->cur.album_id) {
        p->sleep_min = PLAYER_SLEEP_END_ALBUM;     /* stops when the next track is from another album */
        p->sleep_at = 0;
        p->sleep_album = p->cur.album_id;
    } else {
        p->sleep_min = minutes > 0 ? minutes : 0;
        p->sleep_at = minutes > 0 ? (uint64_t)clock_ms() + (uint64_t)minutes * 60000 : 0;
    }
    engine_set_fade(p->eng, 1.0f);
    if ((was_album || p->sleep_album) && p->have_cur) queue_next(p);   /* line up (or not) the next track */
}

int player_sleep_minutes(const player_t *p) { return p->sleep_min; }

int player_sleep_step(int minutes, int dir, int album_ok)
{
    const int step = PLAYER_SLEEP_STEP_MIN, max = PLAYER_SLEEP_MAX_MIN;
    if (!dir) return minutes;
    if (minutes == PLAYER_SLEEP_END_ALBUM) return dir > 0 && album_ok ? PLAYER_SLEEP_END_ALBUM : max;
    if (minutes < 0) minutes = 0;
    if (dir > 0) {
        if (minutes >= max) return album_ok ? PLAYER_SLEEP_END_ALBUM : max;
        return (minutes / step + 1) * step;             /* 37 -> 40, 40 -> 45 */
    }
    if (minutes > max) return max;
    return minutes > 0 ? (minutes - 1) / step * step : 0;   /* 37 -> 35, 40 -> 35, 5 -> off */
}

uint32_t player_sleep_left_ms(const player_t *p)
{
    if (!p->sleep_at) return 0;
    uint64_t now = (uint64_t)clock_ms();
    return p->sleep_at > now ? (uint32_t)(p->sleep_at - now) : 0;
}

/* ---------- the queue ---------- */

static int insert_at(player_t *p, int at, const int64_t *ids, int n)
{
    if (n <= 0) return 0;
    if (grow((void **)&p->ctx, &p->cap_ctx, p->n + n, sizeof *p->ctx) ||
        grow((void **)&p->order, &p->cap_order, p->n_order + n, sizeof *p->order))
        return -1;
    QCHANGED(p);
    memmove(&p->order[at + n], &p->order[at], (size_t)(p->n_order - at) * sizeof *p->order);
    for (int i = 0; i < n; i++) {
        p->ctx[p->n] = ids[i];
        p->order[at + i] = p->n++;
    }
    p->n_order += n;
    return 0;
}

/* Nothing loaded yet: the added tracks become the queue, cued. The radio or a
 * podcast playing plays on: the queue waits under it, as one made before it did
 * (they stopped it, and "Added to queue" was said over the silence). */
static int start_queue_if_empty(player_t *p, const int64_t *ids, int n)
{
    if (p->have_cur) return 0;
    cue_queue(p, ids, n, 0);
    return 1;
}

void player_play_next(player_t *p, const int64_t *ids, int n)
{
    shuffle_all_rest(p);
    if (start_queue_if_empty(p, ids, n)) return;
    catch_up(p);                        /* (after what plays now) */
    user_norm(p);
    int at = p->pos + 1 < p->n_order ? p->pos + 1 : p->n_order;   /* (an order a cycle left empty: its end) */
    if (insert_at(p, at, ids, n)) return;
    p->user_start = at;         /* (with the ones queued before, wherever they are) */
    p->user_end += n;
    queue_next(p);
}

void player_add_to_queue(player_t *p, const int64_t *ids, int n)
{
    shuffle_all_rest(p);
    if (start_queue_if_empty(p, ids, n)) return;
    catch_up(p);
    user_norm(p);
    int at = p->user_end > p->pos + 1 ? p->user_end : p->pos + 1;
    if (at > p->n_order) at = p->n_order;
    if (insert_at(p, at, ids, n)) return;
    p->user_end = at + n;
    queue_next(p);
}

int player_queue_pending(const player_t *p) { return p->all_pending || p->job; }

int player_queue_len(const player_t *p)
{
    return p->have_cur && p->n_order > p->pos + 1 ? p->n_order - p->pos - 1 : 0;
}

int64_t player_queue_at(const player_t *p, int i)
{
    return id_at(p, p->pos + 1 + i);
}

void player_queue_move(player_t *p, int i, int dir)
{
    shuffle_all_rest(p);
    /* i counts from the song playing as the list showed it: where that is in
     * the order is taken before catching up with the engine, which may be on
     * the next song already (gapless, the tick not there yet). That song,
     * playing now, isn't moved, nor one past it. (Without catching up it
     * jumped over the song moved after it, and that one never played.) */
    int a = p->pos + 1 + i, b = a + dir;
    catch_up(p);
    if (a <= p->pos || b <= p->pos || a >= p->n_order || b >= p->n_order) return;
    QCHANGED(p);
    int t = p->order[a];
    p->order[a] = p->order[b];
    p->order[b] = t;
    queue_next(p);
}

void player_queue_remove(player_t *p, int i)
{
    shuffle_all_rest(p);
    int a = p->pos + 1 + i;             /* (as player_queue_move) */
    catch_up(p);
    if (a <= p->pos || a >= p->n_order) return;
    QCHANGED(p);
    p->ctx[p->order[a]] = 0;            /* (out of the context too: not back at the next cycle, or with Shuffle turned on or off) */
    memmove(&p->order[a], &p->order[a + 1], (size_t)(p->n_order - a - 1) * sizeof *p->order);
    p->n_order--;
    if (p->user_end > a) p->user_end--;
    if (p->user_start > a) p->user_start--;
    user_norm(p);
    queue_next(p);
}

void player_queue_clear(player_t *p)
{
    shuffle_all_rest(p);
    if (!p->have_cur) return;
    catch_up(p);
    if (p->pos >= p->n_order) return;   /* (a shuffle that left every song out: no order to keep the playing one from) */
    /* everything but the song playing, those already played too (they stayed
     * in the order: Repeat all brought them back, and a shuffle's new round
     * all the context) */
    QCHANGED(p);
    p->ctx[0] = p->ctx[p->order[p->pos]];
    p->n = p->n_base = 1;
    p->order[0] = 0;
    p->n_order = 1;
    p->pos = 0;
    p->user_start = p->user_end = 1;
    queue_next(p);
}

void player_queue_jump(player_t *p, int i)
{
    shuffle_all_rest(p);
    int a = p->pos + 1 + i;
    if (a <= p->pos || a >= p->n_order) return;
    played_t was = record_take(p, 1);
    if (go_to(p, a, 1, 0, GO_PLAY)) record_put(p, &was);
}

int player_order_len(const player_t *p) { return p->have_cur ? p->n_order : 0; }
int player_order_pos(const player_t *p) { return p->have_cur && p->pos < p->n_order ? p->pos : -1; }
int64_t player_order_at(const player_t *p, int i) { return p->have_cur ? id_at(p, i) : -1; }

void player_order_jump(player_t *p, int i)
{
    shuffle_all_rest(p);
    if (!p->have_cur || i < 0 || i >= p->n_order || i == p->pos) return;
    played_t was = record_take(p, 1);
    if (go_to(p, i, 1, 0, GO_PLAY)) record_put(p, &was);
}

void player_settle(player_t *p) { shuffle_all_rest(p); }

/* ---------- following the engine ---------- */

static void run_sleep_timer(player_t *p)
{
    if (!p->sleep_at) return;
    uint64_t now = (uint64_t)clock_ms();
    if (now >= p->sleep_at) {
        engine_pause(p->eng, 1);
        engine_set_fade(p->eng, 1.0f);
        p->sleep_min = 0;
        p->sleep_at = 0;
    } else if (p->sleep_at - now < SLEEP_FADE_MS) {
        engine_set_fade(p->eng, (float)(p->sleep_at - now) / SLEEP_FADE_MS);
    }
}

/* The current track played to its end. */
static void finished(player_t *p)
{
    record(p, 0);
    if (p->cur.duration_ms >= LONG_FILE_MS) library_set_resume(p->lib, p->cur.id, 0);
}

/* The current track couldn't be played (gone, damaged, a format the output
 * can't take: a 22 kHz MP3 over Bluetooth, 5.1): on to the next one. Not for
 * ever: after a whole queue's worth in a row (an output that takes none of
 * them, with repeat on), it stops there. */
static void skip_failed(player_t *p)
{
    int np = p->pos + 1 < p->n_order ? p->pos + 1 : p->repeat == REPEAT_ALL ? 0 : -1;
    p->fails++;                         /* (the last one counted too: a queue none of which played) */
    int stop = np < 0 || p->fails >= p->n_order;
    eng_status_t st;
    engine_status(p->eng, &st);
    p->fail_seq++;                      /* (said on the screen) */
    p->fail_track = p->cur.id;
    p->fail_output = st.error_output;
    p->fail_memory = st.error_memory;
    p->fail_cover = st.error_cover;
    p->fail_all = p->fails >= p->n_order;   /* every one in the queue, in a row */
    p->fail_end = stop && !p->fail_all;     /* the last one, others before it played: stopped there */
    fprintf(stderr, "player: track %lld couldn't be played: %s\n", (long long)p->cur.id, stop ? "stopped" : "skipped");
    if (stop) return;
    if (np == 0 && p->shuffle && new_cycle(p)) return;
    int fails = p->fails;
    start_at(p, np);
    p->fails = fails;
}

/* The engine started a track since we last looked: which one in the queue. */
static void follow(player_t *p, const eng_status_t *st)
{
    if (st->starting || st->seq == p->eng_seq) return;
    p->eng_seq = st->seq;
    int ours = p->own_start, j = -1;
    p->own_start = 0;
    for (int i = 0; st->tag && i < p->n_ahead && j < 0; i++)
        if (p->ahead[i].tag == st->tag && id_at(p, p->ahead[i].pos) == st->track_id) j = i;
    if (j >= 0) {
        /* it moved on by itself (gapless) through what we lined up: maybe
         * several tracks, if they were short */
        uint32_t t0 = clock_ms32(), t1 = t0, t2 = t0;
        for (int i = 0; i <= j; i++) {
            finished(p);
            t1 = clock_ms32();
            set_pos(p, p->ahead[i].pos);
            library_track(p->lib, id_at(p, p->pos), &p->cur);
            t2 = clock_ms32();
        }
        p->seq++;
        queue_next(p);
        LAT("player: a track's end taken up in %u ms: its play recorded %u, the next looked up %u, what follows lined up %u",
            clock_ms32() - t0, t1 - t0, t2 - t1, clock_ms32() - t2);
    } else if (ours && st->track_id == p->cur.id) {
        /* the track we started ourselves */
    } else if (st->track_id >= 0 && st->track_id != p->cur.id) {
        /* the queue changed while the engine switched: find the track it plays */
        for (int i = p->pos + 1; i < p->n_order; i++)
            if (id_at(p, i) == st->track_id) { set_pos(p, i); break; }
        library_track(p->lib, st->track_id, &p->cur);
        p->seq++;
        queue_next(p);
    }
}

/* Before a change to the queue or a skip: the engine may have gone on since
 * the last tick (short tracks; keys come before the tick after a busy spell),
 * and "next" is after what plays now. */
static void catch_up(player_t *p)
{
    if (p->radio || p->pod) return;
    eng_status_t st;
    engine_status(p->eng, &st);
    follow(p, &st);
}

static void tick_part_said(const char *what, int64_t since_us)
{
    long ms = (long)((clock_us() - since_us) / 1000);
    if (ms >= 100) fprintf(stderr, "player: tick: %s took %ld ms\n", what, ms);
}

static void tick(player_t *p)
{
    /* (a part that keeps the UI waiting 100 ms or more says so: what makes a
     * slide jerk, found with /tmp/fathom-slides) */
#define TICK_PART(what, call) do { int64_t t0_ = clock_us(); call; tick_part_said(what, t0_); } while (0)
    TICK_PART("the rest of a shuffle", shuffle_all_rest_soon(p));
    run_sleep_timer(p);
    engine_tick(p->eng);                /* (a long pause: the output's memory for its queue given back) */
    eng_status_t st;
    int busy = 0;
    TICK_PART("the engine's status", busy = engine_status_try(p->eng, &st) != 0);
    if (busy) return;                   /* (the engine starting a track: at the next tick, not held up here) */
    if (p->radio) { radio_tick(p, &st); return; }
    if (p->pod) { pod_tick(p, &st); return; }
    if (st.starting) return;            /* (what it says is still about the last track) */
    if (st.state == ENG_PLAYING && st.pos_ms) p->fails = 0;   /* (something of it heard: a file with nothing in it "plays" too) */
    TICK_PART("following the engine", follow(p, &st));
    TICK_PART("the next track's file read ahead", warm_next(p, &st));
#undef TICK_PART
    /* playback stopped by itself: once for each time */
    if (st.stop_seq == p->eng_stop || st.state != ENG_STOPPED) return;
    p->eng_stop = st.stop_seq;
    if (!p->have_cur) return;
    if (st.error) {
        skip_failed(p);
    } else if (p->stop_after || p->sleep_album) {
        /* stopped as asked: cue the next track, so Play carries on */
        p->stop_after = 0;
        p->sleep_album = 0;
        if (p->sleep_min == PLAYER_SLEEP_END_ALBUM) p->sleep_min = 0;
        finished(p);
        if (p->pos + 1 < p->n_order) {
            set_pos(p, p->pos + 1);
            library_track(p->lib, id_at(p, p->pos), &p->cur);
            p->resume_ms = 0;
            p->seq++;
        }
        engine_stop(p->eng);
    } else if ((p->all_pending || p->job) && p->pos + 1 >= p->n_order) {
        /* the first song of a Shuffle all ended before the rest of its order
         * was made (a short one: an album's first track; the H2 busy): wait
         * for it, then on. (Playback stopped there, a queue of one.) */
        finished(p);
        shuffle_all_rest(p);
        if (p->pos + 1 < p->n_order) start_at(p, p->pos + 1);
    } else if (p->repeat == REPEAT_ALL && p->shuffle && p->pos + 1 >= p->n_order) {
        finished(p);                    /* shuffle cycle ran out: a fresh one */
        if (new_cycle(p) == 0) start_at(p, 0);
    } else if (p->n_ahead > 0) {
        /* it played all it had lined up before we came to line up more (more
         * than ENGINE_AHEAD tracks, or AHEAD_MS, while the UI was held up):
         * on with the next, after a gap rather than stopping */
        finished(p);
        start_at(p, p->ahead[0].pos);
    } else {
        finished(p);                    /* the end of the queue */
    }
}

int player_idle(player_t *p)
{
    if (p->sleep_at || (p->radio && p->r_want)) return 0;
    eng_status_t st;
    engine_status(p->eng, &st);
    return st.state != ENG_PLAYING && !st.starting && st.seq == p->eng_seq &&
           (st.stop_seq == p->eng_stop || st.state != ENG_STOPPED);
}

/* now's track as a stream's (a station, an episode): nothing of the library's,
 * its address, and the format the engine says it is playing */
static lib_track_t *now_stream(player_now_t *now, const eng_status_t *st, const char *url)
{
    lib_track_t *t = &now->track;
    memset(t, 0, sizeof *t);
    t->id = t->album_id = t->artist_id = -1;
    snprintf(t->path, sizeof t->path, "%s", url);
    snprintf(t->codec, sizeof t->codec, "%s", st->fmt.codec);
    t->sample_rate = st->fmt.rate;
    t->bits = st->fmt.bits;
    t->channels = st->fmt.channels;
    now->active = 1;
    return t;
}

/* ---------- the playing song's waveform ---------- */

void player_set_waves(player_t *p, const char *store)
{
    waver_free(p->waver);
    p->waver = store ? waver_new(store) : NULL;
}

waver_t *player_waver(player_t *p) { return p ? p->waver : NULL; }

/* The worker told what is playing, a song or a downloaded episode (the
 * radio and a streamed episode have no file to measure: waver_want takes
 * their address as none), and the song lined up after it (queue_next) */
static void wave_follow(player_t *p)
{
    if (!p->waver) return;
    int song = !p->radio && !p->pod && p->have_cur;
    waver_want(p->waver, p->radio ? NULL : p->pod ? p->ep.path : song ? p->cur.path : NULL,
               song && p->next_path[0] ? p->next_path : NULL);
}

void player_tick(player_t *p)
{
    tick(p);
    wave_follow(p);
}

void player_meter_on(player_t *p, int on) { if (p && p->eng) engine_meter_on(p->eng, on); }
int player_meter(player_t *p, uint8_t *bands) { return p && p->eng ? engine_meter(p->eng, bands) : 0; }
int player_level(player_t *p, uint8_t out[3]) { return p && p->eng ? engine_level(p->eng, out) : 0; }

void player_now(player_t *p, player_now_t *now)
{
    memset(now, 0, sizeof *now);
    eng_status_t st;
    engine_status(p->eng, &st);
    now->active = p->have_cur;
    now->playing = st.starting ? !st.start_paused : st.state == ENG_PLAYING;
    now->stopped = !p->have_cur || (st.state == ENG_STOPPED && st.ended);
    now->track = p->cur;
    now->fail_seq = p->fail_seq;
    now->fail_track = p->fail_track;
    now->fail_output = p->fail_output;
    now->fail_memory = p->fail_memory;
    now->fail_cover = p->fail_cover;
    now->fail_all = p->fail_all;
    now->fail_end = p->fail_end;
    /* The engine's figures are for what it plays: not yet this item while it
     * starts, or another one (from a radio station to an album, the station's
     * time showed against the track's length until the album began). */
    int64_t want = p->radio ? p->r_eid : p->pod ? POD_ENGINE_ID : p->cur.id;
    int theirs = st.state != ENG_STOPPED && !st.starting && st.track_id == want;
    /* not started yet (or stopped): where it starts (an episode's own place: below) */
    uint32_t parked = st.starting && st.start_ms ? st.start_ms : p->resume_ms;
    now->pos_ms = theirs ? st.pos_ms : !p->radio && (st.state == ENG_STOPPED || st.starting) ? parked : 0;
    now->len_ms = theirs && st.len_ms ? st.len_ms : p->cur.duration_ms;
    now->shuffle = p->shuffle;
    now->repeat = p->repeat;
    now->stop_after = p->stop_after;
    now->sleep_s = p->sleep_at ? (int)((player_sleep_left_ms(p) + 999) / 1000) : -1;
    now->index = p->pos;
    now->count = p->n_order;
    now->fmt = st.fmt;
    if (p->radio) {
        const radio_station_t *s = &p->rst[p->ri];
        lib_track_t *t = now_stream(now, &st, s->url);
        snprintf(t->album, sizeof t->album, "%s", s->name);
        if (p->r_title[0]) {
            snprintf(t->artist, sizeof t->artist, "%s", p->r_artist);
            snprintf(t->title, sizeof t->title, "%s", p->r_title);
            snprintf(now->art_url, sizeof now->art_url, "%s", p->r_art);
        } else if (p->r_meta[0]) {
            radio_split_meta(p->r_meta, t->artist, sizeof t->artist, t->title, sizeof t->title);
            if (image_url(p->r_meta_url)) snprintf(now->art_url, sizeof now->art_url, "%s", p->r_meta_url);
        }
        if (!t->title[0]) snprintf(t->title, sizeof t->title, "%s", s->name);
        now->radio = 1;
        now->playing = p->r_want;
        now->stopped = !p->r_want;
        now->connecting = p->r_want && (st.connecting || st.starting || p->r_retry_at || st.state != ENG_PLAYING);
        now->radio_failed = p->r_failed;
        now->pos_ms = p->r_want && st.state == ENG_PLAYING ? st.pos_ms : 0;
        now->len_ms = 0;
        now->index = p->ri;
        now->count = p->rn;
        now->stop_after = 0;
    }
    if (p->pod) {
        lib_track_t *t = now_stream(now, &st, p->ep.path);
        snprintf(t->title, sizeof t->title, "%s", p->ep.title);
        snprintf(t->artist, sizeof t->artist, "%s", p->ep.show);
        snprintf(t->album, sizeof t->album, "%s", p->ep.show);
        now->podcast = 1;
        now->podcast_stream = is_http(p->ep.path);
        /* (it showed "Streaming" all through a Wi-Fi gap: it waits and goes on
         * by itself, and said nothing meanwhile) */
        now->podcast_waiting = now->podcast_stream && !p->ep_failed &&
                               player_stream_waiting(st.state == ENG_PLAYING, st.starting, st.connecting);
        now->podcast_failed = p->ep_failed;
        now->podcast_fail_seq = p->ep_fail_seq;
        now->stopped = st.state == ENG_STOPPED && !st.starting;
        now->pos_ms = theirs ? st.pos_ms : p->ep_pos;
        now->len_ms = theirs && st.len_ms ? st.len_ms : p->ep.len_ms;
        t->duration_ms = now->len_ms;
        now->index = 0;
        now->count = 1;
        now->stop_after = 0;
    }
}

uint32_t player_seq(const player_t *p) { return p->seq; }

void player_set_levelling(player_t *p, levelling_t mode)
{
    catch_up(p);
    p->levelling = mode;
    queue_next(p);   /* the next track, lined up already, takes the new setting */
}

levelling_t player_levelling(const player_t *p) { return p->levelling; }
