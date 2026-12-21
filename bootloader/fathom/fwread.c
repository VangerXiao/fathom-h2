/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): the Bluetooth and Wi-Fi chip's firmware read out of the
 * stock system still in the H2's flash (fwcopy.c does the reading), each of
 * the three files checked and given to the caller's sink. There are two:
 * fwcopy-h2boot.c writes them to a FAT32 card; exfatboot.c, for an exFAT
 * card, which h2boot only reads, puts them in the archive it hands to Linux.
 *
 * It only reads the flash. This was fwcopy-h2boot.c's copy_firmware() and the
 * flash half of its fathom_note_stock_version(): the same steps in the same
 * order, with the card's part taken out.
 *
 * Written against h2boot's own calls; tests/test_exfatboot.c runs it with
 * stand-ins for them (H2BOOT_HOST, tests/h2boot_host.h) on a made-up flash.
 */
#include "fwread.h"
#include "fwcopy.h"

#ifdef H2BOOT_HOST
#include "h2boot_host.h"
#else
#include "core_alloc.h"
#include "nand-ingenic.h"
#endif
#include <stdbool.h>
#include <string.h>

#if EROSQN_VER == 3
static const char* const stock_names[FATHOM_FW_N] = {
    "csr8811.psr",                             /* its patch/configuration, in the stock /etc */
};
const char* const fathom_fw_card_names[FATHOM_FW_N] = {
    FATHOM_FW_DIR "/csr8811.psr",
};
#else
static const char* const stock_names[3] = {
    "BCM4343A1_001.002.009.0122.0538.hcd",     /* Bluetooth */
    "cyw43438-7.46.58.35.bin",                 /* Wi-Fi */
    "nvram_azw372.txt",                        /* Wi-Fi: the board's calibration */
};
const char* const fathom_fw_card_names[3] = {
    FATHOM_FW_DIR "/BCM43430A1.hcd",
    FATHOM_FW_DIR "/brcmfmac43430-sdio.bin",
    FATHOM_FW_DIR "/brcmfmac43430-sdio.txt",
};
#endif

static int read_flash(void* ctx, uint32_t addr, void* buf, uint32_t len)
{
    return nand_read_bytes((struct nand_drv*)ctx, addr, len, buf) == NAND_SUCCESS ? 0 : -1;
}

/* Which stock firmware is in the flash: the stock kernel's header as a line
 * of text (fwcopy.c's fwc_kernel_note), for /fathom/stock-version. 64 bytes
 * read. Its length, or <0. */
int fathom_stock_note(char* note, int max)
{
    uint8_t h[FWC_UIMAGE_HDR];
    struct nand_drv* ndrv = nand_init();
    nand_lock(ndrv);
    if(nand_open(ndrv) != NAND_SUCCESS) {
        nand_unlock(ndrv);
        return -1;
    }
    int r = nand_read_bytes(ndrv, FWC_KERNEL_ADDR, sizeof(h), h);
    nand_close(ndrv);
    nand_unlock(ndrv);
    if(r != NAND_SUCCESS)
        return -1;
    return fwc_kernel_note(h, note, max);
}

/* 0: all three given to the sink; <0: why not (shown when asked) */
int fathom_firmware_read(const struct fathom_fw_sink* to, void* ctx, const char** why)
{
    int handles[5] = {0, 0, 0, 0, 0}, ret = -1;
    struct fwc f;
    memset(&f, 0, sizeof(f));
    struct fwc_file files[FATHOM_FW_N];
    for(int i = 0; i < FATHOM_FW_N; i++)
        files[i].name = stock_names[i];

    size_t sizes[4] = {FWC_PEB_SIZE, FWC_DATA_MAX * sizeof(struct fwc_data),
                       FWC_INODES_MAX * sizeof(struct fwc_inode), FWC_NODE_MAX};
    void* mem[4];
    for(int i = 0; i < 4; i++) {
        handles[i] = core_alloc_ex(sizes[i], &buflib_ops_locked);
        if(handles[i] <= 0) {
            *why = "Out of memory";
            goto out_free;
        }
        mem[i] = core_get_data(handles[i]);
    }
    f.peb = mem[0];
    f.data = mem[1];
    f.data_max = FWC_DATA_MAX;
    f.inodes = mem[2];
    f.inodes_max = FWC_INODES_MAX;

    struct nand_drv* ndrv = nand_init();
    nand_lock(ndrv);
    if(nand_open(ndrv) != NAND_SUCCESS) {
        *why = "Can't open the flash";
        nand_unlock(ndrv);
        goto out_free;
    }
    f.read = read_flash;
    f.ctx = ndrv;

    if(fwc_scan(&f, files, FATHOM_FW_N) < 0) {
        *why = "No stock firmware in the flash";
        goto out_nand;
    }
    uint32_t largest = 0;
    for(int i = 0; i < FATHOM_FW_N; i++) {
        if(!files[i].inum) {
            *why = "Not in the stock firmware";
            goto out_nand;
        }
        if(files[i].size > largest)
            largest = files[i].size;
    }
    if(largest > 2*1024*1024) {
        *why = "Too big";
        goto out_nand;
    }
    handles[4] = core_alloc_ex(largest, &buflib_ops_locked);
    if(handles[4] <= 0) {
        *why = "Out of memory";
        goto out_nand;
    }
    uint8_t* out = core_get_data(handles[4]);

    to->begin(ctx);
    for(int i = 0; i < FATHOM_FW_N; i++) {
        if(fwc_extract(&f, &files[i], out, mem[3]) < 0) {
            *why = "Read error";
            goto out_nand;
        }
#if EROSQN_VER == 3
        bool ok = files[i].size > 0;          /* a PSR file: text, read by the BT loader */
#else
        bool ok = i == 0 ? fwc_check_hcd(out, files[i].size)
                : i == 1 ? fwc_check_wifi_fw(out, files[i].size)
                         : fwc_check_nvram(out, files[i].size);
#endif
        if(!ok) {
            *why = "It doesn't look right";
            goto out_nand;
        }
        if(to->file(ctx, i, out, files[i].size) < 0) {
            *why = to->cant;
            goto out_nand;
        }
    }
    to->end(ctx);
    ret = 0;

  out_nand:
    nand_close(ndrv);
    nand_unlock(ndrv);
  out_free:
    for(int i = 0; i < 5; i++)
        if(handles[i] > 0)
            core_free(handles[i]);
    return ret;
}
