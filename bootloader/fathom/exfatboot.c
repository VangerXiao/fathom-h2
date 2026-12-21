/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): Linux started from an exFAT card.
 *
 * Rockbox reads and writes FAT only. A card formatted exFAT mounts nothing,
 * and everything h2boot does with a card goes through the mounted volume. So
 * this is a second way to the same jump, used only for such a card
 * (fathom_exfat_card), and it reads: the card through exfat.c, sector by
 * sector, with no call into Rockbox's file code. One sector is ever written,
 * by card_write() below and nowhere else: the 512 bytes of /fathom/boot-count
 * where they lie, while an update's kernel is on trial (bootcount.c says why
 * that is safe where making or renaming a file wouldn't be). No file, folder
 * entry, FAT sector or bitmap is written by h2boot on such a card.
 *
 * What h2boot writes to a FAT32 card, Linux writes here, once it is up
 * (usr/lib/fathom/cardboot.sh):
 *
 *   - the count of an update's starts and the swap back to the previous
 *     kernel: h2boot picks the kernel by the markers it reads (bootpick.c's
 *     fathom_boot_ro_order) and says which one is running, "fathom.boot=ro"
 *     or "fathom.boot=ro,prev", first on the command line. The starts Linux
 *     never sees (a kernel that dies before it has the card) h2boot counts
 *     in boot-count, and after two in a row starts the previous kernel;
 *   - the Bluetooth and Wi-Fi firmware out of the flash and the stock
 *     system's version (fwread.c): put in a cpio archive in memory
 *     (bootcpio.c) that the kernel unpacks into its root as /fathom-boot,
 *     given to it by "rd_start=0x81c00000 rd_size=0x..." on the command line.
 *
 * The archive is only ever extra: whatever goes wrong with it (no memory
 * where it has to be, a kernel grown too near it, the flash unreadable, a
 * command line that names an initrd of its own), Linux is started without
 * it.
 *
 * Written against h2boot's own calls; tests/test_exfatboot.c runs it whole
 * with stand-ins for them (H2BOOT_HOST, tests/h2boot_host.h) on exFAT images
 * and a made-up flash.
 */
#include "exfatboot.h"
#include "exfat.h"
#include "bootcount.h"
#include "bootinstall-h2boot.h"
#include "bootcpio.h"
#include "bootpick.h"
#include "bootlight.h"
#include "fwread.h"

#ifdef H2BOOT_HOST
#include "h2boot_host.h"
#else
#include "x1000bootloader.h"
#include "ingenic/gui-ingenic.h"
#include "core_alloc.h"
#include "system.h"
#include "kernel.h"
#include "storage.h"
#include "fat.h"
#include "linuxboot.h"
#define RAM_PTR(addr) ((uint8_t*)(uintptr_t)(addr))    /* (the tests have their own 32 MB) */
#endif
#include <stdio.h>
#include <string.h>

/* The archive's place: a KSEG0 address on a page boundary, 2 MiB at most
 * (to 0x81e00000, a megabyte below the kernel's panic log at 0x81f00000),
 * and no nearer than 4 MiB to the end of the kernel as loaded (its bss comes
 * after that, and isn't in the uImage header). */
#define RD_ADDR     0x81c00000u
#define RD_CAP      (2u << 20)
#define KERNEL_ROOM (4u << 20)

#define HAND      "fathom-boot"             /* the archive's one top folder */
#define HAND_CARD HAND "/card"              /* under it: what the card should have, by its path */

/* ---- the card ---- */

/* The SD driver wants its buffers aligned to a cache line and stops the
 * player ("unaligned buffer") when one isn't. exfat.c's own two buffers are
 * (the struct is), and a file's whole sectors go straight into the caller's
 * buffer, which may not be: those are read here and copied. */
#define BOUNCE_SECTORS 64
static uint8_t bounce[BOUNCE_SECTORS * 512] STORAGE_ALIGN_ATTR;
static struct exfat fs STORAGE_ALIGN_ATTR;

