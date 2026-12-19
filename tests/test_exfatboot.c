/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot's start from an exFAT card (bootloader/fathom/exfatboot.c, fwread.c),
 * the whole of it run here: the glue is compiled against stand-ins for what
 * it asks of Rockbox (H2BOOT_HOST, tests/h2boot_host.h), and this file plays
 * them all:
 *
 *   the card    tests/data/exfat-boot/h2-card.img.gz, a volume a Mac made
 *               (tools/exfat/make-boot-test-images.sh card), with everything a
 *               start can find on it; each case takes away or damages what it
 *               shouldn't have, in memory. The driver's rules are the SD
 *               driver's: a buffer that isn't aligned to 32 is counted (the
 *               real one stops the player), a read past the end fails.
 *   the heap    the H2's 32 MB, with core_alloc's calls over it: the blocks
 *               are pinned ones, and core_alloc_maximum() serves only the
 *               free space after the last of them, as Rockbox's does.
 *   the kernel  uimage_load() for an image that isn't compressed: the header's
 *               CRC, all that is free taken, the data's CRC, cut to size.
 *   the flash   a stock system made up node by node (as tests/test_fwcopy.c),
 *               holding the chip's three files, and the stock kernel's header.
 *   the screen  every splash, logo and backlight call, in order.
 *
 * What is checked: that a FAT32 card never gets a sector read from here; the
 * kernel chosen in every state of the markers, with either or both damaged
 * or gone; the command line byte for byte; the archive handed to Linux, entry
 * by entry, for every combination of files the card lacks; that everything
 * that can go wrong with the archive leaves the start as it was; the sector
 * callback at every alignment; and the one sector h2boot writes, the count of
 * an update's starts (bootcount.c): when it is written and when not, what it
 * says after, that nothing else of the card changes, and that a count which
 * isn't exactly Linux's is never written over. */
#define _DEFAULT_SOURCE
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootcount.h"
#include "bootcpio.h"
#include "bootinstall-h2boot.h"
#include "bootlight.h"
#include "exfat.h"
#include "exfatboot.h"
#include "fwcopy.h"
#include "fwread.h"
#include "h2boot_host.h"
#include "test_util.h"

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned get16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xffff), put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }

/* the usual CRC-32 (a uImage's two; continued from `c`) */
static uint32_t crc32_of(uint32_t c, const uint8_t *p, size_t n)
{
    c = ~c;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

/* ================= the screen ================= */

#define LOG_MAX 32
static char g_log[LOG_MAX][200];            /* "logo", "light 125", "splash 300: text" */
static int g_logn;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_logn < LOG_MAX)
        vsnprintf(g_log[g_logn++], sizeof g_log[0], fmt, ap);
    va_end(ap);
}

void splashf(long delay, const char *msg, ...)
{
    char text[160];
    va_list ap;
    va_start(ap, msg);
    vsnprintf(text, sizeof text, msg, ap);
    va_end(ap);
    say("splash %ld: %s", delay, text);
}

void show_boot_logo(void) { say("logo"); }
unsigned sleep(unsigned ticks) { (void)ticks; return 0; }
void fathom_boot_light(int pwm) { say("light %d", pwm); }

/* was this said (a part of a line of the log)? */
static bool said(const char *part)
{
    for (int i = 0; i < g_logn; i++)
        if (strstr(g_log[i], part))
            return true;
    return false;
}

/* was there a splash of just these words, for 5 s? */
static bool said_for_5s(const char *text)
{
    for (int i = 0; i < g_logn; i++)
        if (!strncmp(g_log[i], "splash 500: ", 12) && !strcmp(g_log[i] + 12, text))
            return true;
    return false;
}

static int splashes(void)
{
    int n = 0;
    for (int i = 0; i < g_logn; i++)
        n += !strncmp(g_log[i], "splash", 6);
    return n;
}

static void show_log(void)
{
    for (int i = 0; i < g_logn; i++)
        printf("    [%s]\n", g_log[i]);
}

/* ================= the card ================= */

static uint8_t *g_img, *g_orig;             /* the card now, and as the Mac made it */
static uint64_t g_all_sectors, g_sectors;   /* its size, and what the driver says it is */
static bool g_present;                      /* a card in the slot */
static unsigned g_fat;                      /* the FAT volumes of it Rockbox has mounted: bit 0 for volume 0 */
static unsigned long g_reads, g_unaligned;  /* the driver's calls; those with a buffer it would stop at */
static int g_read_max;                      /* the most sectors one call asked for */
static long g_read_fails_at;                /* the nth call from now fails (0: none does) */
static int g_counts[16], g_countn;          /* the sizes of the last calls (card_reads) */
static unsigned long g_writes, g_bad_writes; /* the driver's write calls; those it would refuse or stop at */
static uint64_t g_wrote_at;                 /* the last one's sector */
static long g_write_fails_at;               /* the nth write from now fails (0: none does) */
enum { WRITTEN, LOST, TORN };
static int g_write_how;                     /* LOST: says yes and writes nothing; TORN: writes it with a byte wrong */
static bool g_read_fails_after_write;       /* the read that follows a write fails */

int check_disk(bool wait)
{
    CHECKF(!wait, "check_disk(true) from the glue: it would wait for a card");
    return g_present ? DISK_PRESENT : DISK_ABSENT;
}

bool fat_ismounted(int volume) { return (g_fat >> volume & 1) != 0; }

int storage_read_sectors(sector_t start, int count, void *buf)
{
    g_reads++;
    if (g_countn < 16)
        g_counts[g_countn++] = count;
    if ((uintptr_t)buf & (CACHEALIGN_SIZE - 1)) {
        g_unaligned++;                      /* msc-ingenic.c: panicf("unaligned buffer") */
        return -1;
    }
    if (count < 1 || (uint64_t)start + (uint64_t)count > g_sectors)
        return -1;                          /* sdmmc_host_transfer: start + count > numblocks */
    if (g_read_fails_at && !--g_read_fails_at)
        return -1;
    if (count > g_read_max)
        g_read_max = count;
    memcpy(buf, g_img + (uint64_t)start * 512, (size_t)count * 512);
    return 0;
}

/* One sector at a time, from an aligned buffer, inside the card: all the glue may ask */
int storage_write_sectors(sector_t start, int count, const void *buf)
{
    g_writes++;
    g_wrote_at = start;
    if (((uintptr_t)buf & (CACHEALIGN_SIZE - 1)) || count != 1 || (uint64_t)start + 1 > g_sectors) {
        g_bad_writes++;
        return -1;
    }
    if (g_read_fails_after_write)
        g_read_fails_at = 1;
    if (g_write_fails_at && !--g_write_fails_at)
        return -1;
    if (g_write_how == LOST)
        return 0;
    memcpy(g_img + (uint64_t)start * 512, buf, 512);
    if (g_write_how == TORN)
        g_img[(uint64_t)start * 512 + 300] ^= 0x21;
    return 0;
}

static int load_image_file(const char *dir, const char *name)
{
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "gunzip -c '%s/%s.img.gz'", dir, name);
    FILE *p = popen(cmd, "r");
    if (!p)
        return -1;
    size_t cap = 8u << 20, len = 0, got;
    g_img = malloc(cap);
    while (g_img && (got = fread(g_img + len, 1, cap - len, p)) > 0) {
        len += got;
        if (len == cap)
            g_img = realloc(g_img, cap *= 2);
    }
    if (pclose(p) || !g_img || !len || len % 512)
        return -1;
    g_all_sectors = len / 512;
    g_orig = malloc(len);
    memcpy(g_orig, g_img, len);
    return 0;
}

/* ---- the test's own way round the volume, to change it ---- */

static struct exfat t_fs;                   /* (the reader itself, on the image directly: only to find things) */
static uint32_t t_cluster;                  /* a cluster's bytes */
static uint64_t t_fat, t_heap;              /* the FAT and cluster 2, in sectors */

static int plain_read(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lba + n > g_all_sectors)
        return -1;
    memcpy(buf, g_img + lba * 512, (size_t)n * 512);
    return 0;
}

static void t_open(void)
{
    int r = exfat_open(&t_fs, plain_read, NULL);
    CHECKF(r == 0, "the test's own open of the card: %d", r);
    const uint8_t *b = g_img + t_fs.base * 512;
    unsigned to512 = b[108] - 9u;
    t_fat = t_fs.base + ((uint64_t)get32(b + 80) << to512);
    t_heap = t_fs.base + ((uint64_t)get32(b + 88) << to512);
    t_cluster = 512u << to512 << b[109];
}

static uint8_t *cluster(uint32_t clu) { return g_img + t_heap * 512 + (uint64_t)(clu - 2) * t_cluster; }

static uint32_t next_cluster(const struct exfat_file *f, uint32_t clu, uint32_t nth)
{
    if (f->flags & EXFAT_F_CONTIG)
        return (uint64_t)(nth + 1) * t_cluster < f->size ? clu + 1 : 0;
    uint32_t v = get32(g_img + t_fat * 512 + (uint64_t)clu * 4);
    return v >= 2 && v - 2 < t_fs.clusters ? v : 0;
}

/* The File entry of `path` in its folder: its place in the image, or NULL */
static uint8_t *set_of(const char *path)
{
    char dir[200];
    const char *name = strrchr(path, '/') + 1;
    snprintf(dir, sizeof dir, "%.*s", (int)(name - path > 1 ? name - path - 1 : 1), path);
    t_open();
    struct exfat_file d;
    if (exfat_find(&t_fs, dir, &d))
        return NULL;
    size_t len = strlen(name);
    uint32_t nth = 0;
    for (uint32_t clu = d.first; clu; clu = next_cluster(&d, clu, nth++)) {
        uint8_t *p = cluster(clu);
        for (uint32_t e = 0; e + 96 <= t_cluster; e += 32) {
            if (p[e] != 0x85 || e + 32u * (p[e + 1] + 1u) > t_cluster || p[e + 32 + 3] != len)
                continue;
            size_t i = 0;
            while (i < len && get16(p + e + 64 + 32 * (i / 15) + 2 + 2 * (i % 15)) == (uint8_t)name[i])
                i++;
            if (i == len)
                return p + e;
        }
    }
    return NULL;
}

static void fix_set(uint8_t *e)
{
    unsigned sum = 0, n = 32u * (e[1] + 1u);
    for (unsigned i = 0; i < n; i++)
        if (i != 2 && i != 3)
            sum = ((sum << 15 | sum >> 1) + e[i]) & 0xffff;
    put16(e + 2, sum);
}

/* the file gone from the card: its entries marked not in use, as a delete leaves them */
static void take_away(const char *path)
{
    uint8_t *e = set_of(path);
    CHECKF(e != NULL, "%s isn't on the test's card", path);
    if (!e)
        return;
    for (unsigned i = 0, n = e[1] + 1u; i < n; i++)
        e[32 * i] &= 0x7f;
}

/* path's name on other's bytes: the two files' sizes and clusters changed over */
static void swap_data(const char *path, const char *other)
{
    uint8_t *a = set_of(path), *b = set_of(other), t[32];
    CHECKF(a && b, "%s or %s isn't on the test's card", path, other);
    if (!a || !b)
        return;
    memcpy(t, a + 32, 32);
    a[32 + 1] = b[32 + 1], memcpy(a + 32 + 8, b + 32 + 8, 8), memcpy(a + 32 + 20, b + 32 + 20, 12);
    b[32 + 1] = t[1], memcpy(b + 32 + 8, t + 8, 8), memcpy(b + 32 + 20, t + 20, 12);
    fix_set(a), fix_set(b);
}

/* the first cluster of a file's bytes, in the image */
static uint8_t *bytes_of(const char *path)
{
    t_open();
    struct exfat_file f;
    int r = exfat_find(&t_fs, path, &f);
    CHECKF(r == 0 && f.first, "%s isn't on the test's card (%d)", path, r);
    return r == 0 && f.first ? cluster(f.first) : g_img;
}

/* the sector after a file's last, when it lies in one piece (else 0) */
static uint64_t end_of(const char *path)
{
    t_open();
    struct exfat_file f;
    if (exfat_find(&t_fs, path, &f) || !f.first)
        return 0;
    uint32_t clu = f.first, nth = 0, next;
    while ((next = next_cluster(&f, clu, nth++)) != 0) {
        if (next != clu + 1)
            return 0;
        clu = next;
    }
    return t_heap + (uint64_t)(f.first - 2) * (t_cluster / 512) + (f.size + 511) / 512;
}

/* ---- the count of an update's starts, by the test's own reading ---- */

#define COUNT "/fathom/boot-count"

/* the file's 512 bytes as Linux writes them (cardboot.sh: printf '%s\n%483s\n') */
static void count_text(uint8_t *sec, int tries)
{
    char t[600];
    snprintf(t, sizeof t, "fathom-boot-count 1 tries %d\n%483s\n", tries, "");
    memcpy(sec, t, 512);
}

/* the sector it is in (0: the card has no such file) */
static uint64_t count_lba(void)
{
    t_open();
    struct exfat_file f;
    if (exfat_find(&t_fs, COUNT, &f) || !f.first)
        return 0;
    return t_heap + (uint64_t)(f.first - 2) * (t_cluster / 512);
}

static void set_count(int tries) { count_text(g_img + count_lba() * 512, tries); }

/* a write as bootcount.c asks for it, straight onto the image (g_plain_how: as the driver's g_write_how; -1 refuses) */
static int g_plain_how;
static unsigned long g_plain_writes;
static int plain_write(void *ctx, uint64_t lba, const void *buf)
{
    (void)ctx;
    g_plain_writes++;
    if (g_plain_how < 0 || lba >= g_all_sectors)
        return -1;
    if (g_plain_how == LOST)
        return 0;
    memcpy(g_img + lba * 512, buf, 512);
    if (g_plain_how == TORN)
        g_img[lba * 512 + 300] ^= 0x21;
    return 0;
}

