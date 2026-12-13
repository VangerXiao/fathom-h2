/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The saved queue: the queue's file and the place in it, written (by a
 * thread of its own, or here) and restored. Out of player.c, as it was there. */
#include "player/player_int.h"
#include "core/fsafe.h"
#include "core/hash.h"
#include "core/thread.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- saved queue ----------
 * queue.txt: the queue (shuffle, repeat, the context and the play order). It's
 * written again only when one of those changed (a new file renamed over the
 * old: core/fsafe.h): not at every track change, which for a shuffle of
 * 50,000 songs was 600 KB printed and synced on the UI thread each time.
 * Where playback is in it goes to PATH.pos, a small record written over
 * itself in place (at every track change, and every 10 s while playing: no
 * file replaced, nothing for a power cut to leave half done):
 *   fathom-pos ID MS POS USER_END
 * the track, the position in it, its place in the order, and where what was
 * queued by hand ends. Restoring takes the place from the record when the
 * track at POS in the restored order is ID; otherwise (no record, one from
 * another queue, a cut between the two writes) from queue.txt, which has the
 * place as it was when the queue was last written. A record from before
 * (fathom-pos ID MS) gives the position when ID is the track at queue.txt's
 * place. An order that is just the context, first to last (shuffle off,
 * nothing queued by hand), is written as "order identity". */

/* The order is the context itself, each track once and in its own order. */
static int order_is_identity(const player_t *p)
{
    if (p->n_order != p->n) return 0;
    for (int i = 0; i < p->n_order; i++)
        if (p->order[i] != i) return 0;
    return 1;
}

static uint64_t queue_hash(const player_t *p)
{
    const int head[8] = {p->shuffle, (int)p->repeat, p->n, p->n_order, p->ctx_albums, p->ctx_chosen, p->ctx_all, p->n_base};   /* (not the place: that's PATH.pos's) */
    uint64_t h = fnv64(FNV64_START, head, sizeof head);
    h = fnv64(h, p->ctx, (size_t)p->n * sizeof *p->ctx);
    h = fnv64(h, p->order, (size_t)p->n_order * sizeof *p->order);
    return h | 1;
}

/* ---------- the queue's file and its place, on the card ----------
 * PATH (the queue, whole) and PATH.pos (where in it: 64 bytes written in place). Every
 * 10 s while playing the place is saved, and a new queue (an album played, a Shuffle
 * all) whole: both by one writer on a thread of its own, the card's write and sync off
 * the UI's thread (the place's sync 2-11 ms and over 200 ms with the card busy; a queue
 * of 50,000 songs 53-88 ms and as much again formatting it). The writer always writes a
 * queue before its place (a cut between them leaves the old queue and its own place,
 * player_restore's rule), and doesn't write the place of a queue it couldn't write. A
 * queue goes to it as a copy (12 bytes a song) up to QW_MAX songs; bigger ones are
 * written here, as before (the copy at the moment memory is lowest). A save here (as
 * when stopping: player_save) waits for the writer first (player_save_flush). */
#define QW_MAX 20000
/* A few of the queue's songs and their paths (a hash of each), written with
 * it: the ids are the library's row numbers, and a library made again (one
 * set aside as damaged, library.db deleted or swapped on a computer) numbers
 * its songs from 1 again, so a saved queue named other songs there, and their
 * plays and skips were counted on them. A restore refuses a queue whose
 * songs, where this library has them, are other files. The first, the middle
 * and the last of the queue: three lookups when a whole queue is written. (A
 * queue file without the line, from before, is restored as it was.) */