static int card_read(void* ctx, uint64_t lba, uint32_t n, void* buf)
{
    (void)ctx;
    /* the driver counts sectors in 32 bits; past the card's end it fails the read itself */
    if(n == 0 || lba > 0xffffffffu || lba + n > 0x100000000ull)
        return -1;
    if(!((uintptr_t)buf & (CACHEALIGN_SIZE - 1)))
        return storage_read_sectors(IF_MD(0,) (sector_t)lba, (int)n, buf) ? -1 : 0;
    uint8_t* out = buf;
    while(n > 0) {
        uint32_t k = n < BOUNCE_SECTORS ? n : BOUNCE_SECTORS;
        if(storage_read_sectors(IF_MD(0,) (sector_t)lba, (int)k, bounce))
            return -1;
        memcpy(out, bounce, k * 512);
        out += k * 512;
        lba += k;
        n -= k;
    }
    return 0;
}

/* The one write (bootcount.c): a sector of the open volume's cluster heap,
 * which is where every file's bytes are and nothing else is. */
static uint8_t count_sec[BOOTCOUNT_SIZE] STORAGE_ALIGN_ATTR;

static int card_write(void* ctx, uint64_t lba, const void* buf)
{
    (void)ctx;
    if(lba < fs.heap_lba || lba > 0xffffffffu || ((uintptr_t)buf & (CACHEALIGN_SIZE - 1)))
        return -1;
    return storage_write_sectors(IF_MD(0,) (sector_t)lba, 1, buf) ? -1 : 0;
}

#ifdef H2BOOT_HOST
int fathom_exfat_card_read(void* ctx, uint64_t lba, uint32_t n, void* buf)
{
    return card_read(ctx, lba, n, buf);
}
#endif

/* A card in, and no FAT volume of it mounted */
static bool card_without_fat(void)
{
    if(check_disk(false) != DISK_PRESENT)
        return false;
    /* A FAT32 card: today's way, all of it. (Rockbox numbers the volumes it
     * mounts from 0, and "/uImage" is on volume 0; none of them may be.) */
    for(int volume = 0; volume < NUM_VOLUMES; volume++)
        if(fat_ismounted(IF_MV(volume)))
            return false;
    return true;
}

bool fathom_exfat_card(void)
{
    return card_without_fat() && exfat_open(&fs, card_read, NULL) == 0;
}

bool fathom_card_unreadable(void)
{
    if(!card_without_fat())
        return false;
    int r = exfat_open(&fs, card_read, NULL);
    if(r == 0)
        return false;
    /* (the format named only when the card was read and is neither: one
     * that couldn't be read, or an exFAT that doesn't hold together, isn't
     * a card to format again) */
    if(r == EXFAT_E_NONE)
        splashf(10*HZ, "Can't read the SD card:\nit needs to be FAT32\nor exFAT");
    else
        splashf(10*HZ, "Can't read the SD card");
    return true;
}

bool fathom_needs_fat32(void)
{
    if(!fathom_exfat_card())
        return false;
    splashf(3*HZ, "Needs a FAT32 card");
    return true;
}

/* The menu's Install and Restore on an exFAT card: the one file they read,
 * from its start on, as Rockbox's installer would read it from FAT */
static struct exfat_file src_file;
static uint64_t src_pos;

int fathom_exfat_source(const char* path)
{
    if(!fathom_exfat_card() || exfat_find(&fs, path, &src_file) < 0 || exfat_is_dir(&src_file))
        return -1;
    src_pos = 0;
    return 0;
}

int fathom_exfat_source_read(void* ctx, void* buf, unsigned size)
{
    (void)ctx;
    uint32_t got = 0;
    while(got < size) {
        int32_t n = exfat_read(&fs, &src_file, src_pos, (uint8_t*)buf + got, size - got);
        if(n < 0)
            return -1;
        if(n == 0)
            break;
        got += (uint32_t)n;
        src_pos += (uint32_t)n;
    }
    return (int)got;
}

