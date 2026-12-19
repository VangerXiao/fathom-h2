/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * List a FAT32 folder tree by reading the partition directly: one read per
 * directory cluster, instead of the kernel's many small ones (on the H2's
 * 128 GB card, 32 KB clusters: listing ~500 folders went from ~21 s to a few).
 * Used only to tell quickly that nothing changed (library.c); any difference
 * falls back to an ordinary scan, so a mistake here can't corrupt the library.
 */
#ifndef FATHOM_FATWALK_H
#define FATHOM_FATWALK_H

#include <stdint.h>

/* Called for every file (not folder) under the start folder, with its path as
 * the kernel shows it (mount point + names), date and size. Names starting
 * with '.' are skipped, as walk() does. Return non-zero to stop. */
typedef int (*fatwalk_cb)(const char *path, int64_t mtime, int64_t size, void *ctx);

/* Walk `dev` (e.g. /dev/mmcblk0p1, mounted at `mount`) from the folder
 * `mount`/`rel` (e.g. "Music"; "" for the root). 0 on success, -1 if the
 * device isn't FAT32 or can't be read.
 * A card formatted exFAT (its boot sector says which) is walked too, by
 * exfatwalk.h, with the same callback and the same meaning: this is the one
 * call for either. There -1 is also the answer to anything on the card that
 * the kernel might show otherwise than a direct reading would. */
int fatwalk(const char *dev, const char *mount, const char *rel, fatwalk_cb cb, void *ctx);

/* tools (fathom-fatcheck --dangling): called for every file before cb, with
 * the entry's first cluster, what the FAT holds for it (0: free; 0xFFFFFFFF:
 * no such cluster) and its size. NULL: none. Not for concurrent walks.
 * FAT32 only: never called on an exFAT card (whose files may be past 4 GB,
 * and whose FAT says nothing of a file kept in one piece). */
typedef void (*fatwalk_entry_fn)(const char *path, uint32_t start, uint32_t fat, uint32_t size, void *ctx);
void fatwalk_set_entry_hook(fatwalk_entry_fn fn, void *ctx);

#endif