#define QCHECK 3
typedef struct { int n; int64_t id[QCHECK]; uint32_t hash[QCHECK]; int64_t lib; } qcheck_t;   /* (lib: library_identity, 0 = none) */
typedef struct { int shuffle, repeat, pos, user_end, n, n_order, identity; uint32_t at; qcheck_t chk; int albums, chosen, every, base; } qhead_t;
typedef struct qjob {
    char path[600];
    int has_queue;                 /* a queue to write (h, ctx, order), then the place */
    qhead_t h;
    int64_t *ctx;
    int *order;
    int has_pos;
    char rec[64];                  /* the place's record */
} qjob_t;
static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int on, busy, failed, hold;    /* (hold: tests, the writer waits before writing) */
    int pos_failed;                /* a place's record it couldn't write (the next save writes it again) */
    qjob_t *job;                   /* waiting: a newer place replaces its place, a newer queue its queue */
} g_qw = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

static void pos_path(const char *path, char *out, size_t cap) { snprintf(out, cap, "%s.pos", path); }
/* The place's record, as pos_record writes it and player_restore reads it: ID MS POS USER_END */
#define POS_FMT "fathom-pos %lld %u %d %d"

static uint32_t path_hash(const char *path) { return fnv32(FNV32_START, path, strlen(path)); }

static void queue_check(const player_t *p, qcheck_t *c)
{
    const int at[QCHECK] = {0, p->n / 2, p->n - 1};
    c->n = 0;
    c->lib = library_identity(p->lib);
    for (int i = 0; i < QCHECK && p->n > 0; i++) {
        lib_track_t t;
        if ((i && at[i] == at[i - 1]) || library_track(p->lib, p->ctx[at[i]], &t) != 0) continue;
        c->id[c->n] = p->ctx[at[i]];
        c->hash[c->n++] = path_hash(t.path);
    }
}

/* Track id was at the path whose hash is `hash` before a scan found it moved
 * or renamed (it kept its id): 1 */
static int was_at(library_t *lib, int64_t id, uint32_t hash)
{
    char old[sizeof ((lib_track_t *)0)->path];
    for (int k = 0; library_track_old_path(lib, id, k, old, sizeof old) == 0; k++)
        if (path_hash(old) == hash) return 1;
    return 0;
}

/* 1: the queue was saved with another library (one made again: its ids
 * start over), or a song the check names is another file in this library
 * (a song moved or renamed since is the same one) */
static int queue_check_differs(library_t *lib, const qcheck_t *c)
{
    int64_t now = c->lib ? library_identity(lib) : 0;
    if (now && now != c->lib) return 1;
    for (int i = 0; i < c->n; i++) {
        lib_track_t t;
        if (library_track(lib, c->id[i], &t) == 0 && path_hash(t.path) != c->hash[i] && !was_at(lib, c->id[i], c->hash[i]))
            return 1;
    }
    return 0;
}

static int queue_write(const char *path, const qhead_t *h, const int64_t *ctx, const int *order)
{
    char tmp[620];
    if (file_tmp_name(tmp, sizeof tmp, path)) return -1;
    FILE *f = fopen(tmp, "we");
    if (!f) return -1;
    fprintf(f, "fathom-queue 1\nshuffle %d\nrepeat %d\npos %d\nuser_end %d\nposition_ms %u\nctx %d",
            h->shuffle, h->repeat, h->pos, h->user_end, h->at, h->n);
    /* the numbers written out here, a chunk at a time: a queue of 50,000 songs
     * was 100,000 fprintf calls, ~260 ms on the UI's thread on the H2 at every
     * new queue (a Shuffle all, an album played) */
    char buf[4096];
    size_t bn = 0;
    for (int part = 0; part < 2; part++) {
        int cnt = part == 0 ? h->n : h->identity ? 0 : h->n_order;
        if (part == 1) {
            fwrite(buf, 1, bn, f);
            bn = 0;
            if (h->identity) fputs("\norder identity", f);
            else fprintf(f, "\norder %d", h->n_order);
        }
        for (int i = 0; i < cnt; i++) {
            int64_t x = part == 0 ? ctx[i] : order[i];
            if (x < 0 || x > UINT32_MAX) bn += (size_t)snprintf(buf + bn, sizeof buf - bn, " %lld", (long long)x);
            else {                                      /* (32 bits: no 64-bit division on the H2) */
                uint32_t v = (uint32_t)x;
                char d[12];
                int k = 0;
                do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
                buf[bn++] = ' ';
                while (k) buf[bn++] = d[--k];
            }
            if (bn > sizeof buf - 32) { fwrite(buf, 1, bn, f); bn = 0; }
        }
    }
    fwrite(buf, 1, bn, f);
    fprintf(f, "\ncheck %d", h->chk.n);
    for (int i = 0; i < h->chk.n; i++) fprintf(f, " %lld %08x", (long long)h->chk.id[i], (unsigned)h->chk.hash[i]);
    if (h->chk.lib) fprintf(f, "\nlibrary %lld", (long long)h->chk.lib);
    if (h->albums) fputs("\nalbums 1", f);         /* (whole albums shuffled: so after a restart too; older players stop before it) */
    /* (chosen: spoken word kept in, an audiobook shuffled by name; every: short songs too, all
     * it had. Lost at a restart, the next cycle left out every song: an empty order. Words
     * that start with letters of their own: a word fscanf fails on takes nothing of the next) */
    if (h->chosen) fputs("\nchosen 1", f);
    if (h->every) fputs("\nevery 1", f);
    /* (where the context ends, songs queued by hand after it: restored as context, a
     * song from Play next was in the cycle twice, ctx_compact's once only lost) */
    if (h->base < h->n) fprintf(f, "\nbase %d", h->base);
    fputc('\n', f);
    return file_commit(f, 1, tmp, path);
}

