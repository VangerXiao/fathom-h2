/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A newer h2boot installing itself from the card: the part of it that needs
 * no hardware (bootloader/fathom/bootinstall.c), which is all of what decides
 * whether the flash is written and with what. The flash here is an array, and
 * every read and write of it can be made to fail, to lie, or to go half way.
 *
 * What only an H2 can say isn't here: that an h2boot loaded to memory by
 * another comes up, and that the flash's driver writes what it is given.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bootloader/fathom/bootinstall.h"
#include "test_util.h"

/* ---- zlib's CRC-32, by table: not bootinstall.c's own loop ---- */
static uint32_t crc_table[256];
static uint32_t crc_of(const uint8_t *p, size_t n)
{
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
            crc_table[i] = c;
        }
    uint32_t c = 0xffffffffu;
    while (n--)
        c = crc_table[(c ^ *p++) & 0xff] ^ c >> 8;
    return ~c;
}

/* ---- a tar, as tools make bootloader.erosq ---- */
#define TAR_MAX (300 * 1024)
static uint8_t g_tar[TAR_MAX];
static size_t g_tar_len;

static void tar_begin(void) { g_tar_len = 0, memset(g_tar, 0, sizeof g_tar); }

static uint8_t *tar_add(const char *name, const uint8_t *data, uint32_t size, char type)
{
    uint8_t *h = g_tar + g_tar_len;
    memset(h, 0, 512);
    snprintf((char *)h, 100, "%s", name);
    snprintf((char *)h + 100, 8, "%07o", 0644);
    snprintf((char *)h + 108, 8, "%07o", 0);
    snprintf((char *)h + 116, 8, "%07o", 0);
    snprintf((char *)h + 124, 12, "%011o", (unsigned)size);
    snprintf((char *)h + 136, 12, "%011o", 0);
    h[156] = (uint8_t)type;
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++)
        sum += h[i];
    snprintf((char *)h + 148, 8, "%06o", sum);
    h[155] = ' ';
    if (data)
        memcpy(h + 512, data, size);
    g_tar_len += 512 + (size + 511u) / 512 * 512;
    return h;
}

static void tar_end(void) { g_tar_len += 1024; }

static void fix_sum(uint8_t *h)
{
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++)
        sum += h[i];
    snprintf((char *)h + 148, 8, "%06o", sum);
    h[155] = ' ';
}

/* ---- the flash: one block of 128 KB at 0, as the H2's first is, and a second after it ---- */
#define BLOCK (128u * 1024)
#define FLASH (2 * BLOCK)
static uint8_t g_flash[FLASH], g_before[FLASH];
static int g_reads, g_writes, g_said;
static int g_read_fails_at;             /* the nth read from now fails */
static int g_read_differs_at;           /* the nth read from now gives one bit wrong */
static int g_write_how[8];              /* for the 1st, 2nd... write from now */
static int g_order_wrong;
enum { WR_OK, WR_FAILS_NOTHING, WR_FAILS_HALF, WR_LIES_NOTHING, WR_LIES_HALF, WR_LIES_BIT, WR_FAILS_BUT_WRITES, WR_ERASED };

static int fl_read(void *ctx, uint32_t off, uint32_t len, void *buf)
{
    (void)ctx;
    g_reads++;
    if (off % BLOCK || len % BLOCK || off + len > FLASH || !len)
        return g_order_wrong++, -1;
    if (g_read_fails_at && !--g_read_fails_at)
        return -1;
    memcpy(buf, g_flash + off, len);
    if (g_read_differs_at && !--g_read_differs_at)
        ((uint8_t *)buf)[len / 3] ^= 0x04;
    return 0;
}

