/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): a newer h2boot installing itself from the card: the
 * card and the flash for bootinstall.c (bootinstall-h2boot.c). */
#ifndef FATHOM_BOOTINSTALL_H2BOOT_H
#define FATHOM_BOOTINSTALL_H2BOOT_H

#include "bootinstall.h"
#include <stdbool.h>

/* This h2boot's id (build.sh makes it from everything it is built from):
 * the name of the image it is started from the card as, what the marker has
 * to ask for, and what Linux is told is running ("fathom.h2boot=" on the
 * command line). */
const char* fathom_h2boot_id(void);

/* The marker asks for this h2boot: BI_FILE read with rd and checked, the
 * flash read, and written if it differs (bi_install). The screen says
 * "Updating the bootloader" while it writes, and what came of a write. */
enum bi_result fathom_bootinstall(const struct bi_marker* m, bi_read_fn rd);

/* The recovery menu's Install and Restore (Rockbox's installer, patch 0019):
 * the flash's region off/len written as the self-install writes it, read
 * back and tried again (bi_write_region). 0: written; 1: it couldn't be,
 * and old, what was there, is back; -1: neither (old NULL: nothing to put
 * back). ndrv: the flash, open. */
int fathom_flash_write_checked(void* ndrv, uint32_t off, uint32_t len, const void* img, const void* old);

/* A FAT32 card, before /uImage is loaded: what bi_look() finds acted on.
 *   0   go on and load /uImage, which is a kernel (put back in place from
 *       /uImage.prev if it was an h2boot); *word, when not NULL, is for the
 *       command line after "fathom.blinstall="
 *   1   /uImage is another h2boot, the marker asks for it and the marker
 *       of an update on trial is there: load it and jump (boot.c, which
 *       has the screen's way of standing still for that). If it never
 *       comes up, the third start goes back to the kernel (bootpick.c)
 *   FATHOM_CHAIN_PREV  /uImage is an h2boot and the card wouldn't take the
 *       kernel's rename back into place (said on the screen): load
 *       /uImage.prev instead, and leave the update's count of starts alone
 *       (Linux puts the kernel back once it has the card)
 *   -1  nothing to start: /uImage is an h2boot and there is no kernel beside
 *       it (said on the screen) */
#define FATHOM_CHAIN_PREV 2
int fathom_chain_fat(const char** word);
/* The words a FAT32 card's kernel is given before the card's own, a space
 * after them: "fathom.h2boot=<id> ", with " fathom.blinstall=<word>" for a
 * word. (An exFAT card's are put together in exfatboot.c.) */
void fathom_chain_words(char* out, size_t cap, const char* word);
/* This h2boot was loaded over USB (jztool), not from the flash: Linux is
 * told so ("fathom.usb=1"), and the player then offers no bootloader update
 * (what the flash holds isn't known). */
bool fathom_h2boot_usb(void);
/* (after 1) it wouldn't load: the kernel back in its place; 0,
 * FATHOM_CHAIN_PREV or -1 as above */
int fathom_chain_fat_failed(const char** word);

#endif