static void qjob_queue_free(qjob_t *j)
{
    free(j->ctx);
    free(j->order);
    j->ctx = NULL;
    j->order = NULL;
    j->has_queue = 0;
}

static void qjob_free(qjob_t *j)
{
    if (!j) return;
    qjob_queue_free(j);
    free(j);
}

static void *qw_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&g_qw.m);
    for (;;) {
        while (!g_qw.job || g_qw.hold) pthread_cond_wait(&g_qw.c, &g_qw.m);
        qjob_t *j = g_qw.job;
        g_qw.job = NULL;
        g_qw.busy = 1;
        pthread_mutex_unlock(&g_qw.m);
        int bad = j->has_queue && queue_write(j->path, &j->h, j->ctx, j->order) != 0, pos_bad = 0;
        if (j->has_pos && !bad) {                 /* (the place after its queue, never one for a queue not written) */
            char pp[620];
            pos_path(j->path, pp, sizeof pp);
            pos_bad = file_put_small(pp, j->rec, 1) != 0;
        }
        qjob_free(j);
        pthread_mutex_lock(&g_qw.m);
        g_qw.busy = 0;
        if (bad) g_qw.failed = 1;                 /* (the next save writes it whole again) */
        if (pos_bad) g_qw.pos_failed = 1;
        pthread_cond_broadcast(&g_qw.c);
    }
    return NULL;
}

void player_save_flush(void)
{
    pthread_mutex_lock(&g_qw.m);
    while (g_qw.job || g_qw.busy) pthread_cond_wait(&g_qw.c, &g_qw.m);
    pthread_mutex_unlock(&g_qw.m);
}

void player_test_writer_hold(int on)
{
    pthread_mutex_lock(&g_qw.m);
    g_qw.hold = on;
    pthread_cond_broadcast(&g_qw.c);
    pthread_mutex_unlock(&g_qw.m);
}

int player_save_failed(void)
{
    pthread_mutex_lock(&g_qw.m);
    int f = g_qw.failed;
    pthread_mutex_unlock(&g_qw.m);
    return f;
}

/* Handed to the writer: the place (rec, if any) and the queue as it is (q, if any: copied).
 * 0, or -1 (too big, no memory, no thread: the caller writes them itself) */