/* what the card's count says: 0 to 9, or -1 for bytes that aren't a count's */
static int card_count(void)
{
    uint8_t want[512];
    const uint8_t *sec = g_img + count_lba() * 512;
    if (sec[26] < '0' || sec[26] > '9')
        return -1;
    count_text(want, sec[26] - '0');
    return memcmp(sec, want, 512) ? -1 : sec[26] - '0';
}

/* ---- the files' pattern (make-boot-test-images.sh's pattern()) ---- */

#define PERIOD 32503u

static uint32_t fnv(const char *s)
{
    uint32_t h = 0x811c9dc5u;
    while (*s)
        h = (h ^ (uint8_t)*s++) * 0x01000193u;
    return h;
}

static uint8_t *expected(const char *path, size_t size)
{
    uint32_t seed = fnv(path), j = seed % PERIOD;
    uint8_t *x = malloc(size ? size : 1);
    for (size_t i = 0; i < size; i++) {
        if ((j & 4095) < 4)
            x[i] = (uint8_t)(((j >> 12) * 0x9e3779b1u + seed) >> 8 * (j & 4095));
        else
            x[i] = (uint8_t)(j % 251);
        if (++j == PERIOD)
            j = 0;
    }
    return x;
}

/* the two kernels on the card (the script's uimage() calls) */
#define IMAGE "/uImage"
#define PREV  "/uImage.prev"
#define IMAGE_LEN 299929u                   /* gzip'd */
#define PREV_LEN  200003u                   /* not compressed */
#define LOAD      0x80100000u
#define IMAGE_EP  0x80100400u
#define PREV_EP   0x80100800u
static uint8_t *g_image_bytes, *g_prev_bytes;

static const char CMDLINE[] = "loglevel=7 panic=10 console=ttyGS0,115200 snd_usb_audio.lowlatency=0 "
                              "firmware_class.path=/mnt/sd/fathom/firmware lpj=5038080 driver_async_probe=dwc2 ";

/* ================= the heap ================= */

uint8_t *h2_ram;
struct buflib_callbacks { int unused; };
struct buflib_callbacks buflib_ops_locked;

#define RAM_SIZE   (32u << 20)
#define HEAP_START 0x000dfe40u              /* the bootloader's `audiobuffer`, as its map has it */
#define HEAP_TOP   0x01fff000u              /* (the handle table is above) */
#define HDR        20u                      /* what a block costs in front of its bytes */
#define BLOCKS     16

static struct block { uint32_t off, size; bool used; } g_blocks[BLOCKS];   /* off: its bytes, from h2_ram */
static uint32_t g_heap_top;
static long g_alloc_fails_at, g_max_fails_at, g_shrink_fails_at;           /* the nth call of the glue's from now */
static unsigned long g_allocs;

/* the free space that starts at or after `from`: where its bytes could begin, and its end */
static bool gap_after(uint32_t from, uint32_t *start, uint32_t *end)
{
    for (;;) {
        uint32_t next = g_heap_top;
        const struct block *in = NULL;
        for (int i = 0; i < BLOCKS; i++) {
            const struct block *b = &g_blocks[i];
            if (!b->used)
                continue;
            if (b->off - HDR <= from && from < b->off + b->size)
                in = b;
            else if (b->off - HDR >= from && b->off - HDR < next)
                next = b->off - HDR;
        }
        if (in) {
            from = (in->off + in->size + 3) & ~3u;
            continue;
        }
        if (from >= g_heap_top)
            return false;
        /* Never on a cache line (buflib's own steps are 4 bytes, so its blocks
         * mostly aren't): every whole-sector read into a block then has to go
         * through the glue's bounce buffer. card_reads() tries the aligned
         * ones. (8 past one: what this computer wants for a uint64_t.) */
        *start = ((from + HDR + 31) & ~31u) + 8, *end = next;
        return true;
    }
}

static int new_block(uint32_t off, uint32_t size)
{
    for (int i = 0; i < BLOCKS; i++)
        if (!g_blocks[i].used) {
            g_blocks[i] = (struct block){off, size, true};
            return i + 1;
        }
    return -1;
}

static int heap_alloc(size_t size)
{
    uint32_t from = HEAP_START, start, end;
    while (gap_after(from, &start, &end)) {
        if (start < end && end - start >= size)
            return new_block(start, (uint32_t)size);
        from = end;
    }
    return -1;
}

/* All of the largest free piece, if it is the last one: Rockbox's gives a
 * handle only then (it can't use the space in front of a pinned block). */
static int heap_alloc_maximum(size_t *size)
{
    uint32_t from = HEAP_START, start, end, best = 0, best_start = 0, best_end = 0;
    while (gap_after(from, &start, &end)) {
        if (start < end && end - start > best)
            best = end - start, best_start = start, best_end = end;
        from = end;
    }
    if (!best || best_end != g_heap_top)
        return -2;
    *size = best;
    return new_block(best_start, best);
}

static int blocks_used(void)
{
    int n = 0;
    for (int i = 0; i < BLOCKS; i++)
        n += g_blocks[i].used;
    return n;
}

int core_alloc_ex(size_t size, struct buflib_callbacks *ops)
{
    CHECK(ops == &buflib_ops_locked);
    g_allocs++;
    if (g_alloc_fails_at && !--g_alloc_fails_at)
        return -1;
    return heap_alloc(size);
}

int core_alloc_maximum(size_t *size, struct buflib_callbacks *ops)
{
    CHECK(ops == &buflib_ops_locked);
    g_allocs++;
    if (g_max_fails_at && !--g_max_fails_at)
        return -1;
    return heap_alloc_maximum(size);
}

/* buflib_shrink(): a new start at or after the old one, an end at or before it */
static bool heap_shrink(int handle, void *new_start, size_t new_size)
{
    struct block *b = &g_blocks[handle - 1];
    CHECK(handle >= 1 && handle <= BLOCKS && b->used);
    uint32_t off = new_start ? (uint32_t)((uint8_t *)new_start - h2_ram) : b->off;
    if (off < b->off || (off != b->off && off < b->off + HDR) || off + new_size > b->off + b->size || (off & 3))
        return false;
    b->off = off, b->size = (uint32_t)new_size;
    return true;
}

bool core_shrink(int handle, void *new_start, size_t new_size)
{
    if (g_shrink_fails_at && !--g_shrink_fails_at)
        return false;
    return heap_shrink(handle, new_start, new_size);
}

void *core_get_data(int handle)
{
    CHECK(handle >= 1 && handle <= BLOCKS && g_blocks[handle - 1].used);
    return h2_ram + g_blocks[handle - 1].off;
}

int core_free(int handle)
{
    CHECKF(handle >= 1 && handle <= BLOCKS && g_blocks[handle - 1].used, "core_free(%d): not a block", handle);
    if (handle >= 1 && handle <= BLOCKS)
        g_blocks[handle - 1].used = false;
    return 0;
}

/* ================= the kernel's loader ================= */

uint32_t uimage_get_size(const struct uimage_header *uh) { return be32((const uint8_t *)&uh->ih_size); }
uint32_t uimage_get_load(const struct uimage_header *uh) { return be32((const uint8_t *)&uh->ih_load); }
uint32_t uimage_get_ep(const struct uimage_header *uh) { return be32((const uint8_t *)&uh->ih_ep); }
uint8_t uimage_get_comp(const struct uimage_header *uh) { return uh->ih_comp; }
uint32_t uimage_crc(uint32_t crc, const void *data, size_t size) { return crc32_of(crc, data, size); }

/* What Rockbox's inflate does with a gzip stream whose blocks are all
 * "stored" (the card's /uImage is one): the bytes into `out`, the stream's
 * CRC of them checked, its length field not looked at. <0 as inflate's
 * failures; *wrote: how much of `out` was filled, either way. */
static int stored_gunzip(const uint8_t *in, size_t n, uint8_t *out, size_t room, size_t *wrote)
{
    size_t at = 10;
    *wrote = 0;
    if (n < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8)
        return -1;
    CHECKF(in[3] == 0, "the stand-in for inflate: a gzip header with flags %#x", in[3]);
    for (;;) {
        if (at + 5 > n)
            return -1;
        unsigned last = in[at] & 1, len = get16(in + at + 1);
        if (in[at] & 6) {
            CHECKF((in[at] & 6) == 6, "the stand-in for inflate knows stored blocks only (%#x)", in[at]);
            return -1;
        }
        if ((len ^ get16(in + at + 3)) != 0xffff || at + 5 + len > n)
            return -1;
        size_t fits = len <= room - *wrote ? len : room - *wrote;
        memcpy(out + *wrote, in + at + 5, fits);
        *wrote += fits;
        if (fits < len)
            return -1;                      /* (the writer took less than it was given) */
        at += 5 + len;
        if (last)
            break;
    }
    if (at + 4 > n || get32(in + at) != crc32_of(0, out, *wrote))
        return -1;
    return 0;
}

/* linuxboot.c's uimage_load(), for a kernel that isn't compressed and for a
 * gzip'd one: the same steps with the same results (its E_ numbers), and the
 * same blocks (for gzip the inflater's state first, about 70 KB, freed at
 * the end; the compressed bytes come through it, 32768 at a time).
 *
 * And the same length given back: for a gzip'd kernel NOT the kernel's, but
 * the room that was left in the block ("*out_size = w_ctx.end - w_ctx.buf"),
 * with the block cut to that. g_loader_right: a Rockbox where that has been
 * put right, which the glue must take as well. */
static unsigned long g_reads_at_load;        /* the card's reads before the first kernel of a start was begun */
static bool g_load_seen;
static bool g_loader_right;
static size_t g_said_len;                    /* the length the last kernel loaded was given */

int uimage_load(struct uimage_header *uh, size_t *out_size, uimage_reader reader, void *rctx)
{
    if (!g_load_seen)
        g_load_seen = true, g_reads_at_load = g_reads;
    if (reader(uh, sizeof *uh, rctx) != (ssize_t)sizeof *uh)
        return -7;                          /* E_READ */
    const uint8_t *h = (const uint8_t *)uh;
    if (be32(h) != 0x27051956u)
        return -3;                          /* E_MAGIC_MISMATCH */
    uint8_t copy[64];
    memcpy(copy, h, 64);
    memset(copy + 4, 0, 4);
    if (be32(h + 4) != crc32_of(0, copy, 64))
        return -4;                          /* E_HCRC_MISMATCH */
    if (uh->ih_comp != IH_COMP_NONE && uh->ih_comp != IH_COMP_GZIP)
        return -6;                          /* E_UNSUPPORTED_COMPRESSION */
    int state_h = 0, ret;
    if (uh->ih_comp == IH_COMP_GZIP && (state_h = heap_alloc(71496)) < 0)
        return -1;                          /* E_OUT_OF_MEMORY */
    *out_size = 0;
    int out_h = heap_alloc_maximum(out_size);
    if (out_h <= 0) {
        ret = -1;
        goto err;
    }
    size_t in_size = be32(h + 12);
    uint8_t *out = core_get_data(out_h);
    if (uh->ih_comp == IH_COMP_NONE) {
        ret = -2;                           /* E_BUFFER_OVERFLOW */
        if (*out_size < in_size)
            goto err;
        ssize_t len = reader(out, in_size, rctx);
        ret = -7;
        if (len < 0 || (size_t)len != in_size)
            goto err;
        ret = -5;                           /* E_DCRC_MISMATCH */
        if (crc32_of(0, out, in_size) != be32(h + 24))
            goto err;
        *out_size = in_size;
    } else {
        uint8_t *block = (uint8_t *)core_get_data(state_h) + 4, *gz = malloc(in_size + 1);
        size_t remain = in_size, have = 0, wrote;
        uint32_t dcrc = 0;
        ret = 0;
        while (remain > 0) {
            ssize_t len = reader(block, 32768, rctx);
            if (len < 0) {
                ret = -7;
                break;
            }
            if ((size_t)len > remain)
                len = (ssize_t)remain;
            if (len == 0)
                break;
            remain -= (size_t)len;
            dcrc = crc32_of(dcrc, block, (size_t)len);
            memcpy(gz + have, block, (size_t)len), have += (size_t)len;
        }
        if (ret == 0 && stored_gunzip(gz, have, out, *out_size, &wrote) < 0)
            ret = wrote == *out_size ? -2 : -8;         /* E_BUFFER_OVERFLOW, E_INFLATE */
        free(gz);
        if (ret == 0 && remain > 0)
            ret = -9;                       /* E_INFLATE_UNCONSUMED */
        if (ret == 0 && dcrc != be32(h + 24))
            ret = -5;
        if (ret)
            goto err;
        *out_size = g_loader_right ? wrote : *out_size - wrote;
    }
    heap_shrink(out_h, NULL, *out_size);
    g_said_len = *out_size;
    ret = 0;
  err:
    if (state_h)
        core_free(state_h);
    if (out_h > 0) {
        if (ret == 0)
            ret = out_h;
        else
            core_free(out_h);
    }
    return ret;
}

/* ================= the flash ================= */

#define HELD (4u << 20)                     /* of the stock partition's 64 MiB: the rest is erased */
static uint8_t *g_flash;
static uint8_t g_kernel_hdr[FWC_UIMAGE_HDR];
static uint32_t g_at;
static bool g_nand_wont_open;
static long g_nand_fails_at;                /* the nth read from now fails */
static unsigned long g_nand_reads;
static int g_nand_locks, g_nand_opens;      /* held now: both 0 when the glue is done */

static struct nand_drv g_nand;

struct nand_drv *nand_init(void) { return &g_nand; }
void nand_lock(struct nand_drv *drv) { CHECK(drv == &g_nand); g_nand_locks++; }
void nand_unlock(struct nand_drv *drv) { CHECK(drv == &g_nand); g_nand_locks--; }
int nand_open(struct nand_drv *drv)
{
    CHECK(drv == &g_nand && g_nand_locks == 1);
    if (g_nand_wont_open)
        return -1;
    g_nand_opens++;
    return NAND_SUCCESS;
}
void nand_close(struct nand_drv *drv) { CHECK(drv == &g_nand); g_nand_opens--; }

