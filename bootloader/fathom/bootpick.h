/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): which kernel to start after an update (bootpick.c). */
#ifndef FATHOM_BOOTPICK_H
#define FATHOM_BOOTPICK_H

/* Before loading /uImage: a kernel an update put there gets two starts to
 * reach the player; on the third, the one before it goes back in place.
 * 1 if it fell back now. */
int fathom_boot_pick(void);
/* /uImage won't load at all: the one before it back in place at once.
 * 0 if it did (load /uImage again), -1 if there's none to go back to. */
int fathom_boot_fall_back(void);
/* The same for the recovery menu's "Linux (previous system)": the note the
 * player reads (fathom/boot-fell-back) says it was asked for */
int fathom_boot_fall_back_asked(void);

/* 1 with the marker of an update on trial on the card (boot-new, boot-try1
 * or boot-try2): fathom_boot_pick() counts this start */
int fathom_boot_on_trial(void);

/* /uImage is no kernel but an h2boot put there to be started from the card
 * (bootinstall.c), and it has had its start: the kernel beside it,
 * /uImage.prev, back in its place, and the markers of the trial gone. 0, or
 * -1 with no kernel beside it (nothing changed). */
int fathom_chain_put_back(void);

/* ---- a card h2boot only reads (exFAT) ----
 * Neither of the two above is for such a card: they write. There the choice
 * of kernel comes from what the card holds, and Linux, once up, does the
 * counting and the renaming (usr/lib/fathom/cardboot.sh, which reads the
 * markers the same way and acts on the word given here).
 *
 * What was seen: which of the markers in /fathom exist, and whether the
 * recovery menu's "Linux (previous system)" asked. */
enum {
    FATHOM_BOOT_NEW   = 1 << 0,     /* boot-new: an update's kernel, not started yet */
    FATHOM_BOOT_TRY1  = 1 << 1,     /* boot-try1: started once without the player getting up */
    FATHOM_BOOT_TRY2  = 1 << 2,     /* boot-try2: twice */
    FATHOM_BOOT_BACK  = 1 << 3,     /* boot-back: Linux has begun putting the previous kernel back */
    FATHOM_BOOT_ASKED = 1 << 4,     /* the menu asked for the previous system */
    FATHOM_BOOT_STUCK = 1 << 5,     /* boot-count: the update's kernel was started twice and Linux never had the card */
};
/* The starts an update's kernel gets, by either count: Linux's (the markers)
 * or h2boot's own, of starts Linux never saw (bootcount.c). */
#define FATHOM_BOOT_STARTS 2
/* 1 when an update's kernel is on trial and this start is one of its own:
 * one of its three markers is there and nothing has sent the start to
 * /uImage.prev. Only then does h2boot's own count apply: read before the
 * order is asked for (at FATHOM_BOOT_STARTS: FATHOM_BOOT_STUCK), and one
 * more written when it is /uImage that starts. */
int fathom_boot_ro_trial(unsigned seen);
/* The two images in the order to try them: order[0], and order[1] if that
 * one won't load. /uImage.prev first when it was asked for, when going back
 * has begun, when the update's kernel is stuck before Linux has the card, or
 * at the third start (boot-try2 with neither boot-new nor
 * boot-try1 there: the order fathom_boot_pick reads them in, so a marker
 * left by an earlier update doesn't count against a new one). */
void fathom_boot_ro_order(unsigned seen, const char *order[2]);
/* The word for the kernel's command line (best first on it: the kernel cuts
 * a long line at its end), by the image that loaded: "fathom.boot=ro", or
 * "fathom.boot=ro,prev" for /uImage.prev. */
const char *fathom_boot_ro_word(const char *image);
/* The word as it goes on the line: fathom_boot_ro_word's, with ",asked"
 * for /uImage.prev when the menu asked for it (FATHOM_BOOT_ASKED in seen) */
const char *fathom_boot_ro_word_seen(unsigned seen, const char *image);
/* Both at once, knowing which of the two load: the image to start and the
 * word for it, 0; or -1, neither loads (the recovery menu, as for a FAT32
 * card with no kernel). */
int fathom_boot_ro_pick(unsigned seen, int image_loads, int prev_loads, const char **image, const char **word);

#ifdef BOOTPICK_HOST
void fathom_boot_root(const char *root);   /* (tests: the card's top folder) */
const char *fathom_boot_root_dir(void);
#endif

#endif