static int fl_write(void *ctx, uint32_t off, uint32_t len, const void *buf)
{
    (void)ctx;
    int how = g_writes < 8 ? g_write_how[g_writes] : WR_OK;
    g_writes++;
    if (!g_said)
        g_order_wrong++;                /* (a write nobody was told of) */
    if (off % BLOCK || len % BLOCK || off + len > FLASH || !len)
        return g_order_wrong++, -1;
    switch (how) {
    case WR_OK:
        memcpy(g_flash + off, buf, len);
        return 0;
    case WR_FAILS_NOTHING:
        return -1;
    case WR_FAILS_HALF:                  /* erased, and the first half programmed */
        memset(g_flash + off, 0xff, len);
        memcpy(g_flash + off, buf, len / 2);
        return -1;
    case WR_LIES_NOTHING:
        return 0;
    case WR_LIES_HALF:
        memset(g_flash + off, 0xff, len);
        memcpy(g_flash + off, buf, len / 2);
        return 0;
    case WR_LIES_BIT:
        memcpy(g_flash + off, buf, len);
        g_flash[off + len - 7] ^= 0x80;
        return 0;
    case WR_FAILS_BUT_WRITES:
        memcpy(g_flash + off, buf, len);
        return -1;
    case WR_ERASED:
        memset(g_flash + off, 0xff, len);
        return -1;
    }
    return -1;
}

static void fl_writing(void *ctx)
{
    (void)ctx;
    if (g_writes)
        g_order_wrong++;
    g_said++;
}

static const struct bi_flash FL = {fl_read, fl_write, fl_writing, NULL};

/* The H2's parts: the SPL at 0 (12 KB of room), the packed bootloader at
 * 0x6800 (102 KB), which ends where the first block does */
static const struct bi_part PARTS[] = {
    {"spl.erosq", 0, 12 * 1024},
    {"bootloader.ucl", 0x6800, 102 * 1024},
};
#define SPL_LEN 10572u
#define UCL_LEN 93033u

static uint8_t g_spl[12 * 1024 + 1], g_ucl[102 * 1024 + 1];       /* (a byte more than their rooms: the too-long cases) */
static uint8_t g_img[BLOCK], g_old[BLOCK], g_check[BLOCK], g_want[BLOCK];
static struct bi_marker g_m;

static void fill(uint8_t *p, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        p[i] = (uint8_t)(seed >> 24);
    }
}

/* A player with an older h2boot in its flash, and the new one's file */
static void fresh(void)
{
    fill(g_flash, FLASH, 7);            /* (an older SPL and bootloader, and what lies between and after) */
    memcpy(g_before, g_flash, FLASH);
    fill(g_spl, sizeof g_spl, 11), fill(g_ucl, sizeof g_ucl, 13);
    tar_begin();
    tar_add("spl.erosq", g_spl, SPL_LEN, '0');
    tar_add("bootloader.ucl", g_ucl, UCL_LEN, '0');
    tar_add("bootloader-info.txt", (const uint8_t *)"fathom-v0.29.0-rb0123456789ab\n", 30, '0');
    tar_end();
    memset(&g_m, 0, sizeof g_m);
    snprintf(g_m.id, sizeof g_m.id, "bnew");
    g_m.size = (uint32_t)g_tar_len, g_m.crc = crc_of(g_tar, g_tar_len);
    g_reads = g_writes = g_said = g_order_wrong = 0;
    g_read_fails_at = g_read_differs_at = 0;
    memset(g_write_how, 0, sizeof g_write_how);
    /* what the first block should hold after it */
    memcpy(g_want, g_before, BLOCK);
    memset(g_want, 0xff, 12 * 1024), memcpy(g_want, g_spl, SPL_LEN);
    memset(g_want + 0x6800, 0xff, 102 * 1024), memcpy(g_want + 0x6800, g_ucl, UCL_LEN);
}

static enum bi_result go(void)
{
    memset(g_img, 0x11, BLOCK), memset(g_old, 0x22, BLOCK), memset(g_check, 0x33, BLOCK);
    return bi_install(&g_m, "bnew", g_tar, g_tar_len, PARTS, 2, BLOCK, &FL, g_img, g_old, g_check, BLOCK);
}

static bool untouched(void) { return !memcmp(g_flash, g_before, FLASH) && g_writes == 0 && g_said == 0; }
static bool second_block_kept(void) { return !memcmp(g_flash + BLOCK, g_before + BLOCK, BLOCK); }

/* ---- what the card says ---- */

static void header(uint8_t h[64], const char *name)
{
    memset(h, 0, 64);
    h[0] = 0x27, h[1] = 0x05, h[2] = 0x19, h[3] = 0x56;
    size_t n = strlen(name);
    memcpy(h + 32, name, n > 32 ? 32 : n);
}