int nand_read_bytes(struct nand_drv *drv, uint32_t addr, uint32_t len, void *buf)
{
    CHECK(drv == &g_nand && g_nand_opens == 1 && g_nand_locks == 1);
    g_nand_reads++;
    if (g_nand_fails_at && !--g_nand_fails_at)
        return -1;
    if (addr == FWC_KERNEL_ADDR && len == FWC_UIMAGE_HDR) {
        memcpy(buf, g_kernel_hdr, len);
        return NAND_SUCCESS;
    }
    if (addr < FWC_ROOTFS_ADDR || addr - FWC_ROOTFS_ADDR + len > FWC_ROOTFS_SIZE)
        return -1;
    uint32_t off = addr - FWC_ROOTFS_ADDR, held = off < HELD ? (HELD - off < len ? HELD - off : len) : 0;
    memcpy(buf, g_flash + off, held);
    memset((uint8_t *)buf + held, 0xff, len - held);
    return NAND_SUCCESS;
}

/* UBIFS nodes, as tests/test_fwcopy.c makes them; none crosses its eraseblock */
static uint32_t crc_ubifs(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
    }
    return c;
}

static uint8_t *node(uint8_t type, uint64_t sqnum, uint32_t len)
{
    if (g_at % FWC_PEB_SIZE + len > FWC_PEB_SIZE)
        g_at = (g_at / FWC_PEB_SIZE + 1) * FWC_PEB_SIZE + 0x1000;
    uint8_t *p = g_flash + g_at;
    memset(p, 0, len);
    put32(p, 0x06101831u);
    put64(p + 8, sqnum);
    put32(p + 16, len);
    p[20] = type;
    g_at += (len + 7) & ~7u;
    return p;
}

static void seal(uint8_t *p) { put32(p + 4, crc_ubifs(p + 8, get32(p + 16) - 8)); }

static void flash_file(const char *name, uint32_t ino, const uint8_t *bytes, uint32_t size)
{
    uint32_t n = (uint32_t)strlen(name);
    uint8_t *p = node(2, ino, 56 + n + 1);              /* its name */
    put64(p + 40, ino);
    p[50] = (uint8_t)n;
    memcpy(p + 56, name, n);
    seal(p);
    p = node(0, ino, 160);                              /* its size */
    put32(p + 24, ino);
    put64(p + 48, size);
    seal(p);
    for (uint32_t b = 0; b * 4096 < size; b++) {        /* its blocks, not compressed */
        uint32_t part = size - b * 4096 < 4096 ? size - b * 4096 : 4096;
        p = node(1, ino, 48 + part);
        put32(p + 24, ino);
        put32(p + 28, b | 1u << 29);
        put32(p + 40, part);
        memcpy(p + 48, bytes + b * 4096, part);
        seal(p);
    }
}

/* The chip's three files as the stock system names them, and what a flash holds of them */
static const char *const STOCK[3] = {"BCM4343A1_001.002.009.0122.0538.hcd", "cyw43438-7.46.58.35.bin", "nvram_azw372.txt"};
static uint8_t *g_fw[3];
static uint32_t g_fw_len[3];
#define NOTE "name=Linux-3.10.14\ntime=1762858730\n"     /* (what the card's /fathom/stock-version says too) */

static void kernel_header(uint32_t time)
{
    uint8_t *h = g_kernel_hdr;
    memset(h, 0, sizeof g_kernel_hdr);
    put_be32(h, 0x27051956u);
    put_be32(h + 8, time);
    memcpy(h + 32, "Linux-3.10.14", 13);
    put_be32(h + 4, crc32_of(0, h, sizeof g_kernel_hdr));
}

/* A stock system with the three files: hcd_len and wifi_len bytes of the first two */
static void make_flash(uint32_t hcd_len, uint32_t wifi_len)
{
    memset(g_flash, 0xff, HELD);
    memcpy(g_flash, "UBI#", 4);
    g_at = 0x1000;
    for (int i = 0; i < 3; i++)
        free(g_fw[i]);
    /* Bluetooth: HCI vendor commands, 5 bytes each (fwc_check_hcd follows them to the end) */
    g_fw_len[0] = hcd_len / 5 * 5;
    g_fw[0] = malloc(g_fw_len[0]);
    for (uint32_t i = 0; i < g_fw_len[0]; i += 5) {
        const uint8_t cmd[5] = {0x4c, 0xfc, 2, (uint8_t)(i / 5), (uint8_t)(i / 1280)};
        memcpy(g_fw[0] + i, cmd, 5);
    }
    /* Wi-Fi: more than 200000 bytes with the chip's name in them */
    g_fw_len[1] = wifi_len;
    g_fw[1] = malloc(wifi_len);
    for (uint32_t i = 0; i < wifi_len; i++)
        g_fw[1][i] = (uint8_t)(i * 7 + (i >> 9) + 3);
    memcpy(g_fw[1] + 1000, "43430a1-roml/sdio", 17);
    /* its calibration */
    static const char nv[] = "# H2\nmanfid=0x2d0\nprodid=0x0726\nboardtype=0x0726\nboardrev=0x1101\n";
    g_fw_len[2] = sizeof nv - 1;
    g_fw[2] = malloc(sizeof nv);
    memcpy(g_fw[2], nv, sizeof nv);
    for (int i = 0; i < 3; i++)
        flash_file(STOCK[i], 100 + (uint32_t)i, g_fw[i], g_fw_len[i]);
    CHECKF(g_at <= HELD, "the made-up flash needs %u bytes", g_at);
    kernel_header(1762858730u);
}

/* ================= a start ================= */

static struct fathom_exfat_boot g_b;
static int g_ret;
static unsigned long g_reads_before, g_writes_before;
static uint64_t g_count_at;                 /* where the card's count was when the start began (0: it had none) */

/* everything as it was: the Mac's card in the slot, an empty heap, a good flash, a clear screen */
/* ---- bootinstall-h2boot.c's (the flash's side of it is tests/test_bootinstall.c's) ---- */
#define ME      "bme0123456789"
#define OTHER   "bother9876543"
#define RO      "fathom.boot=ro fathom.h2boot=" ME
#define RO_PREV "fathom.boot=ro,prev fathom.h2boot=" ME
#define RO_PREV_ASKED "fathom.boot=ro,prev,asked fathom.h2boot=" ME
static int g_want_asked;                    /* the menu asked for the previous system (start()) */
static int g_bi_calls, g_bi_file;
static enum bi_result g_bi_result;
static struct bi_marker g_bi_marker;

const char *fathom_h2boot_id(void) { return ME; }
static bool g_usb;
bool fathom_h2boot_usb(void) { return g_usb; }

enum bi_result fathom_bootinstall(const struct bi_marker *m, bi_read_fn rd)
{
    char start[8];
    g_bi_calls++;
    g_bi_marker = *m;
    g_bi_file = rd(BI_MARKER, start, sizeof start); /* (the reader it is given is the card's) */
    say("bootinstall");
    return g_bi_result;
}

static bool begins(const char *s, const char *with) { return !strncmp(s, with, strlen(with)); }
static const char *g_want_bl;           /* the word a start is to give after fathom.blinstall= (NULL: none) */

static void fresh(void)
{
    g_bi_calls = 0, g_bi_result = BI_DONE, g_bi_file = 0;
    g_want_bl = NULL;
    memcpy(g_img, g_orig, g_all_sectors * 512);
    g_sectors = g_all_sectors;
    g_present = true, g_fat = 0;
    g_read_fails_at = 0, g_countn = 0;
    g_write_fails_at = 0, g_write_how = WRITTEN, g_read_fails_after_write = false;
    memset(g_blocks, 0, sizeof g_blocks);
    g_heap_top = HEAP_TOP;
    g_alloc_fails_at = g_max_fails_at = g_shrink_fails_at = 0;
    g_allocs = 0;
    g_loader_right = false;
    g_nand_wont_open = false, g_nand_fails_at = 0, g_nand_reads = 0;
    make_flash(4000, 250000);
    g_logn = 0;
    memset(h2_ram + 0x1c00000, 0xa5, 2u << 20);       /* (what was at 0x81c00000 before: not zeros) */
}

static const char *const MARKERS[4] = {"/fathom/boot-new", "/fathom/boot-try1", "/fathom/boot-try2", "/fathom/boot-back"};
static const char *const FW[3] = {"/fathom/firmware/brcm/BCM43430A1.hcd", "/fathom/firmware/brcm/brcmfmac43430-sdio.bin",
                                  "/fathom/firmware/brcm/brcmfmac43430-sdio.txt"};
#define TRIED "/fathom/firmware/brcm/.not-copied"
#define STOCK_NOTE "/fathom/stock-version"

/* fresh, and the card of an ordinary day: no update on trial, the firmware
 * there and never a failed copy, the stock system's version noted */
static void ordinary(void)
{
    fresh();
    for (int i = 0; i < 4; i++)
        take_away(MARKERS[i]);
    take_away(TRIED);
}

static void start(unsigned flags)
{
    memset(&g_b, 0, sizeof g_b);
    g_count_at = count_lba();
    g_reads_before = g_reads, g_writes_before = g_writes;
    g_load_seen = false;
    g_want_asked = (flags & FATHOM_EXFAT_PREV) != 0;
    g_ret = fathom_exfat_boot(flags, &g_b);
}

static int count_of(const char *text, const char *word)
{
    int n = 0;
    for (const char *p = text; (p = strstr(p, word)) != NULL; p += strlen(word))
        n++;
    return n;
}

/* What holds after every start, whatever it was given: no buffer the driver
 * would stop at, the flash closed, no memory left held but the kernel and
 * the archive; and when it starts, the kernel's bytes and numbers are its
 * file's, and the command line is one the kernel takes whole, with each of
 * h2boot's words once and at its front. `what`: the case, for a failure. */
static void sound(const char *what)
{
    CHECKF(g_unaligned == 0, "%s: %lu reads into a buffer the SD driver stops at", what, g_unaligned);
    /* Written, if anything: once, one sector, the one the card's count was in */
    unsigned long wrote = g_writes - g_writes_before;
    CHECKF(g_bad_writes == 0, "%s: %lu writes the SD driver refuses or stops at", what, g_bad_writes);
    CHECKF(wrote <= 1 && (!wrote || (g_count_at && g_wrote_at == g_count_at)),
           "%s: %lu writes, the last to sector %llu (the count is in %llu)", what, wrote, (unsigned long long)g_wrote_at,
           (unsigned long long)g_count_at);
    CHECKF(!wrote || g_ret == 0, "%s: the count written for a start that didn't happen", what);
    CHECKF(g_nand_locks == 0 && g_nand_opens == 0, "%s: the flash left locked or open (%d, %d)", what, g_nand_locks, g_nand_opens);
    if (g_ret < 0) {
        CHECKF(blocks_used() == 0, "%s: no start, and %d blocks still held", what, blocks_used());
        CHECKF(splashes() > 0, "%s: no start, and not a word on the screen", what);
        return;
    }
    CHECKF(g_ret == 0, "%s: fathom_exfat_boot gave %d", what, g_ret);
    bool prev = g_b.file && !strcmp(g_b.file, PREV);
    CHECKF(g_b.file && (prev || !strcmp(g_b.file, IMAGE)), "%s: which file?", what);
    size_t len = prev ? PREV_LEN : IMAGE_LEN;
    CHECKF(g_b.load == LOAD && g_b.entry == (prev ? PREV_EP : IMAGE_EP),
           "%s: %s for %#x, entered at %#x", what, g_b.file ? g_b.file : "?", g_b.load, g_b.entry);
    CHECKF((const uint8_t *)g_b.image >= h2_ram + HEAP_START && (const uint8_t *)g_b.image + len <= h2_ram + 0x1c00000,
           "%s: the kernel is held at %#lx", what, (unsigned long)((const uint8_t *)g_b.image - h2_ram));
    CHECKF(!memcmp(g_b.image, prev ? g_prev_bytes : g_image_bytes, len), "%s: the kernel's bytes aren't %s's", what, g_b.file);
    /* What is moved at the jump: the kernel's block as the heap has it (so
     * nothing else's memory), with all of the kernel in it. Either the
     * kernel alone, or what uimage_load() gave as its length, which is what
     * a FAT32 card's start moves; with an archive, the kernel alone. */
    const struct block *kb = NULL;
    for (int i = 0; i < BLOCKS; i++)
        if (g_blocks[i].used && h2_ram + g_blocks[i].off == (const uint8_t *)g_b.image)
            kb = &g_blocks[i];
    CHECKF(kb && kb->size == g_b.length, "%s: %zu bytes to move, from a block of %u", what, g_b.length, kb ? kb->size : 0);
    CHECKF(g_b.length >= len && (g_b.length == len || g_b.length == g_said_len),
           "%s: %zu bytes to move, for a kernel of %zu that uimage_load gave as %zu", what, g_b.length, len, g_said_len);
    CHECKF(!g_b.rd_size || g_b.length == len, "%s: an archive, and %zu bytes to move for a kernel of %zu", what, g_b.length, len);

    char word[160];
    const char *a = g_b.args;
    snprintf(word, sizeof word, "%s%s%s ", prev ? (g_want_asked ? RO_PREV_ASKED : RO_PREV) : RO, g_want_bl ? " fathom.blinstall=" : "", g_want_bl ? g_want_bl : "");
    CHECKF(count_of(a, "fathom.blinstall=") == (g_want_bl != NULL) && count_of(a, "fathom.h2boot=") == 1,
           "%s: fathom.blinstall= %d times", what, count_of(a, "fathom.blinstall="));
    CHECKF(strlen(a) <= 4095, "%s: a command line of %zu bytes", what, strlen(a));
    CHECKF(!strncmp(a, word, strlen(word)), "%s: the command line begins \"%.40s\"", what, a);
    CHECKF(count_of(a, "fathom.boot=") == 1, "%s: fathom.boot= %d times", what, count_of(a, "fathom.boot="));
    if (g_b.rd_size) {
        char rd[64];
        snprintf(rd, sizeof rd, "rd_start=0x81c00000 rd_size=0x%x ", g_b.rd_size);
        CHECKF(!strncmp(a + strlen(word), rd, strlen(rd)), "%s: after the word, \"%.50s\"", what, a + strlen(word));
        CHECKF(count_of(a, "rd_start=") == 1 && count_of(a, "rd_size=") == 1, "%s: rd_start= or rd_size= twice", what);
        CHECKF(g_b.rd_size % 4096 == 0 && g_b.rd_size <= 2u << 20, "%s: rd_size %#x", what, g_b.rd_size);
        /* held where the kernel is told it is: one block of 2 MiB at 0x81c00000, besides the kernel's */
        bool held = false;
        for (int i = 0; i < BLOCKS; i++)
            held |= g_blocks[i].used && g_blocks[i].off == 0x1c00000 && g_blocks[i].size == 2u << 20;
        CHECKF(held && blocks_used() == 2, "%s: the archive's memory isn't held (%d blocks)", what, blocks_used());
        CHECKF((uint64_t)g_b.load + g_b.length + (4u << 20) <= 0x81c00000u, "%s: an archive this near the kernel", what);
    } else {
        CHECKF(!strstr(a + strlen(word), "0x81c00000"), "%s: no archive, but the command line names one", what);
        CHECKF(blocks_used() == 1, "%s: %d blocks held, for a kernel alone", what, blocks_used());
    }
}

