/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "player/wavestore.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/fsafe.h"
#include "core/hash.h"
#include "library/cue.h"

/* The file: a header, then `slots` slots (a power of two). A song's slot is
 * the first free one from its key's place on, within WS_PROBE: looking one up
 * reads from there until it is found or an empty slot says it isn't kept.
 * Numbers as the machine has them: the file never leaves the player. */
#define WS_MAGIC   0x56415746u     /* "FWAV" */
#define WS_VERSION 1
#define WS_PROBE   16
#define WS_FIRST   1024            /* 148 KB: some 700 songs before it first grows */
#define WS_MOST    (1u << 17)      /* 19 MB, some 90,000 songs: past that a new song takes an old one's slot */

typedef struct { uint32_t magic; uint16_t version, bins; uint32_t slots, spare; } ws_head_t;
typedef struct {
    uint64_t key;                  /* 0: empty */
    uint32_t check;                /* the file's size and date */
    uint32_t sum;                  /* of the rest: a slot half written is one not kept */
    uint8_t  bins[WAVE_BINS];
} ws_slot_t;

static uint32_t g_first = WS_FIRST;
void wavestore_test_first_slots(uint32_t slots) { g_first = slots ? slots : WS_FIRST; }

int wave_id(const char *path, wave_id_t *id)
{
    char file[1024];
    const char *real = cue_part_file(path, file, sizeof file);
    struct stat st;
    if (!real || stat(real, &st) || !S_ISREG(st.st_mode)) return -1;
    id->key = fnv64(FNV64_START, path, strlen(path));
    if (!id->key) id->key = 1;
    id->check = (uint32_t)st.st_size ^ ((uint32_t)st.st_mtime * 2654435761u);
    return 0;
}

static uint32_t slot_sum(const ws_slot_t *s)
{
    uint32_t h = fnv32(FNV32_START, &s->key, sizeof s->key);
    h = fnv32(h, &s->check, sizeof s->check);
    return fnv32(h, s->bins, sizeof s->bins);
}

static off_t slot_at(uint32_t i) { return (off_t)sizeof(ws_head_t) + (off_t)i * (off_t)sizeof(ws_slot_t); }

/* The store open (flags: O_RDONLY or O_RDWR) and its header, if it is one of
 * ours and whole: the descriptor, or -1. */