int fathom_exfat_source_seek(void* ctx, unsigned pos)
{
    (void)ctx;
    if(pos > exfat_size(&src_file))
        return -1;
    src_pos = pos;
    return 0;
}

static bool on_card(const char* path)
{
    struct exfat_file f;
    return exfat_find(&fs, path, &f) == 0;
}

static bool folder_on_card(const char* path)
{
    struct exfat_file f;
    return exfat_find(&fs, path, &f) == 0 && exfat_is_dir(&f);
}

/* up to max bytes of a file, from its start: how many, or <0 */
static int32_t read_start(const struct exfat_file* f, void* buf, uint32_t max)
{
    uint32_t got = 0;
    while(got < max) {
        int32_t n = exfat_read(&fs, f, got, (uint8_t*)buf + got, max - got);
        if(n < 0)
            return -1;
        if(n == 0)
            break;
        got += (uint32_t)n;
    }
    return (int32_t)got;
}

/* the same by its path: <0 too when it isn't there, or is a folder */
static int32_t read_file(const char* path, void* buf, uint32_t max)
{
    struct exfat_file f;
    if(exfat_find(&fs, path, &f) < 0 || exfat_is_dir(&f))
        return -1;
    return read_start(&f, buf, max);
}

/* ---- the kernel ---- */

struct image_reader {
    struct exfat_file f;
    uint64_t off;
};

/* uimage_load()'s reader, as uimage_fd_reader is for a file of Rockbox's */
static ssize_t image_read(void* buf, size_t size, void* ctx)
{
    struct image_reader* r = ctx;
    size_t got = 0;
    while(got < size) {
        size_t want = size - got;
        if(want > (1u << 30))
            want = 1u << 30;
        int32_t n = exfat_read(&fs, &r->f, r->off, (uint8_t*)buf + got, (uint32_t)want);
        if(n < 0)
            return -1;
        if(n == 0)
            break;
        got += (size_t)n;
        r->off += (uint32_t)n;
    }
    return (ssize_t)got;
}

/* A kernel in memory.
 *
 * `moved` is the length uimage_load() gives, and what x1000_boot_linux()
 * moves to the load address at the jump: the same for a FAT32 card's. For a
 * kernel that isn't compressed it is the kernel's length. For a gzip'd one
 * (the H2's are) Rockbox gives the room that was LEFT in the block it
 * inflated into, not what it wrote (linuxboot.c, uimage_decompress_gzip():
 * "*out_size = w_ctx.end - w_ctx.buf"), and cuts the block to that: about
 * 25 MB for a kernel of 7. More than the kernel as long as the kernel is
 * under half the heap, so it starts all the same; but nothing is free behind
 * it then except the very top of the heap.
 *
 * The archive needs the kernel's own length, and the memory behind it. A
 * gzip file ends with its content's CRC and length (RFC 1952): `crc` and
 * `length` are those, as the file has them, checked against the memory
 * (kernel_cut()) before anything is built on them. */
struct kernel {
    struct uimage_header uh;
    int handle;                 /* its block of the heap */
    size_t moved;
    uint32_t length;            /* its own length; 0: not known */
    bool gz;
    uint32_t crc;               /* (gz) */
};

/* A kernel through the checks every kernel gets (uimage_load: the header's
 * and the data's CRC, inflated whole): its handle; 0 when the card has no
 * such file; <0 when it has and it won't load, after saying so. */
static int load_image(const char* path, struct kernel* k)
{
    struct image_reader r;
    int e = exfat_find(&fs, path, &r.f);
    if(e == EXFAT_E_NOENT)
        return 0;
    if(e < 0 || exfat_is_dir(&r.f)) {
        splashf(5*HZ, "Can't open file\n%s", path);
        return -1;
    }
    r.off = 0;
    k->moved = 0;
    k->handle = uimage_load(&k->uh, &k->moved, image_read, &r);
    if(k->handle <= 0) {
        splashf(5*HZ, "Cannot load uImage (%d)\n%s", k->handle, path);
        return -1;
    }

    uint32_t in = uimage_get_size(&k->uh);
    uint8_t end[8];
    k->gz = uimage_get_comp(&k->uh) == IH_COMP_GZIP;
    k->length = 0, k->crc = 0;
    if(!k->gz)
        k->length = k->moved <= 0xffffffffu ? (uint32_t)k->moved : 0;
    else if(in >= 18 && exfat_read(&fs, &r.f, (uint64_t)64 + in - 8, end, 8) == 8) {
        k->crc = end[0] | end[1] << 8 | end[2] << 16 | (uint32_t)end[3] << 24;
        k->length = end[4] | end[5] << 8 | end[6] << 16 | (uint32_t)end[7] << 24;
    }
    return k->handle;
}