/* ================= the archive, read back ================= */

struct entry {
    char name[160];
    unsigned mode;                          /* with the kind: 040755, 0100644 */
    const uint8_t *data;
    uint32_t len;
};

static uint32_t hex8(const uint8_t *p)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) {
        unsigned c = p[i];
        v = v << 4 | (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
    }
    return v;
}

/* a newc archive of `size` bytes: its entries (the trailer not among them), or <0 */
static int read_archive(const uint8_t *a, uint32_t size, struct entry *out, int max)
{
    uint32_t at = 0;
    for (int n = 0;; n++) {
        if (at + 110 > size || memcmp(a + at, "070701", 6))
            return -1;
        uint32_t mode = hex8(a + at + 6 + 8), nlink = hex8(a + at + 6 + 32), len = hex8(a + at + 6 + 48),
                 namesize = hex8(a + at + 6 + 88);
        if (!namesize || namesize > 159 || at + 110 + namesize > size || a[at + 110 + namesize - 1])
            return -2;
        const char *name = (const char *)a + at + 110;
        uint32_t data = (at + 110 + namesize + 3) & ~3u;
        if (data + len > size)
            return -3;
        if (!strcmp(name, "TRAILER!!!")) {
            for (uint32_t i = (data + 3) & ~3u; i < size; i++)
                if (a[i])
                    return -4;              /* (zeros to the end: the kernel skips those) */
            return n;
        }
        if (n == max || ((mode & 0170000) == 0100000 && nlink != 1))
            return -5;                      /* (a file with more links is looked up as a hard link) */
        snprintf(out[n].name, sizeof out[n].name, "%s", name);
        out[n].mode = mode, out[n].data = a + data, out[n].len = len;
        at = (data + len + 3) & ~3u;
    }
}

/* what an archive should hold, in order */
static struct entry g_want[16];
static int g_wantn;

static void want_dir(const char *name)
{
    snprintf(g_want[g_wantn].name, sizeof g_want[0].name, "%s", name);
    g_want[g_wantn].mode = 040755, g_want[g_wantn].data = NULL, g_want[g_wantn++].len = 0;
}

static void want_file(const char *name, const void *data, uint32_t len)
{
    snprintf(g_want[g_wantn].name, sizeof g_want[0].name, "%s", name);
    g_want[g_wantn].mode = 0100644, g_want[g_wantn].data = data, g_want[g_wantn++].len = len;
}

/* the archive at 0x81c00000 is exactly g_want (none wanted: none handed over) */
static void archive_is(const char *what)
{
    if (!g_wantn) {
        CHECKF(g_ret == 0 && g_b.rd_size == 0, "%s: an archive of %#x bytes, and nothing to hand over", what, g_b.rd_size);
        return;
    }
    CHECKF(g_ret == 0 && g_b.rd_size, "%s: no archive", what);
    if (g_ret || !g_b.rd_size)
        return;
    struct entry got[16];
    int n = read_archive(h2_ram + 0x1c00000, g_b.rd_size, got, 16);
    CHECKF(n == g_wantn, "%s: the archive reads as %d entries, not %d", what, n, g_wantn);
    for (int i = 0; i < n && i < g_wantn; i++) {
        const struct entry *g = &got[i], *w = &g_want[i];
        CHECKF(!strcmp(g->name, w->name) && g->mode == w->mode && g->len == w->len && !memcmp(g->data, w->data, w->len),
               "%s: entry %d is %s (%o, %u bytes), not %s (%o, %u bytes) or not its bytes", what, i, g->name, g->mode, g->len,
               w->name, w->mode, w->len);
    }
    if (n != g_wantn)
        for (int i = 0; i < n; i++)
            printf("    %o %s (%u)\n", got[i].mode, got[i].name, got[i].len);
}

#define A_TOP  "fathom-boot"
#define A_CARD A_TOP "/card"

/* g_want for a card that gets: the firmware (fw 1), the marker of a failed
 * copy instead (fw 2) or neither (0); the note; the marker's removal */
static void want_archive(int fw, bool note, bool removal)
{
    g_wantn = 0;
    if (!fw && !note)
        return;
    want_dir(A_TOP), want_dir(A_CARD), want_dir(A_CARD "/fathom");
    if (fw) {
        want_dir(A_CARD "/fathom/firmware"), want_dir(A_CARD "/fathom/firmware/brcm");
        if (fw == 1)
            for (int i = 0; i < 3; i++) {
                static char names[3][96];
                snprintf(names[i], sizeof names[i], A_CARD "%s", FW[i]);
                want_file(names[i], g_fw[i], g_fw_len[i]);
            }
        else
            want_file(A_CARD TRIED, "", 0);
    }
    if (note)
        want_file(A_CARD STOCK_NOTE, NOTE, sizeof NOTE - 1);
    if (removal)
        want_file(A_TOP "/remove", "fathom/firmware/brcm/.not-copied\n", 33);
    want_file(A_TOP "/complete", "", 0);
}

/* ================= the cases ================= */

/* The menu's Install and Restore on an exFAT card: a file read from its start
 * on, in pieces of any size, and seeks; nothing for a FAT32 card */
static void exfat_source(void)
{
    /* what the file holds, read by exfat.c itself */
    static struct exfat rfs;
    struct exfat_file rf;
    fresh();
    CHECK(exfat_open(&rfs, fathom_exfat_card_read, NULL) == 0 && exfat_find(&rfs, "/uImage", &rf) == 0);
    uint32_t size = (uint32_t)exfat_size(&rf);
    uint8_t *want = malloc(size), *buf = malloc(size + 64);
    CHECK(exfat_read(&rfs, &rf, 0, want, size) == (int32_t)size && size > 200000);

    fresh();
    g_fat = 1;
    unsigned long reads = g_reads;
    CHECK(fathom_exfat_source("/uImage") < 0 && g_reads == reads);
    fresh();
    CHECK(fathom_exfat_source("/no-such-file") < 0);
    CHECK(fathom_exfat_source("/fathom") < 0);           /* (a folder) */
    CHECK(fathom_exfat_source("/uImage") == 0);
    uint32_t got = 0;
    for (unsigned piece = 1;; piece = piece * 3 + 7) {
        int n = fathom_exfat_source_read(NULL, buf + got, piece < size + 64 - got ? piece : size + 64 - got);
        CHECK(n >= 0);
        if (n <= 0)
            break;
        got += (uint32_t)n;
    }
    CHECKF(got == size && !memcmp(buf, want, size), "read %u bytes of %u", got, size);
    CHECK(fathom_exfat_source_read(NULL, buf, 10) == 0);    /* (at the end) */
    CHECK(fathom_exfat_source_seek(NULL, 4097) == 0 && fathom_exfat_source_read(NULL, buf, 1000) == 1000 &&
          !memcmp(buf, want + 4097, 1000));
    CHECK(fathom_exfat_source_seek(NULL, size + 1) < 0);
    CHECK(fathom_exfat_source_seek(NULL, size) == 0 && fathom_exfat_source_read(NULL, buf, 10) == 0);
    CHECK(fathom_exfat_source_seek(NULL, 0) == 0 && fathom_exfat_source_read(NULL, buf, 512) == 512 &&
          !memcmp(buf, want, 512));
    CHECKF(g_unaligned == 0, "%lu reads into a buffer the SD driver stops at", g_unaligned);
    CHECK(g_logn == 0);
    free(want), free(buf);
}

/* A card that isn't exFAT, or isn't there: nothing of this is for it. With a
 * FAT volume mounted, not one sector is read. */
static void not_for_fat32(void)
{
    struct fathom_exfat_boot b;
    /* the exFAT card itself, but Rockbox says it mounted a FAT volume of it:
     * (it can't have; the point is that the question is asked first) */
    fresh();
    unsigned long reads = g_reads;
    for (g_fat = 1; g_fat < 16; g_fat++) {  /* (volume 0, as it always is; and any others, with it or without) */
        CHECKF(!fathom_exfat_card() && g_reads == reads, "FAT volumes %#x mounted: taken for an exFAT card, or read", g_fat);
        CHECK(!fathom_needs_fat32() && g_reads == reads && g_logn == 0);
        CHECK(!fathom_card_unreadable() && g_reads == reads && g_logn == 0);
        CHECK(fathom_exfat_boot(0, &b) < 0 && g_reads == reads && g_logn == 0 && blocks_used() == 0);
        CHECK(fathom_exfat_boot(FATHOM_EXFAT_PREV, &b) < 0 && g_reads == reads && g_logn == 0);
        CHECK(fathom_exfat_boot(FATHOM_EXFAT_FW, &b) < 0 && g_reads == reads && g_logn == 0 && g_nand_reads == 0);
    }

    /* no card */
    fresh();
    g_present = false;
    reads = g_reads;
    CHECK(!fathom_exfat_card() && !fathom_needs_fat32() && fathom_exfat_boot(0, &b) < 0 && g_reads == reads && g_logn == 0);
    CHECK(!fathom_card_unreadable() && g_reads == reads && g_logn == 0);

    /* a FAT32 card not mounted yet (just put in): read, and found not to be exFAT */
    fresh();
    memset(g_img, 0, 64 * 512);
    static const uint8_t jump[3] = {0xeb, 0x58, 0x90};
    memcpy(g_img, jump, 3), memcpy(g_img + 3, "MSDOS5.0", 8), memcpy(g_img + 82, "FAT32   ", 8);
    put16(g_img + 11, 512), g_img[13] = 8, put16(g_img + 14, 32), g_img[16] = 2, g_img[510] = 0x55, g_img[511] = 0xaa;
    reads = g_reads;
    CHECK(!fathom_exfat_card() && g_reads > reads);
    CHECK(!fathom_needs_fat32() && fathom_exfat_boot(0, &b) < 0 && g_logn == 0 && blocks_used() == 0);
    /* the same with the exFAT backup boot region still there, as a FAT32
     * format over exFAT leaves it: (sectors 12 to 23 are the Mac's still) */
    memcpy(g_img + 12 * 512, g_orig + 12 * 512, 12 * 512);
    CHECK(!fathom_exfat_card() && fathom_exfat_boot(0, &b) < 0 && g_logn == 0);

    /* a blank card, and one that can't be read */
    fresh();
    memset(g_img, 0, g_all_sectors * 512);
    CHECK(!fathom_exfat_card() && fathom_exfat_boot(0, &b) < 0 && g_logn == 0);
    fresh();
    g_read_fails_at = 1;
    CHECK(!fathom_exfat_card());
    /* each of those, with no FAT volume of it mounted: said */
    static const char unreadable[] = "splash 1000: Can't read the SD card:\nit needs to be FAT32\nor exFAT";
    fresh();
    memset(g_img, 0, g_all_sectors * 512);
    CHECK(fathom_card_unreadable() && g_logn == 1 && !strcmp(g_log[0], unreadable));
    fresh();
    g_read_fails_at = 1;    /* (a read failed: not told to format it) */
    CHECK(fathom_card_unreadable() && g_logn == 1 && !strcmp(g_log[0], "splash 1000: Can't read the SD card"));
    /* (an NTFS boot sector, as Windows makes one) */
    fresh();
    memset(g_img, 0, 64 * 512);
    memcpy(g_img, jump, 3), memcpy(g_img + 3, "NTFS    ", 8), g_img[510] = 0x55, g_img[511] = 0xaa;
    CHECK(fathom_card_unreadable() && g_logn == 1 && !strcmp(g_log[0], unreadable));
    CHECKF(g_unaligned == 0, "%lu reads into a buffer the SD driver stops at", g_unaligned);

    /* and the exFAT card: yes, and the menu's writers are told */
    fresh();
    CHECK(fathom_exfat_card());
    CHECK(fathom_needs_fat32() && g_logn == 1 && !strcmp(g_log[0], "splash 300: Needs a FAT32 card"));
    CHECK(!fathom_card_unreadable() && g_logn == 1);
    CHECKF(g_writes == 0, "%lu writes to a card that isn't exFAT, or for a question", g_writes);
}

/* The sector callback exfat.c is given: straight into a buffer the driver
 * takes, through the bounce buffer (64 sectors a time) into any other, and
 * no read at all past what 32 bits of sector number hold. */