static void names(void)
{
    uint8_t h[64];
    char id[BI_ID_MAX + 1];
    header(h, "h2boot b0123456789a");
    CHECK(bi_chain_id(h, id) == 1 && !strcmp(id, "b0123456789a"));
    header(h, "h2boot x");
    CHECK(bi_chain_id(h, id) == 1 && !strcmp(id, "x"));
    /* the longest: 24, which with "h2boot " is 31 of the name's 32 bytes */
    header(h, "h2boot 123456789012345678901234");
    CHECK(bi_chain_id(h, id) == 1 && strlen(id) == 24);
    header(h, "h2boot 1234567890123456789012345");          /* (25: fills the name, no end to it) */
    CHECK(bi_chain_id(h, id) == 0);
    static const char *const no[] = {
        "Linux-6.18.63", "", "h2boot", "h2boot ", "h2boot  b1", "H2boot b1", "h2boot b1 ", "h2boot b1/x", "h2boot b_1", "xh2boot b1",
        "h2boot b1\n",
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        header(h, no[i]);
        CHECKF(bi_chain_id(h, id) == 0, "\"%s\" is taken for an h2boot", no[i]);
    }
    /* something after the name's end */
    header(h, "h2boot b1");
    h[32 + 12] = 'x';
    CHECK(bi_chain_id(h, id) == 1);     /* (after the NUL: not part of the name) */
    /* not a uImage */
    header(h, "h2boot b1");
    for (int i = 0; i < 4; i++) {
        h[i] ^= 1;
        CHECKF(bi_chain_id(h, id) == 0, "magic byte %d isn't looked at", i);
        h[i] ^= 1;
    }
}

static int parse(const char *t, struct bi_marker *m) { return bi_marker_parse(t, strlen(t), m); }

static void markers(void)
{
    struct bi_marker m;
    CHECK(parse("id=b0123456789a\nerosq=89abcdef 112640\n", &m) == 0 && !strcmp(m.id, "b0123456789a") && m.crc == 0x89abcdefu &&
          m.size == 112640 && !m.dry);
    CHECK(parse("erosq=00000001 7\nid=x", &m) == 0 && !strcmp(m.id, "x") && m.crc == 1 && m.size == 7);       /* (any order, no last new line) */
    CHECK(parse("id=b1\r\nerosq=0000000a 999999999\r\ndry=1\r\n", &m) == 0 && m.dry == 1 && m.size == 999999999);
    CHECK(parse("id=b1\nlater=something new\n\nerosq=ffffffff 1\n", &m) == 0 && m.crc == 0xffffffffu);        /* (a line it doesn't know) */
    CHECK(parse("id=b1\nerosq=00000000 1\ndry=0\n", &m) == 0 && !m.dry);
    CHECK(parse("id=b1\nerosq=00000000 1\ndry=1 \n", &m) == 0 && !m.dry);
    static const char *const no[] = {
        "", "\n", "id=b1\n", "erosq=89abcdef 112640\n", "id=\nerosq=89abcdef 112640\n", "id=b 1\nerosq=89abcdef 112640\n",
        "id=b1\nerosq=89abcdef 0\n",                        /* nothing to write */
        "id=b1\nerosq=89abcde 112640\n",                    /* 7 digits */
        "id=b1\nerosq=89ABCDEF 112640\n",                   /* (as the player writes it: small letters) */
        "id=b1\nerosq=89abcdeg 112640\n", "id=b1\nerosq=89abcdef112640\n", "id=b1\nerosq=89abcdef  112640\n",
        "id=b1\nerosq=89abcdef 1126x0\n", "id=b1\nerosq=89abcdef 1234567890\n", "id=b1\nerosq=89abcdef \n",
        "id=b1\nerosq=89abcdef 112640 \n", "id=b1\nid=b2\nerosq=89abcdef 112640\n",
        "id=b1\nerosq=89abcdef 112640\nerosq=89abcdef 112640\n", "id=1234567890123456789012345\nerosq=89abcdef 112640\n",
        " id=b1\nerosq=89abcdef 112640\n", "id=b1 erosq=89abcdef 112640\n",
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++)
        CHECKF(parse(no[i], &m) < 0, "the marker \"%s\" is taken", no[i]);
    /* a NUL in it, and the length given honoured */
    CHECK(bi_marker_parse("id=b1\nerosq=89abcdef 112640\n", 6, &m) < 0);
    CHECK(bi_marker_parse("id=b1\0\nerosq=89abcdef 112640\n", 28, &m) < 0);
}