/* The kernel's block cut to the kernel, so that all the memory behind it is
 * free: false when its length can't be relied on (nothing is changed then).
 * For a gzip'd kernel the length is its file's word: taken when the CRC that
 * goes with it is that of those bytes of the block, which says they are the
 * whole kernel and no more. */
static bool kernel_cut(struct kernel* k)
{
    if(k->length == 0 || k->length > k->moved)
        return false;
    if(k->gz && uimage_crc(0, core_get_data(k->handle), k->length) != k->crc)
        return false;
    if(k->length < k->moved && !core_shrink(k->handle, NULL, k->length))
        return false;
    k->moved = k->length;
    return true;
}

/* ---- the command line ----
 * The kernel takes 4096 bytes with the final 0 (COMMAND_LINE_SIZE) and cuts
 * a longer one at its end without a word: so h2boot's own words go first,
 * and the card's text is cut here to what is left. */
#define ARGS_MAX   4096
#define ARGS_FRONT 160          /* room for h2boot's words: 139 bytes at most with the space after them */
static char args[ARGS_MAX];

/* The card's /linux_cmdline.txt at args + ARGS_FRONT, as read_linux_args()
 * leaves a FAT32 card's (new lines and the like made spaces): its length, or
 * <0 after saying why. */
static int read_args(void)
{
    static const char name[] = "/linux_cmdline.txt";
    char* text = args + ARGS_FRONT;
    struct exfat_file f;
    if(exfat_find(&fs, name, &f) < 0 || exfat_is_dir(&f)) {
        splashf(5*HZ, "Can't open args file\n%s", name);
        return -1;
    }
    int32_t n = read_start(&f, text, ARGS_MAX - ARGS_FRONT - 1);
    if(n < 0) {
        splashf(5*HZ, "Can't read args file");
        return -1;
    }
    text[n] = 0;
    n = (int32_t)strlen(text);
    for(int32_t i = 0; i < n; i++)
        if(text[i] == ' ' || (text[i] >= '\t' && text[i] <= '\r'))
            text[i] = ' ';
    return n;
}

/* ---- the files for the card ---- */

static void fw_nothing(void* ctx)
{
    (void)ctx;
}

static int fw_file(void* ctx, int i, const uint8_t* data, uint32_t len)
{
    char name[96];
    snprintf(name, sizeof(name), HAND_CARD "%s", fathom_fw_card_names[i]);
    return bootcpio_file(ctx, name, data, len, 0644) < 0 ? -1 : 0;
}

static const struct fathom_fw_sink to_archive = {
    fw_nothing, fw_file, fw_nothing, "Too big to hand over",
};

/* the two folders the firmware's files are in */
static int fw_folders(struct bootcpio* c)
{
    if(bootcpio_dir(c, HAND_CARD "/fathom/firmware", 0755) < 0)
        return -1;
#if EROSQN_VER != 3
    if(bootcpio_dir(c, HAND_CARD FATHOM_FW_DIR, 0755) < 0)
        return -1;
#endif
    return 0;
}

/* The archive, when there is something for the card and a safe place for it:
 * its length for rd_size (a multiple of 4096), or 0 for none. Called with
 * the kernel loaded: it is the heap's first big block, and once that is cut
 * to the kernel, what is free after it is one piece that holds RD_ADDR
 * (taken the other way round, uimage_load() finds no memory: Rockbox's
 * core_alloc_maximum() can't use the space in front of a block that doesn't
 * move).
 * k: the kernel, to run at `load`. *said: something was put on the screen
 * over the logo. *fw: 1 the firmware is in the archive, -1 it couldn't be
 * read (said), 0 neither. */