static void card_reads(void)
{
    static uint8_t space[258 * 512 + 96] STORAGE_ALIGN_ATTR;
    static const unsigned shifts[] = {0, 32, 1, 4, 31, 448 % 32 + 16, 33};
    static const uint32_t counts[] = {1, 2, 63, 64, 65, 128, 129, 256};
    fresh();
    for (unsigned s = 0; s < sizeof shifts / sizeof shifts[0]; s++)
        for (unsigned k = 0; k < sizeof counts / sizeof counts[0]; k++) {
            uint32_t n = counts[k];
            uint64_t lba = 1000 + 37 * k + s;
            uint8_t *buf = space + 32 + shifts[s];
            memset(space, 0x5a, sizeof space);
            g_countn = 0;
            int r = fathom_exfat_card_read(NULL, lba, n, buf);
            bool aligned = shifts[s] % 32 == 0;
            CHECKF(r == 0 && !memcmp(buf, g_img + lba * 512, n * 512), "%u sectors at +%u: %d, or not the card's bytes", n, shifts[s], r);
            bool around = true;
            for (uint8_t *p = space; p < space + sizeof space; p++)
                around &= (p >= buf && p < buf + n * 512) || *p == 0x5a;
            CHECKF(around, "%u sectors at +%u: bytes written outside the buffer", n, shifts[s]);
            int calls = aligned ? 1 : (int)((n + 63) / 64);
            bool sizes = g_countn == calls;
            for (int i = 0; sizes && i < calls; i++)
                sizes = g_counts[i] == (aligned ? (int)n : i + 1 < calls ? 64 : (int)(n - 64 * (uint32_t)i));
            CHECKF(sizes, "%u sectors at +%u: %d calls of the driver (the first of %d sectors)", n, shifts[s], g_countn, g_counts[0]);
        }
    CHECKF(g_unaligned == 0, "%lu reads into a buffer the SD driver stops at", g_unaligned);

    /* the card's end: the last sector reads, one more doesn't, either way in */
    uint8_t *al = space + 32, *un = space + 33;
    CHECK(fathom_exfat_card_read(NULL, g_sectors - 1, 1, al) == 0 && fathom_exfat_card_read(NULL, g_sectors - 1, 1, un) == 0);
    CHECK(fathom_exfat_card_read(NULL, g_sectors - 1, 2, al) < 0 && fathom_exfat_card_read(NULL, g_sectors - 1, 2, un) < 0);
    CHECK(fathom_exfat_card_read(NULL, g_sectors - 70, 71, un) < 0);         /* (its second piece is the one past the end) */
    CHECK(fathom_exfat_card_read(NULL, g_sectors, 1, al) < 0 && fathom_exfat_card_read(NULL, g_sectors, 1, un) < 0);
    /* nothing asked of the driver that its 32 bits would wrap: sector 2^32 is not sector 0 */
    unsigned long reads = g_reads;
    CHECK(fathom_exfat_card_read(NULL, 0x100000000ull, 1, al) < 0 && fathom_exfat_card_read(NULL, 0x100000000ull, 1, un) < 0);
    CHECK(fathom_exfat_card_read(NULL, 0xffffffffull, 2, al) < 0 && fathom_exfat_card_read(NULL, 0xffffff00ull, 257, un) < 0);
    CHECK(fathom_exfat_card_read(NULL, 0xffffffffffffffffull, 1, al) < 0 && fathom_exfat_card_read(NULL, 1ull << 40, 8, al) < 0);
    CHECK(fathom_exfat_card_read(NULL, 0, 0, al) < 0);
    CHECKF(g_reads == reads, "%lu reads asked of the driver for sectors it can't number", g_reads - reads);
    /* a read the driver fails, in the second piece of a bounced one */
    g_read_fails_at = 2;
    CHECK(fathom_exfat_card_read(NULL, 100, 100, un) < 0);
    g_read_fails_at = 0;
    CHECKF(g_unaligned == 0, "%lu reads into a buffer the SD driver stops at", g_unaligned);
}

enum { GOOD, DAMAGED_HEADER, DAMAGED_DATA, GONE };
static const char *const STATE[] = {"good", "its header damaged", "its data damaged", "gone"};

static void make(const char *path, int state)
{
    if (state == DAMAGED_HEADER)
        bytes_of(path)[30] ^= 0x10;
    else if (state == DAMAGED_DATA)
        bytes_of(path)[64 + 1800] ^= 0x01;
    else if (state == GONE)
        take_away(path);
}

/* uimage_load()'s number for a damaged kernel: a header whose CRC is wrong;
 * data that isn't what it was, which for a gzip'd kernel the inflater finds
 * first (its own CRC, E_INFLATE) and for the other the uImage's does */
static int load_error(const char *path, int state)
{
    return state == DAMAGED_HEADER ? -4 : !strcmp(path, IMAGE) ? -8 : -5;
}

/* Which kernel: every state of the four markers, asked for or not from the
 * menu, with each of the two files good, damaged or gone. The rule, said
 * again here from the design (not taken from bootpick.c): the previous one
 * first when the menu asked, when going back has begun (boot-back), or at
 * the third start (boot-try2 with neither boot-new nor boot-try1); the other
 * when that one won't load; the word says which is running. */
static void which_kernel(void)
{
    int cases = 0, started_prev = 0, started_none = 0;
    for (unsigned m = 0; m < 16; m++)
        for (int asked = 0; asked < 2; asked++)
            for (int image = GOOD; image <= GONE; image++)
                for (int prev = GOOD; prev <= GONE; prev++) {
                    char what[160];
                    snprintf(what, sizeof what, "markers%s%s%s%s%s, /uImage %s, /uImage.prev %s", m & 1 ? " new" : "",
                             m & 2 ? " try1" : "", m & 4 ? " try2" : "", m & 8 ? " back" : "", asked ? ", asked" : "",
                             STATE[image], STATE[prev]);
                    fresh();
                    take_away(TRIED);
                    for (int i = 0; i < 4; i++)
                        if (!(m & 1u << i))
                            take_away(MARKERS[i]);
                    make(IMAGE, image), make(PREV, prev);
                    start(asked ? FATHOM_EXFAT_PREV : 0);
                    sound(what);
                    cases++;

                    bool third = (m & 4) && !(m & 3);
                    bool prev_first = asked || (m & 8) || third;
                    const char *want = NULL;
                    if (asked && prev == GONE)
                        want = NULL;                     /* "No previous system": back to the menu */
                    else if (prev_first)
                        want = prev == GOOD ? PREV : image == GOOD ? IMAGE : NULL;
                    else
                        want = image == GOOD ? IMAGE : prev == GOOD ? PREV : NULL;
                    if (!want) {
                        CHECKF(g_ret < 0, "%s: started %s", what, g_b.file ? g_b.file : "?");
                        started_none++;
                    } else {
                        CHECKF(g_ret == 0 && g_b.file && !strcmp(g_b.file, want), "%s: %s, not %s", what,
                               g_ret ? "no start" : g_b.file, want);
                        started_prev += want[7] == '.';
                    }
                    /* the card's count (0 here): one more when it is the update's kernel that starts, on trial */
                    bool counted = (m & 7) && !prev_first && want && !strcmp(want, IMAGE);
                    CHECKF(g_writes - g_writes_before == counted && card_count() == counted, "%s: %lu writes, the count says %d",
                           what, g_writes - g_writes_before, card_count());
                    /* what the screen said on the way */
                    if (asked && prev == GONE)
                        CHECKF(g_logn == 1 && !strcmp(g_log[0], "splash 500: No previous system\non the card"), "%s: said \"%s\"",
                               what, g_logn ? g_log[0] : "");
                    else {
                        CHECKF(g_logn >= 2 && !strcmp(g_log[0], "logo") && !strcmp(g_log[1], "light 125"), "%s: first on the screen: %s",
                               what, g_logn ? g_log[0] : "nothing");
                        const char *first = prev_first ? PREV : IMAGE, *second = prev_first ? IMAGE : PREV;
                        int fs = prev_first ? prev : image, ss = prev_first ? image : prev;
                        char line[120];
                        snprintf(line, sizeof line, "Cannot load uImage (%d)\n%s", load_error(first, fs), first);
                        CHECKF(said_for_5s(line) == (fs == DAMAGED_HEADER || fs == DAMAGED_DATA), "%s: of the first one's damage", what);
                        snprintf(line, sizeof line, "Cannot load uImage (%d)\n%s", load_error(second, ss), second);
                        CHECKF(said_for_5s(line) == (fs != GOOD && (ss == DAMAGED_HEADER || ss == DAMAGED_DATA)),
                               "%s: of the second one's damage", what);
                        CHECKF(said_for_5s("Can't open file\n/uImage") == (fs == GONE && ss == GONE), "%s: of neither being there", what);
                        /* the logo back on the screen for a start that said something */
                        if (g_ret == 0 && splashes())
                            CHECKF(!strcmp(g_log[g_logn - 1], "logo"), "%s: the screen is left on \"%s\"", what, g_log[g_logn - 1]);
                    }
                    if (t_fails > 20) {
                        show_log();
                        return;
                    }
                }
    printf("exfatboot: %d starts over the markers and the two kernels: %d of /uImage.prev, %d of neither\n", cases, started_prev,
           started_none);
}

/* The count of an update's starts that Linux never saw (bootcount.c), the
 * one sector h2boot writes. The rule, from the design: with one of the
 * update's markers there and nothing sending the start to the previous
 * system (the menu, boot-back, the third start by Linux's own count), a
 * count of 2 or more does send it there; under 2, one is added when it is
 * /uImage that starts. In no other case is anything written. */
