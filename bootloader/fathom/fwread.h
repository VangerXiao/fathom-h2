/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): the Bluetooth and Wi-Fi chip's firmware read out of the
 * stock system in the flash, and given to whoever puts it on the card
 * (fwread.c). */
#ifndef FATHOM_FWREAD_H
#define FATHOM_FWREAD_H

#include <stdint.h>

/* Where the files go on the card, and the marker of a copy that was
 * tried and couldn't be made (so that it isn't tried at every start).
 * hw4 (EROSQN_VER 4): the Broadcom Bluetooth patch and the Wi-Fi firmware
 * and its calibration, three files under brcm/. hw3 (EROSQN_VER 3): the
 * Qualcomm CSR8811's patch/configuration, one file; there is no Wi-Fi. */
#if EROSQN_VER == 3
#define FATHOM_FW_DIR   "/fathom/firmware"
#define FATHOM_FW_N     1
#else
#define FATHOM_FW_DIR   "/fathom/firmware/brcm"
#define FATHOM_FW_N     3
#endif
#define FATHOM_FW_TRIED FATHOM_FW_DIR "/.not-copied"
extern const char* const fathom_fw_card_names[FATHOM_FW_N];

/* What is done with the files. begin: once, when the three have been found
 * in the flash and before the first is read; file: each in turn (i: 0 to 2),
 * read and checked, <0 if it can't be taken; end: after the third. */
struct fathom_fw_sink {
    void (*begin)(void* ctx);
    int (*file)(void* ctx, int i, const uint8_t* data, uint32_t len);
    void (*end)(void* ctx);
    const char* cant;               /* what to say when file() can't */
};

/* The three files out of the flash, each to `to`: 0, or <0 and *why (a few
 * words for the screen). Nothing is kept: what it allocates it frees. */
int fathom_firmware_read(const struct fathom_fw_sink* to, void* ctx, const char** why);

/* The stock kernel's header as a line of text, for /fathom/stock-version (up
 * to max bytes, no 0 after them): its length, or <0 (no flash, not a kernel). */
int fathom_stock_note(char* note, int max);
#define FATHOM_STOCK_NOTE "/fathom/stock-version"

#endif
