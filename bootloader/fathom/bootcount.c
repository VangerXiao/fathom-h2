/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): an update's starts counted on an exFAT card.
 *
 * h2boot only reads an exFAT card (exfat.c), and Linux counts an update's
 * starts once it has the card mounted (usr/lib/fathom/cardboot.sh). A system
 * that dies before that counted nothing, and was started for ever. This is
 * the count of those starts, and the one thing h2boot writes on such a card.
 *
 * Not a file made, renamed or grown: that needs exFAT's allocation bitmap
 * and its checksummed folder entries written right, on the card that holds
 * the music, with no tool on the player to mend a mistake. Linux makes the
 * file, /fathom/boot-count, 512 bytes that are all the count's (the text
 * below and the number, a new line, then spaces and a last new line: a first
 * line short enough for a shell to read at every start, which it does a byte
 * at a time). h2boot overwrites those 512 bytes where they lie: one sector of one cluster that belongs to the file. The folder, the
 * FAT, the bitmap and the file's size are as they were; exFAT keeps no sum
 * of a file's bytes, and the file's times aren't looked at by anything.
 *
 * Before the write the sector has to be the count's, every byte of it
 * (bootcount_parse): a folder entry that points somewhere it shouldn't is
 * not written over. After it the sector is read again. Whatever fails, there
 * is no count for this start, which is how it was before this file.
 *
 * Who counts what: h2boot adds one before it starts an update's kernel
 * (exfatboot.c), and Linux puts 0 back as soon as it has the card. So the
 * count is of starts in a row that never got that far, and at two of them
 * the next start is the previous system's (bootpick.c, FATHOM_BOOT_STUCK).
 * With no update on trial nobody writes anything.
 */
#include "bootcount.h"

#include <string.h>

static const char text[] = "fathom-boot-count 1 tries ";
#define DIGIT (sizeof(text) - 1)

void bootcount_make(uint8_t *sec, int tries)
{
    memset(sec, ' ', BOOTCOUNT_SIZE);
    memcpy(sec, text, DIGIT);
    sec[DIGIT] = (uint8_t)('0' + tries);
    sec[DIGIT + 1] = '\n';
    sec[BOOTCOUNT_SIZE - 1] = '\n';
}

int bootcount_parse(const uint8_t *sec)
{
    if (memcmp(sec, text, DIGIT) || sec[DIGIT] < '0' || sec[DIGIT] > '9' || sec[DIGIT + 1] != '\n'
        || sec[BOOTCOUNT_SIZE - 1] != '\n')
        return -1;
    for (unsigned i = DIGIT + 2; i < BOOTCOUNT_SIZE - 1; i++)
        if (sec[i] != ' ')
            return -1;
    return sec[DIGIT] - '0';
}

int bootcount_find(struct exfat *fs, uint8_t *sec, struct bootcount *c)
{
    struct exfat_file f;
    uint64_t lba;
    if (exfat_find(fs, BOOTCOUNT_FILE, &f) < 0 || exfat_is_dir(&f))
        return -1;
    if (f.size != BOOTCOUNT_SIZE || f.valid != BOOTCOUNT_SIZE || exfat_first_lba(fs, &f, &lba) < 0)
        return -1;
    /* (not exfat_read: nothing of this sector may be in the reader's buffer) */
    if (fs->read(fs->ctx, lba, 1, sec) < 0)
        return -1;
    int tries = bootcount_parse(sec);
    if (tries < 0)
        return -1;
    c->lba = lba;
    c->tries = tries;
    return 0;
}

int bootcount_set(struct exfat *fs, const struct bootcount *c, int tries, bootcount_write_fn write, void *ctx,
                  uint8_t *sec)
{
    if (tries < 0 || tries > 9)
        return -1;
    bootcount_make(sec, tries);
    if (write(ctx, c->lba, sec) < 0)
        return -1;
    memset(sec, 0, BOOTCOUNT_SIZE);
    if (fs->read(fs->ctx, c->lba, 1, sec) < 0)
        return -1;
    return bootcount_parse(sec) == tries ? 0 : -1;
}
