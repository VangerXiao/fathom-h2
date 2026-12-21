/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): put the Bluetooth and Wi-Fi chip's firmware on the card,
 * copied from the stock system still in the H2's flash (fwcopy.c does the
 * reading). Fathom can't ship these files (they're Cypress's and HiBy's), but
 * every H2 has them, so a fresh install gets Bluetooth and Wi-Fi without a
 * computer:
 *
 *   - whenever it boots Linux (by default, or from the menu's Boot select),
 *     once: when the card is Fathom's (it has /fathom)
 *     and any of the three files is missing. If the copy can't be made (no
 *     stock system in the flash, a read error), a marker file stops it from
 *     being tried at every start;
 *   - from the recovery menu (Advanced > Copy BT/Wi-Fi firmware), any time.
 *
 * It only reads the flash (fwread.c). The files are written next to the
 * card's other firmware, each to a new file renamed into place.
 *
 * This is for a FAT32 card, which h2boot writes. An exFAT card it only
 * reads: there exfatboot.c hands the same files to Linux in memory.
 */
#include "x1000bootloader.h"
#include "ingenic/gui-ingenic.h"
#include "file.h"
#include "dir.h"
#include "kernel.h"
#include "fwread.h"
#include "exfatboot.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define FW_DIR  FATHOM_FW_DIR
#define TRIED   FATHOM_FW_TRIED
#define card_names fathom_fw_card_names

static bool has_file(const char* path)
{
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return false;
    close(fd);
    return true;
}

static bool has_dir(const char* path)
{
    DIR* d = opendir(path);
    if(!d)
        return false;
    closedir(d);
    return true;
}

static int write_file(const char* path, const uint8_t* data, uint32_t len)
{
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    int fd = open(tmp, O_WRONLY|O_CREAT|O_TRUNC);
    if(fd < 0)
        return -1;
    ssize_t w = write(fd, data, len);
    if(close(fd) < 0 || w != (ssize_t)len) {
        remove(tmp);
        return -1;
    }
    remove(path);
    return rename(tmp, path) < 0 ? -1 : 0;
}

static void mark_tried(void)
{
    int fd = open(TRIED, O_WRONLY|O_CREAT|O_TRUNC);
    if(fd >= 0)
        close(fd);
}

/* The three files onto the card, as fwread.c reads them out of the flash:
 * the folders made before the first, the marker removed after the last. */
static void card_begin(void* ctx)
{
    (void)ctx;
    mkdir("/fathom/firmware");
    mkdir(FW_DIR);
}

static int card_file(void* ctx, int i, const uint8_t* data, uint32_t len)
{
    (void)ctx;
    return write_file(card_names[i], data, len);
}

static void card_end(void* ctx)
{
    (void)ctx;
    remove(TRIED);
}

static const struct fathom_fw_sink to_card = {
    card_begin, card_file, card_end, "Can't write to the card",
};

/* 0: copied; <0: why not (shown when asked) */
static int copy_firmware(const char** why)
{
    return fathom_firmware_read(&to_card, NULL, why);
}

void fathom_copy_firmware(bool asked)
{
    if(check_disk(asked) != DISK_PRESENT)
        return;
    /* From the menu, with an exFAT card in: h2boot only reads it, so Linux
     * is started with the firmware handed over, and writes it (patch 0021,
     * exfatboot.c; a start from one never gets here, boot.c). */
    if(asked && fathom_exfat_card()) {
        boot_linux_firmware();
        return;
    }
    if(!asked) {
        if(!has_dir("/fathom"))             /* not a Fathom card */
            return;
        bool have = true;
        for(int i = 0; i < FATHOM_FW_N; i++)
            if(!has_file(card_names[i]))
                have = false;
        if(have)
            return;
        if(has_file(TRIED))
            return;
    }

#if EROSQN_VER == 3
    splashf(0, "Copying the Bluetooth\nfirmware from the\nstock firmware...");
#else
    splashf(0, "Copying the Bluetooth and\nWi-Fi firmware from the\nstock firmware...");
#endif
    long start = current_tick;
    const char* why = "";
    if(copy_firmware(&why) == 0) {
#if EROSQN_VER == 3
        splashf(asked ? 3*HZ : HZ, "Bluetooth firmware\ncopied\n(%ld s)",
                (current_tick - start + HZ/2) / HZ);
#else
        splashf(asked ? 3*HZ : HZ, "Bluetooth and Wi-Fi\nfirmware copied\n(%ld s)",
                (current_tick - start + HZ/2) / HZ);
#endif
    } else {
#if EROSQN_VER == 3
        const char* what = "Couldn't copy the Bluetooth\nfirmware:\n%s";
#else
        const char* what = "Couldn't copy the Bluetooth\nand Wi-Fi firmware:\n%s";
#endif
        if(!asked) {
            mark_tried();
            splashf(3*HZ, what, why);
        } else {
            splashf(5*HZ, what, why);
        }
    }
}

void fathom_copy_firmware_menu(void)
{
    fathom_copy_firmware(true);
}

/* Which stock firmware is in the flash, for Uninstall Fathom (Linux can't
 * read the flash): the stock kernel's header as /fathom/stock-version, at
 * every Linux start from a Fathom card, written only when it changed (after
 * HiBy's recovery installed another release). 64 bytes read; nothing shown. */
#define STOCK_NOTE FATHOM_STOCK_NOTE

void fathom_note_stock_version(void)
{
    if(check_disk(false) != DISK_PRESENT || !has_dir("/fathom"))
        return;
    char note[96], old[96];
    int n = fathom_stock_note(note, sizeof(note));
    if(n < 0)
        return;
    int fd = open(STOCK_NOTE, O_RDONLY);
    if(fd >= 0) {
        ssize_t m = read(fd, old, sizeof(old));
        close(fd);
        if(m == n && !memcmp(old, note, n))
            return;
    }
    write_file(STOCK_NOTE, (const uint8_t*)note, n);
}