/* bi_look()'s card */
static uint8_t g_c_image[64];
static const char *g_c_marker;
static int g_c_image_len, g_c_looked_marker;

static int32_t card_read(const char *path, void *buf, uint32_t max)
{
    if (!strcmp(path, "/uImage")) {
        if (g_c_image_len < 0)
            return -1;
        uint32_t n = (uint32_t)g_c_image_len < max ? (uint32_t)g_c_image_len : max;
        memcpy(buf, g_c_image, n);
        return (int32_t)n;
    }
    if (!strcmp(path, BI_MARKER)) {
        g_c_looked_marker++;
        if (!g_c_marker)
            return -1;
        uint32_t n = (uint32_t)strlen(g_c_marker);
        if (n > max)
            n = max;
        memcpy(buf, g_c_marker, n);
        return (int32_t)n;
    }
    return -1;
}

static enum bi_chain look(const char *image_name, const char *marker, int *asked, struct bi_marker *m)
{
    if (image_name)
        header(g_c_image, image_name), g_c_image_len = 64;
    else
        g_c_image_len = -1;
    g_c_marker = marker;
    g_c_looked_marker = 0;
    return bi_look(card_read, "bme", asked, m);
}

static void looks(void)
{
    struct bi_marker m;
    int asked = 7;
    /* a kernel, or none: nothing more is read */
    CHECK(look("Linux-6.18.63", "id=bme\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_NONE && !asked && !g_c_looked_marker);
    CHECK(look(NULL, "id=bme\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_NONE && !asked);
    header(g_c_image, "h2boot bme"), g_c_image_len = 63, g_c_marker = NULL;                    /* (a file shorter than a header) */
    CHECK(bi_look(card_read, "bme", &asked, &m) == BI_CHAIN_NONE);
    /* this very one */
    CHECK(look("h2boot bme", "id=bme\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_MINE && asked && m.size == 5);
    CHECK(look("h2boot bme", NULL, &asked, &m) == BI_CHAIN_MINE && !asked);
    CHECK(look("h2boot bme", "", &asked, &m) == BI_CHAIN_MINE && !asked);
    CHECK(look("h2boot bme", "junk\n", &asked, &m) == BI_CHAIN_MINE && !asked);
    CHECK(look("h2boot bme", "id=bother\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_MINE && asked && !strcmp(m.id, "bother"));
    /* another one: started only when the marker asks for that very one */
    CHECK(look("h2boot bnew", "id=bnew\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_START && asked);
    CHECK(look("h2boot bnew", "id=bnew\nerosq=00000001 5\ndry=1\n", &asked, &m) == BI_CHAIN_START && m.dry);
    CHECK(look("h2boot bnew", "id=bme\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_STALE);
    CHECK(look("h2boot bnew", "id=bne\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_STALE);
    CHECK(look("h2boot bnew", "id=bnew2\nerosq=00000001 5\n", &asked, &m) == BI_CHAIN_STALE);
    CHECK(look("h2boot bnew", NULL, &asked, &m) == BI_CHAIN_STALE && !asked);
    CHECK(look("h2boot bnew", "id=bnew\n", &asked, &m) == BI_CHAIN_STALE && !asked);
    /* a marker too long to be one (255 bytes at most): none */
    char big[400];
    int at = snprintf(big, sizeof big, "id=bnew\nerosq=00000001 5\n");
    memset(big + at, '\n', 255 - at), big[255] = '\0';
    CHECK(look("h2boot bnew", big, &asked, &m) == BI_CHAIN_START);
    big[255] = '\n', big[256] = '\0';
    CHECK(look("h2boot bnew", big, &asked, &m) == BI_CHAIN_STALE && !asked);
}

/* ---- the tar ---- */

static void tars(void)
{
    const uint8_t *d;
    uint32_t sz;
    fresh();
    CHECK(bi_tar_find(g_tar, g_tar_len, "spl.erosq", &d, &sz) == 0 && sz == SPL_LEN && d == g_tar + 512);
    CHECK(bi_tar_find(g_tar, g_tar_len, "bootloader.ucl", &d, &sz) == 0 && sz == UCL_LEN && !memcmp(d, g_ucl, UCL_LEN));
    CHECK(bi_tar_find(g_tar, g_tar_len, "bootloader-info.txt", &d, &sz) == 0 && sz == 30);
    CHECK(bi_tar_find(g_tar, g_tar_len, "spl.erosq2", &d, &sz) < 0 && bi_tar_find(g_tar, g_tar_len, "spl", &d, &sz) < 0);
    CHECK(bi_tar_find(g_tar, g_tar_len, "", &d, &sz) < 0);
    /* cut short: anywhere in a member's bytes or header, none of what is at or after the cut */
    size_t ucl_at = 512 + (SPL_LEN + 511) / 512 * 512;
    CHECK(bi_tar_find(g_tar, ucl_at + 512 + UCL_LEN - 1, "bootloader.ucl", &d, &sz) < 0);
    CHECK(bi_tar_find(g_tar, ucl_at + 512 + UCL_LEN, "bootloader.ucl", &d, &sz) == 0);
    CHECK(bi_tar_find(g_tar, ucl_at + 511, "bootloader.ucl", &d, &sz) < 0);
    CHECK(bi_tar_find(g_tar, 511, "spl.erosq", &d, &sz) < 0 && bi_tar_find(g_tar, 0, "spl.erosq", &d, &sz) < 0);
    /* a header that doesn't add up stops the search, for members after it too */
    g_tar[5] ^= 1;
    CHECK(bi_tar_find(g_tar, g_tar_len, "bootloader.ucl", &d, &sz) < 0);
    g_tar[5] ^= 1;
    /* a length that isn't octal, or runs past the end */
    fresh();
    memcpy(g_tar + ucl_at + 124, "0000000008 ", 12), fix_sum(g_tar + ucl_at);
    CHECK(bi_tar_find(g_tar, g_tar_len, "bootloader.ucl", &d, &sz) < 0);
    fresh();
    memcpy(g_tar + ucl_at + 124, "77777777777", 12), fix_sum(g_tar + ucl_at);
    CHECK(bi_tar_find(g_tar, g_tar_len, "bootloader.ucl", &d, &sz) < 0);
    memcpy(g_tar + ucl_at + 124, "777777777777", 12), fix_sum(g_tar + ucl_at);     /* (more than 32 bits) */
    CHECK(bi_tar_find(g_tar, g_tar_len, "bootloader.ucl", &d, &sz) < 0);
    /* a folder or a link of that name is no file */
    static const char types[] = {'1', '2', '5', 'L', 'x'};
    for (unsigned i = 0; i < sizeof types; i++) {
        tar_begin();
        tar_add("spl.erosq", g_spl, 100, types[i]);
        tar_end();
        CHECKF(bi_tar_find(g_tar, g_tar_len, "spl.erosq", &d, &sz) < 0, "a member of type '%c' is taken", types[i]);
    }
    tar_begin();
    tar_add("spl.erosq", g_spl, 100, '\0');       /* (an old tar's plain file) */
    tar_end();
    CHECK(bi_tar_find(g_tar, g_tar_len, "spl.erosq", &d, &sz) == 0 && sz == 100);
    /* the real thing, when a bootloader has been built here */
    FILE *f = fopen("build/bootloader/bootloader.erosq", "rb");
    if (f) {
        size_t n = fread(g_tar, 1, sizeof g_tar, f);
        fclose(f);
        uint32_t a = 0, b = 0;
        CHECKF(bi_tar_find(g_tar, n, "spl.erosq", &d, &a) == 0 && a > 0 && a <= 12 * 1024 &&
               bi_tar_find(g_tar, n, "bootloader.ucl", &d, &b) == 0 && b > 0 && b <= 102 * 1024,
               "build/bootloader/bootloader.erosq: its parts aren't found or don't fit (%u, %u)", a, b);
        printf("bootinstall: build/bootloader/bootloader.erosq read: spl %u bytes, bootloader %u\n", a, b);
    }
}

static void regions(void)
{
    uint32_t off = 9, len = 9;
    bi_region(PARTS, 2, BLOCK, &off, &len);
    CHECK(off == 0 && len == BLOCK);
    bi_region(PARTS, 2, 2048, &off, &len);
    CHECK(off == 0 && len == BLOCK);
    bi_region(PARTS + 1, 1, 4096, &off, &len);
    CHECK(off == 0x6000 && len == 0x20000 - 0x6000);
    static const struct bi_part far[] = {{"a", BLOCK + 5, 10}, {"b", 3 * BLOCK - 1, 2}};
    bi_region(far, 2, BLOCK, &off, &len);
    CHECK(off == BLOCK && len == 3 * BLOCK);
    bi_region(PARTS, 0, BLOCK, &off, &len);
    CHECK(len == 0);
    bi_region(PARTS, 2, 0, &off, &len);
    CHECK(len == 0);

    /* A part that isn't inside the image it is to go into (bi_install always gives the parts' own region; this
     * is for a caller that doesn't): refused before anything is put in, a byte either side untouched */
    static uint8_t space[3 * 4096];
    static const struct { uint32_t img_off, img_len; int ok; } in[] = {
        {0, BLOCK, 1},
        {0x6800, 102 * 1024, -1},       /* the SPL lies before it */
        {0, 0x6800 + 102 * 1024 - 1, -1},      /* the bootloader's room ends a byte after it */
        {0, 12 * 1024, -1},             /* the bootloader begins after it */
        {4096, BLOCK, -1},
    };
    fresh();
    for (unsigned i = 0; i < sizeof in / sizeof in[0]; i++) {
        uint8_t *img = in[i].ok > 0 ? g_img : space + 4096;
        memset(space, 0x5a, sizeof space);
        int r = bi_patch(img, in[i].img_off, in[i].img_len, PARTS, 2, g_tar, g_tar_len);
        int clean = 1;
        for (size_t k = 0; k < sizeof space; k++)
            clean &= space[k] == 0x5a;
        CHECKF((r == 0) == (in[i].ok > 0) && clean, "a part outside the image (%u): %d, the room around it %s", i, r,
               clean ? "kept" : "written");
    }
}

/* ---- the whole of it ---- */

static void installs(void)
{
    /* the ordinary one: read twice, said, written once, read back */
    fresh();
    CHECK(go() == BI_DONE);
    CHECK(!memcmp(g_flash, g_want, BLOCK) && second_block_kept());
    CHECKF(g_reads == 3 && g_writes == 1 && g_said == 1 && !g_order_wrong, "%d reads, %d writes, said %d times, %d out of order",
           g_reads, g_writes, g_said, g_order_wrong);
    /* what lies between the SPL's room and the bootloader is as it was, and the rest of each part is 0xff */
    CHECK(!memcmp(g_flash + 12 * 1024, g_before + 12 * 1024, 0x6800 - 12 * 1024));
    CHECK(g_flash[SPL_LEN] == 0xff && g_flash[12 * 1024 - 1] == 0xff && g_flash[0x6800 + UCL_LEN] == 0xff && g_flash[BLOCK - 1] == 0xff);

    /* again, with it in the flash: nothing written */
    memcpy(g_before, g_flash, FLASH);
    g_reads = g_writes = g_said = 0;
    CHECK(go() == BI_SAME && untouched() && g_reads == 2);

    /* a trial writes nothing, and says which it would have been */
    fresh();
    g_m.dry = 1;
    CHECK(go() == BI_DRY_DIFFERS && untouched());
    memcpy(g_flash, g_want, BLOCK), memcpy(g_before, g_flash, FLASH);
    CHECK(go() == BI_DRY_SAME && untouched());

    /* another h2boot's marker: not even read */
    fresh();
    snprintf(g_m.id, sizeof g_m.id, "bnew2");
    CHECK(go() == BI_NOT_ME && untouched() && g_reads == 0);
    fresh();
    snprintf(g_m.id, sizeof g_m.id, "bne");
    CHECK(go() == BI_NOT_ME && untouched() && g_reads == 0);

    /* the file isn't the marker's: by its length, by one bit anywhere */
    fresh();
    g_m.size++;
    CHECK(go() == BI_BAD_FILE && untouched() && g_reads == 0);
    fresh();
    g_m.crc ^= 1;
    CHECK(go() == BI_BAD_FILE && untouched() && g_reads == 0);
    int bad = 0;
    for (size_t at = 0; at < g_tar_len; at += 997) {
        fresh();
        g_tar[at] ^= 0x20;
        bad += go() == BI_BAD_FILE && untouched();
        g_tar[at] ^= 0x20;
    }
    CHECKF(bad == (int)((g_tar_len + 996) / 997), "a bit wrong in the file: caught %d times", bad);

    /* the marker's file to the byte, but not the tar it should be (so: a release put together wrong) */
    fresh();
    tar_begin();
    tar_add("spl.erosq", g_spl, SPL_LEN, '0');
    tar_end();                                      /* no bootloader in it */
    g_m.size = (uint32_t)g_tar_len, g_m.crc = crc_of(g_tar, g_tar_len);
    CHECK(go() == BI_BAD_FILE && untouched());
    fresh();
    tar_begin();
    tar_add("spl.erosq", g_spl, 12 * 1024 + 1, '0');        /* an SPL a byte too long for its room */
    tar_add("bootloader.ucl", g_ucl, UCL_LEN, '0');
    tar_end();
    g_m.size = (uint32_t)g_tar_len, g_m.crc = crc_of(g_tar, g_tar_len);
    CHECK(go() == BI_BAD_FILE && untouched());
    fresh();
    tar_begin();
    tar_add("spl.erosq", g_spl, 12 * 1024, '0');            /* (each filling its room: fine) */
    tar_add("bootloader.ucl", g_ucl, 102 * 1024, '0');
    tar_end();
    g_m.size = (uint32_t)g_tar_len, g_m.crc = crc_of(g_tar, g_tar_len);
    CHECK(go() == BI_DONE && !memcmp(g_flash, g_spl, 12 * 1024) && !memcmp(g_flash + 0x6800, g_ucl, 102 * 1024));
    fresh();
    tar_begin();
    tar_add("spl.erosq", g_spl, SPL_LEN, '0');
    tar_add("bootloader.ucl", g_ucl, 0, '0');               /* an empty bootloader */
    tar_end();
    g_m.size = (uint32_t)g_tar_len, g_m.crc = crc_of(g_tar, g_tar_len);
    CHECK(go() == BI_BAD_FILE && untouched());

    /* no room for the region */
    fresh();
    memset(g_img, 0, BLOCK);
    CHECK(bi_install(&g_m, "bnew", g_tar, g_tar_len, PARTS, 2, BLOCK, &FL, g_img, g_old, g_check, BLOCK - 1) == BI_NO_MEMORY && untouched());

    /* the flash can't be read, or reads differently twice: nothing written */
    for (int n = 1; n <= 2; n++) {
        fresh();
        g_read_fails_at = n;
        CHECKF(go() == BI_FLASH_READ && untouched(), "read %d failing", n);
        fresh();
        g_read_differs_at = n;
        CHECKF(go() == BI_FLASH_READ && untouched(), "read %d a bit off", n);
    }
}

/* Every way a write can go, for each of the writes there can be: the flash
 * ends as it should be, or as it was, and the word says which; never a word
 * that says more than was read back. */
static void failures(void)
{
    static const char *const HOW[] = {"ok", "fails, nothing written", "fails half way", "says ok, nothing written", "says ok, half written",
                                      "says ok, a bit wrong", "fails, but wrote it all", "fails, leaving it erased"};
    int cases = 0, done = 0, restored = 0, broken = 0;
    int how[6];
    for (how[0] = 0; how[0] < 8; how[0]++)
        for (how[1] = 0; how[1] < 8; how[1]++)
            for (how[2] = 0; how[2] < 8; how[2]++)
                for (int tail = 0; tail < 9; tail++) {
                    /* the three writes back of what was there: all one way, or all failing but the last */
                    fresh();
                    for (int i = 0; i < 3; i++)
                        g_write_how[i] = how[i];
                    for (int i = 3; i < 6; i++)
                        g_write_how[i] = tail < 8 ? tail : i == 5 ? WR_OK : WR_ERASED;
                    enum bi_result r = go();
                    cases++;
                    char what[200];
                    snprintf(what, sizeof what, "writes: %s; %s; %s; then %s", HOW[how[0]], HOW[how[1]], HOW[how[2]],
                             tail < 8 ? HOW[tail] : "erased twice, then ok");
                    bool is_new = !memcmp(g_flash, g_want, BLOCK), is_old = !memcmp(g_flash, g_before, BLOCK);
                    CHECKF(second_block_kept() && !g_order_wrong && g_said == 1, "%s: the second block touched, or out of order", what);
                    /* the first of the three that leaves it right ends it */
                    int first_right = -1;
                    for (int i = 0; i < 3 && first_right < 0; i++)
                        if (how[i] == WR_OK || how[i] == WR_FAILS_BUT_WRITES)
                            first_right = i;
                    if (first_right >= 0) {
                        CHECKF(r == BI_DONE && is_new && g_writes == first_right + 1, "%s: %s after %d writes", what, bi_word(r), g_writes);
                        done++;
                    } else if (r == BI_RESTORED) {
                        CHECKF(is_old && g_writes > 3 && g_writes <= 6, "%s: \"restored\" with the flash not as it was", what);
                        restored++;
                    } else {
                        CHECKF(r == BI_BROKEN && g_writes == 6, "%s: %s after %d writes", what, bi_word(r), g_writes);
                        /* (it may read as it was all the same: a write that says ok and writes nothing after three that did the same) */
                        bool could_restore = tail == WR_OK || tail == WR_FAILS_BUT_WRITES || tail == 8;
                        CHECKF(!could_restore, "%s: \"broken\" though what was there could be written back", what);
                        CHECKF(!is_new, "%s: \"broken\" with the new one in the flash", what);
                        broken++;
                    }
                    /* a write that left it untouched three times, and three more: as it was, and said so */
                    if (r == BI_BROKEN && is_old)
                        CHECKF(0, "%s: \"broken\" with the flash as it was", what);
                    if (t_fails > 12)
                        return;
                }
    printf("bootinstall: %d ways for the writes to go: %d done, %d with what was there put back, %d left broken\n", cases, done, restored,
           broken);
}

/* The menu's Install and Restore write through bi_write_region alone: the
 * same, and with nothing to put back (a Restore over a flash that couldn't be
 * read) three failed writes are "broken" with no fourth */
static void write_region(void)
{
    static uint8_t img[BLOCK], old[BLOCK], check[BLOCK];
    fresh();
    g_said = 1;
    memcpy(old, g_flash, BLOCK);
    fill(img, BLOCK, 77);
    g_write_how[0] = WR_FAILS_HALF, g_write_how[1] = WR_LIES_BIT;
    CHECK(bi_write_region(&FL, 0, BLOCK, img, old, check) == BI_DONE && g_writes == 3 && !memcmp(g_flash, img, BLOCK));
    fresh();
    g_said = 1;
    g_write_how[0] = g_write_how[1] = g_write_how[2] = WR_FAILS_HALF;
    CHECK(bi_write_region(&FL, 0, BLOCK, img, old, check) == BI_RESTORED && g_writes == 4 && !memcmp(g_flash, old, BLOCK));
    fresh();
    g_said = 1;
    g_write_how[0] = g_write_how[1] = g_write_how[2] = WR_ERASED;
    CHECK(bi_write_region(&FL, 0, BLOCK, img, NULL, check) == BI_BROKEN && g_writes == 3);
    fresh();
    g_said = 1;
    g_write_how[0] = WR_ERASED;
    CHECK(bi_write_region(&FL, 0, BLOCK, img, NULL, check) == BI_DONE && g_writes == 2 && !memcmp(g_flash, img, BLOCK));
    CHECK(second_block_kept() && !g_order_wrong);
}

static void words(void)
{
    static const char *const W[] = {"done", "same", "dry-same", "dry-differs", "stale", "not-me", "bad-marker", "no-file", "bad-file",
                                    "no-memory", "flash-read", "restored", "broken"};
    for (int r = BI_DONE; r <= BI_BROKEN; r++)
        CHECK_STR(bi_word((enum bi_result)r), W[r]);
    static const uint8_t check[] = "123456789";
    CHECK(bi_crc32(0, check, 9) == 0xcbf43926u && bi_crc32(0, check, 0) == 0);
    CHECK(bi_crc32(bi_crc32(0, check, 4), check + 4, 5) == 0xcbf43926u);
    fill(g_img, BLOCK, 99);
    CHECK(bi_crc32(0, g_img, BLOCK) == crc_of(g_img, BLOCK));
}

int main(void)
{
    names();
    markers();
    looks();
    tars();
    regions();
    words();
    installs();
    failures();
    write_region();
    return t_result();
}
