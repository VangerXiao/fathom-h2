/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): Linux started from an exFAT card, which h2boot reads and
 * writes one sector of, an update's count of starts (exfatboot.c). */
#ifndef FATHOM_EXFATBOOT_H
#define FATHOM_EXFATBOOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Is the card in the slot one only exfatboot.c can start from: a card, no
 * FAT volume of it mounted, and an exFAT volume found on it by reading.
 * With a FAT32 card mounted this is false without a sector read: nothing of
 * this file is for such a card. */
bool fathom_exfat_card(void);

/* A card in that is neither: no FAT volume of it mounted, and no exFAT one
 * found (NTFS, never formatted, or it can't be read). True after saying
 * "Can't read the SD card: it needs to be FAT32 or exFAT" for 10 s. */
bool fathom_card_unreadable(void);

/* What the recovery menu asked for (0: an ordinary start) */
enum {
    FATHOM_EXFAT_PREV = 1 << 0,     /* "Linux (previous system)": /uImage.prev */
    FATHOM_EXFAT_FW   = 1 << 1,     /* the Bluetooth and Wi-Fi firmware handed over again, whatever the card has */
};

/* A kernel ready to start: what x1000_boot_linux() takes */
struct fathom_exfat_boot {
    const void* image;              /* the kernel, inflated and checked */
    size_t length;                  /* what to move to `load`: the kernel, and for a gzip'd one handed nothing, as from a
                                     * FAT32 card, the rest of its block (see struct kernel in exfatboot.c) */
    uint32_t load, entry;           /* from its uImage header */
    const char* args;               /* the command line: "fathom.boot=ro[,prev] [rd_start=... rd_size=...] " and the card's */
    const char* file;               /* which file it is: "/uImage" or "/uImage.prev" */
    uint32_t rd_size;               /* the archive handed to Linux at 0x81c00000: its bytes (0: none) */
};

/* Everything boot_linux() does before the jump, by reading (and, with an
 * update's kernel on trial, one more in /fathom/boot-count): the logo at
 * the user's brightness, the kernel the markers in /fathom ask for (the other
 * one when that won't load), the card's /linux_cmdline.txt, and the files
 * h2boot has for the card (the chip's firmware out of the flash, the stock
 * system's version) as an archive in memory for Linux to write.
 * 0 and *b: start it. <0: it can't be started, the screen has said why. */
int fathom_exfat_boot(unsigned flags, struct fathom_exfat_boot* b);

/* For the menu's entries that write to the card, or read it through
 * Rockbox's FAT code: true, after saying "Needs a FAT32 card", when the card
 * is exFAT. */
bool fathom_needs_fat32(void);

/* The menu's Install and Restore, which only read a file, on an exFAT card:
 * path opened for reading (0), or <0 when the card isn't exFAT or has no
 * such file. Then read (bytes, fewer only at the end; <0 on an error) and
 * seek (0, <0 past the end) go through it, one file at a time; ctx unused. */
int fathom_exfat_source(const char* path);
int fathom_exfat_source_read(void* ctx, void* buf, unsigned size);
int fathom_exfat_source_seek(void* ctx, unsigned pos);

#ifdef H2BOOT_HOST
/* (tests: the card's sectors as exfat.c is given them) */
int fathom_exfat_card_read(void* ctx, uint64_t lba, uint32_t n, void* buf);
#endif

#endif