static int qw_hand(const player_t *p, const char *path, const qhead_t *q, const char *rec)
{
    qjob_t *add = NULL;
    if (q) {
        if (q->n > QW_MAX || q->n_order > QW_MAX) return -1;
        if (!(add = calloc(1, sizeof *add))) return -1;
        add->h = *q;
        add->ctx = malloc((size_t)(q->n ? q->n : 1) * sizeof *add->ctx);
        add->order = q->identity ? NULL : malloc((size_t)(q->n_order ? q->n_order : 1) * sizeof *add->order);
        if (!add->ctx || (!q->identity && !add->order)) { qjob_free(add); return -1; }
        memcpy(add->ctx, p->ctx, (size_t)q->n * sizeof *add->ctx);
        if (!q->identity) memcpy(add->order, p->order, (size_t)q->n_order * sizeof *add->order);
        add->has_queue = 1;
    }
    pthread_mutex_lock(&g_qw.m);
    if (!g_qw.on) {
        if (thread_detached(qw_thread, NULL, 64 * 1024) != 0) { pthread_mutex_unlock(&g_qw.m); qjob_free(add); return -1; }
        g_qw.on = 1;
    }
    qjob_t *j = g_qw.job;
    if (!j || strcmp(j->path, path)) {            /* (another queue file's: written first) */
        while (g_qw.job) pthread_cond_wait(&g_qw.c, &g_qw.m);
        if (!add && !(add = calloc(1, sizeof *add))) { pthread_mutex_unlock(&g_qw.m); return -1; }
        j = add;
        add = NULL;
        snprintf(j->path, sizeof j->path, "%s", path);
        g_qw.job = j;
    } else if (add) {                             /* a newer queue for the job waiting */
        qjob_queue_free(j);
        j->h = add->h;
        j->ctx = add->ctx;
        j->order = add->order;
        j->has_queue = 1;
        add->ctx = NULL;
        add->order = NULL;
        qjob_free(add);
    }
    if (rec) {
        snprintf(j->rec, sizeof j->rec, "%s", rec);
        j->has_pos = 1;
    }
    pthread_cond_broadcast(&g_qw.c);
    pthread_mutex_unlock(&g_qw.m);
    return 0;
}

static void pos_record(const player_t *p, uint32_t at, char *rec, size_t cap)
{
    snprintf(rec, cap, POS_FMT, (long long)p->cur.id, at, p->pos, p->user_end);   /* (at most 57 characters: file_put_small takes 62) */
}

/* Where the queue's current track is, for the saved queue: the engine's
 * position only when the engine is on that track (player_now()'s rule). While
 * it still starts, the engine's figures are the track before's: saved then, a
 * power cut restored the new track at the old one's position. Cued or about
 * to start: where it starts. The radio or an episode on: where the queue was
 * left. */
static uint32_t queue_position(const player_t *p, const eng_status_t *st)
{
    if (p->radio || p->pod) return p->resume_ms;
    if (st->state != ENG_STOPPED && !st->starting && st->track_id == p->cur.id) return st->pos_ms;
    if (st->starting && st->start_ms) return st->start_ms;
    return st->state == ENG_STOPPED || st->starting ? p->resume_ms : 0;
}

/* The place's record just written (or handed to the writer, which says so if
 * it couldn't: pos_failed) to the file named by path_hash rec_path */
static void rec_saved(player_t *p, const char *rec, uint32_t rec_path)
{
    snprintf(p->saved_rec, sizeof p->saved_rec, "%s", rec);
    p->saved_rec_path = rec_path;
}

