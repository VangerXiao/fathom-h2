/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): reading an exFAT card (exfat.c). Read-only: nothing here
 * can write to the card. */
#ifndef FATHOM_EXFAT_H
#define FATHOM_EXFAT_H

#include <stddef.h>
#include <stdint.h>

enum {
    EXFAT_E_NONE  = -1,      /* no exFAT volume on the card */
    EXFAT_E_IO    = -2,      /* a read of the card failed */
    EXFAT_E_BAD   = -3,      /* it says exFAT but doesn't hold together (or this file's part of it doesn't) */
    EXFAT_E_NOENT = -4,      /* no such file or folder */
    EXFAT_E_INVAL = -5,      /* the call itself: no exfat_open before it, a folder read as a file... */
};

/* Reads n 512-byte sectors of the card starting at lba into buf: 0, or <0 if
 * it can't. Always 512-byte units, whatever sector size the volume declares.
 * n is 1 to EXFAT_BUF_SECTORS for the reader's own buffers and up to
 * EXFAT_RUN_SECTORS for a file's data.
 *
 * buf is either inside struct exfat (its two buffers are its first members,
 * at offsets 0 and 4096: align the struct and they are aligned) or inside the
 * buffer given to exfat_read, at the alignment that buffer and the offset
 * asked for give it. Storage that wants aligned buffers (Rockbox's
 * STORAGE_OVERLAP) has to bounce the others in this callback. */
typedef int (*exfat_read_fn)(void *ctx, uint64_t lba, uint32_t n, void *buf);

#define EXFAT_BUF_SECTORS 8      /* the work buffer: 4 KB of a folder at a time */
#define EXFAT_RUN_SECTORS 256    /* the most of a file read in one call: 128 KB */
#define EXFAT_NAME_MAX    255    /* a name's UTF-16 code units */

/* A found file or folder. Filled in by exfat_find and exfat_list; plain
 * values, good for as long as the card isn't changed. */
struct exfat_file {
    uint64_t size;           /* DataLength: the file's bytes (a folder's: its entries' bytes; the root's: 0, not known) */
    uint64_t valid;          /* ValidDataLength: what was written; from there to size reads as zeros */
    uint32_t first;          /* first cluster; 0 when it has none (an empty file) */
    uint32_t flags;          /* EXFAT_F_* */
};
#define EXFAT_F_DIR    1u    /* a folder */
#define EXFAT_F_CONTIG 2u    /* NoFatChain: its clusters follow one another, the FAT isn't asked */
#define EXFAT_F_ROOT   4u    /* the root folder: no size, its FAT chain says where it ends */

/* A walk along a FAT chain watched for going round (exfat.c's loop_step) */
struct exfat_loop {
    uint32_t mark, steps, limit;
};

/* An open volume: the caller's memory, 5.2 KB (sizeof(struct exfat) is 5208
 * on the X1000 and 5216 on a 64-bit host), no malloc anywhere. Nothing in it
 * is for the caller to change; `base` may be read (which volume was found),
 * and `read` and `ctx` used (the callback as it was given).
 * One reader at a time: not for two threads. */
struct exfat {
    uint8_t  buf[EXFAT_BUF_SECTORS * 512];   /* a folder's sectors, the boot region, a file's first and last partial sector */
    uint8_t  fat[512];                       /* one sector of the FAT (the partition table, while opening) */
    uint16_t name[EXFAT_NAME_MAX];           /* the name of the entry set being read */
    uint8_t  sec_shift;                      /* BytesPerSectorShift, 9..12 */
    uint8_t  clus_shift;                     /* a cluster's bytes, as a shift: 9..25 */
    exfat_read_fn read;
    void    *ctx;
    uint64_t buf_lba;                        /* what `buf` holds: buf_n sectors from buf_lba (buf_n 0: nothing) */
    uint64_t fat_cached;                     /* the sector `fat` holds (0: none; the FAT is never at 0) */
    uint64_t base;                           /* the volume's first sector on the card */
    uint64_t fat_lba;                        /* the FAT in use, and cluster 2, as card sectors */
    uint64_t heap_lba;
    uint32_t buf_n;
    uint32_t clusters;                       /* ClusterCount: clusters are numbered 2 .. clusters + 1 */
    uint32_t root;                           /* the root folder's first cluster */
    uint32_t cur_first, cur_idx, cur_clu;    /* where the last read of a chained file got to: cluster number cur_idx
                                              * of the file that starts at cur_first is cur_clu */
    struct exfat_loop cur_loop;              /* and that walk's watch for a chain going round */
    uint32_t magic;                          /* set by a successful exfat_open */
};

