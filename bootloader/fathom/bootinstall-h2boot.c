/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): a newer h2boot installing itself from the card: the card
 * and the flash for bootinstall.c, which has the why and the order.
 *
 * The flash is written here and nowhere else in bootloader/fathom, through
 * the driver the recovery menu's Install or update uses
 * (nand_write_bytes(), which erases each block it writes), and the same
 * parts of it: the SPL at 0 and the packed bootloader at 0x6800, which
 * together end where the flash's first block does. What lies between them
 * is read and written back as it was.
 */
#include "bootinstall-h2boot.h"
#include "bootpick.h"
#ifdef H2BOOT_HOST
/* (on this computer: tests/test_bootup.c, with the player's half) */
#include "h2boot_host.h"
#include <fcntl.h>
#include <unistd.h>
#else
#include "x1000bootloader.h"
#include "ingenic/gui-ingenic.h"
#include "h2boot-id.h"
#include "installer-ingenic.h"
#include "nand-ingenic.h"
#include "ingenic-soc.h"
#include "boot-x1000.h"
#include "core_alloc.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#endif
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* As firmware/target/mips/ingenic/installer-ingenic.c has them (its
 * `updates`, which is static there) */
static const struct bi_part parts[] = {
    {"spl." BOOTFILE_EXT, 0, INSTALL_SPL_LENGTH},
    {INSTALL_BOOTLOADER_NAME, 0x6800, 102 * 1024},
};
#define NPARTS ((int)(sizeof(parts) / sizeof(parts[0])))

const char* fathom_h2boot_id(void)
{
    return FATHOM_H2BOOT_ID;
}

bool fathom_h2boot_usb(void)
{
#ifdef H2BOOT_HOST
    return h2boot_host_usb;
#else
    /* (set by the SPL when it was loaded over USB, and kept until the next
     * SPL: also through a card's h2boot started from this one) */
    return get_boot_flag(BOOT_FLAG_USB_BOOT);
#endif
}

void fathom_chain_words(char* out, size_t cap, const char* word)
{
    snprintf(out, cap, "fathom.h2boot=%s%s%s%s ", FATHOM_H2BOOT_ID,
             word ? " fathom.blinstall=" : "", word ? word : "",
             fathom_h2boot_usb() ? " fathom.usb=1" : "");
}

static int flash_read(void* ctx, uint32_t off, uint32_t len, void* buf)
{
    return nand_read_bytes(ctx, off, len, buf) == NAND_SUCCESS ? 0 : -1;
}

static int flash_write(void* ctx, uint32_t off, uint32_t len, const void* buf)
{
    return nand_write_bytes(ctx, off, len, buf) == NAND_SUCCESS ? 0 : -1;
}

static void flash_writing(void* ctx)
{
    (void)ctx;
    splashf(0, "Updating the bootloader.\nDon't turn the player off.");
}

int fathom_flash_write_checked(void* ndrv, uint32_t off, uint32_t len, const void* img, const void* old)
{
    /* the read-back's room, on a cache line as the flash driver wants it */
    size_t need = (size_t)len + 2 * CACHEALIGN_SIZE;
    int handle = core_alloc_ex(need, &buflib_ops_locked);
    if(handle < 0) {
        /* (no room to check: written once, as Rockbox's installer always did) */
        return nand_write_bytes(ndrv, off, len, img) == NAND_SUCCESS ? 0 : -1;
    }
    uint8_t* check = core_get_data(handle);
    size_t left = need;
    CACHEALIGN_BUFFER(check, left);
    struct bi_flash fl = {flash_read, flash_write, NULL, ndrv};
    enum bi_result r = bi_write_region(&fl, off, len, img, old, check);
    core_free(handle);
    return r == BI_DONE ? 0 : r == BI_RESTORED ? 1 : -1;
}

enum bi_result fathom_bootinstall(const struct bi_marker* m, bi_read_fn rd)
{
    /* Nothing of the flash is touched for a marker that isn't this h2boot's */
    if(strcmp(m->id, FATHOM_H2BOOT_ID))
        return BI_NOT_ME;
    if(m->size > BI_FILE_MAX)
        return BI_BAD_FILE;

    struct nand_drv* ndrv = nand_init();
    nand_lock(ndrv);
    if(nand_open(ndrv) != NAND_SUCCESS) {
        nand_unlock(ndrv);
        return BI_FLASH_READ;
    }

