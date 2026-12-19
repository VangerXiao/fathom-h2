/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): a few files handed to Linux in memory, as a cpio archive
 * the kernel unpacks into its root file system (bootcpio.c). */
#ifndef FATHOM_BOOTCPIO_H
#define FATHOM_BOOTCPIO_H

#include <stddef.h>
#include <stdint.h>

#define BOOTCPIO_HDR     110u       /* an entry's header: "070701" and 13 fields of 8 hex digits */
#define BOOTCPIO_TRAILER 124u       /* the last entry, "TRAILER!!!": its header and name, padded */
#define BOOTCPIO_NAME_MAX 255u      /* a name's length, without its 0 */

enum {
    BOOTCPIO_FULL = -1,             /* the buffer is too small: nothing was added */
    BOOTCPIO_BAD = -2,              /* a name that can't be, a folder that isn't there yet, the same name twice, after the end */
};

struct bootcpio {
    uint8_t *buf;                   /* the caller's */
    uint32_t cap;                   /* (rounded down to a multiple of block) */
    uint32_t len;                   /* bytes used */
    uint32_t block;
    uint32_t ino;                   /* the next entry's inode number */
    int ended;
};

/* An empty archive in buf (cap bytes). block: what its final length is a
 * multiple of, a power of two from 4 up (4096 for the kernel: the pages of an
 * initrd are given back whole; 512 is cpio's own). 0, BOOTCPIO_FULL when not
 * even the trailer fits, BOOTCPIO_BAD for a block that can't be. */
int32_t bootcpio_begin(struct bootcpio *c, void *buf, uint32_t cap, uint32_t block);

/* A folder ("fathom-boot", "fathom-boot/firmware": no "/" first or last), its
 * permissions in mode (0755). The folder it's in must have been added before
 * it: the kernel makes none by itself. The bytes used so far, or <0. */
int32_t bootcpio_dir(struct bootcpio *c, const char *name, uint32_t mode);

/* A file: its name (its folder added before it), its len bytes and its
 * permissions (0644). The bytes used so far, or <0 with nothing added. */
int32_t bootcpio_file(struct bootcpio *c, const char *name, const void *data, uint32_t len, uint32_t mode);

/* The trailer, and zeros up to a multiple of block: the archive's length,
 * what the kernel is given as rd_size. Every add leaves room for it, so after
 * a begin that worked this can't fail for want of room. */
int32_t bootcpio_end(struct bootcpio *c);

#endif