/* Finds the card's exFAT volume: the whole card, or the first one among the
 * partitions Rockbox would try (an MBR's entries; a GPT's basic data ones
 * without flags, as a Mac's Disk Utility makes). 0, or <0: EXFAT_E_NONE (no
 * exFAT volume), EXFAT_E_IO (a read failed), EXFAT_E_BAD (it says exFAT but
 * doesn't hold together).
 *
 * The boot sector's fields and the boot region's checksum are both checked;
 * when the main region (sectors 0..11) fails, the backup (12..23) is used if
 * it passes. The backup is only looked at when the first sector still says
 * "EXFAT   ": a card formatted FAT32 over exFAT keeps an intact exFAT backup
 * region, and must not be taken for exFAT.
 *
 * Call it again after the card is changed or swapped (what was read is kept). */
int exfat_open(struct exfat *fs, exfat_read_fn read, void *ctx);

/* "/uImage", "/fathom/boot-new", "/fathom/firmware": 0 and *f, or <0
 * (EXFAT_E_NOENT, _IO, _BAD). "/" is the root folder.
 *
 * ASCII paths only. ASCII letters match in either case, as exFAT's names do;
 * every other character has to be the same, and a name with a character
 * outside ASCII is never found (the volume's up-case table isn't read, nor
 * UTF-8 in `path`). No "." or "..": exFAT folders don't hold them. When two
 * entries have the same name, the first is found.
 *
 * An entry set that doesn't hold together (its checksum, its counts) is
 * treated as not there: a half-written name is EXFAT_E_NOENT. One whose
 * checksum is right but whose size or clusters can't be (larger than the
 * volume, out of range) is EXFAT_E_BAD when it's the one asked for. */
int exfat_find(struct exfat *fs, const char *path, struct exfat_file *f);

/* Up to len bytes of f from byte offset off into buf: how many were read (0
 * at the end, and never more than INT32_MAX), or <0. Whole sectors go straight
 * into buf, a run of clusters that follow one another in one call of the
 * read callback (EXFAT_RUN_SECTORS at most). Reading on from where the last
 * call stopped doesn't walk a chained file's FAT again from its start.
 * A folder isn't read this way (EXFAT_E_INVAL): exfat_list. */
int32_t exfat_read(struct exfat *fs, const struct exfat_file *f, uint64_t off, void *buf, uint32_t len);

uint64_t exfat_size(const struct exfat_file *f);
int exfat_is_dir(const struct exfat_file *f);

/* Where a file's first byte lies on the card: the 512-byte sector, for the
 * read callback (and for bootcount.c, which writes one sector of one file
 * there; nothing in exfat.c writes). 0 and *lba, or <0: EXFAT_E_INVAL for a
 * folder, EXFAT_E_BAD for a file with no bytes written or with sizes or a
 * cluster the volume can't hold. */
int exfat_first_lba(struct exfat *fs, const struct exfat_file *f, uint64_t *lba);

/* A folder's entries, one call of fn each, in the folder's order: the name as
 * stored (len UTF-16 code units, no 0 after them) and what exfat_find would
 * give. fn returns 0 to go on; anything else stops the listing and is what
 * exfat_list returns. 0 at the folder's end, or <0 (EXFAT_E_IO, _BAD, _INVAL
 * when dir isn't a folder). Entries that don't hold together are left out.
 *
 * fn may call exfat_find and exfat_read; `name` is only good until it does. */
typedef int (*exfat_list_fn)(void *ctx, const uint16_t *name, unsigned len, const struct exfat_file *f);
int exfat_list(struct exfat *fs, const struct exfat_file *dir, exfat_list_fn fn, void *ctx);

#endif
