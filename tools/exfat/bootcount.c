/* SPDX-License-Identifier: GPL-2.0-or-later */
/* bootcount DEVICE [N]: h2boot's count of an update's starts (bootloader/
 * fathom/bootcount.c, over its exFAT reader exfat.c), run by hand on a card
 * or on an image of one that isn't mounted. The same code h2boot runs, for
 * trying it against a volume Linux or a computer made:
 *
 *   bootcount DEVICE      what the card's /fathom/boot-count says: a number,
 *                         or "none" (h2boot wouldn't count on this card)
 *   bootcount DEVICE N    N (0 to 9) written as h2boot writes it: the file's
 *                         512 bytes where they lie, then read again
 *
 * Built by hand (the bootloader's files are GPL-2.0-or-later, as this is):
 *   cc -O2 -Ibootloader/fathom tools/exfat/bootcount.c bootloader/fathom/bootcount.c \
 *      bootloader/fathom/exfat.c -o bootcount
 */
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "bootcount.h"

static int card;
static unsigned long writes;
static unsigned long long wrote_at;

static int rd(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    size_t len = (size_t)n * 512;
    return pread(card, buf, len, (off_t)(lba * 512)) == (ssize_t)len ? 0 : -1;
}

static int wr(void *ctx, uint64_t lba, const void *buf)
{
    (void)ctx;
    writes++;
    wrote_at = lba;
    if (pwrite(card, buf, 512, (off_t)(lba * 512)) != 512)
        return -1;
    return fsync(card) ? -1 : 0;
}

int main(int argc, char **argv)
{
    static struct exfat fs;
    static uint8_t sec[512];
    struct bootcount c;
    if (argc < 2 || argc > 3 || (argc == 3 && (argv[2][0] < '0' || argv[2][0] > '9' || argv[2][1]))) {
        fprintf(stderr, "usage: %s DEVICE [0-9]\n", argv[0]);
        return 2;
    }
    card = open(argv[1], argc == 3 ? O_RDWR : O_RDONLY);
    if (card < 0) {
        perror(argv[1]);
        return 2;
    }
    int r = exfat_open(&fs, rd, NULL);
    if (r) {
        fprintf(stderr, "no exFAT volume (%d)\n", r);
        return 2;
    }
    if (bootcount_find(&fs, sec, &c) < 0) {
        puts("none");
        return 1;
    }
    if (argc == 2) {
        printf("%d\n", c.tries);
        return 0;
    }
    r = bootcount_set(&fs, &c, argv[2][0] - '0', wr, NULL, sec);
    printf("%d -> %s: %s (%lu write, sector %llu; the volume's first is %llu, its cluster heap's %llu)\n", c.tries, argv[2],
           r ? "FAILED" : "written and read back", writes, wrote_at, (unsigned long long)fs.base,
           (unsigned long long)fs.heap_lba);
    return r ? 1 : 0;
}
