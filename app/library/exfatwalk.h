/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The quick walk (fatwalk.h) for a card formatted exFAT: a folder tree listed
 * by reading the partition directly, each file with the path, date and size
 * that Linux's exfat driver shows for it through readdir() and stat(). Callers
 * use fatwalk(), which tells the two file systems apart; what's here is for
 * that, for the tests and for tools.
 *
 * Used only to tell quickly that nothing changed, so the rule is the same and
 * stricter: whatever the kernel might show otherwise than this reading would
 * (a damaged entry, a name it can't look up, two entries of one name, a mount
 * option that isn't modelled) makes the walk fail, -1, and the caller's
 * ordinary walk takes over. exfatwalk.c says what, case by case.
 */
#ifndef FATHOM_EXFATWALK_H
#define FATHOM_EXFATWALK_H

#include <stddef.h>
#include <stdint.h>

#include "fatwalk.h"

/* What a walk met, for the tests and tools (exfatwalk_opts_t.stats). */
typedef struct {
    const char *why;          /* a walk that failed: what stopped it (NULL: the device couldn't be opened, or nothing did) */
    unsigned dirs;            /* folders read */
    unsigned chained_dirs;    /* of them, not the root: those whose clusters are found through the FAT */
    unsigned split_dirs;      /* of those: the ones whose clusters don't follow one another on the card */
    unsigned max_clusters;    /* the most clusters read of one folder */
    unsigned deleted;         /* deleted entries passed over */
    size_t peak_dir;          /* the largest folder held in memory, bytes */
} exfatwalk_stats_t;

/* The mount options that change what the kernel shows (fs/exfat/super.c). */
typedef struct {
    int time_offset;          /* time_offset=: minutes east of UTC, for the dates written without their own offset (0: the kernel's default) */
    int keep_last_dots;       /* keep_last_dots: names ending in '.' can be looked up (without it stat() can't find them) */
    exfatwalk_stats_t *stats; /* NULL: none wanted */
} exfatwalk_opts_t;

/* Walk the exFAT partition `dev`, mounted at `mount`, from `mount`/`rel`: as
 * fatwalk(). The options are the mount's own, read from /proc/mounts (not
 * listed there, a card image in a test: the kernel's defaults; mounted sys_tz
 * or with another iocharset than utf8: -1). 0 on success, -1 otherwise. */
int exfatwalk(const char *dev, const char *mount, const char *rel, fatwalk_cb cb, void *ctx);

/* The same, with the options given. */
int exfatwalk_opts(const char *dev, const char *mount, const char *rel, const exfatwalk_opts_t *o,
                   fatwalk_cb cb, void *ctx);

/* The options exfatwalk() would use for `mount`, into `o` (zeroed by the
 * caller, its stats apart): 0, or -1 when it is mounted in a way the walk
 * doesn't follow. */
int exfatwalk_mount_opts(const char *mount, exfatwalk_opts_t *o);
int exfatwalk_mount_opts_from(const char *mounts, const char *mount, exfatwalk_opts_t *o);   /* tests: from another file than /proc/mounts */

#endif
