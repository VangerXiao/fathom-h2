/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What h2boot's glue (bootloader/fathom/exfatboot.c, fwread.c) asks of
 * Rockbox, for a test that runs it on this computer (H2BOOT_HOST): the same
 * names with the same arguments, declared here and made up by the test
 * (tests/test_exfatboot.c), which plays the card, the flash, the heap and
 * the screen. Each block names the Rockbox header it stands in for. */
#ifndef FATHOM_H2BOOT_HOST_H
#define FATHOM_H2BOOT_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* bootloader/x1000/x1000bootloader.h */
enum { DISK_PRESENT = 0, DISK_ABSENT = -1, DISK_CANCELED = -2 };
int check_disk(bool wait);
void show_boot_logo(void);

/* bootloader/ingenic/gui-ingenic.h */
void splashf(long delay, const char* msg, ...) __attribute__((format(printf, 2, 3)));

/* kernel.h */
#define HZ 100
unsigned sleep(unsigned ticks);

/* system.h: the X1000's cache line, which its SD driver wants buffers aligned to */
#define CACHEALIGN_SIZE 32
#define STORAGE_ALIGN_ATTR __attribute__((aligned(CACHEALIGN_SIZE)))

/* storage.h: one drive (IF_MD's argument goes), sectors counted in 32 bits */
typedef uint32_t sector_t;
#define IF_MD(...)
int storage_read_sectors(sector_t start, int count, void* buf);
int storage_write_sectors(sector_t start, int count, const void* buf);

/* config.h, mv.h, fat.h: the Eros Q's bootloader keeps HAVE_MULTIVOLUME (it
 * has BOOT_REDIR), so up to four partitions of the card are mounted, as
 * volumes 0 to 3 */
#define NUM_VOLUMES 4
#define IF_MV(x...) x
bool fat_ismounted(int volume);

/* core_alloc.h, buflib.h */
struct buflib_callbacks;
extern struct buflib_callbacks buflib_ops_locked;
int core_alloc_ex(size_t size, struct buflib_callbacks* ops);
int core_alloc_maximum(size_t* size, struct buflib_callbacks* ops);
bool core_shrink(int handle, void* new_start, size_t new_size);
void* core_get_data(int handle);
int core_free(int handle);

/* linuxboot.h */
struct uimage_header {
    uint32_t ih_magic, ih_hcrc, ih_time, ih_size, ih_load, ih_ep, ih_dcrc;     /* big-endian */
    uint8_t ih_os, ih_arch, ih_type, ih_comp;
    uint8_t ih_name[32];
};
enum { IH_COMP_NONE = 0, IH_COMP_GZIP };
uint32_t uimage_get_size(const struct uimage_header* uh);
uint32_t uimage_get_load(const struct uimage_header* uh);
uint32_t uimage_get_ep(const struct uimage_header* uh);
uint8_t uimage_get_comp(const struct uimage_header* uh);
uint32_t uimage_crc(uint32_t crc, const void* data, size_t size);
typedef ssize_t (*uimage_reader)(void* buf, size_t size, void* ctx);
int uimage_load(struct uimage_header* uh, size_t* out_size, uimage_reader reader, void* rctx);

/* nand-ingenic.h (what of the chip and the driver is looked at) */
struct nand_chip { unsigned log2_ppb, page_size; };
struct nand_drv { const struct nand_chip* chip; };
#define NAND_SUCCESS 0
struct nand_drv* nand_init(void);
void nand_lock(struct nand_drv* drv);
void nand_unlock(struct nand_drv* drv);
int nand_open(struct nand_drv* drv);
void nand_close(struct nand_drv* drv);
int nand_read_bytes(struct nand_drv* drv, uint32_t byte_addr, uint32_t byte_len, void* buffer);
int nand_write_bytes(struct nand_drv* drv, uint32_t byte_addr, uint32_t byte_len, const void* buffer);

/* ingenic-soc.h, config.h: the flash's parts on the H2 */
#define INSTALL_SPL_LENGTH      (12 * 1024)
#define INSTALL_BOOTLOADER_NAME "bootloader.ucl"
#define BOOTFILE_EXT            "erosq"

/* system.h: a buffer's start moved up to a cache line, its size down with it */
#define CACHEALIGN_BUFFER(start, size) do { \
    uintptr_t a1_ = (uintptr_t)(start), a2_ = a1_ + (size); \
    a1_ = (a1_ + CACHEALIGN_SIZE - 1) & ~(uintptr_t)(CACHEALIGN_SIZE - 1); \
    a2_ &= ~(uintptr_t)(CACHEALIGN_SIZE - 1); \
    (start) = (void*)a1_; \
    (size) = a2_ > a1_ ? a2_ - a1_ : 0; \
} while(0)

/* h2boot-id.h (made by bootloader/build.sh): here, which h2boot is running
 * is the test's to say */
extern const char* h2boot_host_id;
extern bool h2boot_host_usb;            /* (fathom_h2boot_usb: loaded over USB) */
#define FATHOM_H2BOOT_ID h2boot_host_id

/* bootlight.h's own target half (hidden there by BOOTLIGHT_HOST) */
void fathom_boot_light(int pwm);

/* The H2's 32 MB of RAM, 0x80000000 to 0x82000000, as the test holds it */
extern uint8_t* h2_ram;
#define RAM_PTR(addr) (h2_ram + ((addr) - 0x80000000u))

#endif
