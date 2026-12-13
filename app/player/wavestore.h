/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The waveforms measured (audio/wave.h), kept in one file: a table of slots,
 * a song's place in it found from its path, so one is read or added with a
 * read or a write of 144 bytes whatever the number kept, and nothing of it is
 * held in memory. A song is its path and its file's size and date: a file
 * changed under the same name is measured again. The file is the store's
 * alone: nothing else of the player's is touched, and losing it loses only
 * measurements that are made again.
 *
 * One thread at a time (the worker's, player/waver.h).
 */
#ifndef FATHOM_WAVESTORE_H
#define FATHOM_WAVESTORE_H

#include <stdint.h>

#include "audio/wave.h"

typedef struct { uint64_t key; uint32_t check; } wave_id_t;

/* A song's identity from its path (a CUE track's: its own, with its file's
 * size and date). 0, or -1: there is no such file. */
int wave_id(const char *path, wave_id_t *id);

/* 0 and its levels; 1: not kept (or kept for the file as it was); -1: the
 * store couldn't be read. */
int wavestore_get(const char *store, const wave_id_t *id, uint8_t bins[WAVE_BINS]);
/* Kept (over what was kept for it). 0, or -1. A store that is full grows
 * to twice its size first, which rewrites it. */
int wavestore_put(const char *store, const wave_id_t *id, const uint8_t bins[WAVE_BINS]);

/* (tests) the slots a new store starts with (0: the usual); a store's slots, or -1 */
void wavestore_test_first_slots(uint32_t slots);
long wavestore_slots(const char *store);

#endif
