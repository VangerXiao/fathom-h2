/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The waveform of the song that is playing, found on a thread of its own
 * behind the music and the interface: from the store (player/wavestore.h) if
 * it was measured before, else measured (audio/wave.h) and kept. Then the
 * same for the song that comes next, so that it is known by the time it
 * plays: with songs played one after another, or passed over a few seconds
 * each, a song has its waveform as it starts.
 *
 * A measurement starts only once the two songs have stayed the same for a
 * moment, and one under way stops as soon as its song is neither of them:
 * going through songs quickly measures none. One under way for the song
 * that comes next goes on when that song starts. And while songs are passed
 * over a few seconds each, the song to come is measured before the one
 * playing: the playing one's would only be dropped with it, the next one's
 * is there when it is reached.
 *
 * A playing song whose measurement takes long (a long one, or one of many
 * samples a second) is first answered with a preview (wave_first), a few
 * seconds' work, and then with what the whole of it gives: only that is kept.
 */
#ifndef FATHOM_WAVER_H
#define FATHOM_WAVER_H

#include "audio/wave.h"

typedef struct waver waver_t;

/* store: the store's file. NULL if it couldn't be made. Its thread starts
 * with the first song wanted. */
waver_t *waver_new(const char *store);
void waver_free(waver_t *w);

/* The song playing now is `path`, and `next` comes after it (either NULL, or
 * a stream: none). Call as often as wanted: the same again changes nothing. */
void waver_want(waver_t *w, const char *path, const char *next);
/* Waveforms are shown (1) or not (0, as at first: nothing is looked up or
 * measured, whatever is wanted). The interface's: a theme with a waveform
 * in it. */
void waver_use(waver_t *w, int on);
/* Measuring may go on (WAVER_ALL, as at first), must wait (WAVER_NONE: one
 * under way stops, and starts again from the song's start when it may), or
 * no new one may start (WAVER_NO_NEW: one under way goes on to its end).
 * Looking a song up in the store goes on whichever. The device's: none
 * during a scan, no new one while memory is short. */
enum { WAVER_NONE, WAVER_ALL, WAVER_NO_NEW };
void waver_allow(waver_t *w, int how);

/* The playing song's levels, if they are known: 1 and bins, else 0. *seq
 * (may be NULL) changes whenever the answer does: ask again only then. */
int  waver_get(waver_t *w, uint8_t bins[WAVE_BINS], unsigned *seq);
unsigned waver_seq(waver_t *w);

/* What the worker has done since waver_new: songs found in the store,
 * measured to the end (ahead: those of them measured as the song to come),
 * shown as a preview first (audio/wave.h), given up half way (neither song
 * any more), not measurable; and the last one measured: how long it took,
 * and what it was; and how long the last preview took. And what came of it:
 * the songs that have played, how many of them had an answer while they
 * did, and how long after they started in all (ms: 0 for one known ahead). */
typedef struct {
    unsigned found, measured, ahead, previews, stopped, failed;
    unsigned last_ms, preview_ms;
    wave_cost_t last;
    unsigned songs, answered, answer_ms;
} waver_stats_t;
void waver_stats(waver_t *w, waver_stats_t *out);

/* How long the two songs must have stayed the same before one is measured,
 * in ms (as built: WAVER_WAIT_MS) */
#define WAVER_WAIT_MS 1000
void waver_set_wait(waver_t *w, int ms);
/* A song left sooner than this was passed over, and the one after it is taken
 * for another that will be while it is no older itself, in ms (as built:
 * WAVER_SKIP_MS; 0: never) */
#define WAVER_SKIP_MS 10000
void waver_set_skip(waver_t *w, int ms);

#endif
