/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): a newer h2boot installing itself from the card (bootinstall.c). */
#ifndef FATHOM_BOOTINSTALL_H
#define FATHOM_BOOTINSTALL_H

#include <stddef.h>
#include <stdint.h>

/* The card's files (the player stages them, app/net/update.c: bootup_arm) */
#define BI_MARKER   "/fathom/boot-install"            /* asked for: "id=", "erosq=", "dry=1" */
#define BI_FILE     "/fathom/boot/bootloader.erosq"   /* what goes into the flash */
#define BI_FILE_MAX (256u * 1024)
#define BI_ID_MAX   24

/* A system image's first 64 bytes (its uImage header): 1 and its id when it
 * is no kernel but an h2boot to be started from the card, which is said by
 * its name alone, "h2boot <id>"; 0 for anything else. */
int bi_chain_id(const uint8_t header[64], char id[BI_ID_MAX + 1]);

struct bi_marker {
    char id[BI_ID_MAX + 1];     /* the h2boot that is to install itself */
    uint32_t crc, size;         /* of BI_FILE */
    int dry;                    /* everything but the write */
};
/* The marker's text ("id=b1c2...\nerosq=89abcdef 112640\n", and "dry=1\n"
 * for a trial): 0, or -1 for one that doesn't say all of it. */
int bi_marker_parse(const char *text, size_t len, struct bi_marker *m);

/* Up to max bytes of a file of the card, from its start: how many, or <0
 * (none, a folder, a read that failed). */
typedef int32_t (*bi_read_fn)(const char *path, void *buf, uint32_t max);

/* What /uImage is to the h2boot running (me: its id):
 *   BI_CHAIN_NONE   a kernel, or nothing: the start as ever
 *   BI_CHAIN_MINE   this very h2boot. Install if the marker asks (*asked,
 *                   *m), then start the kernel beside it, /uImage.prev
 *   BI_CHAIN_START  another h2boot, and the marker asks for that one: start it
 *   BI_CHAIN_STALE  another, which nothing asks for: the kernel beside it */
enum bi_chain { BI_CHAIN_NONE, BI_CHAIN_MINE, BI_CHAIN_START, BI_CHAIN_STALE };
enum bi_chain bi_look(bi_read_fn rd, const char *me, int *asked, struct bi_marker *m);

/* CRC-32 as zlib's and a uImage's: 0 to begin */
uint32_t bi_crc32(uint32_t crc, const void *data, size_t len);

/* A part of the flash and the member of BI_FILE (a tar) that goes there:
 * the part's whole length is written, 0xff after the member's end. */
struct bi_part {
    const char *name;
    uint32_t offset, length;
};
/* A member of a tar held in memory: 0 with its bytes, -1 none (or a header
 * that doesn't add up, a member past the end, one that is no plain file). */
int bi_tar_find(const uint8_t *tar, size_t len, const char *name, const uint8_t **data, uint32_t *size);
/* The whole blocks of the flash the parts lie in */
void bi_region(const struct bi_part *parts, int n, uint32_t block, uint32_t *off, uint32_t *len);
/* The parts put into img, which holds what the flash has from img_off on:
 * 0, or -1 with img not to be used (a member missing or longer than its part). */
int bi_patch(uint8_t *img, uint32_t img_off, uint32_t img_len, const struct bi_part *parts, int n, const uint8_t *tar,
             size_t tar_len);

/* The flash, in whole blocks: 0 or <0. write erases what it writes. */
struct bi_flash {
    int (*read)(void *ctx, uint32_t off, uint32_t len, void *buf);
    int (*write)(void *ctx, uint32_t off, uint32_t len, const void *buf);
    void (*writing)(void *ctx);         /* (may be NULL) just before the first write: say so */
    void *ctx;
};

enum bi_result {
    BI_DONE,            /* written, and read back the same */
    BI_SAME,            /* the flash has it already: nothing written */
    BI_DRY_SAME,        /* (a trial) it has it already */
    BI_DRY_DIFFERS,     /* (a trial) it would have been written */
    BI_STALE,           /* an h2boot image with no marker that asks for it */
    BI_NOT_ME,          /* the marker asks for another h2boot than the one running */
    BI_BAD_MARKER,
    BI_NO_FILE,
    BI_BAD_FILE,        /* not the length or CRC the marker gives, or not the tar it should be */
    BI_NO_MEMORY,
    BI_FLASH_READ,      /* the flash couldn't be read: nothing written */
    BI_RESTORED,        /* the write failed; what was there before is back, read back the same */
    BI_BROKEN,          /* the write failed and so did putting back what was there */
};
/* For the kernel's command line, after "fathom.blinstall=" (the player reads
 * it: app/net/update.c) */
const char *bi_word(enum bi_result r);

/* The whole of it, with the file read and the marker parsed: me is the id of
 * the h2boot running. Three buffers of cap bytes each, cap at least the
 * region (BI_NO_MEMORY). Nothing is written unless the marker is for me, the
 * file is the marker's to the byte, every part is in it and the flash, read,
 * differs from the result; then the region is written, read back and
 * compared, up to BI_WRITES times, and if it never reads back right, what
 * was there before is written back the same way. */
#define BI_WRITES 3
enum bi_result bi_install(const struct bi_marker *m, const char *me, const uint8_t *file, size_t file_len,
                          const struct bi_part *parts, int n, uint32_t block, const struct bi_flash *fl, uint8_t *img,
                          uint8_t *old, uint8_t *check, uint32_t cap);

/* The write itself, as bi_install does it: img written to the region, read
 * back into check and compared, up to BI_WRITES times; if it never reads
 * back right, old (when there is one) written back the same way. BI_DONE,
 * BI_RESTORED, or BI_BROKEN. (Also the menu's Install and Restore, through
 * fathom_flash_write_checked: bootinstall-h2boot.c.) */
enum bi_result bi_write_region(const struct bi_flash *fl, uint32_t off, uint32_t len, const uint8_t *img, const uint8_t *old,
                               uint8_t *check);

#endif