static void counting(void)
{
    uint8_t sec[512], mine[512];
    for (int t = 0; t <= 9; t++) {
        bootcount_make(sec, t), count_text(mine, t);
        CHECKF(!memcmp(sec, mine, 512) && bootcount_parse(sec) == t, "bootcount_make(%d) isn't what Linux writes", t);
    }

    /* bootcount.c's two calls by themselves, on the test's own open of the
     * card: what they say when the count isn't one, or the write isn't made */
    struct bootcount bc = {0, 77};
    fresh();
    set_count(4);
    CHECK(bootcount_find(&t_fs, sec, &bc) == 0 && bc.tries == 4 && bc.lba == count_lba());
    bytes_of(COUNT)[100] = 'x';
    bc.tries = 77;
    CHECK(bootcount_find(&t_fs, sec, &bc) < 0 && bc.tries == 77);
    set_count(4);
    CHECK(bootcount_find(&t_fs, sec, &bc) == 0);
    g_plain_writes = 0, g_plain_how = WRITTEN;
    CHECK(bootcount_set(&t_fs, &bc, 5, plain_write, NULL, sec) == 0 && card_count() == 5 && g_plain_writes == 1);
    CHECK(bootcount_set(&t_fs, &bc, 10, plain_write, NULL, sec) < 0 && bootcount_set(&t_fs, &bc, -1, plain_write, NULL, sec) < 0);
    CHECKF(card_count() == 5 && g_plain_writes == 1, "a count that isn't 0 to 9 was written (%d)", card_count());
    g_plain_how = LOST;
    CHECK(bootcount_set(&t_fs, &bc, 6, plain_write, NULL, sec) < 0 && card_count() == 5);
    g_plain_how = TORN;
    CHECK(bootcount_set(&t_fs, &bc, 6, plain_write, NULL, sec) < 0 && card_count() == -1);
    g_plain_how = -1;                       /* (the card refuses) */
    set_count(5);
    CHECK(bootcount_set(&t_fs, &bc, 6, plain_write, NULL, sec) < 0 && card_count() == 5);

    int cases = 0, wrote = 0, sent_back = 0;
    static const int counts[] = {0, 1, 2, 3, 9};
    for (unsigned m = 0; m < 16; m++)
        for (int asked = 0; asked < 2; asked++)
            for (unsigned c = 0; c < 5; c++)
                for (int image = GOOD; image <= DAMAGED_DATA; image += 2)
                    for (int prev = GOOD; prev <= GONE; prev += 3) {
                        char what[160];
                        snprintf(what, sizeof what, "count %d, markers%s%s%s%s%s, /uImage %s, /uImage.prev %s", counts[c],
                                 m & 1 ? " new" : "", m & 2 ? " try1" : "", m & 4 ? " try2" : "", m & 8 ? " back" : "",
                                 asked ? ", asked" : "", STATE[image], STATE[prev]);
                        fresh();
                        take_away(TRIED);
                        for (int i = 0; i < 4; i++)
                            if (!(m & 1u << i))
                                take_away(MARKERS[i]);
                        make(IMAGE, image), make(PREV, prev);
                        set_count(counts[c]);
                        start(asked ? FATHOM_EXFAT_PREV : 0);
                        sound(what);
                        cases++;

                        bool third = (m & 4) && !(m & 3);
                        bool trial = (m & 7) && !(asked || (m & 8) || third);
                        bool stuck = trial && counts[c] >= 2;
                        bool prev_first = asked || (m & 8) || third || stuck;
                        const char *want = NULL;
                        if (asked && prev == GONE)
                            want = NULL;
                        else if (prev_first)
                            want = prev == GOOD ? PREV : image == GOOD ? IMAGE : NULL;
                        else
                            want = image == GOOD ? IMAGE : prev == GOOD ? PREV : NULL;
                        CHECKF(want ? g_ret == 0 && g_b.file && !strcmp(g_b.file, want) : g_ret < 0, "%s: %s, not %s", what,
                               g_ret ? "no start" : g_b.file, want ? want : "none");
                        bool adds = trial && !stuck && want && !strcmp(want, IMAGE);
                        CHECKF(g_writes - g_writes_before == adds && card_count() == counts[c] + adds,
                               "%s: %lu writes, the count says %d", what, g_writes - g_writes_before, card_count());
                        wrote += adds, sent_back += stuck && want && !strcmp(want, PREV);
                        if (t_fails > 20) {
                            show_log();
                            return;
                        }
                    }
    printf("exfatboot: %d starts over the count: one added in %d, the previous system started for it in %d\n", cases, wrote,
           sent_back);

    /* Three starts of an update whose kernel dies before Linux has the card,
     * as they come: /uImage, /uImage, then /uImage.prev with the word that
     * has Linux put it back in place. And nothing of the card but the
     * count's sector is other than it was. */
    fresh();
    take_away(TRIED), take_away(MARKERS[1]), take_away(MARKERS[2]), take_away(MARKERS[3]);
    uint8_t *before = malloc(g_all_sectors * 512);
    memcpy(before, g_img, g_all_sectors * 512);
    uint64_t at = count_lba();
    CHECK(at >= t_heap && at < g_all_sectors);
    for (int n = 1; n <= 4; n++) {
        memset(g_blocks, 0, sizeof g_blocks), g_logn = 0;
        start(0);
        sound("an update that never gets to the card");
        CHECKF(g_ret == 0 && !strcmp(g_b.file, n <= 2 ? IMAGE : PREV), "start %d of it: %s", n, g_ret ? "none" : g_b.file);
        CHECKF(begins(g_b.args, n <= 2 ? RO " " : RO_PREV " "), "start %d: \"%.24s\"", n, g_b.args);
        CHECKF(card_count() == (n < 2 ? n : 2), "after start %d the count says %d", n, card_count());
        CHECKF(!memcmp(before, g_img, at * 512)
               && !memcmp(before + (at + 1) * 512, g_img + (at + 1) * 512, (g_all_sectors - at - 1) * 512),
               "start %d changed the card outside the count's sector", n);
    }
    /* Linux, up at last, puts 0 back: the update's kernel gets its two starts again */
    set_count(0);
    memset(g_blocks, 0, sizeof g_blocks);
    start(0);
    CHECK(g_ret == 0 && !strcmp(g_b.file, IMAGE) && card_count() == 1);
    free(before);

    /* No update on trial: not read, not written, whatever it says */
    for (int t = 0; t <= 9; t += 3) {
        ordinary();
        set_count(t);
        start(0);
        sound("an ordinary start");
        CHECKF(g_ret == 0 && !strcmp(g_b.file, IMAGE) && g_writes == g_writes_before && card_count() == t,
               "an ordinary start with the count at %d", t);
    }

    /* A count that isn't exactly Linux's is no count: the start is as it was
     * before there was one (/uImage, for an update on trial), and nothing is
     * written. `how`: what is wrong with it. */
    #define NO_COUNT(how, damage) do { \
            fresh(); \
            take_away(TRIED), take_away(MARKERS[1]), take_away(MARKERS[2]), take_away(MARKERS[3]); \
            set_count(2); \
            damage; \
            memcpy(before2, g_img, g_all_sectors * 512); \
            start(0); \
            sound(how); \
            CHECKF(g_ret == 0 && !strcmp(g_b.file, IMAGE) && g_writes == g_writes_before, "%s: %s, %lu writes", how, \
                   g_ret ? "no start" : g_b.file, g_writes - g_writes_before); \
            CHECKF(!memcmp(before2, g_img, g_all_sectors * 512), "%s: the card was changed", how); \
        } while (0)
    uint8_t *before2 = malloc(g_all_sectors * 512), *e;
    NO_COUNT("no boot-count on the card", take_away(COUNT));
    NO_COUNT("a boot-count of 511 bytes", (e = set_of(COUNT), put64(e + 32 + 8, 511), put64(e + 32 + 24, 511), fix_set(e)));
    NO_COUNT("a boot-count of 513 bytes", (e = set_of(COUNT), put64(e + 32 + 8, 513), put64(e + 32 + 24, 513), fix_set(e)));
    NO_COUNT("a boot-count of 1024 bytes, 512 written", (e = set_of(COUNT), put64(e + 32 + 24, 1024), fix_set(e)));
    NO_COUNT("a boot-count of 512 bytes, 500 written", (e = set_of(COUNT), put64(e + 32 + 8, 500), fix_set(e)));
    NO_COUNT("a boot-count of 512 bytes, none written", (e = set_of(COUNT), put64(e + 32 + 8, 0), fix_set(e)));
    NO_COUNT("a boot-count that is a folder", (e = set_of(COUNT), e[4] |= 0x10, fix_set(e)));
    /* its entry pointing at another file's bytes: the kernel's first cluster */
    NO_COUNT("a boot-count whose entry points into /uImage",
             (e = set_of(COUNT), memcpy(e + 32 + 20, set_of(IMAGE) + 32 + 20, 4), fix_set(e)));
    NO_COUNT("a boot-count whose first cluster is past the volume", (e = set_of(COUNT), put32(e + 32 + 20, t_fs.clusters + 2), fix_set(e)));
    NO_COUNT("a boot-count with no cluster", (e = set_of(COUNT), put32(e + 32 + 20, 0), fix_set(e)));
    /* any one byte of the 512 other than Linux writes it */
    for (int i = 0; i < 512 && t_fails <= 20; i++) {
        char how[80];
        snprintf(how, sizeof how, "byte %d of boot-count changed", i);
        NO_COUNT(how, bytes_of(COUNT)[i] = (uint8_t)(i == 26 ? ':' : bytes_of(COUNT)[i] ^ 0x01));
    }
    NO_COUNT("a count of '/'", bytes_of(COUNT)[26] = '/');
    NO_COUNT("a boot-count of zeros", memset(bytes_of(COUNT), 0, 512));
    #undef NO_COUNT
    free(before2);

    /* A card that won't take the write, or says it did and didn't, or wrote
     * it wrong, or can't be read after: the start goes on all the same, and
     * the next one finds what the card then holds. */
    static const char *const HOW[] = {"the write fails", "the write is lost", "the write is torn", "the read after it fails"};
    for (int h = 0; h < 4; h++) {
        fresh();
        take_away(TRIED), take_away(MARKERS[1]), take_away(MARKERS[2]), take_away(MARKERS[3]);
        set_count(1);
        if (h == 0)
            g_write_fails_at = 1;
        else if (h == 3)
            g_read_fails_after_write = true;
        else
            g_write_how = h == 1 ? LOST : TORN;
        start(0);
        sound(HOW[h]);
        CHECKF(g_ret == 0 && !strcmp(g_b.file, IMAGE) && g_writes - g_writes_before == 1, "%s: %s, %lu writes", HOW[h],
               g_ret ? "no start" : g_b.file, g_writes - g_writes_before);
        CHECKF(card_count() == (h == 3 ? 2 : h == 2 ? -1 : 1), "%s: the count says %d after", HOW[h], card_count());
        g_write_fails_at = 0, g_write_how = WRITTEN, g_read_fails_after_write = false;
        memset(g_blocks, 0, sizeof g_blocks), g_logn = 0;
        start(0);
        sound(HOW[h]);
        /* (torn: no count any more, so /uImage and no write, until Linux makes the file again) */
        CHECKF(g_ret == 0 && !strcmp(g_b.file, h == 3 ? PREV : IMAGE) && g_writes - g_writes_before == (h < 2), "%s, the start after: %s, %lu writes",
               HOW[h], g_ret ? "no start" : g_b.file, g_writes - g_writes_before);
    }

    /* Each read of such a start failing in its turn: whatever comes of the
     * start, never a write anywhere but the count's sector (sound()) */
    fresh();
    take_away(TRIED), take_away(MARKERS[1]), take_away(MARKERS[2]), take_away(MARKERS[3]);
    start(0);
    unsigned long reads = g_reads - g_reads_before;
    int failed_starts = 0;
    for (unsigned long n = 1; n <= reads; n++) {
        char how[80];
        snprintf(how, sizeof how, "read %lu of %lu fails", n, reads);
        fresh();
        take_away(TRIED), take_away(MARKERS[1]), take_away(MARKERS[2]), take_away(MARKERS[3]);
        g_read_fails_at = (long)n;
        start(0);
        /* (the first read is the one that says whether this is an exFAT card
         * at all: failed, it isn't one, and there is nothing to say) */
        if (n > 1 || g_ret == 0)
            sound(how);
        else
            CHECKF(g_writes == g_writes_before && blocks_used() == 0, "%s: %lu writes", how, g_writes - g_writes_before);
        failed_starts += g_ret < 0;
        CHECKF(card_count() == (int)(g_writes - g_writes_before), "%s: the count says %d after %lu writes", how, card_count(),
               g_writes - g_writes_before);
        if (t_fails > 20)
            return;
    }
    printf("exfatboot: a counted start reads the card %lu times; with each read failing in turn, %d starts didn't happen\n", reads,
           failed_starts);
}

/* The command line, byte for byte */
static void command_line(void)
{
    char want[5000];
    /* an ordinary day: the word, a space, the card's line (its new line a space, as on FAT32) */
    ordinary();
    start(0);
    sound("an ordinary start");
    snprintf(want, sizeof want, RO " %s", CMDLINE);
    if (g_ret == 0)
        CHECK_STR(g_b.args, want);
    CHECKF(g_nand_reads == 1 && g_b.rd_size == 0, "an ordinary start: %lu reads of the flash (the stock kernel's header is one)",
           g_nand_reads);
    CHECKF(g_logn == 2, "an ordinary start: %d things on the screen", g_logn);
    CHECKF((uintptr_t)g_b.image % CACHEALIGN_SIZE != 0, "the kernel's block is on a cache line: no start here tries the bounce buffer");

    /* the previous system, asked for */
    ordinary();
    start(FATHOM_EXFAT_PREV);
    sound("the previous system");
    snprintf(want, sizeof want, RO_PREV_ASKED " %s", CMDLINE);
    if (g_ret == 0)
        CHECK_STR(g_b.args, want);

    /* with an archive: where it is and how long, between the two */
    ordinary();
    take_away(FW[1]);
    start(0);
    sound("a start with an archive");
    CHECKF(g_b.rd_size == 0x3f000, "the firmware's archive is %#x bytes", g_b.rd_size);
    snprintf(want, sizeof want, RO " rd_start=0x81c00000 rd_size=0x3f000 %s", CMDLINE);
    if (g_ret == 0)
        CHECK_STR(g_b.args, want);
    fresh();
    take_away(FW[1]), take_away(TRIED), take_away(MARKERS[0]), take_away(MARKERS[1]);     /* boot-try2 and boot-back left */
    start(0);
    sound("the previous system with an archive");
    snprintf(want, sizeof want, RO_PREV " rd_start=0x81c00000 rd_size=0x3f000 %s", CMDLINE);
    if (g_ret == 0)
        CHECK_STR(g_b.args, want);

    /* tabs, new lines and returns in the card's line: spaces, one for one */
    ordinary();
    uint8_t *text = bytes_of("/linux_cmdline.txt");
    CHECK(text[10] == ' ' && text[19] == ' ');
    text[10] = '\t', text[19] = '\r';
    start(0);
    sound("a line with a tab");
    snprintf(want, sizeof want, RO " %s", CMDLINE);
    if (g_ret == 0)
        CHECK_STR(g_b.args, want);
    /* and a 0 byte in it ends it there, as it does for the kernel */
    ordinary();
    bytes_of("/linux_cmdline.txt")[10] = 0;
    start(0);
    sound("a line with a 0 in it");
    if (g_ret == 0)
        CHECK_STR(g_b.args, RO " loglevel=7");

    /* a line longer than the kernel takes (6600 bytes): h2boot's words first
     * and whole, then as much of the card's as leaves 4095 in all */
    ordinary();
    take_away(FW[0]);
    swap_data("/linux_cmdline.txt", "/cmdline-long.txt");
    start(0);
    sound("a long line");
    if (g_ret == 0) {
        static const char front[] = RO " rd_start=0x81c00000 rd_size=0x3f000 ";
        size_t len = strlen(g_b.args);
        CHECKF(len == sizeof front - 1 + 3935, "a long line: %zu bytes", len);
        CHECK(!strncmp(g_b.args, front, sizeof front - 1));
        bool same = true;                   /* the file's words, each saying where it is: "w0000=0000 w0001=0001 ..." */
        const char *p = g_b.args + sizeof front - 1;
        for (size_t i = 0; i < 3935 && same; i++) {
            char word[12];
            snprintf(word, sizeof word, "w%04u=%04u ", (unsigned)(i / 11), (unsigned)(i / 11));
            same = p[i] == word[i % 11];
        }
        CHECKF(same, "a long line: not the first 3935 bytes of the card's");
    }

    /* the card's line names an initrd of its own: no archive (the kernel adds
     * every rd_start= up), no memory taken for one, the flash not read */
    ordinary();
    for (int i = 0; i < 3; i++)
        take_away(FW[i]);
    take_away(STOCK_NOTE);
    swap_data("/linux_cmdline.txt", "/cmdline-rd.txt");
    start(0);
    sound("a line with rd_start");
    if (g_ret == 0)
        CHECK_STR(g_b.args, RO " loglevel=7 rd_start=0x81000000 rd_size=0x1000 panic=10 ");
    CHECKF(g_b.rd_size == 0 && g_nand_reads == 0 && g_allocs == 0, "a line with rd_start: an archive made, or begun (%lu flash reads)",
           g_nand_reads);
    /* ... and the menu's Copy BT/Wi-Fi firmware with it: said, the start goes on */
    ordinary();
    swap_data("/linux_cmdline.txt", "/cmdline-rd.txt");
    start(FATHOM_EXFAT_FW);
    sound("asked for, a line with rd_start");
    CHECK(g_ret == 0 && g_b.rd_size == 0 &&
          said("splash 500: Couldn't copy the Bluetooth\nand Wi-Fi firmware:\nLinux can't be handed it") &&
          !strcmp(g_log[g_logn - 1], "logo"));
    /* An h2boot loaded over USB says so: the player then offers no bootloader update */
    ordinary();
    swap_data("/linux_cmdline.txt", "/cmdline-rd.txt");
    g_usb = true;
    start(0);
    g_usb = false;
    if (g_ret == 0)
        CHECK_STR(g_b.args, RO " fathom.usb=1 loglevel=7 rd_start=0x81000000 rd_size=0x1000 panic=10 ");

    /* no line on the card: no start, as on FAT32 */
    ordinary();
    take_away("/linux_cmdline.txt");
    start(0);
    sound("no command line");
    CHECK(g_ret < 0 && said("splash 500: Can't open args file\n/linux_cmdline.txt"));
    /* one that can't be read */
    ordinary();
    g_sectors = end_of("/linux_cmdline.txt") - 1;
    CHECK(g_sectors > 1000);
    start(0);
    if (g_ret < 0)                          /* (the kernels may lie before it or after: either way no start) */
        CHECK(said("Can't read args file") || said("Cannot load uImage") || said("Can't open"));
    CHECKF(g_ret < 0 && g_unaligned == 0 && blocks_used() == 0, "a card cut short at its command line: %d", g_ret);
}