static int ws_open(const char *store, int flags, ws_head_t *h)
{
    int fd = open(store, flags | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (pread(fd, h, sizeof *h, 0) == (ssize_t)sizeof *h && h->magic == WS_MAGIC && h->version == WS_VERSION &&
        h->bins == WAVE_BINS && h->slots >= 2 && h->slots <= WS_MOST && !(h->slots & (h->slots - 1)) &&
        !fstat(fd, &st) && st.st_size >= slot_at(h->slots))
        return fd;
    close(fd);
    return -1;
}

/* An empty store of `slots` at path (over what is there): its descriptor, open to read and write, or -1 */
static int ws_create(const char *path, uint32_t slots)
{
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    ws_head_t h = {WS_MAGIC, WS_VERSION, WAVE_BINS, slots, 0};
    if (pwrite(fd, &h, sizeof h, 0) != (ssize_t)sizeof h || ftruncate(fd, slot_at(slots))) {
        close(fd);
        unlink(path);
        return -1;
    }
    return fd;
}

/* A key's place in a store of `slots` (every bit of the key in it) */
static uint32_t ws_place(uint64_t key, uint32_t slots)
{
    key ^= key >> 33;
    key *= 0xff51afd7ed558ccdULL;
    key ^= key >> 33;
    return (uint32_t)key & (slots - 1);
}

/* id's slot in a store of `slots`: the one it is in (*found), else the first
 * it could take. -1: neither within WS_PROBE (the store is full there), or a
 * read failed (*found is -1 then). */
static long ws_find(int fd, uint32_t slots, const wave_id_t *id, int *found, ws_slot_t *s)
{
    *found = 0;
    long free_at = -1;
    uint32_t first = ws_place(id->key, slots);
    for (uint32_t k = 0; k < WS_PROBE; k++) {
        uint32_t i = (first + k) & (slots - 1);
        if (pread(fd, s, sizeof *s, slot_at(i)) != (ssize_t)sizeof *s) { *found = -1; return -1; }
        if (s->key == id->key && s->sum == slot_sum(s)) { *found = 1; return (long)i; }
        int unused = !s->key || s->sum != slot_sum(s);         /* (empty, or half written) */
        if (unused && free_at < 0) free_at = (long)i;
        if (!s->key) break;                                   /* nothing was ever placed past here */
    }
    return free_at;
}

/* id kept in the store open on fd. 0; -1: the card's error; 1: no place for
 * it (not with `force`: it then takes the slot at its key's place, and the
 * song that was there is measured again some day). */
static int ws_write(int fd, uint32_t slots, const wave_id_t *id, const uint8_t bins[WAVE_BINS], int force)
{
    ws_slot_t s;
    int found;
    long i = ws_find(fd, slots, id, &found, &s);
    if (i < 0 && found < 0) return -1;
    if (i < 0 && !force) return 1;
    if (i < 0) i = (long)ws_place(id->key, slots);
    memset(&s, 0, sizeof s);
    s.key = id->key;
    s.check = id->check;
    memcpy(s.bins, bins, WAVE_BINS);
    s.sum = slot_sum(&s);
    return pwrite(fd, &s, sizeof s, slot_at((uint32_t)i)) == (ssize_t)sizeof s ? 0 : -1;
}

int wavestore_get(const char *store, const wave_id_t *id, uint8_t bins[WAVE_BINS])
{
    ws_head_t h;
    int fd = ws_open(store, O_RDONLY, &h);
    if (fd < 0) return access(store, F_OK) ? 1 : -1;
    ws_slot_t s;
    int found;
    ws_find(fd, h.slots, id, &found, &s);
    close(fd);
    if (found < 0) return -1;
    if (!found || s.check != id->check) return 1;
    memcpy(bins, s.bins, WAVE_BINS);
    return 0;
}

/* The store rewritten with twice the slots: beside it, then put in its
 * place. 0, or -1 with the store as it was (the card's error or no room on
 * it, or the store is as big as it gets). */
static int ws_grow(const char *store, int fd, uint32_t slots)
{
    char tmp[1100];
    if (slots >= WS_MOST || file_tmp_name(tmp, sizeof tmp, store)) return -1;
    int out = ws_create(tmp, slots * 2), rc = out < 0 ? -1 : 0;
    ws_slot_t s;
    for (uint32_t i = 0; !rc && i < slots; i++) {
        if (pread(fd, &s, sizeof s, slot_at(i)) != (ssize_t)sizeof s) { rc = -1; break; }
        if (!s.key || s.sum != slot_sum(&s)) continue;
        rc = ws_write(out, slots * 2, &(wave_id_t){s.key, s.check}, s.bins, 1);
    }
    if (out >= 0) {
        if (!rc && fsync(out)) rc = -1;
        close(out);
    }
    if (!rc && !file_replace(tmp, store)) return 0;
    unlink(tmp);
    return -1;
}

int wavestore_put(const char *store, const wave_id_t *id, const uint8_t bins[WAVE_BINS])
{
    /* (no place for it: the store grows, once, and it is put in the new one,
     * or, if that couldn't be or still gives it none, over another song) */
    for (int grown = 0;; grown = 1) {
        ws_head_t h;
        int fd = ws_open(store, O_RDWR, &h);
        if (fd < 0) {                                         /* none, or not one of ours: a new one */
            fd = ws_create(store, g_first);
            if (fd < 0) return -1;
            h.slots = g_first;
        }
        int rc = ws_write(fd, h.slots, id, bins, grown);
        if (rc == 1 && ws_grow(store, fd, h.slots)) rc = ws_write(fd, h.slots, id, bins, 1);
        close(fd);
        if (rc <= 0) return rc;
    }
}

long wavestore_slots(const char *store)
{
    ws_head_t h;
    int fd = ws_open(store, O_RDONLY, &h);
    if (fd < 0) return -1;
    close(fd);
    return (long)h.slots;
}