    enum bi_result r = BI_NO_MEMORY;
    uint32_t block = (uint32_t)ndrv->chip->page_size << ndrv->chip->log2_ppb;
    uint32_t off, len;
    bi_region(parts, NPARTS, block, &off, &len);
    /* The file, and the region three times: what it should hold, what it
     * held, and what it is read back as; each on a cache line, as the flash
     * and the card's drivers want their buffers */
    size_t file_cap = (BI_FILE_MAX + CACHEALIGN_SIZE) & ~(size_t)(CACHEALIGN_SIZE - 1);
    size_t need = file_cap + 3 * (size_t)len + 2 * CACHEALIGN_SIZE;
    int handle = len && !(len & (CACHEALIGN_SIZE - 1)) ? core_alloc_ex(need, &buflib_ops_locked) : -1;
    if(handle >= 0) {
        uint8_t* buf = core_get_data(handle);
        size_t left = need;
        CACHEALIGN_BUFFER(buf, left);
        uint8_t* file = buf;
        uint8_t* img = file + file_cap;
        int32_t n = rd(BI_FILE, file, BI_FILE_MAX + 1);
        if(n <= 0)
            r = BI_NO_FILE;
        else {
            struct bi_flash fl = {flash_read, flash_write, flash_writing, ndrv};
            r = bi_install(m, FATHOM_H2BOOT_ID, file, (size_t)n, parts, NPARTS, block, &fl,
                           img, img + len, img + 2 * (size_t)len, len);
        }
        core_free(handle);
    }
    nand_close(ndrv);
    nand_unlock(ndrv);

    switch(r) {
    case BI_DONE:
        splashf(2*HZ, "Bootloader updated");
        break;
    case BI_RESTORED:
        splashf(5*HZ, "The bootloader couldn't\nbe updated.\nNothing has changed.");
        break;
    case BI_BROKEN:
        /* It runs from memory now, and the player comes up; the next start
         * from the flash may not. The player says what to do (it reads the
         * word): this is for someone watching. */
        splashf(10*HZ, "The bootloader couldn't\nbe written.\nKeep the player on.");
        break;
    default:
        break;
    }
    return r;
}

/* ---- a FAT32 card ---- */

static int32_t fat_read(const char* path, void* buf, uint32_t max)
{
#ifdef H2BOOT_HOST
    char host[600];
    snprintf(host, sizeof(host), "%s%s", fathom_boot_root_dir(), path);
    path = host;
#endif
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return -1;
    uint32_t got = 0;
    while(got < max) {
        ssize_t n = read(fd, (uint8_t*)buf + got, max - got);
        if(n < 0) {
            close(fd);
            return -1;
        }
        if(n == 0)
            break;
        got += (uint32_t)n;
    }
    close(fd);
    return (int32_t)got;
}

/* /uImage is an h2boot, and it has had its start or isn't to have one: the
 * kernel back in its place. A card that won't take the renames (one gone
 * read-only): the kernel started where it is, /uImage.prev, which Linux puts
 * back once it has the card (app/net/update.c, bootup_finish), rather than
 * a player that can't start without a computer. */
static int put_back(void)
{
    if(fathom_chain_put_back() == 0)
        return 0;
    uint8_t head[64];
    if(fat_read("/uImage.prev", head, sizeof(head)) != (int32_t)sizeof(head)) {
        splashf(5*HZ, "No system on the card:\n/uImage is a bootloader");
        return -1;
    }
    splashf(3*HZ, "Couldn't put the system\nback in place: starting\n/uImage.prev");
    return FATHOM_CHAIN_PREV;
}

int fathom_chain_fat(const char** word)
{
    struct bi_marker m;
    int asked;
    *word = NULL;
    switch(bi_look(fat_read, FATHOM_H2BOOT_ID, &asked, &m)) {
    case BI_CHAIN_NONE:
        return 0;
    case BI_CHAIN_START:
        /* (only one whose starts are counted: bootpick.c) */
        if(fathom_boot_on_trial())
            return 1;
        *word = bi_word(BI_STALE);
        break;
    case BI_CHAIN_MINE:
        *word = asked ? bi_word(fathom_bootinstall(&m, fat_read)) : bi_word(BI_STALE);
        break;
    case BI_CHAIN_STALE:
        *word = bi_word(BI_STALE);
        break;
    }
    return put_back();
}

int fathom_chain_fat_failed(const char** word)
{
    *word = "no-load";
    return put_back();
}