/* The archive, entry by entry, for every card: each of the three files there
 * or not, the marker of a failed copy there or not, the stock system's note
 * the same, another, or missing. */
static void archives(void)
{
    int made = 0, none = 0;
    for (unsigned missing = 0; missing < 8; missing++)
        for (int tried = 0; tried < 2; tried++)
            for (int note = 0; note < 3; note++) {
                char what[120];
                snprintf(what, sizeof what, "files missing %u%u%u, %s, the note %s", missing & 1, missing >> 1 & 1, missing >> 2,
                         tried ? "tried before" : "not tried", note == 0 ? "the same" : note == 1 ? "another" : "missing");
                fresh();
                for (int i = 0; i < 4; i++)
                    take_away(MARKERS[i]);
                for (int i = 0; i < 3; i++)
                    if (missing & 1u << i)
                        take_away(FW[i]);
                if (!tried)
                    take_away(TRIED);
                if (note == 1)
                    bytes_of(STOCK_NOTE)[30] ^= 1;      /* (a digit of its time) */
                else if (note == 2)
                    take_away(STOCK_NOTE);
                start(0);
                sound(what);
                bool fw = missing && !tried;
                want_archive(fw, note != 0, false);
                archive_is(what);
                /* the flash is read through only for the firmware; the screen says so, and gets its logo back */
                CHECKF((g_nand_reads > 1) == fw, "%s: %lu reads of the flash", what, g_nand_reads);
                CHECKF(said("Copying the Bluetooth and\nWi-Fi firmware from the\nstock firmware...") == fw, "%s: the screen", what);
                CHECKF(!strcmp(g_log[g_logn - 1], fw ? "logo" : "light 125") && g_logn == (fw ? 4 : 2), "%s: the screen ends on \"%s\"",
                       what, g_log[g_logn - 1]);
                g_wantn ? made++ : none++;
            }
    printf("exfatboot: 48 cards: %d get an archive, %d none\n", made, none);

    /* Asked for (FATHOM_EXFAT_FW): handed over whatever the card has, and the
     * marker of the earlier failure taken away by a line in "remove" */
    fresh();
    start(FATHOM_EXFAT_FW);
    sound("asked for, all there");
    want_archive(1, false, true);
    archive_is("asked for, all there");
    ordinary();
    take_away(STOCK_NOTE);
    start(FATHOM_EXFAT_FW);
    sound("asked for, never tried");
    want_archive(1, true, false);
    archive_is("asked for, never tried");
    CHECK(said("splash 300: Bluetooth and Wi-Fi\nfirmware read: Linux\nputs it on the card") && !said("Couldn't copy"));
    CHECKF(!strcmp(g_log[g_logn - 1], "logo"), "asked for: the screen is left on \"%s\"", g_log[g_logn - 1]);

    /* Not a Fathom card (no /fathom): nothing handed over, the flash not touched */
    fresh();
    take_away("/fathom");
    start(0);
    sound("no /fathom");
    want_archive(0, false, false);
    archive_is("no /fathom");
    CHECKF(g_nand_reads == 0 && g_allocs == 0, "no /fathom: %lu reads of the flash", g_nand_reads);
    CHECKF(!strcmp(g_log[1], "light 58"), "no /fathom: the backlight at \"%s\", not the default", g_log[1]);
}

/* one refusal: the card lacks its firmware and its note (so both are wanted),
 * something is made to go wrong, and the start must be what it would have
 * been, with `fw` and `note` of the archive left (want_archive) and `why` on
 * the screen (NULL: nothing said) */
static void refused(const char *what, int fw, bool note, const char *why, unsigned flags)
{
    start(flags);
    sound(what);
    CHECKF(g_ret == 0 && g_b.file && !strcmp(g_b.file, IMAGE), "%s: the start was stopped, or isn't /uImage's", what);
    want_archive(fw, note, false);
    archive_is(what);
    char line[200];
    snprintf(line, sizeof line, "splash %d: Couldn't copy the Bluetooth\nand Wi-Fi firmware:\n%s", flags ? 500 : 300, why ? why : "");
    CHECKF(said("Couldn't copy") == (why != NULL) && (!why || said(line)), "%s: the screen", what);
    if (why && !said(line))
        show_log();
    if (splashes())
        CHECKF(!strcmp(g_log[g_logn - 1], "logo"), "%s: the screen is left on \"%s\"", what, g_log[g_logn - 1]);
}

static void lacking(void)
{
    ordinary();
    take_away(FW[0]), take_away(FW[2]), take_away(STOCK_NOTE);
}

/* Everything that can go wrong on the way to an archive: the start goes on
 * without it, or with what of it is still right */
static void refusals(void)
{
    /* (as it should be, first: the three files and the note) */
    lacking();
    refused("nothing wrong", 1, true, NULL, 0);

    /* the flash: won't open; holds no stock system; lacks a file; a read
     * fails in the scan, and while a file is read out; a file that isn't
     * what it should be. Each time the marker goes to Linux instead, so
     * that it isn't tried at every start; never part of the files. */
    lacking();
    g_nand_wont_open = true;
    refused("a flash that won't open", 2, false, "Can't open the flash", 0);
    lacking();
    g_flash[0] = 0;
    refused("no stock system in the flash", 2, true, "No stock firmware in the flash", 0);
    lacking();
    make_flash(4000, 250000);
    for (uint32_t i = 0; i + 128 < HELD; i += 8)      /* (the name of the third file, wherever it is) */
        if (!memcmp(g_flash + i + 56, STOCK[2], strlen(STOCK[2])))
            g_flash[i + 56] ^= 1;
    refused("a file that isn't in the stock system", 2, true, "Not in the stock firmware", 0);
    lacking();
    g_nand_fails_at = 2;                    /* (the note's read is the first) */
    refused("the flash's first read fails", 2, true, "No stock firmware in the flash", 0);
    lacking();
    g_nand_fails_at = 1 + 512 + 1 + 30;     /* (the note, the scan's 512 eraseblocks, the first file, some of the second) */
    refused("a read fails in the second file", 2, true, "Read error", 0);
    lacking();
    make_flash(4000, 150000);               /* (too small for the Wi-Fi firmware) */
    refused("a Wi-Fi file that doesn't look right", 2, true, "It doesn't look right", 0);
    lacking();
    make_flash(4000, 250000);
    memset(g_fw[1] + 1000, 'x', 12);        /* (its chip's name gone: the flash made again with that) */
    {
        uint8_t *copy = malloc(g_fw_len[1]);
        memcpy(copy, g_fw[1], g_fw_len[1]);
        memset(g_flash, 0xff, HELD), memcpy(g_flash, "UBI#", 4), g_at = 0x1000;
        flash_file(STOCK[0], 100, g_fw[0], g_fw_len[0]), flash_file(STOCK[1], 101, copy, g_fw_len[1]);
        flash_file(STOCK[2], 102, g_fw[2], g_fw_len[2]);
        free(copy);
    }
    refused("a Wi-Fi file without the chip's name", 2, true, "It doesn't look right", 0);
    lacking();
    make_flash(700000, 1500000);            /* (the first fits, the two together are more than 2 MiB) */
    refused("files too big for the archive", 2, true, "Too big to hand over", 0);
    lacking();
    make_flash(4000, 2200000);
    refused("a file too big by itself", 2, true, "Too big", 0);
    lacking();
    kernel_header(1762858730u);
    g_kernel_hdr[40] ^= 1;                  /* (no stock kernel to name: no note; the firmware as ever) */
    refused("no stock kernel in the flash", 1, false, NULL, 0);

    /* memory: none for the scan (its first block, its fifth); none at
     * 0x81c00000 (no block to be had, one that can't be cut down, a heap
     * that ends below it, something else already there) */
    lacking();
    g_alloc_fails_at = 1;
    refused("no memory for the scan", 2, true, "Out of memory", 0);
    lacking();
    g_alloc_fails_at = 5;
    refused("no memory for a file", 2, true, "Out of memory", 0);
    lacking();
    g_max_fails_at = 1;
    refused("no memory at all for the archive", 0, false, NULL, 0);
    CHECKF(g_nand_reads == 1, "no memory for the archive, and the flash read %lu times", g_nand_reads);
    lacking();
    g_shrink_fails_at = 1;
    refused("the kernel's block can't be cut down", 0, false, NULL, 0);
    CHECKF(g_allocs == 0 && g_b.length == g_said_len, "the kernel's block not cut down: %lu blocks asked for after it", g_allocs);
    lacking();
    g_shrink_fails_at = 2;
    refused("the archive's block can't be cut down", 0, false, NULL, 0);
    CHECK(g_b.length == IMAGE_LEN);
    lacking();
    g_heap_top = 0x1d00000;
    refused("a heap that ends inside the archive's place", 0, false, NULL, 0);
    lacking();
    g_heap_top = 0x1c00000 - 4096;
    refused("a heap that ends below the archive's place", 0, false, NULL, 0);
    /* a heap so full that the kernel itself is held where the archive would
     * go: what is free after it begins above 0x81c00000 */
    lacking();
    int other = new_block(HEAP_START + HDR, 0x1bf0000 - HEAP_START - HDR);
    start(0);
    CHECKF(g_ret == 0 && g_b.rd_size == 0 && blocks_used() == 2 && begins(g_b.args, RO " loglevel=7") &&
           g_b.length >= IMAGE_LEN && !memcmp(g_b.image, g_image_bytes, IMAGE_LEN) && g_unaligned == 0,
           "the kernel held in the archive's place: %d, archive %#x, %d blocks", g_ret, g_b.rd_size, blocks_used());
    CHECK((const uint8_t *)g_b.image + IMAGE_LEN > h2_ram + 0x1c00000);
    core_free(other);

    /* the kernel: one that would run within 4 MiB of the archive gets none,
     * and the flash isn't read for it; one just far enough does */
    for (int near = 0; near < 2; near++) {
        lacking();
        uint8_t *h = bytes_of(IMAGE);
        uint32_t load = 0x81c00000u - (4u << 20) - IMAGE_LEN + (uint32_t)near;
        put_be32(h + 16, load), put_be32(h + 20, load + 0x400);
        memset(h + 4, 0, 4);
        put_be32(h + 4, crc32_of(0, h, 64));
        start(0);
        CHECKF(g_ret == 0 && g_b.load == load && (g_b.rd_size == 0) == near, "a kernel loaded at %#x: archive %#x", load, g_b.rd_size);
        CHECKF(near ? g_nand_reads == 0 && g_allocs == 0 && blocks_used() == 1 : blocks_used() == 2,
               "a kernel loaded at %#x: %lu flash reads, %d blocks", load, g_nand_reads, blocks_used());
        CHECKF(begins(g_b.args, near ? RO " loglevel=7" : RO " rd_start=0x81c00000 rd_size=0x"),
               "a kernel loaded at %#x: \"%.60s\"", load, g_b.args);
    }

    /* asked for from the menu and it can't be done: said for longer, no
     * marker (it was asked for), the note still handed over, the start goes on */
    lacking();
    g_flash[0] = 0;
    refused("asked for, and no stock system", 0, true, "No stock firmware in the flash", FATHOM_EXFAT_FW);
    fresh();                                /* (all on the card, the earlier failure's marker too: nothing to hand over) */
    for (int i = 0; i < 4; i++)
        take_away(MARKERS[i]);
    g_flash[0] = 0;
    refused("asked for, no stock system, nothing else to say", 0, false, "No stock firmware in the flash", FATHOM_EXFAT_FW);

    /* the card: a read that fails while /uImage loads (the third of its
     * reads) is the other kernel started, and the archive as ever; one that
     * fails while the card is asked what firmware it has is a start that
     * hands over what it could still tell was wanted, or nothing */
    lacking();
    start(0);
    unsigned long to_load = g_reads_at_load - g_reads_before, in_all = g_reads - g_reads_before;
    lacking();
    g_read_fails_at = (long)to_load + 3;
    start(0);
    sound("a read that fails in /uImage");
    CHECKF(g_ret == 0 && !strcmp(g_b.file, PREV) && said_for_5s("Cannot load uImage (-7)\n/uImage"), "a read that fails in /uImage: %d", g_ret);
    want_archive(1, true, false);
    archive_is("a read that fails in /uImage");
    int with = 0, without = 0;
    for (unsigned long at = to_load + 1; at <= in_all + 2; at++) {
        char what[80];
        snprintf(what, sizeof what, "the card's read %lu of %lu fails", at, in_all);
        lacking();
        g_read_fails_at = (long)at;
        start(0);
        sound(what);
        g_b.rd_size ? with++ : without++;
        if (t_fails > 20)
            return;
    }
    printf("exfatboot: a failed read at each of %lu places from the kernel's load on: %d starts with an archive, %d without\n",
           in_all + 2 - to_load, with, without);
}

/* The kernel's length. uimage_load() gives a gzip'd kernel the room left in
 * its block instead (see the stand-in), so the glue takes the length from
 * the gzip's own end, and believes it only when the CRC beside it is that of
 * so many bytes in memory. */
