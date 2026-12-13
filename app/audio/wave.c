/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "audio/wave.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/decoder.h"
#include "core/thread.h"

#define WAVE_BLOCK_FIRST 256       /* frames in a block at first: a song of a second and a half fills them */
#define WAVE_CHUNK 128             /* frames summed in 32 bits before they are added to a block */

void wave_acc_init(wave_acc_t *a)
{
    memset(a, 0, sizeof *a);
    a->block = WAVE_BLOCK_FIRST;
}

/* Every block full and more to come: each pair one block, of twice the length */
static void acc_fold(wave_acc_t *a)
{
    for (int i = 0; i < WAVE_BLOCKS / 2; i++) a->sum[i] = a->sum[2 * i] + a->sum[2 * i + 1];
    memset(a->sum + WAVE_BLOCKS / 2, 0, sizeof a->sum / 2);
    a->n = WAVE_BLOCKS / 2;
    a->block *= 2;
    a->in_last = a->block;                 /* (the last of them was full: so is the pair) */
}

/* The squares of n frames (n <= WAVE_CHUNK), of the samples' top 12 bits: 23
 * bits a frame at most, so 128 of them in 32 bits, which the H2's processor
 * adds in one step where 64 bits take several. */
static uint32_t chunk_energy(const int32_t *pcm, int n, int channels)
{
    uint32_t e = 0;
    if (channels == 2) {
        for (int i = 0; i < n; i++) {
            int32_t l = pcm[2 * i] >> 20, r = pcm[2 * i + 1] >> 20;
            e += (uint32_t)(l * l) + (uint32_t)(r * r);
        }
    } else {
        for (int i = 0; i < n; i++) {
            int32_t m = pcm[(long)i * channels] >> 20;
            e += 2 * (uint32_t)(m * m);
        }
    }
    return e;
}

void wave_acc_add(wave_acc_t *a, const int32_t *pcm, long frames, int channels)
{
    if (channels < 1) return;
    while (frames > 0) {
        if (!a->n || a->in_last == a->block) {            /* a new block */
            if (a->n == WAVE_BLOCKS) acc_fold(a);
            a->n++;
            a->in_last = 0;
        }
        long room = (long)(a->block - a->in_last), n = frames < room ? frames : room;
        if (n > WAVE_CHUNK) n = WAVE_CHUNK;
        a->sum[a->n - 1] += chunk_energy(pcm, (int)n, channels);
        a->in_last += (uint32_t)n;
        pcm += n * channels;
        frames -= n;
    }
}

/* Each bin's mean square as its level: its root, of the loudest bin's as 255 */
static void levels_of(const double ms[WAVE_BINS], uint8_t bins[WAVE_BINS])
{
    double top = 0;
    for (int i = 0; i < WAVE_BINS; i++) if (ms[i] > top) top = ms[i];
    for (int i = 0; i < WAVE_BINS; i++) {
        double v = top > 0 ? sqrt(ms[i] / top) * 255.0 + 0.5 : 0;
        bins[i] = (uint8_t)(v > 255 ? 255 : v);
    }
}

int wave_acc_levels(const wave_acc_t *a, uint8_t bins[WAVE_BINS])
{
    if (!a->n) return -1;
    uint64_t total = (uint64_t)(a->n - 1) * a->block + a->in_last;
    if (!total) return -1;
    /* each bin its share of the song's frames; a block that lies across two
     * bins gives each the part of its energy that its frames in it are */
    double ms[WAVE_BINS];
    for (int i = 0; i < WAVE_BINS; i++) {
        double from = (double)total * i / WAVE_BINS, to = (double)total * (i + 1) / WAVE_BINS, e = 0;
        uint32_t k0 = (uint32_t)(from / a->block), k1 = (uint32_t)(to / a->block);
        for (uint32_t k = k0; k <= k1 && k < a->n; k++) {
            double b0 = (double)k * a->block, len = k == a->n - 1 ? a->in_last : a->block, b1 = b0 + len;
            double lo = from > b0 ? from : b0, hi = to < b1 ? to : b1;
            if (hi > lo && len > 0) e += (double)a->sum[k] * (hi - lo) / len;
        }
        ms[i] = to > from ? e / (to - from) : 0;
    }
    levels_of(ms, bins);
    return 0;
}

/* ---------- a file's ---------- */

enum { READ_FRAMES = 4096 };       /* frames asked of the decoder at a time (32 KB of samples) */
/* A preview's frames a bin: four of FLAC's usual blocks, a third of a second
 * of a CD's sound out of the two seconds or so a bin of a four-minute song
 * is. On the H2 that is some 3 s of work whatever the song. */
#define WAVE_PREVIEW_FRAMES 16384
/* The songs worth a preview: those the whole of which is some 10 s of work
 * or more on the H2 (nine minutes of a CD's sound, two of 24/192) */
#define WAVE_PREVIEW_FROM 24000000

static uint32_t g_preview_frames = WAVE_PREVIEW_FRAMES;
static int g_preview_any;

