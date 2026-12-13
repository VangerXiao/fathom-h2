/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "player/waver.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio/decoder.h"
#include "core/clock.h"
#include "core/thread.h"
#include "player/wavestore.h"

/* A song the worker is to know: where it has got with it */
enum {
    W_NEW,                         /* to look up in the store */
    W_MISSING,                     /* not there: to measure (the song playing: a preview first, if it is one for that) */
    W_PREVIEWED,                   /* ...its preview shown: to measure whole */
    W_KNOWN, W_FAILED              /* known; can't be measured */
};
typedef struct {
    char path[1024];               /* "": none */
    int  state;
    uint8_t bins[WAVE_BINS];       /* W_KNOWN: its levels */
} wsong_t;
enum { CUR, NEXT, N_SONGS };

struct waver {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    pthread_t       th;
    int             started, quit;
    char            store[1024];
    wsong_t         song[N_SONGS];         /* the song playing, and the one to come */
    int64_t         changed_ms;            /* when either last changed (clock_ms) */
    int64_t         cur_ms;                /* when the song playing became it */
    int             skipped;               /* ...the one before it having been left within skip_ms */
    int             answered;              /* ...and whether it has had an answer yet (the stats') */
    int             use, allowed, wait_ms, skip_ms;
    char            busy[1024];            /* the song being measured ("": none) */
    volatile int    stop;                  /* ...which is to stop */
    /* the answer for the song playing */
    int             have;
    uint8_t         bins[WAVE_BINS];
    unsigned        seq;
    waver_stats_t   stats;
};

waver_t *waver_new(const char *store)
{
    waver_t *w = calloc(1, sizeof *w);
    if (!w || !store || strlen(store) >= sizeof w->store) { free(w); return NULL; }
    pthread_mutex_init(&w->mu, NULL);
    cond_init_mono(&w->cv);                                /* (a wait's end: not moved by the clock being set) */
    strcpy(w->store, store);
    w->allowed = WAVER_ALL;
    w->wait_ms = WAVER_WAIT_MS;
    w->skip_ms = WAVER_SKIP_MS;
    return w;
}

/* The worker waits (under the lock) for word from the others, ms at most (< 0: until there is some) */
static void wait_for_word(waver_t *w, int64_t ms)
{
    if (ms < 0) { pthread_cond_wait(&w->cv, &w->mu); return; }
    cond_wait_ms(&w->cv, &w->mu, ms);
}

static void answer(waver_t *w, const uint8_t *bins)
{
    if (!bins && !w->have) return;
    w->have = bins != NULL;
    if (bins) memcpy(w->bins, bins, WAVE_BINS);
    w->seq++;
    if (bins && !w->answered) {            /* (a preview and then the whole: one song answered) */
        w->answered = 1;
        w->stats.answered++;
        w->stats.answer_ms += (unsigned)(clock_ms() - w->cur_ms);
    }
}

/* Where the worker has got with `path`, said of the wanted songs that are it (both, when the
 * song to come is the one playing again: repeat one) */
static void mark(waver_t *w, const char *path, int state)
{
    for (int k = 0; k < N_SONGS; k++)
        if (!strcmp(w->song[k].path, path)) w->song[k].state = state;
}

/* path's waveform is known: kept with its song (the one to come: for when it starts), and
 * answered if it is the one playing */
static void known(waver_t *w, const char *path, const uint8_t *bins)
{
    mark(w, path, W_KNOWN);
    for (int k = 0; k < N_SONGS; k++)
        if (!strcmp(w->song[k].path, path)) memcpy(w->song[k].bins, bins, WAVE_BINS);
    if (!strcmp(w->song[CUR].path, path)) answer(w, bins);
}

/* The song there is work to do for now (NULL: neither) */
static wsong_t *work(waver_t *w)
{
    /* first what is quick, a look in the store: the song playing, then the one to come */
    for (int k = 0; k < N_SONGS; k++)
        if (w->song[k].path[0] && w->song[k].state == W_NEW) return &w->song[k];
    if (w->allowed != WAVER_ALL) return NULL;
    /* then what takes seconds: the song playing first. But while songs are
     * being passed over (the one before this was left early, and this one
     * is no older yet), the one to come: reached in its turn it is known,
     * or nearly, where the playing one's would be dropped half way with it. */
    int skipping = w->skipped && clock_ms() - w->cur_ms < w->skip_ms;
    for (int k = 0; k < N_SONGS; k++) {
        wsong_t *s = &w->song[skipping ? N_SONGS - 1 - k : k];
        if (s->path[0] && (s->state == W_MISSING || s->state == W_PREVIEWED)) return s;
    }
    return NULL;
}