static int queue_save(player_t *p, const char *path, int later)
{
    if (!later) player_save_flush();              /* (here: after anything the writer has, never under it) */
    /* (a worker making a Shuffle all's order: the queue of one is saved, not
     * waited on, every 10 s while playing; the whole one at the next save) */
    shuffle_all_rest_soon(p);
    if (!p->have_cur || !p->n_order) return 0;
    pthread_mutex_lock(&g_qw.m);
    int failed = g_qw.failed, pos_failed = g_qw.pos_failed;
    g_qw.failed = g_qw.pos_failed = 0;
    pthread_mutex_unlock(&g_qw.m);
    if (failed) p->saved_hash = 0;                /* (the writer's last didn't make it: whole again) */
    if (failed || pos_failed) p->saved_rec[0] = '\0';
    eng_status_t st;
    engine_status(p->eng, &st);
    uint32_t at = queue_position(p, &st);
    char rec[64], pp[620];
    pos_record(p, at, rec, sizeof rec);
    pos_path(path, pp, sizeof pp);
    uint32_t rec_path = path_hash(path);
    /* the same queue: where it is, only. Unchanged as far as QCHANGED knows: no hash
     * (but every HASH_EVERY-th time, in case a change wasn't marked) */
    int same = p->saved_hash && p->qgen == p->saved_qgen && ++p->hash_skips % HASH_EVERY;
    uint64_t hash = 0;
    if (!same) {
        hash = queue_hash(p);
        same = hash == p->saved_hash;
        if (same) p->saved_qgen = p->qgen;
    }
    if (same) {
        /* (nor the place, if it hasn't moved: the radio or an episode on, the
         * queue's place stays put, and the same 64 bytes were written and
         * synced to the card every 10 s for as long as they played) */
        if (rec_path == p->saved_rec_path && !strcmp(rec, p->saved_rec)) return 0;
        if ((later && qw_hand(p, path, NULL, rec) == 0) || file_put_small(pp, rec, 1) == 0) rec_saved(p, rec, rec_path);
        return 0;
    }
    qhead_t h = {p->shuffle, (int)p->repeat, p->pos, p->user_end, p->n, p->n_order, order_is_identity(p), at, {0}, p->ctx_albums, p->ctx_chosen, p->ctx_all, p->n_base};
    queue_check(p, &h.chk);
    if (later && qw_hand(p, path, &h, rec) == 0) {
        p->saved_hash = hash;
        p->saved_qgen = p->qgen;
        rec_saved(p, rec, rec_path);
        return 0;
    }
    player_save_flush();                          /* (one handed over, older, not after this one) */
    p->saved_rec[0] = '\0';                       /* (whatever happens to the file now) */
    if (queue_write(path, &h, p->ctx, p->order)) return -1;
    p->saved_hash = hash;
    p->saved_qgen = p->qgen;
    if (file_put_small(pp, rec, 1) == 0) rec_saved(p, rec, rec_path);
    return 0;
}

int player_save(player_t *p, const char *path) { return queue_save(p, path, 0); }
int player_save_place(player_t *p, const char *path) { return queue_save(p, path, 1); }

/* Where what was queued by hand ends, kept within an order of `no`: not
 * before the song after the place, nor past the order's end */
static int clamp_user_end(int end, int pos, int no) { return end < pos + 1 ? pos + 1 : end > no ? no : end; }