void wave_set_preview(uint32_t frames_a_bin, int any)
{
    g_preview_frames = frames_a_bin ? frames_a_bin : WAVE_PREVIEW_FRAMES;
    g_preview_any = any;
}

/* The kinds of file whose decoder goes to a place in them at little cost */
static int cheap_to_seek(const audio_format_t *f)
{
    return !strcmp(f->codec, "FLAC");
}

/* Every frame from where the decoder is: 0 (all read), 1 stopped, -1 a read failed */
static int measure_whole(decoder_t *d, int32_t *buf, const volatile int *stop, uint8_t bins[WAVE_BINS], uint64_t *done)
{
    wave_acc_t *a = malloc(sizeof *a);
    if (!a) return -1;
    wave_acc_init(a);
    long n = 0;
    while (!flag_get(stop) && (n = decoder_read(d, buf, READ_FRAMES)) > 0) {
        wave_acc_add(a, buf, n, 2);                    /* (a mono file comes as two channels) */
        *done += (uint64_t)n;
    }
    int rc = n < 0 ? -1 : flag_get(stop) ? 1 : wave_acc_levels(a, bins);
    free(a);
    return rc;
}

/* A stretch of frames at each bin's start. 0, 1 stopped, -1: the decoder
 * couldn't be sent somewhere or gave nothing there. */
static int measure_sampled(decoder_t *d, uint64_t total, int32_t *buf, const volatile int *stop,
                           uint8_t bins[WAVE_BINS], uint64_t *done)
{
    double ms[WAVE_BINS];
    for (int i = 0; i < WAVE_BINS; i++) {
        if (flag_get(stop)) return 1;
        if (i && decoder_seek(d, total * (uint64_t)i / WAVE_BINS)) return -1;   /* (the first: where it is) */
        uint64_t e = 0;
        uint32_t got = 0;
        while (got < g_preview_frames) {
            long want = (long)(g_preview_frames - got) < READ_FRAMES ? (long)(g_preview_frames - got) : READ_FRAMES;
            long n = decoder_read(d, buf, want);
            if (n < 0) return -1;
            if (n == 0) break;                         /* (the file's end, in its last bin) */
            for (long at = 0; at < n; at += WAVE_CHUNK)
                e += chunk_energy(buf + at * 2, (int)(n - at < WAVE_CHUNK ? n - at : WAVE_CHUNK), 2);
            got += (uint32_t)n;
        }
        if (!got && i < WAVE_BINS - 1) return -1;
        ms[i] = got ? (double)e / got : 0;
        *done += got;
    }
    levels_of(ms, bins);
    return 0;
}

/* path's levels: the whole's (0), or with `first` a preview's if it is a
 * song for one (WAVE_PREVIEW). 1 stopped, -1. */
static int measure(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop, wave_cost_t *cost, int first)
{
    if (cost) memset(cost, 0, sizeof *cost);
    if (!path || decoder_is_stream(path)) return -1;
    audio_format_t f;
    decoder_t *d = decoder_open(path, &f);
    if (!d) return -1;
    int32_t *buf = malloc(READ_FRAMES * 2 * sizeof *buf);  /* (32 KB, while this song is measured) */
    uint64_t done = 0;
    int rc = -1;
    if (buf && flag_get(stop)) rc = 1;                     /* (while it was opened) */
    else if (buf) {
        if (first && (g_preview_any ? f.total_frames >= (uint64_t)WAVE_BINS * g_preview_frames
                                    : cheap_to_seek(&f) && f.total_frames >= WAVE_PREVIEW_FROM)) {
            rc = measure_sampled(d, f.total_frames, buf, stop, bins, &done);
            if (rc == 0) rc = WAVE_PREVIEW;
            else if (rc < 0 && decoder_seek(d, 0)) {       /* (it couldn't be: whole, from its start again) */
                decoder_close(d);
                d = decoder_open(path, &f);
            }
        }
        if (rc < 0 && d) {
            done = 0;
            rc = measure_whole(d, buf, stop, bins, &done);
        }
    }
    if (d) decoder_close(d);
    free(buf);
    if (cost) {
        *cost = (wave_cost_t){.frames = done, .total = f.total_frames, .rate = f.rate, .bits = (uint8_t)f.bits};
        snprintf(cost->codec, sizeof cost->codec, "%s", f.codec);
    }
    return rc;
}

int wave_measure_cost(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop, wave_cost_t *cost)
{
    return measure(path, bins, stop, cost, 0);
}

int wave_measure(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop)
{
    return measure(path, bins, stop, NULL, 0);
}

int wave_first(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop, wave_cost_t *cost)
{
    return measure(path, bins, stop, cost, 1);
}

void wave_resample(const uint8_t bins[WAVE_BINS], uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) {
        int b0 = i * WAVE_BINS / n, b1 = (i + 1) * WAVE_BINS / n;
        uint8_t v = bins[b0];
        for (int b = b0 + 1; b < b1; b++) if (bins[b] > v) v = bins[b];
        out[i] = v;
    }
}