static void *run(void *arg)
{
    waver_t *w = arg;
    thread_nice(19);                       /* behind the music and the interface */
    pthread_mutex_lock(&w->mu);
    while (!w->quit) {
        wsong_t *s = work(w);
        if (!s) { wait_for_word(w, -1); continue; }
        char path[sizeof s->path];
        strcpy(path, s->path);
        uint8_t bins[WAVE_BINS];
        wave_id_t id;
        if (s->state == W_NEW) {           /* kept from before? (one short read of the card) */
            pthread_mutex_unlock(&w->mu);
            int no_file = wave_id(path, &id), got = no_file ? -1 : wavestore_get(w->store, &id, bins);
            pthread_mutex_lock(&w->mu);
            if (!got) { w->stats.found++; known(w, path, bins); }
            else mark(w, path, no_file ? W_FAILED : W_MISSING);
            continue;
        }
        /* to measure: once the two songs have stayed the same a moment */
        int64_t left = w->changed_ms + w->wait_ms - clock_ms();
        if (left > 0) { wait_for_word(w, left); continue; }
        int ahead = s != &w->song[CUR];
        /* the song playing, with nothing shown yet: a likeness soon, if its whole takes long */
        int first = !ahead && s->state == W_MISSING;
        strcpy(w->busy, path);
        flag_set(&w->stop, 0);
        pthread_mutex_unlock(&w->mu);

        int64_t t0 = clock_ms();
        wave_cost_t cost;
        int rc = wave_id(path, &id) ? -1
               : first ? wave_first(path, bins, &w->stop, &cost)
               : wave_measure_cost(path, bins, &w->stop, &cost);
        unsigned ms = (unsigned)(clock_ms() - t0);
        if (rc == 0) wavestore_put(w->store, &id, bins);        /* (kept even if it is neither song any more) */

        pthread_mutex_lock(&w->mu);
        w->busy[0] = '\0';
        if (rc == WAVE_PREVIEW) {              /* shown, not kept; then the whole */
            w->stats.previews++;
            w->stats.preview_ms = ms;
            if (!strcmp(w->song[CUR].path, path)) answer(w, bins);
            for (int k = 0; k < N_SONGS; k++)
                if (!strcmp(w->song[k].path, path) && w->song[k].state == W_MISSING) w->song[k].state = W_PREVIEWED;
        } else if (rc == 0) {
            w->stats.measured++;
            w->stats.ahead += (unsigned)ahead;
            w->stats.last_ms = ms;
            w->stats.last = cost;
            known(w, path, bins);
        } else if (rc > 0) w->stats.stopped++;
        else {
            w->stats.failed++;
            mark(w, path, W_FAILED);
            if (!strcmp(w->song[CUR].path, path)) answer(w, NULL);   /* (its preview, if one showed) */
        }
    }
    pthread_mutex_unlock(&w->mu);
    return NULL;
}

/* A song's path as the worker takes it: "" for none, a stream, or one too long */
static const char *wanted(const char *path)
{
    return !path || decoder_is_stream(path) || strlen(path) >= sizeof ((wsong_t *)0)->path ? "" : path;
}

/* The two songs set (under the lock): what is known of them carried over, the answer changed, the worker told */
static void set_songs(waver_t *w, const char *cur, const char *next)
{
    if (!strcmp(cur, w->song[CUR].path) && !strcmp(next, w->song[NEXT].path)) return;
    wsong_t was[N_SONGS];
    memcpy(was, w->song, sizeof was);
    const char *path[N_SONGS] = {cur, next};
    for (int k = 0; k < N_SONGS; k++) {
        wsong_t *s = &w->song[k];
        strcpy(s->path, path[k]);
        s->state = W_NEW;
        for (int j = 0; j < N_SONGS; j++)                      /* (the song to come, now playing: as far as it had got) */
            if (s->path[0] && !strcmp(s->path, was[j].path)) *s = was[j];
    }
    w->changed_ms = clock_ms();
    if (strcmp(cur, was[CUR].path)) {
        w->skipped = was[CUR].path[0] && cur[0] && w->changed_ms - w->cur_ms < w->skip_ms;
        w->cur_ms = w->changed_ms;
        w->answered = 0;
        if (cur[0]) w->stats.songs++;
        answer(w, w->song[CUR].state == W_KNOWN ? w->song[CUR].bins : NULL);
    }
    if (w->busy[0] && strcmp(w->busy, cur) && strcmp(w->busy, next)) flag_set(&w->stop, 1);
    if (!w->started && (cur[0] || next[0])) w->started = !pthread_create(&w->th, NULL, run, w);
    pthread_cond_broadcast(&w->cv);
}

void waver_want(waver_t *w, const char *path, const char *next)
{
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    if (w->use) set_songs(w, wanted(path), wanted(next));
    pthread_mutex_unlock(&w->mu);
}

void waver_use(waver_t *w, int on)
{
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    if (w->use != !!on) {
        w->use = !!on;
        if (!on) set_songs(w, "", "");                         /* (what is wanted: told again at the next waver_want) */
    }
    pthread_mutex_unlock(&w->mu);
}

void waver_allow(waver_t *w, int how)
{
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    if (w->allowed != how) {
        w->allowed = how;
        if (how == WAVER_NONE && w->busy[0]) flag_set(&w->stop, 1);
        w->changed_ms = clock_ms();                            /* (allowed again: after a moment, as a new song) */
        pthread_cond_broadcast(&w->cv);
    }
    pthread_mutex_unlock(&w->mu);
}

int waver_get(waver_t *w, uint8_t bins[WAVE_BINS], unsigned *seq)
{
    if (!w) return 0;
    pthread_mutex_lock(&w->mu);
    int have = w->have;
    if (have && bins) memcpy(bins, w->bins, WAVE_BINS);
    if (seq) *seq = w->seq;
    pthread_mutex_unlock(&w->mu);
    return have;
}

unsigned waver_seq(waver_t *w)
{
    unsigned seq = 0;
    waver_get(w, NULL, &seq);
    return seq;
}

void waver_stats(waver_t *w, waver_stats_t *out)
{
    memset(out, 0, sizeof *out);
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    *out = w->stats;
    pthread_mutex_unlock(&w->mu);
}

void waver_set_wait(waver_t *w, int ms)
{
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    w->wait_ms = ms < 0 ? 0 : ms;
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
}

void waver_set_skip(waver_t *w, int ms)
{
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    w->skip_ms = ms < 0 ? 0 : ms;
    pthread_mutex_unlock(&w->mu);
}

void waver_free(waver_t *w)
{
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    w->quit = 1;
    flag_set(&w->stop, 1);
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
    if (w->started) pthread_join(w->th, NULL);
    pthread_cond_destroy(&w->cv);
    pthread_mutex_destroy(&w->mu);
    free(w);
}