int player_restore(player_t *p, const char *path)
{
    p->all_pending = 0;
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    int version = 0, shuffle = 0, repeat = 0, pos = 0, user_end = 0, n = 0, no = 0;
    unsigned at = 0;
    int ok = fscanf(f, "fathom-queue %d shuffle %d repeat %d pos %d user_end %d position_ms %u ctx %d",
                    &version, &shuffle, &repeat, &pos, &user_end, &at, &n) == 7 &&
             version == 1 && n > 0 && n < 1000000;
    int64_t *ctx = ok ? malloc((size_t)n * sizeof *ctx) : NULL;
    for (int i = 0; ok && i < n; i++) {
        long long v;
        ok = ctx && fscanf(f, "%lld", &v) == 1;
        if (ok) ctx[i] = v;
    }
    char word[16] = "";                              /* the order: how many and each, or "identity" */
    ok = ok && fscanf(f, " order %15s", word) == 1;
    int identity = ok && !strcmp(word, "identity");
    if (identity) {
        no = n;
    } else if (ok) {
        char *end;
        long v = strtol(word, &end, 10);
        ok = end != word && !*end && v > 0 && v < 2000000;
        no = ok ? (int)v : 0;
    }
    int *order = ok ? malloc((size_t)no * sizeof *order) : NULL;
    for (int i = 0; ok && i < no; i++) {
        if (identity && order) order[i] = i;
        else ok = order && fscanf(f, "%d", &order[i]) == 1 && order[i] >= 0 && order[i] < n;
    }
    qcheck_t chk = {0};                              /* (none in a file from before) */
    if (ok && fscanf(f, " check %d", &chk.n) == 1) {
        ok = chk.n >= 0 && chk.n <= QCHECK;
        for (int i = 0; ok && i < chk.n; i++) {
            long long id;
            unsigned hash;
            ok = fscanf(f, "%lld %x", &id, &hash) == 2;
            chk.id[i] = id;
            chk.hash[i] = hash;
        }
        long long lid;
        if (ok && fscanf(f, " library %lld", &lid) == 1) chk.lib = lid;
    }
    int albums = 0, chosen = 0, every = 0;           /* (an album shuffle's queue: whole albums at its next cycle too) */
    if (ok && fscanf(f, " albums %d", &albums) != 1) albums = 0;
    if (ok && fscanf(f, " chosen %d", &chosen) != 1) chosen = 0;
    if (ok && fscanf(f, " every %d", &every) != 1) every = 0;
    int base = n;                                    /* (none written: all context, as before) */
    if (ok && (fscanf(f, " base %d", &base) != 1 || base < 1 || base > n)) base = n;
    fclose(f);
    if (ok && queue_check_differs(p->lib, &chk)) {
        fprintf(stderr, "player: the saved queue's songs are other files in this library (made again?): not restored\n");
        ok = 0;
    }
    if (ok) {   /* where it was, as last noted (player_save) */
        char posf[620];
        long long pid = 0;
        unsigned ms = 0;
        int rpos = -1, rend = -1;
        pos_path(path, posf, sizeof posf);
        FILE *pf = fopen(posf, "re");
        int got = pf ? fscanf(pf, POS_FMT, &pid, &ms, &rpos, &rend) : 0;
        if (pf) fclose(pf);
        if (got == 4) {
            /* the place too, when it's this queue's: that track is there */
            if (rpos >= 0 && rpos < no && (long long)ctx[order[rpos]] == pid) {
                pos = rpos;
                user_end = clamp_user_end(rend, pos, no);
                at = ms;
            }
        } else if (got >= 2 && pos >= 0 && pos < no && (long long)ctx[order[pos]] == pid) {
            at = ms;                                 /* (a record from before: the position only) */
        }
    }
    ok = ok && pos >= 0 && pos < no;
    lib_track_t t;
    ok = ok && library_track(p->lib, ctx[order[pos]], &t) == 0;   /* the track must still exist */
    if (!ok) { free(ctx); free(order); return -1; }

    stream_stop(p);
    free(p->ctx);
    free(p->order);
    p->ctx = ctx; p->n = p->cap_ctx = n;
    p->n_base = base;
    p->n_ahead = 0;
    p->order = order; p->n_order = p->cap_order = no;
    p->shuffle = !!shuffle;
    p->ctx_chosen = chosen == 1;
    p->ctx_all = every == 1;
    p->ctx_albums = albums == 1;
    p->repeat = repeat >= REPEAT_OFF && repeat <= REPEAT_ONE ? (repeat_t)repeat : REPEAT_OFF;
    p->pos = pos;
    /* (a header's own, its place's record not this queue's: kept within the order, as that record's is) */
    p->user_end = clamp_user_end(user_end, pos, no);
    p->user_start = pos + 1;
    p->cur = t;
    p->have_cur = 1;
    p->resume_ms = at;
    p->saved_hash = queue_hash(p);                   /* (as the file has it) */
    p->saved_qgen = p->qgen;
    p->seq++;
    return 0;
}

void player_restore_albums(player_t *p)
{
    if (!p->shuffle || p->ctx_albums) return;
    p->ctx_albums = 1;
    QCHANGED(p);                                     /* (saved with "albums 1" from now on) */
}