static uint32_t hand_over(unsigned flags, struct kernel* k, uint32_t load, bool* said, int* fw)
{
    if(k->length == 0 || k->length > k->moved)
        return 0;                           /* its length isn't known, or its block doesn't hold all of it */
    if((uint64_t)load + k->length + KERNEL_ROOM > RD_ADDR)
        return 0;                           /* this kernel has grown too near it */
    if(!folder_on_card("/fathom"))
        return 0;                           /* not a Fathom card */

    /* The firmware: as for a FAT32 card (fwcopy-h2boot.c), when one of the
     * three files is missing and a copy hasn't been tried and failed */
    bool asked = (flags & FATHOM_EXFAT_FW) != 0;
    bool tried = on_card(FATHOM_FW_TRIED);
    bool want_fw = asked;
    if(!asked && !tried) {
        struct exfat_file f;
        for(int i = 0; i < FATHOM_FW_N; i++)
            if(exfat_find(&fs, fathom_fw_card_names[i], &f) == EXFAT_E_NOENT)
                want_fw = true;
    }
    /* The stock system's version: when the card's note isn't this one */
    char note[96], old[96];
    int note_len = fathom_stock_note(note, sizeof(note));
    bool want_note = note_len >= 0
        && !(read_file(FATHOM_STOCK_NOTE, old, sizeof(old)) == note_len && !memcmp(old, note, (size_t)note_len));
    if(!want_fw && !want_note)
        return 0;

    /* The memory: all that is free behind the kernel, cut down to the 2 MiB
     * at RD_ADDR, and held there (buflib_ops_locked: nothing moves it) until
     * the jump */
    if(!kernel_cut(k))
        return 0;
    size_t max = 0;
    int handle = core_alloc_maximum(&max, &buflib_ops_locked);
    if(handle <= 0)
        return 0;
    uint8_t* start = core_get_data(handle);
    uint8_t* at = RAM_PTR(RD_ADDR);
    uint32_t used = 0;
    if(start + 64 > at || start + max < at + RD_CAP)
        goto out;
    if(!core_shrink(handle, at, RD_CAP) || core_get_data(handle) != (void*)at)
        goto out;

    struct bootcpio c;
    bool any = false, remove_tried = false;
    if(bootcpio_begin(&c, at, RD_CAP, 4096) < 0
       || bootcpio_dir(&c, HAND, 0755) < 0
       || bootcpio_dir(&c, HAND_CARD, 0755) < 0
       || bootcpio_dir(&c, HAND_CARD "/fathom", 0755) < 0)
        goto out;

    if(want_fw) {
        /* All three files or none: the writer only adds to the end, and the
         * struct is all it knows, so a copy of it is the archive as it was */
        struct bootcpio before = c;
        const char* why = to_archive.cant;
#if EROSQN_VER == 3
        splashf(0, "Copying the Bluetooth\nfirmware from the\nstock firmware...");
#else
        splashf(0, "Copying the Bluetooth and\nWi-Fi firmware from the\nstock firmware...");
#endif
        *said = true;
        if(fw_folders(&c) == 0 && fathom_firmware_read(&to_archive, &c, &why) == 0) {
            any = true;
            remove_tried = tried;
            *fw = 1;
        } else {
            *fw = -1;
            c = before;
            if(!asked) {                    /* the marker, for Linux to write: not tried at every start */
                if(fw_folders(&c) < 0 || bootcpio_file(&c, HAND_CARD FATHOM_FW_TRIED, "", 0, 0644) < 0)
                    goto out;
                any = true;
            }
#if EROSQN_VER == 3
            splashf(asked ? 5*HZ : 3*HZ, "Couldn't copy the Bluetooth\nfirmware:\n%s", why);
#else
            splashf(asked ? 5*HZ : 3*HZ, "Couldn't copy the Bluetooth\nand Wi-Fi firmware:\n%s", why);
#endif
        }
    }
    if(want_note) {
        if(bootcpio_file(&c, HAND_CARD FATHOM_STOCK_NOTE, note, (uint32_t)note_len, 0644) < 0)
            goto out;
        any = true;
    }
    if(!any)
        goto out;
    if(remove_tried) {                      /* a path a line, as Linux has the card: no "/" first */
        static const char line[] = FATHOM_FW_TRIED "\n";
        if(bootcpio_file(&c, HAND "/remove", line + 1, sizeof(line) - 2, 0644) < 0)
            goto out;
    }
    /* Last: Linux takes nothing from an archive without it */
    if(bootcpio_file(&c, HAND "/complete", "", 0, 0644) < 0)
        goto out;
    int32_t len = bootcpio_end(&c);
    if(len > 0 && (uint32_t)len <= RD_CAP && !(len & 4095))
        used = (uint32_t)len;

  out:
    if(!used)
        core_free(handle);
    return used;
}