static void kernel_lengths(void)
{
    /* a Rockbox that gives the kernel's length: all as ever */
    lacking();
    g_loader_right = true;
    start(0);
    sound("uimage_load gives the kernel's length");
    want_archive(1, true, false);
    archive_is("uimage_load gives the kernel's length");
    CHECK(g_b.length == IMAGE_LEN && g_said_len == IMAGE_LEN);

    /* the kernel that isn't compressed, with an archive */
    lacking();
    start(FATHOM_EXFAT_PREV);
    sound("the previous kernel, not compressed");
    want_archive(1, true, false);
    archive_is("the previous kernel, not compressed");
    CHECK(g_b.file && !strcmp(g_b.file, PREV) && g_b.length == PREV_LEN && g_said_len == PREV_LEN);

    /* a gzip whose last word isn't its content's length (everything else
     * right: uimage_load takes it, Rockbox's inflate doesn't look there):
     * the kernel starts as it would from a FAT32 card, and nothing is built
     * on that length: no archive, no block asked for behind the kernel */
    static const struct { const char *what; uint32_t says; } LIES[] = {
        {"one byte less", IMAGE_LEN - 1}, {"half", IMAGE_LEN / 2}, {"nothing", 0}, {"one byte more", IMAGE_LEN + 1},
        {"a megabyte more", IMAGE_LEN + (1u << 20)}, {"more than its block", 0x01f00000u}, {"all ones", 0xffffffffu},
    };
    for (int right = 0; right < 2; right++)
        for (size_t i = 0; i < sizeof LIES / sizeof LIES[0]; i++) {
            char what[96];
            snprintf(what, sizeof what, "a gzip that says its length is %s%s", LIES[i].what, right ? " (uimage_load right)" : "");
            lacking();
            g_loader_right = right;
            uint8_t *h = bytes_of(IMAGE);
            uint32_t in = be32(h + 12);
            CHECK(get32(h + 64 + in - 4) == IMAGE_LEN);
            put32(h + 64 + in - 4, LIES[i].says);
            put_be32(h + 24, crc32_of(0, h + 64, in));
            memset(h + 4, 0, 4);
            put_be32(h + 4, crc32_of(0, h, 64));
            start(0);
            sound(what);
            CHECKF(g_ret == 0 && g_b.file && !strcmp(g_b.file, IMAGE) && g_b.rd_size == 0 && g_b.length == g_said_len &&
                   g_allocs == 0 && splashes() == 0,
                   "%s: %d, archive %#x, %zu bytes to move, %lu blocks asked for", what, g_ret, g_b.rd_size, g_b.length, g_allocs);
        }
}

/* fwread.c by itself, as fwcopy-h2boot.c uses it for a FAT32 card: begin
 * once the three are found and not before, the files in order with their
 * bytes, end after the third and only then */
static char g_calls[16];
static bool g_sink_bytes;
static int g_sink_fails_at;

static void sink_begin(void *ctx) { strcat((char *)ctx, "b"); }
static void sink_end(void *ctx) { strcat((char *)ctx, "e"); }
static int sink_file(void *ctx, int i, const uint8_t *data, uint32_t len)
{
    char one[2] = {(char)('0' + i), 0};
    strcat((char *)ctx, one);
    g_sink_bytes &= i >= 0 && i < 3 && len == g_fw_len[i] && !memcmp(data, g_fw[i], len);
    return g_sink_fails_at == i ? -1 : 0;
}

static void firmware_reader(void)
{
    static const struct fathom_fw_sink sink = {sink_begin, sink_file, sink_end, "Can't write to the card"};
    const char *why = "";
    fresh();
    g_calls[0] = 0, g_sink_bytes = true, g_sink_fails_at = -1;
    CHECK(fathom_firmware_read(&sink, g_calls, &why) == 0);
    CHECK_STR(g_calls, "b012e");
    CHECK(g_sink_bytes && blocks_used() == 0 && g_nand_locks == 0 && g_nand_opens == 0);
    CHECK(!strcmp(fathom_fw_card_names[0], FW[0]) && !strcmp(fathom_fw_card_names[1], FW[1]) && !strcmp(fathom_fw_card_names[2], FW[2]));

    g_calls[0] = 0, g_sink_fails_at = 1;    /* the card can't take the second */
    CHECK(fathom_firmware_read(&sink, g_calls, &why) < 0);
    CHECK_STR(g_calls, "b01");
    CHECK_STR(why, "Can't write to the card");
    CHECK(blocks_used() == 0 && g_nand_locks == 0 && g_nand_opens == 0);

    g_calls[0] = 0, g_sink_fails_at = -1;   /* no stock system: the card isn't touched */
    g_flash[0] = 0;
    CHECK(fathom_firmware_read(&sink, g_calls, &why) < 0);
    CHECK_STR(g_calls, "");
    CHECK_STR(why, "No stock firmware in the flash");
    CHECK(blocks_used() == 0 && g_nand_locks == 0 && g_nand_opens == 0);

    char note[96];
    fresh();
    CHECK(fathom_stock_note(note, sizeof note) == (int)sizeof NOTE - 1 && !strcmp(note, NOTE));
    g_nand_wont_open = true;
    CHECK(fathom_stock_note(note, sizeof note) < 0 && g_nand_locks == 0);
}

/* ---- /uImage is an h2boot (bootinstall.c) ---- */

/* A system image's name, its header's CRC made right again */
static void name_image(const char *path, const char *name)
{
    uint8_t *h = bytes_of(path);
    memset(h + 32, 0, 32);
    memcpy(h + 32, name, strlen(name));
    memset(h + 4, 0, 4);
    uint32_t c = crc32_of(0, h, 64);
    h[4] = (uint8_t)(c >> 24), h[5] = (uint8_t)(c >> 16), h[6] = (uint8_t)(c >> 8), h[7] = (uint8_t)c;
}

static void ask_for(const char *text)
{
    uint8_t *p = bytes_of(BI_MARKER);
    memset(p, '\n', 96);
    memcpy(p, text, strlen(text));
}

/* the card as the player leaves it: the h2boot as /uImage, the kernel beside it, an update's marker and a count of 0 */
static void staged(const char *id, const char *marker)
{
    char name[40];
    fresh();
    take_away(TRIED), take_away(MARKERS[1]), take_away(MARKERS[2]), take_away(MARKERS[3]);
    snprintf(name, sizeof name, "h2boot %s", id);
    name_image(IMAGE, name);
    if (marker)
        ask_for(marker);
    set_count(0);
}

static void self_install(void)
{
    static const char FOR_ME[] = "id=" ME "\nerosq=89abcdef 112640\n", FOR_OTHER[] = "id=" OTHER "\nerosq=0123abcd 777\n";
    char what[200];

    /* a kernel: nothing of this happens, whatever the marker says */
    ordinary();
    ask_for(FOR_ME);
    start(0);
    sound("a kernel, and a marker left behind");
    CHECK(g_ret == 0 && !strcmp(g_b.file, IMAGE) && g_bi_calls == 0);

    /* this very h2boot, asked for: it installs, with each end there is, and the kernel beside it starts as the previous system */
    for (int r = BI_DONE; r <= BI_BROKEN; r++)
        for (int archive = 0; archive < 2; archive++) {
            staged(ME, FOR_ME);
            if (archive)
                take_away(FW[1]);
            g_bi_result = (enum bi_result)r, g_want_bl = bi_word(g_bi_result);
            start(0);
            snprintf(what, sizeof what, "this h2boot on the card, the install \"%s\"%s", g_want_bl, archive ? ", an archive" : "");
            sound(what);
            CHECKF(g_ret == 0 && !strcmp(g_b.file, PREV) && g_bi_calls == 1, "%s: %s started, %d installs", what, g_ret ? "nothing" : g_b.file,
                   g_bi_calls);
            CHECKF(!strcmp(g_bi_marker.id, ME) && g_bi_marker.crc == 0x89abcdefu && g_bi_marker.size == 112640 && g_bi_file == 8,
                   "%s: the marker it was given", what);
            CHECKF(g_writes == g_writes_before && card_count() == 0, "%s: counted", what);
            CHECKF((g_b.rd_size != 0) == archive, "%s: archive %#x", what, g_b.rd_size);
            /* the logo is what the screen is left on */
            CHECKF(!strcmp(g_log[g_logn - 1], "logo"), "%s: the screen is left on \"%s\"", what, g_log[g_logn - 1]);
        }
    /* ... a trial of it */
    staged(ME, "id=" ME "\nerosq=89abcdef 112640\ndry=1\n");
    g_bi_result = BI_DRY_DIFFERS, g_want_bl = "dry-differs";
    start(0);
    sound("a trial");
    CHECK(g_ret == 0 && g_bi_calls == 1 && g_bi_marker.dry == 1 && !strcmp(g_b.file, PREV));

    /* this h2boot with no marker that says all of it, and another one nothing asks for or that isn't counted:
     * nothing installed, nothing but the kernel beside it started */
    static const struct { const char *id, *marker; int count; const char *why; } STALE[] = {
        {ME, NULL, 0, "this h2boot, a blank marker"},
        {ME, "id=" ME "\n", 0, "this h2boot, half a marker"},
        {OTHER, NULL, 0, "another h2boot, a blank marker"},
        {OTHER, FOR_ME, 0, "another h2boot, the marker for this one"},
        {OTHER, "id=" OTHER "x\nerosq=0123abcd 777\n", 0, "another h2boot, the marker for a third"},
        {OTHER, FOR_OTHER, -1, "another h2boot asked for, the card without a count"},
    };
    for (unsigned i = 0; i < sizeof STALE / sizeof STALE[0]; i++) {
        staged(STALE[i].id, STALE[i].marker);
        if (STALE[i].count < 0)
            take_away(COUNT);
        g_want_bl = "stale";
        start(0);
        sound(STALE[i].why);
        CHECKF(g_ret == 0 && !strcmp(g_b.file, PREV) && g_bi_calls == 0 && g_writes == g_writes_before, "%s: %s started, %d installs",
               STALE[i].why, g_ret ? "nothing" : g_b.file, g_bi_calls);
    }
    /* ... the marker for another, on this h2boot's own image: asked, and the install says it isn't for it */
    staged(ME, FOR_OTHER);
    g_bi_result = BI_NOT_ME, g_want_bl = "not-me";
    start(0);
    sound("this h2boot, the marker for another");
    CHECK(g_ret == 0 && !strcmp(g_b.file, PREV) && g_bi_calls == 1);
    /* ... and without an update's marker on the card: not a trial, so not started */
    staged(OTHER, FOR_OTHER);
    take_away(MARKERS[0]);
    g_want_bl = "stale";
    start(0);
    sound("another h2boot asked for, no update on trial");
    CHECK(g_ret == 0 && !strcmp(g_b.file, PREV) && g_bi_calls == 0);

    /* never the h2boot when there is no kernel beside it, or one that won't load: back to the menu */
    for (int prev = DAMAGED_HEADER; prev <= GONE; prev++)
        for (int mine = 0; mine < 2; mine++) {
            staged(mine ? ME : OTHER, mine ? FOR_ME : NULL);
            make(PREV, prev);
            start(0);
            snprintf(what, sizeof what, "%s h2boot, /uImage.prev %s", mine ? "this" : "a stale", STATE[prev]);
            sound(what);
            CHECKF(g_ret < 0, "%s: %s started", what, g_b.file ? g_b.file : "?");
            CHECKF(g_bi_calls == mine, "%s: %d installs", what, g_bi_calls);
        }

    /* another h2boot, asked for: started as it is, twice, each start counted; then the kernel */
    staged(OTHER, FOR_OTHER);
    take_away(FW[1]);                           /* (a card that would get an archive) */
    for (int n = 1; n <= 4; n++) {
        g_logn = 0;
        memset(g_blocks, 0, sizeof g_blocks);
        g_nand_reads = 0;
        start(0);
        snprintf(what, sizeof what, "start %d of another h2boot", n);
        sound(what);
        CHECKF(g_ret == 0 && !strcmp(g_b.file, n <= 2 ? IMAGE : PREV) && g_bi_calls == 0, "%s: %s", what, g_ret ? "none" : g_b.file);
        CHECKF(card_count() == (n < 2 ? n : 2), "%s: the count says %d", what, card_count());
        if (n <= 2) {
            /* nothing handed over to it, the flash not read for it: it does its own reading */
            CHECKF(g_b.rd_size == 0 && g_nand_reads == 0 && blocks_used() == 1, "%s: archive %#x, %lu flash reads", what, g_b.rd_size,
                   g_nand_reads);
            CHECKF(g_b.load == LOAD && g_b.entry == IMAGE_EP, "%s: to %#x, entered at %#x", what, g_b.load, g_b.entry);
        } else
            CHECKF(g_b.rd_size != 0, "%s: the kernel got no archive", what);
    }
    /* ... the previous system asked for at the menu: the kernel, not the h2boot (which that start doesn't count) */
    staged(OTHER, FOR_OTHER);
    g_want_bl = "stale";
    start(FATHOM_EXFAT_PREV);
    sound("another h2boot, the previous system asked for");
    CHECK(g_ret == 0 && !strcmp(g_b.file, PREV) && card_count() == 0);
    staged(ME, FOR_ME);
    g_want_bl = "done";
    start(FATHOM_EXFAT_PREV);
    sound("this h2boot, the previous system asked for");
    CHECK(g_ret == 0 && !strcmp(g_b.file, PREV) && g_bi_calls == 1);
    printf("exfatboot: an h2boot as /uImage: installs itself, starts another on trial, and never without a kernel beside it\n");
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/data/exfat-boot";
    if (load_image_file(dir, "h2-card")) {
        printf("FAIL: can't read %s/h2-card.img.gz (run from the top of the source)\n", dir);
        return 1;
    }
    if (posix_memalign((void **)&h2_ram, 4096, RAM_SIZE))
        return 1;
    memset(h2_ram, 0, RAM_SIZE);
    g_flash = malloc(HELD);
    g_image_bytes = expected(IMAGE, IMAGE_LEN), g_prev_bytes = expected(PREV, PREV_LEN);
    if (!h2_ram || !g_flash)
        return 1;

    not_for_fat32();
    exfat_source();
    card_reads();
    which_kernel();
    counting();
    self_install();
    command_line();
    archives();
    refusals();
    kernel_lengths();
    firmware_reader();
    printf("exfatboot: the most sectors in one read of the card: %d; %lu reads in all, %lu writes\n", g_read_max, g_reads, g_writes);
    return t_result();
}
