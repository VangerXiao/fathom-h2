/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): the one sector h2boot writes on an exFAT card, the count
 * of an update's starts that Linux never saw (bootcount.c). */
#ifndef FATHOM_BOOTCOUNT_H
#define FATHOM_BOOTCOUNT_H

#include "exfat.h"

#define BOOTCOUNT_FILE "/fathom/boot-count"
#define BOOTCOUNT_SIZE 512              /* the file's bytes: one sector, all of it this file's */

/* Writes the one 512-byte sector at lba from buf: 0, or <0 if it can't. */
typedef int (*bootcount_write_fn)(void *ctx, uint64_t lba, const void *buf);

/* The count as found (bootcount_find) */
struct bootcount {
    uint64_t lba;                       /* the sector of the card it is in */
    int tries;                          /* 0 to 9 */
};

/* The file's 512 bytes for a count of 0 to 9, and the count in such bytes:
 * -1 unless every one of them is as bootcount_make writes it. */
void bootcount_make(uint8_t *sec, int tries);
int bootcount_parse(const uint8_t *sec);

/* The card's count: 0 and *c, or <0 when the card has none that can be
 * relied on (no such file, a folder, not 512 bytes all written, or bytes
 * that aren't the count's). The sector is read with the volume's own
 * callback into sec (512 bytes, aligned as that callback wants them). */
int bootcount_find(struct exfat *fs, uint8_t *sec, struct bootcount *c);

/* The count changed where it is: the sector written, read again and found
 * to say `tries`: 0, or <0 (nothing written when tries isn't 0 to 9). Only
 * ever the sector bootcount_find gave, which it has just seen to be the
 * count's. */
int bootcount_set(struct exfat *fs, const struct bootcount *c, int tries, bootcount_write_fn write, void *ctx,
                  uint8_t *sec);

#endif
