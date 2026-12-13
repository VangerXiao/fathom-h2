/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * A song's waveform: how loud it is along its length, as WAVE_BINS levels
 * (0 to 255, the loudest stretch of the song 255), for a progress bar in the
 * song's own shape. Measured by decoding the file, which the H2 does many
 * times faster than it plays it.
 */
#ifndef FATHOM_WAVE_H
#define FATHOM_WAVE_H

#include <stdint.h>

#define WAVE_BINS 128

/* The samples of a song, added as they come (any number at a time, of a
 * length not known beforehand); then its levels. Blocks of frames, each
 * its energy: when the song outgrows them, pairs become one and a block is
 * twice as long, so a song of any length takes the same room. */
#define WAVE_BLOCKS (2 * WAVE_BINS)
typedef struct {
    uint64_t sum[WAVE_BLOCKS];     /* each block's squares, both channels */
    uint32_t block;                /* frames in a block */
    uint32_t n;                    /* blocks begun */
    uint32_t in_last;              /* frames in the last of them */
} wave_acc_t;

void wave_acc_init(wave_acc_t *a);
/* frames of decoder samples (audio/decoder.h: 32 bits, left-justified), interleaved */
void wave_acc_add(wave_acc_t *a, const int32_t *pcm, long frames, int channels);
/* 0 and the levels, or -1: nothing was added */
int  wave_acc_levels(const wave_acc_t *a, uint8_t bins[WAVE_BINS]);

/* A file's waveform. 0, 1: stopped before its end (*stop became nonzero;
 * stop may be NULL), -1: it couldn't be read (or is a stream: no file). */
int  wave_measure(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop);

/* What a measurement cost: the frames decoded and of how many (0: not
 * known), and what the file is */
typedef struct {
    uint64_t frames, total;
    uint32_t rate;
    uint8_t  bits;                 /* (0: lossy, or DSD) */
    char     codec[8];
} wave_cost_t;
int  wave_measure_cost(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop, wave_cost_t *cost);

/* What there is to show first of a song that is playing. For most that is
 * the whole's levels, as wave_measure_cost gives them (0). For the songs
 * whose whole takes long (a long song, or one of many samples a second, in
 * a kind of file the decoder goes about in cheaply: FLAC) it is a preview
 * (WAVE_PREVIEW): the levels of a stretch of frames at each bin's start, a
 * few seconds' work on the H2 whatever the song. A likeness, a seventh of
 * the height off a bar on average: to show until the whole is measured
 * (wave_measure_cost), not to keep. 1 stopped, -1 as wave_measure. */
#define WAVE_PREVIEW 2
int  wave_first(const char *path, uint8_t bins[WAVE_BINS], const volatile int *stop, wave_cost_t *cost);
/* (tools, tests) a preview's frames a bin (0: as built); any: every file of at least that many frames a bin gets one */
void wave_set_preview(uint32_t frames_a_bin, int any);

/* n levels (1 to 255 wide) out of a song's WAVE_BINS: each the loudest of the
 * bins it stands for (fewer bars than bins), or its bin's (more). */
void wave_resample(const uint8_t bins[WAVE_BINS], uint8_t *out, int n);

#endif