/* ---- the start ---- */

int fathom_exfat_boot(unsigned flags, struct fathom_exfat_boot* b)
{
    static char ini[4096];
    if(!fathom_exfat_card())
        return -1;

    /* What the card says about an update on trial (as bootpick.c reads it) */
    unsigned seen = 0;
    if(on_card("/fathom/boot-new"))
        seen |= FATHOM_BOOT_NEW;
    if(on_card("/fathom/boot-try1"))
        seen |= FATHOM_BOOT_TRY1;
    if(on_card("/fathom/boot-try2"))
        seen |= FATHOM_BOOT_TRY2;
    if(on_card("/fathom/boot-back"))
        seen |= FATHOM_BOOT_BACK;
    if(flags & FATHOM_EXFAT_PREV) {
        if(!on_card("/uImage.prev")) {
            splashf(5*HZ, "No previous system\non the card");
            return -1;
        }
        seen |= FATHOM_BOOT_ASKED;
    }

    /* An update's kernel on trial: how many starts in a row it has had
     * without Linux getting as far as the card (-1: the card has no count) */
    struct bootcount count;
    int tries = -1;
    if(fathom_boot_ro_trial(seen) && bootcount_find(&fs, count_sec, &count) == 0) {
        tries = count.tries;
        if(tries >= FATHOM_BOOT_STARTS)
            seen |= FATHOM_BOOT_STUCK;
    }

    /* The logo at the user's brightness (bootlight.c), on screen from here */
    int32_t n = read_file("/fathom/settings.ini", ini, sizeof(ini));
    int light = fathom_boot_level_pwm(fathom_boot_level(ini, n > 0 ? n : 0));
    show_boot_logo();
    fathom_boot_light(light);

    /* /uImage may be no kernel but an h2boot put there to install itself
     * (bootinstall.c). This one: it does so if the marker asks, and then
     * starts the kernel beside it, /uImage.prev, as "the previous system",
     * which Linux, told so, renames into place (cardboot.sh). Another one
     * that is asked for: started like a kernel on trial, counted below, so
     * that two starts of it that come to nothing end with the kernel (and
     * so only on trial, with a count on the card). One nothing asks for:
     * the kernel beside it. */
    struct bi_marker bl_marker;
    int bl_asked;
    const char* bl_word = NULL;
    bool chain = false, only_prev = false;
    switch(bi_look(read_file, fathom_h2boot_id(), &bl_asked, &bl_marker)) {
    case BI_CHAIN_NONE:
        break;
    case BI_CHAIN_START:
        if(tries >= 0) {
            chain = true;
            break;
        }
        bl_word = bi_word(BI_STALE);
        only_prev = true;
        break;
    case BI_CHAIN_MINE:
        bl_word = bl_asked ? bi_word(fathom_bootinstall(&bl_marker, read_file)) : bi_word(BI_STALE);
        only_prev = true;
        show_boot_logo();                   /* (back over what the install said) */
        break;
    case BI_CHAIN_STALE:
        bl_word = bi_word(BI_STALE);
        only_prev = true;
        break;
    }

    int text_len = read_args();
    if(text_len < 0)
        return -1;
    const char* text = args + ARGS_FRONT;
    /* (the kernel adds up every rd_start= and rd_size= it is given) */
    bool card_rd = strstr(text, "rd_start=") || strstr(text, "rd_size=");

    /* The kernel: the first of the two that loads */
    const char* order[2];
    fathom_boot_ro_order(seen, order);
    if(only_prev) {                         /* (/uImage is an h2boot: never that) */
        order[0] = "/uImage.prev";
        order[1] = NULL;
    }
    struct kernel k;
    int handle = 0;
    const char* file = NULL;
    bool said = false;
    for(int i = 0; i < 2 && handle <= 0 && order[i]; i++) {
        handle = load_image(order[i], &k);
        if(handle > 0)
            file = order[i];
        else if(handle < 0)
            said = true;
    }
    if(handle <= 0) {
        if(!said)
            splashf(5*HZ, "Can't open file\n%s", "/uImage");
        return -1;
    }

    /* From here nothing stops the start. One more for the update's kernel,
     * for Linux to put back to 0 when it has the card (a card that won't
     * take it: this start isn't counted, as none was before there was a
     * count). */
    if(tries >= 0 && tries < FATHOM_BOOT_STARTS && !strcmp(file, "/uImage"))
        bootcount_set(&fs, &count, tries + 1, card_write, NULL, count_sec);
    uint32_t load = uimage_get_load(&k.uh);
    /* (another h2boot: nothing handed over, it reads the flash itself) */
    chain = chain && !strcmp(file, "/uImage");
    int fw = 0;
    uint32_t rd_size = card_rd || chain ? 0 : hand_over(flags, &k, load, &said, &fw);
    /* The menu's "Copy BT/Wi-Fi firmware" (fwcopy-h2boot.c): what came of it,
     * also when there was nothing to say on the way (no room to hand it
     * over, an rd_start of the card's own, an h2boot as /uImage) */
    if(flags & FATHOM_EXFAT_FW) {
        if(rd_size && fw > 0)
            splashf(3*HZ, "Bluetooth and Wi-Fi\nfirmware read: Linux\nputs it on the card");
        else if(fw >= 0)
            splashf(5*HZ, "Couldn't copy the Bluetooth\nand Wi-Fi firmware:\n%s", "Linux can't be handed it");
        said = true;
    }
    if(said) {
        show_boot_logo();                   /* (back over what was said on the way) */
        /* lcd_update() only starts the frame, and the jump stops the screen's
         * DMA where it is: a frame cut short leaves the panel part way through
         * a write, and Linux, which keeps the bootloader's picture, then gets
         * none of its own through (the H2 ran with the screen frozen there,
         * a line three quarters down taking Linux's frames). A frame takes
         * about 10 ms, and Rockbox's own wait for one can give up before it
         * ends: a quarter of a second, and it has. */
        sleep(HZ/4);
    }

    int front = snprintf(args, ARGS_FRONT, "%s fathom.h2boot=%s", fathom_boot_ro_word_seen(seen, file), fathom_h2boot_id());
    if(bl_word)
        front += snprintf(args + front, ARGS_FRONT - front, " fathom.blinstall=%s", bl_word);
    if(fathom_h2boot_usb())
        front += snprintf(args + front, ARGS_FRONT - front, " fathom.usb=1");
    if(rd_size)
        front += snprintf(args + front, ARGS_FRONT - front, " rd_start=0x%x rd_size=0x%x",
                          (unsigned)RD_ADDR, (unsigned)rd_size);
    args[front++] = ' ';
    memmove(args + front, text, (size_t)text_len + 1);

    b->image = core_get_data(handle);
    b->length = k.moved;
    b->load = load;
    b->entry = uimage_get_ep(&k.uh);
    b->args = args;
    b->file = file;
    b->rd_size = rd_size;
    return 0;
}
