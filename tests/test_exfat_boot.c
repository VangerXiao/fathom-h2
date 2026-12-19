/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot's exFAT reader (bootloader/fathom/exfat.c) on volumes a Mac made
 * (the .img.gz files of tests/data/exfat-boot, from
 * tools/exfat/make-boot-test-images.sh: its table of files is the one here),
 * then on the same volumes damaged, by hand and at random, and on a card
 * that's only numbers (a root folder with no end, the boot sector's fields at
 * the edges of what they may be).
 *
 * The files on the volumes are a pattern made again here (expected()), so
 * every byte read is compared. Where a test needs something of a volume that
 * macOS decided (a file in pieces, a folder in pieces, a file's place on the
 * card), it finds it with its own few lines of exFAT below, not with the
 * reader's, and says so when it isn't there.
 *
 * The images are read through `gunzip -c` (no library for it). Run from the
 * source folder, or give the folder of the images as the first argument.
 * EXFAT_FUZZ_N: how many random damages (25000; the same ones on every run
 * and from every compiler, so a failure can be had again).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "exfat.h"
#include "test_util.h"

/* ---- the volumes, as make-boot-test-images.sh's table has them ---- */

struct image {
    const char *name;
    int table;                              /* 0 none, 1 MBR, 2 GPT */
    unsigned sec_shift;
    uint32_t cluster;                       /* bytes */
    uint32_t big;                           /* /uImage's size */
    int many, appends;
    int fill;                               /* free clusters were written with 0xEE first */
    int fats;
};

static const struct image images[] = {
    {"whole-4k",  0, 9,  4096,   4195538, 300, 20,  1, 1},
    {"mbr-32k",   1, 9,  32768,  3145745, 320, 14,  0, 1},
    {"gpt-128k",  2, 9,  131072, 2101249, 24,  8,   0, 1},
    {"whole-512", 0, 9,  512,    1572867, 60,  200, 0, 2},
    {"sector-4k", 0, 12, 4096,   2097663, 100, 20,  0, 1},
};
#define IMAGES (int)(sizeof images / sizeof images[0])

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ---- a card in memory ---- */

struct card {
    const struct image *im;
    uint8_t *img, *orig;                    /* the card, and as it was loaded */
    uint64_t sectors;
    /* the volume, read here from its boot sector (not by the reader) */
    uint64_t base, fat, heap;               /* card sectors */
    uint32_t fat_sectors;                   /* one FAT's, in card sectors */
    uint32_t clusters, root;
    /* how it fails */
    uint64_t fail_from;                     /* reads reaching this sector or past it fail (a card cut short) */
    long fail_nth;                          /* the nth read from now fails (0: none) */
    /* what was asked of it */
    unsigned long reads, sectors_read, fat_reads, biggest, odd;
};

static int card_read(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    struct card *c = ctx;
    c->reads++;
    if (!n || n > EXFAT_RUN_SECTORS)
        c->odd++;                           /* (never asked: checked at the end) */
    if (n > c->biggest)
        c->biggest = n;
    if (lba >= c->sectors || n > c->sectors - lba || lba + n > c->fail_from)
        return -1;
    if (c->fail_nth && !--c->fail_nth)
        return -1;
    if (lba >= c->fat && lba < c->fat + c->fat_sectors)
        c->fat_reads++;
    c->sectors_read += n;
    memcpy(buf, c->img + lba * 512, (size_t)n * 512);
    return 0;
}

static void count_from_here(struct card *c)
{
    c->reads = c->sectors_read = c->fat_reads = c->biggest = 0;
}

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static unsigned get16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xffff), put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }

static const char *g_dir = "tests/data/exfat-boot";

static int load_card(struct card *c, const struct image *im)
{
    char cmd[1200];
    memset(c, 0, sizeof *c);
    c->im = im;
    c->fail_from = UINT64_MAX;
    snprintf(cmd, sizeof cmd, "gunzip -c '%s/%s.img.gz'", g_dir, im->name);
    FILE *p = popen(cmd, "r");
    if (!p)
        return -1;
    size_t cap = 8u << 20, len = 0, got;
    c->img = malloc(cap);
    while (c->img && (got = fread(c->img + len, 1, cap - len, p)) > 0) {
        len += got;
        if (len == cap)
            c->img = realloc(c->img, cap *= 2);
    }
    if (pclose(p) || !c->img || !len || len % 512) {
        free(c->img);
        c->img = NULL;
        return -1;
    }
    c->sectors = len / 512;
    c->orig = malloc(len);
    memcpy(c->orig, c->img, len);

    /* where macOS put the volume: the first sector that names itself exFAT */
    for (c->base = 0; c->base < c->sectors && memcmp(c->img + c->base * 512 + 3, "EXFAT   ", 8); c->base++)
        ;
    if (c->base == c->sectors)
        return -1;
    const uint8_t *b = c->img + c->base * 512;
    unsigned to512 = b[108] - 9u;
    c->fat = c->base + ((uint64_t)get32(b + 80) << to512);
    c->fat_sectors = get32(b + 84) << to512;
    c->heap = c->base + ((uint64_t)get32(b + 88) << to512);
    c->clusters = get32(b + 92);
    c->root = get32(b + 96);
    return 0;
}

static void restore(struct card *c)
{
    memcpy(c->img, c->orig, c->sectors * 512);
    c->fail_from = UINT64_MAX;
    c->fail_nth = 0;
}

static void free_card(struct card *c)
{
    free(c->img);
    free(c->orig);
}

/* ---- the test's own exFAT: just enough to look things up in a good volume ---- */

static uint8_t *fat_entry(struct card *c, uint32_t clu) { return c->img + c->fat * 512 + (uint64_t)clu * 4; }
static uint8_t *cluster(struct card *c, uint32_t clu) { return c->img + c->heap * 512 + (uint64_t)(clu - 2) * c->im->cluster; }

/* the cluster after clu in a file or folder (0 at its end) */
static uint32_t next_cluster(struct card *c, const struct exfat_file *f, uint32_t clu, uint32_t nth)
{
    if (f->flags & EXFAT_F_CONTIG)
        return (uint64_t)(nth + 1) * c->im->cluster < f->size ? clu + 1 : 0;
    uint32_t v = get32(fat_entry(c, clu));
    return v >= 2 && v - 2 < c->clusters ? v : 0;
}

/* how many pieces a file is in on the card, and how many sectors of the FAT say so */
static void pieces(struct card *c, const struct exfat_file *f, int *runs, int *fat_sectors)
{
    uint32_t clu = f->first, nth = 0, last_sector = 0;
    *runs = *fat_sectors = 0;
    while (clu) {
        uint32_t next = next_cluster(c, f, clu, nth++);
        if (clu / 128 + 1 != last_sector)
            last_sector = clu / 128 + 1, ++*fat_sectors;
        if (next != clu + 1)
            ++*runs;
        clu = next;
    }
}

/* The File entry of `name` in folder dir: its place in the image, or NULL.
 * Only a set that lies whole inside one cluster is found (the tests that
 * change one say so if theirs isn't). */
static uint8_t *find_set(struct card *c, const struct exfat_file *dir, const char *name)
{
    size_t len = strlen(name);
    uint32_t nth = 0;
    for (uint32_t clu = dir->first; clu; clu = next_cluster(c, dir, clu, nth++)) {
        uint8_t *p = cluster(c, clu);
        for (uint32_t e = 0; e + 96 <= c->im->cluster; e += 32) {
            if (p[e] != 0x85 || e + 32u * (p[e + 1] + 1u) > c->im->cluster || p[e + 32 + 3] != len)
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

/* SetChecksum of the set at e, made right again after a change to it */
static void fix_set(uint8_t *e)
{
    unsigned sum = 0, n = 32u * (e[1] + 1u);
    for (unsigned i = 0; i < n; i++)
        if (i != 2 && i != 3)
            sum = ((sum << 15 | sum >> 1) + e[i]) & 0xffff;
    put16(e + 2, sum);
}

/* the checksum sector of a boot region (0: the main one, 1: the backup), made right again */
static void fix_boot(struct card *c, int backup)
{
    unsigned bytes = 1u << c->im->sec_shift;
    uint8_t *r = c->img + c->base * 512 + (backup ? 12u * bytes : 0);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 11 * bytes; i++)
        if (i != 106 && i != 107 && i != 112)
            sum = (sum << 31 | sum >> 1) + r[i];
    for (unsigned i = 0; i < bytes; i += 4)
        put32(r + 11 * bytes + i, sum);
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

/* the file at `path`, size bytes of it: the pattern up to valid, zeros after */
static uint8_t *expected(const char *path, uint64_t size, uint64_t valid)
{
    uint32_t seed = fnv(path), j = seed % PERIOD;
    uint8_t *x = malloc(size ? size : 1);
    for (uint64_t i = 0; i < size; i++) {
        if (i >= valid)
            x[i] = 0;
        else if ((j & 4095) < 4)
            x[i] = (uint8_t)(((j >> 12) * 0x9e3779b1u + seed) >> 8 * (j & 4095));
        else
            x[i] = (uint8_t)(j % 251);
        if (++j == PERIOD)
            j = 0;
    }
    return x;
}

static uint32_t g_rnd = 0x2545f491u;
static uint32_t rnd(void)
{
    g_rnd ^= g_rnd << 13, g_rnd ^= g_rnd >> 17, g_rnd ^= g_rnd << 5;
    return g_rnd;
}

/* The longest name there is: 255 units (the script's `longest`) */
static const char *longest(void)
{
    static char n[257];
    n[0] = '/';
    for (int i = 0; i < 251; i++)
        n[1 + i] = (char)('a' + i * 7 % 26);
    memcpy(n + 252, ".BIN", 5);
    return n;
}

/* path in another case: every letter the other way (`how` 0), all upper (1), all lower (2) */
static const char *recased(const char *path, int how)
{
    static char out[300];
    size_t i;
    for (i = 0; path[i] && i < sizeof out - 1; i++) {
        char ch = path[i];
        int up = ch >= 'A' && ch <= 'Z', low = ch >= 'a' && ch <= 'z';
        if (low && how != 2)
            ch = (char)(ch - 32);
        else if (up && how != 1)
            ch = (char)(ch + 32);
        out[i] = ch;
    }
    out[i] = 0;
    return out;
}

/* One read, into a buffer of exactly the bytes it may fill (the sanitizer
 * sees one byte more), compared with what the file holds there. */
static void read_at(struct exfat *fs, const struct exfat_file *f, const char *path, const uint8_t *want,
                    uint64_t off, uint32_t len)
{
    uint64_t size = exfat_size(f);
    uint32_t fits = off >= size ? 0 : size - off < len ? (uint32_t)(size - off) : len;
    uint8_t *buf = malloc(fits ? fits : 1);
    int32_t got = exfat_read(fs, f, off, buf, len);
    CHECKF(got == (int32_t)fits, "%s: read %u at %llu gave %d, not %u", path, len, (unsigned long long)off, got, fits);
    if (got == (int32_t)fits && fits && memcmp(buf, want + off, fits)) {
        uint32_t i = 0;
        while (buf[i] == want[off + i])
            i++;
        CHECKF(0, "%s: read %u at %llu: byte %llu is %02x, not %02x", path, len, (unsigned long long)off,
               (unsigned long long)(off + i), buf[i], want[off + i]);
    }
    free(buf);
}

/* A file that should be there: found (in any case of its name), its size,
 * every byte of it, and reads at awkward places. */
static void check_file(struct exfat *fs, const struct card *c, const char *path, uint64_t size, uint64_t valid)
{
    struct exfat_file f, g;
    int r = exfat_find(fs, path, &f);
    CHECKF(r == 0, "%s %s: find gave %d", c->im->name, path, r);
    if (r)
        return;
    CHECKF(!exfat_is_dir(&f) && exfat_size(&f) == size, "%s %s: %llu bytes%s, not %llu", c->im->name, path,
           (unsigned long long)exfat_size(&f), exfat_is_dir(&f) ? " (a folder)" : "", (unsigned long long)size);
    if (exfat_is_dir(&f) || exfat_size(&f) != size)
        return;
    CHECKF(f.valid == valid, "%s %s: %llu valid, not %llu", c->im->name, path, (unsigned long long)f.valid,
           (unsigned long long)valid);
    for (int how = 0; how < 3; how++) {
        r = exfat_find(fs, recased(path, how), &g);
        CHECKF(r == 0 && g.first == f.first && g.size == f.size, "%s %s: not found as %s (%d)", c->im->name, path,
               recased(path, how), r);
    }

    uint8_t *want = expected(path, size, valid);
    uint32_t cl = c->im->cluster;

    /* where its first byte lies on the card (exfat_first_lba, for the one
     * sector bootcount.c writes): the test's own sum from the boot sector,
     * and the file's bytes are there. None for a file with nothing written. */
    uint64_t lba = 12345;
    r = exfat_first_lba(fs, &f, &lba);
    if (valid) {
        uint64_t mine = c->heap + (uint64_t)(f.first - 2) * (cl / 512);
        uint64_t n = valid < 512 ? valid : 512;
        CHECKF(r == 0 && lba == mine && !memcmp(c->img + lba * 512, want, (size_t)n), "%s %s: its first sector is %llu (%d), not %llu",
               c->im->name, path, (unsigned long long)lba, r, (unsigned long long)mine);
    } else
        CHECKF(r == EXFAT_E_BAD && lba == 12345, "%s %s: nothing written, and its first sector is %llu (%d)", c->im->name, path,
               (unsigned long long)lba, r);
    CHECK(exfat_first_lba(NULL, &f, &lba) == EXFAT_E_INVAL && exfat_first_lba(fs, NULL, &lba) == EXFAT_E_INVAL
          && exfat_first_lba(fs, &f, NULL) == EXFAT_E_INVAL);
    if (valid) {                            /* (f may not be from exfat_find: what it says is checked) */
        g = f, g.first = 1;
        CHECK(exfat_first_lba(fs, &g, &lba) == EXFAT_E_BAD);
        g = f, g.first = c->clusters + 2;
        CHECK(exfat_first_lba(fs, &g, &lba) == EXFAT_E_BAD);
        g = f, g.first = c->clusters + 1;
        CHECK(exfat_first_lba(fs, &g, &lba) == 0 && lba == c->heap + (uint64_t)(c->clusters - 1) * (cl / 512));
        g = f, g.valid = g.size + 1;
        CHECK(exfat_first_lba(fs, &g, &lba) == EXFAT_E_BAD);
        g = f, g.size = g.valid = ((uint64_t)c->clusters * cl) + 1;
        CHECK(exfat_first_lba(fs, &g, &lba) == EXFAT_E_BAD);
    }
    read_at(fs, &f, path, want, 0, (uint32_t)size);              /* all of it */
    read_at(fs, &f, path, want, 0, (uint32_t)size + 1000);       /* more than there is */
    read_at(fs, &f, path, want, 0, 0xffffffffu);
    read_at(fs, &f, path, want, size, 100);                      /* at the end, and past it */
    read_at(fs, &f, path, want, size + 1, 100);
    read_at(fs, &f, path, want, size + cl, 1);
    read_at(fs, &f, path, want, UINT64_MAX, 100);
    read_at(fs, &f, path, want, 0, 0);
    if (size) {
        read_at(fs, &f, path, want, size - 1, 1);                /* the last byte */
        read_at(fs, &f, path, want, size - 1, 2);
        read_at(fs, &f, path, want, 0, 1);
        read_at(fs, &f, path, want, size / 2, 1);
    }
    /* across a sector's boundary and each of the first cluster boundaries */
    const uint64_t edges[] = {512, cl, 2ull * cl, 3ull * cl, 4ull * cl};
    for (int k = cl == 512; k < 5 && edges[k] < size; k++) {
        uint64_t edge = edges[k];
        read_at(fs, &f, path, want, edge - 1, 2);
        read_at(fs, &f, path, want, edge - 7, 14);
        read_at(fs, &f, path, want, edge, 512);
        read_at(fs, &f, path, want, edge - 512, 1024);
        read_at(fs, &f, path, want, edge - 511, 1022);
        read_at(fs, &f, path, want, edge + 1, cl);
        read_at(fs, &f, path, want, edge - 1, cl + 2);
    }
    /* anywhere, any length up to a few clusters or 300 KB */
    for (int i = 0; i < 40 && size; i++) {
        uint64_t off = rnd() % size;
        uint32_t len = rnd() % (i < 30 ? 3 * cl + 2 : 300000) + 1;
        if (i % 4 == 0)
            off &= ~(uint64_t)511;          /* (sector-aligned: straight into the buffer) */
        if (i % 8 == 0)
            len = (len + 511) & ~511u;
        read_at(fs, &f, path, want, off, len);
    }
    /* from start to end in pieces, as a loader with a small buffer would */
    for (uint64_t off = 0, piece = 10007; off < size; off += piece)
        read_at(fs, &f, path, want, off, (uint32_t)piece);
    free(want);
}

static void check_missing(struct exfat *fs, const struct card *c, const char *path)
{
    struct exfat_file f;
    int r = exfat_find(fs, path, &f);
    CHECKF(r == EXFAT_E_NOENT, "%s %s: find gave %d, not EXFAT_E_NOENT", c->im->name, path, r);
}

/* ---- listing ---- */

struct listing {
    struct exfat *fs;
    struct card *cut;                       /* the card stops answering once an entry has been seen */
    int n, entries, doomed, first, last, long_name, not_ascii, nested, stop_at;
    unsigned char seen[1000];               /* entry-NNNN.dat: how often */
};

static int list_one(void *ctx, const uint16_t *name, unsigned len, const struct exfat_file *f)
{
    struct listing *l = ctx;
    char a[EXFAT_NAME_MAX + 1];
    unsigned num;
    for (unsigned i = 0; i < len; i++) {
        if (name[i] >= 0x80)
            l->not_ascii = 1;
        a[i] = name[i] < 0x80 ? (char)name[i] : '?';
    }
    a[len] = 0;
    l->n++;
    if (len == EXFAT_NAME_MAX)
        l->long_name++;
    if (sscanf(a, "entry-%4u.dat", &num) == 1 && len == 14 && num < sizeof l->seen) {
        l->seen[num]++;
        l->entries++;
        CHECKF(!exfat_is_dir(f) && exfat_size(f) == 0, "%s: %llu bytes", a, (unsigned long long)exfat_size(f));
    }
    l->doomed += !strncmp(a, "doomed-", 7);
    l->first += !strcmp(a, "First.txt");
    l->last += !strcmp(a, "last-one.txt");
    if (l->nested) {
        /* another file found and read in the middle of the listing: it goes
         * on as if nothing had been (the reader's one buffer was used for
         * both) */
        struct exfat_file other;
        uint8_t b[97];
        uint8_t *want = expected("/linux_cmdline.txt", 97, 97);
        CHECK(exfat_find(l->fs, "/linux_cmdline.txt", &other) == 0);
        CHECK(exfat_read(l->fs, &other, 0, b, sizeof b) == 97 && !memcmp(b, want, 97));
        free(want);
    }
    if (l->cut)
        l->cut->fail_from = 0;
    return l->n == l->stop_at ? 7 : 0;
}

/* ---- a volume as it was made ---- */

static void good_volume(struct card *c)
{
    const struct image *im = c->im;
    static struct exfat fs;
    struct exfat_file f, d;
    char path[300];
    uint32_t cl = im->cluster;

    memset(&fs, 0xa5, sizeof fs);
    CHECKF(exfat_find(&fs, "/uImage", &f) == EXFAT_E_INVAL, "%s: find before open", im->name);
    int r = exfat_open(&fs, card_read, c);
    CHECKF(r == 0, "%s: open gave %d", im->name, r);
    if (r)
        return;

    /* the volume the reader found is the one the test found */
    CHECKF(fs.base == c->base && fs.fat_lba == c->fat && fs.heap_lba == c->heap && fs.clusters == c->clusters &&
           fs.root == c->root, "%s: the reader's volume isn't the test's (base %llu, %llu)", im->name,
           (unsigned long long)fs.base, (unsigned long long)c->base);
    CHECKF((1u << fs.clus_shift) == cl && fs.sec_shift == im->sec_shift, "%s: clusters of %u, sectors of %u",
           im->name, 1u << fs.clus_shift, 1u << fs.sec_shift);
    CHECKF((im->table == 0) == (c->base == 0), "%s: volume at sector %llu", im->name, (unsigned long long)c->base);
    CHECKF(c->img[c->base * 512 + 110] == im->fats, "%s: %d FATs", im->name, c->img[c->base * 512 + 110]);
    if (im->table)
        CHECKF(c->img[450] == (im->table == 2 ? 0xee : 0x07), "%s: partition type %02x", im->name, c->img[450]);

    /* what the boot reads, sizes around a cluster, names */
    check_file(&fs, c, "/uImage", im->big, im->big);
    check_file(&fs, c, "/linux_cmdline.txt", 97, 97);
    check_file(&fs, c, "/fathom/boot-new", 0, 0);
    check_file(&fs, c, "/fathom/firmware/bcm43438.bin", cl + 1, cl + 1);
    check_file(&fs, c, "/sizes/zero", 0, 0);
    check_file(&fs, c, "/sizes/one", 1, 1);
    check_file(&fs, c, "/sizes/cluster-less-1", cl - 1, cl - 1);
    check_file(&fs, c, "/sizes/cluster", cl, cl);
    check_file(&fs, c, "/sizes/cluster-plus-1", cl + 1, cl + 1);
    check_file(&fs, c, "/sizes/three-clusters", 3 * cl, 3 * cl);
    check_file(&fs, c, "/MixedCase.TXT", 33, 33);
    check_file(&fs, c, "/Deep/Deeper/Deepest/File.Bin", 1000, 1000);
    check_file(&fs, c, "/names/exactly-15.name", 15, 15);
    check_file(&fs, c, "/names/exactly-16.names", 16, 16);
    check_file(&fs, c, "/names/thirty-characters-long.30-name", 30, 30);
    CHECK(strlen(longest()) == 256);
    check_file(&fs, c, longest(), 300, 300);
    check_file(&fs, c, "/many/First.txt", 11, 11);
    check_file(&fs, c, "/many/last-one.txt", 10, 10);
    for (int i = 0; i < im->many; i += 7) {
        snprintf(path, sizeof path, "/many/entry-%04d.dat", i);
        check_file(&fs, c, path, 0, 0);
        if (i % 16 == 5) {
            snprintf(path, sizeof path, "/gaps/g-%04d", i);
            check_file(&fs, c, path, 1, 1);
        }
    }

    /* two files in pieces (the FAT says where), and that they are */
    uint64_t frag = (uint64_t)im->appends * (cl + cl / 4 + 3);
    check_file(&fs, c, "/frag/a.bin", frag, frag);
    check_file(&fs, c, "/frag/b.bin", frag, frag);
    int runs = 0, fat_sectors = 0;
    if (exfat_find(&fs, "/frag/a.bin", &f) == 0) {
        pieces(c, &f, &runs, &fat_sectors);
        CHECKF(!(f.flags & EXFAT_F_CONTIG) && runs >= 4, "%s: /frag/a.bin isn't in pieces (%d): the FAT wasn't tried",
               im->name, runs);
        if (cl == 512)
            CHECKF(fat_sectors >= 3, "%s: /frag/a.bin's chain is in %d sectors of the FAT", im->name, fat_sectors);

        /* all of it in one call: a read for each piece (and for each 128 KB
         * of a piece), and each sector of the FAT read once, not once a cluster */
        uint8_t *all = malloc(frag), *want = expected("/frag/a.bin", frag, frag);
        exfat_open(&fs, card_read, c);      /* (nothing remembered from the reads above) */
        count_from_here(c);
        CHECK(exfat_read(&fs, &f, 0, all, (uint32_t)frag) == (int32_t)frag && !memcmp(all, want, frag));
        unsigned long most = (unsigned long)runs + (unsigned long)(frag / (EXFAT_RUN_SECTORS * 512)) + 2;
        CHECKF(c->reads - c->fat_reads <= most && c->fat_reads <= (unsigned long)fat_sectors,
               "%s: /frag/a.bin (%d pieces, %d FAT sectors) took %lu reads and %lu of the FAT", im->name, runs,
               fat_sectors, c->reads - c->fat_reads, c->fat_reads);
        /* in pieces of 1000 bytes from the start: the chain still walked once */
        count_from_here(c);
        for (uint64_t off = 0; off < frag; off += 1000)
            exfat_read(&fs, &f, off, all, 1000);
        CHECKF(c->fat_reads <= (unsigned long)fat_sectors, "%s: /frag/a.bin 1000 bytes at a time read the FAT %lu times",
               im->name, c->fat_reads);
        /* and backwards: right as well, if slower */
        for (uint64_t off = frag; off;) {
            uint32_t step = off < 3000 ? (uint32_t)off : 3000;
            off -= step;
            read_at(&fs, &f, "/frag/a.bin", want, off, step);
        }
        free(all);
        free(want);
    }

    /* the kernel image: in one piece on these volumes (NoFatChain), so the
     * FAT isn't read at all, and it comes in 128 KB reads */
    if (exfat_find(&fs, "/uImage", &f) == 0) {
        uint8_t *all = malloc(im->big);
        CHECKF(f.flags & EXFAT_F_CONTIG, "%s: /uImage isn't contiguous: NoFatChain wasn't tried", im->name);
        count_from_here(c);
        CHECK(exfat_read(&fs, &f, 0, all, im->big) == (int32_t)im->big);
        CHECKF(c->fat_reads == 0 && c->reads <= im->big / (EXFAT_RUN_SECTORS * 512) + 2 &&
               c->biggest == EXFAT_RUN_SECTORS, "%s: /uImage took %lu reads (%lu of the FAT), the largest %lu sectors",
               im->name, c->reads, c->fat_reads, c->biggest);
        /* as uimage_load does: 64 bytes of header, then the rest */
        count_from_here(c);
        CHECK(exfat_read(&fs, &f, 0, all, 64) == 64);
        CHECK(exfat_read(&fs, &f, 64, all + 64, im->big - 64) == (int32_t)(im->big - 64));
        CHECKF(c->reads <= im->big / (EXFAT_RUN_SECTORS * 512) + 4, "%s: /uImage after its header took %lu reads",
               im->name, c->reads);
        uint8_t *want = expected("/uImage", im->big, im->big);
        CHECK(!memcmp(all, want, im->big));
        free(want);
        free(all);
    }

    /* written to cluster + 77, then made 4 clusters + 100 long: zeros from
     * there on, whatever the card holds */
    check_file(&fs, c, "/sparse.bin", 4ull * cl + 100, cl + 77);
    if (im->fill && exfat_find(&fs, "/sparse.bin", &f) == 0 && (f.flags & EXFAT_F_CONTIG)) {
        const uint8_t *raw = cluster(c, f.first);
        int stale = 0;
        for (uint64_t i = f.valid; i < f.size; i++)
            stale |= raw[i];
        CHECKF(stale, "%s: the card holds zeros past /sparse.bin's valid length: the reader's zeros weren't tried", im->name);
    }

    /* folders */
    CHECK(exfat_find(&fs, "/", &d) == 0 && exfat_is_dir(&d) && (d.flags & EXFAT_F_ROOT) && exfat_size(&d) == 0);
    CHECK(exfat_find(&fs, "", &d) == 0 && exfat_is_dir(&d));
    CHECK(exfat_find(&fs, "/fathom", &d) == 0 && exfat_is_dir(&d));
    CHECK(exfat_find(&fs, "/fathom/firmware", &d) == 0 && exfat_is_dir(&d));
    CHECK(exfat_find(&fs, "/FATHOM/Firmware/", &d) == 0 && exfat_is_dir(&d));
    CHECK(exfat_find(&fs, "//fathom///boot-new", &f) == 0 && !exfat_is_dir(&f));
    CHECK(exfat_find(&fs, "fathom/boot-new", &f) == 0 && !exfat_is_dir(&f));
    uint8_t one;
    uint64_t lba;
    CHECK(exfat_read(&fs, &d, 0, &one, 1) == EXFAT_E_INVAL);
    CHECK(exfat_first_lba(&fs, &d, &lba) == EXFAT_E_INVAL);
    CHECK(exfat_first_lba(&fs, &f, &lba) == EXFAT_E_BAD);          /* (boot-new: an empty file) */
    CHECK(exfat_list(&fs, &f, list_one, NULL) == EXFAT_E_INVAL);

    /* not there: never made, deleted, a file used as a folder, a name too
     * long, and names only close to one that is */
    check_missing(&fs, c, "/nope");
    check_missing(&fs, c, "/fathom/nope");
    check_missing(&fs, c, "/nope/uImage");
    check_missing(&fs, c, "/uImage/uImage");
    check_missing(&fs, c, "/uImag");
    check_missing(&fs, c, "/uImagee");
    check_missing(&fs, c, "/uImage ");
    check_missing(&fs, c, "/deleted.tmp");
    check_missing(&fs, c, "/filler");
    check_missing(&fs, c, "/many/doomed-0003.tmp");
    check_missing(&fs, c, "/cafe.txt");
    check_missing(&fs, c, "/caf\xc3\xa9.txt");                    /* (UTF-8: said in exfat.h not to match) */
    check_missing(&fs, c, "/caf\xe9.txt");
    check_missing(&fs, c, "/names/exactly-15.nam");
    check_missing(&fs, c, "/names/exactly-16.name");
    snprintf(path, sizeof path, "%sx", longest());
    check_missing(&fs, c, path);
    snprintf(path, sizeof path, "%s", longest());
    path[200] = '#';
    check_missing(&fs, c, path);

    /* the folder of many files: every one listed once, the deleted ones not,
     * and the folder in more clusters than one (in pieces, where it is) */
    static struct listing l, plain;
    memset(&l, 0, sizeof l);
    r = exfat_find(&fs, "/many", &d);
    CHECK(r == 0);
    if (!r) {
        CHECK(exfat_list(&fs, &d, list_one, &l) == 0);
        int once = 1;
        for (int i = 0; i < im->many; i++)
            once &= l.seen[i] == 1;
        CHECKF(once && l.entries == im->many && !l.doomed && l.first == 1 && l.last == 1,
               "%s: /many lists %d of %d entries (%d deleted ones)", im->name, l.entries, im->many, l.doomed);
        pieces(c, &d, &runs, &fat_sectors);
        if (cl < 131072) {
            CHECKF(exfat_size(&d) >= 2ull * cl, "%s: /many is %llu bytes: one folder over several clusters wasn't tried",
                   im->name, (unsigned long long)exfat_size(&d));
            CHECKF(!(d.flags & EXFAT_F_CONTIG) && runs >= 2, "%s: /many isn't in pieces (%d): a chained folder wasn't tried",
                   im->name, runs);
        }
        /* deleted entries really are in it (the script deleted a tenth) */
        int deleted = 0;
        for (uint32_t e = 0; e < cl; e += 32)
            deleted += cluster(c, d.first)[e] == 0x05;
        CHECKF(deleted, "%s: /many's first cluster has no deleted entry", im->name);
        /* stopped by the callback */
        memset(&l, 0, sizeof l);
        l.stop_at = 3;
        CHECK(exfat_list(&fs, &d, list_one, &l) == 7 && l.n == 3);
    }
    /* the root: the 255-unit name and the two that aren't ASCII are listed;
     * the same listing with a find and a read inside each call */
    memset(&plain, 0, sizeof plain);
    CHECK(exfat_find(&fs, "/", &d) == 0 && exfat_list(&fs, &d, list_one, &plain) == 0);
    CHECKF(plain.long_name == 1 && plain.not_ascii && plain.n >= 16, "%s: the root lists %d entries, %d of 255 units",
           im->name, plain.n, plain.long_name);
    memset(&l, 0, sizeof l);
    l.fs = &fs;
    l.nested = 1;
    CHECK(exfat_list(&fs, &d, list_one, &l) == 0 && l.n == plain.n && l.long_name == 1);
    CHECK(exfat_find(&fs, "/many", &d) == 0 && exfat_list(&fs, &d, list_one, &l) == 0 && l.entries == im->many);
    /* and the card gone once the callback has read from it: the listing can't go on */
    memset(&l, 0, sizeof l);
    l.fs = &fs;
    l.nested = 1;
    l.cut = c;
    CHECK(exfat_list(&fs, &d, list_one, &l) == EXFAT_E_IO && l.n == 1);
    c->fail_from = UINT64_MAX;

    /* A folder of several clusters that follow one another (NoFatChain):
     * macOS made none here, so /many is made into one, its clusters copied
     * in their order to the end of the volume (free: one byte value all
     * through each) and its set pointed there. */
    uint32_t n_many = (uint32_t)(exfat_size(&d) / cl);
    uint8_t *set = NULL;
    struct exfat_file root_dir;
    if (n_many >= 2 && !(d.flags & EXFAT_F_CONTIG) && exfat_find(&fs, "/", &root_dir) == 0)
        set = find_set(c, &root_dir, "many");
    CHECKF(set != NULL || cl == 131072, "%s: /many's set not found by the test: a contiguous folder wasn't tried", im->name);
    if (set) {
        uint32_t to = c->clusters + 2 - n_many, from = d.first;
        int free_there = 1;
        for (uint32_t k = 0; k < n_many; k++) {
            const uint8_t *p = cluster(c, to + k);
            for (uint32_t i = 1; i < cl; i++)
                free_there &= p[i] == p[0];
            free_there &= get32(fat_entry(c, to + k)) == 0;
        }
        CHECKF(free_there, "%s: the volume's last %u clusters aren't free", im->name, n_many);
        for (uint32_t k = 0; k < n_many && free_there; k++) {
            memcpy(cluster(c, to + k), cluster(c, from), cl);
            from = get32(fat_entry(c, from));
        }
        put32(set + 32 + 20, to), set[32 + 1] = 3, fix_set(set);
        struct exfat_file moved;
        memset(&l, 0, sizeof l);
        CHECK(exfat_open(&fs, card_read, c) == 0 && exfat_find(&fs, "/many", &moved) == 0 &&
              (moved.flags & EXFAT_F_CONTIG) && moved.first == to);
        count_from_here(c);
        CHECKF(exfat_list(&fs, &moved, list_one, &l) == 0 && l.entries == im->many && l.first == 1 && l.last == 1 &&
               !c->fat_reads, "%s: /many made contiguous lists %d of %d (%lu reads of the FAT)", im->name, l.entries,
               im->many, c->fat_reads);
        check_file(&fs, c, "/many/last-one.txt", 10, 10);
        check_missing(&fs, c, "/many/nope");
        /* its last cluster the volume's last: one more can't be */
        put64(set + 32 + 24, (uint64_t)(n_many + 1) * cl), fix_set(set);
        CHECK(exfat_open(&fs, card_read, c) == 0 && exfat_find(&fs, "/many/nope", &moved) == EXFAT_E_BAD);
        restore(c);
        CHECK(exfat_open(&fs, card_read, c) == 0);
    }

    CHECKF(!c->odd, "%s: %lu reads of no sector or of more than %d", im->name, c->odd, EXFAT_RUN_SECTORS);
    CHECKF(!memcmp(c->img, c->orig, c->sectors * 512), "%s: the card changed", im->name);
    restore(c);
}

/* ---- damaged by hand ---- */

static struct exfat g_fs;

static int open_card(struct card *c)
{
    return exfat_open(&g_fs, card_read, c);
}

/* open, find, and read all of a file: the first of them that fails, or 0 */
static int fetch(struct card *c, const char *path)
{
    struct exfat_file f;
    int r = open_card(c);
    if (r)
        return r;
    r = exfat_find(&g_fs, path, &f);
    if (r)
        return r;
    uint64_t size = exfat_size(&f);
    if (size > 64u << 20)
        return -100;
    uint8_t *buf = malloc(size ? size : 1), *want = expected(path, size, f.valid);
    int32_t got = exfat_read(&g_fs, &f, 0, buf, (uint32_t)size);
    r = got < 0 ? got : got != (int32_t)size || memcmp(buf, want, size) ? -101 : 0;
    free(buf);
    free(want);
    return r;
}

/* a field of both boot sectors changed, and both checksums made right:
 * only the fields' own checks can refuse it */
static void boot_field(struct card *c, unsigned at, unsigned bytes, uint64_t v, const char *what)
{
    for (int backup = 0; backup < 2; backup++) {
        uint8_t *b = c->img + c->base * 512 + (backup ? 12u << c->im->sec_shift : 0);
        for (unsigned i = 0; i < bytes; i++)
            b[at + i] = (uint8_t)(v >> 8 * i);
        fix_boot(c, backup);
    }
    int r = open_card(c);
    CHECKF(r == EXFAT_E_BAD, "%s: %s: open gave %d, not EXFAT_E_BAD", c->im->name, what, r);
    restore(c);
}

static int misplaced;                       /* volumes the misplaced boot region was tried on */

static void damaged_boot(struct card *c)
{
    const char *n = c->im->name;
    uint8_t *main_ = c->img + c->base * 512, *backup = main_ + (12u << c->im->sec_shift);
    unsigned bytes = 1u << c->im->sec_shift;
    int r;

    /* fix_boot is right about a good volume (or nothing below means much) */
    fix_boot(c, 0);
    fix_boot(c, 1);
    CHECKF(!memcmp(c->img, c->orig, c->sectors * 512), "%s: the test's boot checksum isn't the volume's", n);
    restore(c);

    /* the main region's checksum wrong, the backup good: opened from the backup */
    main_[11 * bytes + 5] ^= 0x10;
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0, "%s: main checksum sector damaged: %d", n, r);
    restore(c);
    main_[3 * bytes + 100] ^= 1;            /* (an extended boot sector) */
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0, "%s: main region damaged: %d", n, r);
    restore(c);
    /* the main boot sector's fields nonsense (the FAT at 0), found by the
     * field's check; the heap moved one sector, found only by the checksum */
    put32(main_ + 80, 0);
    CHECKF((r = fetch(c, "/frag/a.bin")) == 0, "%s: main FatOffset 0: %d", n, r);
    restore(c);
    put32(main_ + 88, get32(main_ + 88) + 1);
    CHECKF((r = fetch(c, "/frag/a.bin")) == 0, "%s: main ClusterHeapOffset + 1: %d", n, r);
    restore(c);
    main_[108] = 0;                         /* (no sector size to find the backup by: all four are tried) */
    main_[109] = 77;
    CHECKF((r = fetch(c, "/frag/a.bin")) == 0, "%s: main shifts 0 and 77: %d", n, r);
    restore(c);
    /* the main region unreadable past its first sector (the reads before it: the tables, the sector) */
    c->fail_nth = c->im->table == 2 ? 5 : 3;
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0, "%s: main region's second read failing: %d", n, r);
    restore(c);
    /* VolumeFlags and PercentInUse aren't in the checksum (they change in use) */
    main_[106] ^= 2, main_[107] ^= 0x80, main_[112] = 55;
    CHECKF((r = open_card(c)) == 0 && g_fs.base == c->base, "%s: VolumeFlags changed: %d", n, r);
    restore(c);

    /* both wrong: not opened */
    main_[11 * bytes + 5] ^= 0x10;
    backup[11 * bytes + 9] ^= 0x10;
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: both checksums wrong: %d", n, r);
    restore(c);
    main_[200] ^= 1;
    backup[200] ^= 4;
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: both boot sectors changed: %d", n, r);
    restore(c);
    /* each of the 11 sectors is in the checksum: the last two (OEM parameters, reserved) as well */
    for (unsigned at = 9 * bytes + 7; at < 11 * bytes; at += bytes / 2 + 1) {
        main_[at] ^= 1, backup[at] ^= 1;
        CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: byte %u of both boot regions changed: %d", n, at, r);
        restore(c);
    }
    main_[11 * bytes - 1] ^= 0x80, backup[11 * bytes - 1] ^= 0x80;
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: the last byte under both checksums changed: %d", n, r);
    restore(c);
    /* the backup is held to the same checks as the main boot sector: its name too */
    main_[11 * bytes + 5] ^= 0x10;
    backup[4] = 'x', fix_boot(c, 1);
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: main wrong, the backup not named exFAT: %d", n, r);
    restore(c);
    /* a backup that says another sector size than the one it's found by: not taken */
    main_[11 * bytes + 5] ^= 0x10;
    backup[108] = (uint8_t)(c->im->sec_shift == 9 ? 10 : c->im->sec_shift - 1);
    fix_boot(c, 1);
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: main wrong, the backup of another sector size: %d", n, r);
    restore(c);
    main_[11 * bytes + 5] ^= 0x10;
    c->fail_from = c->base + (12u << (c->im->sec_shift - 9));
    CHECKF((r = open_card(c)) == EXFAT_E_IO, "%s: main wrong, backup unreadable: %d", n, r);
    restore(c);
    /* a sound boot region where a volume of another sector size would keep
     * its backup: not this volume's backup */
    uint64_t where = 12ull << (c->im->sec_shift == 9 ? 10 : 9);
    if ((uint64_t)get32(main_ + 80) * bytes >= where + 12 * bytes) {
        main_[11 * bytes + 5] ^= 0x10;
        backup[11 * bytes + 9] ^= 0x10;
        memcpy(main_ + where, c->orig + c->base * 512, 12 * bytes);
        CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: a boot region at another sector size's backup place: %d", n, r);
        restore(c);
        misplaced++;
    }
    /* any one read of an open failing, with no backup to turn to: said as the read it is */
    count_from_here(c);
    CHECK(open_card(c) == 0);
    long reads = (long)c->reads;
    CHECKF(reads >= 4 && reads < 40, "%s: an open took %ld reads", n, reads);
    for (long nth = 1; nth <= reads; nth++) {
        backup[11 * bytes + 9] ^= 0x10;
        c->fail_nth = nth;
        CHECKF((r = open_card(c)) == EXFAT_E_IO, "%s: read %ld of %ld of an open failing, the backup wrong: %d", n, nth, reads, r);
        restore(c);
    }

    /* the first sector no longer says exFAT: not exFAT, whatever the backup
     * says (FAT32 made over exFAT leaves the backup as it was) */
    memcpy(main_ + 3, "MSDOS5.0", 8);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: FAT32's name over exFAT: %d", n, r);
    restore(c);
    memset(main_, 0, 512);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: first sector blank: %d", n, r);
    restore(c);

    /* fields that can't be, in both regions and with right checksums */
    uint64_t vol = get64(main_ + 72);
    uint32_t fat_off = get32(main_ + 80), fat_len = get32(main_ + 84), heap = get32(main_ + 88);
    uint32_t count = get32(main_ + 92);
    boot_field(c, 0, 1, 0xe9, "jump");
    boot_field(c, 1, 1, 0x3c, "jump's second byte");
    boot_field(c, 2, 1, 0x00, "jump's third byte");
    boot_field(c, 30, 1, 1, "MustBeZero");
    boot_field(c, 63, 1, 0x80, "MustBeZero's last byte");
    boot_field(c, 510, 2, 0xaa54, "signature");
    boot_field(c, 105, 1, 2, "revision 2.0");
    boot_field(c, 108, 1, 0, "sector shift 0");
    boot_field(c, 108, 1, 8, "sector shift 8");
    boot_field(c, 108, 1, 13, "sector shift 13");
    boot_field(c, 108, 1, 255, "sector shift 255");
    boot_field(c, 109, 1, 26 - c->im->sec_shift, "cluster shift past 32 MB");
    boot_field(c, 109, 1, 255, "cluster shift 255");
    boot_field(c, 110, 1, 0, "no FAT");
    boot_field(c, 110, 1, 3, "three FATs");
    boot_field(c, 72, 8, 0, "VolumeLength 0");
    boot_field(c, 72, 8, heap + ((uint64_t)count << main_[109]) - 1, "VolumeLength a sector short");
    boot_field(c, 72, 8, UINT64_MAX, "VolumeLength all ones");
    boot_field(c, 80, 4, 0, "FatOffset 0");
    boot_field(c, 80, 4, 23, "FatOffset inside the boot regions");
    boot_field(c, 80, 4, heap - fat_len * c->im->fats + 1, "FAT running into the heap");
    boot_field(c, 80, 4, 0xffffffffu, "FatOffset all ones");
    boot_field(c, 84, 4, 0, "FatLength 0");
    boot_field(c, 84, 4, ((count + 2) * 4 - 1) >> c->im->sec_shift, "FatLength too short for the clusters");
    boot_field(c, 84, 4, 0xffffffffu, "FatLength all ones");
    boot_field(c, 88, 4, fat_off + fat_len * c->im->fats - 1, "heap inside the FAT");
    boot_field(c, 88, 4, 0, "ClusterHeapOffset 0");
    boot_field(c, 88, 4, (uint32_t)vol, "heap at the volume's end");
    boot_field(c, 88, 4, 0xffffffffu, "ClusterHeapOffset all ones");
    boot_field(c, 92, 4, 0, "no clusters");
    boot_field(c, 92, 4, (uint32_t)((vol - heap) >> main_[109]) + 1, "a cluster more than fits");
    boot_field(c, 92, 4, 0xffffffffu, "ClusterCount all ones");
    boot_field(c, 96, 4, 0, "root at cluster 0");
    boot_field(c, 96, 4, 1, "root at cluster 1");
    boot_field(c, 96, 4, count + 2, "root past the last cluster");
    boot_field(c, 96, 4, 0xffffffffu, "root all ones");
    /* the root in the volume's last cluster: as good as any */
    for (int k = 0; k < 2; k++)
        put32(k ? backup + 96 : main_ + 96, count + 1), fix_boot(c, k);
    CHECKF((r = open_card(c)) == 0 && g_fs.root == count + 1, "%s: root in the last cluster: %d", n, r);
    restore(c);
}

static int count_names(void *ctx, const uint16_t *name, unsigned len, const struct exfat_file *f)
{
    (void)name, (void)f;
    *(unsigned *)ctx += len != 0;
    return 0;
}

/* a FAT entry or a set's field changed, and what the named call then gives */
static void want_result(struct card *c, const char *path, int want, const char *what)
{
    count_from_here(c);
    int r = fetch(c, path);
    CHECKF(r == want, "%s: %s: %s gave %d, not %d", c->im->name, what, path, r, want);
    CHECKF(c->sectors_read < c->sectors, "%s: %s: %lu sectors read", c->im->name, what, c->sectors_read);
    restore(c);
}

static void damaged_files(struct card *c)
{
    const char *n = c->im->name;
    struct exfat_file a, d, root, many;
    uint32_t cl = c->im->cluster;
    int r = open_card(c);
    CHECK(r == 0);
    if (r || exfat_find(&g_fs, "/frag/a.bin", &a) || exfat_find(&g_fs, "/frag", &d) ||
        exfat_find(&g_fs, "/", &root) || exfat_find(&g_fs, "/many", &many)) {
        CHECKF(0, "%s: /frag/a.bin, /many not found", n);
        return;
    }
    uint32_t second = get32(fat_entry(c, a.first));

    /* the FAT: a chain that goes round, entries that aren't clusters, a chain too short */
    put32(fat_entry(c, a.first), a.first);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "chain back to itself");
    put32(fat_entry(c, second), a.first);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "chain back to its start");
    uint32_t nclu = (uint32_t)((a.size + cl - 1) / cl), third = 0, at = a.first;
    for (uint32_t i = 0; i < nclu - 2; i++) {
        if (i == 2)
            third = at;
        if (i == 3) {
            put32(fat_entry(c, at), third);
            want_result(c, "/frag/a.bin", EXFAT_E_BAD, "chain's 4th cluster back to its 3rd");
        }
        at = get32(fat_entry(c, at));
    }
    /* joined to itself one cluster before its end: the walk is over before
     * it has gone round, and nothing says the last cluster is the wrong one
     * (exfat.c says so; the kernel image has its own CRC) */
    put32(fat_entry(c, at), third);
    count_from_here(c);
    r = fetch(c, "/frag/a.bin");
    CHECKF(r == -101 || r == EXFAT_E_BAD, "%s: chain's last link back to its 3rd cluster: %d", n, r);
    restore(c);
    static const uint32_t not_clusters[] = {0, 1, 0xfffffff7u, 0xfffffff6u, 0x12345678u, 0x80000000u};
    for (unsigned i = 0; i < sizeof not_clusters / sizeof not_clusters[0]; i++) {
        put32(fat_entry(c, second), not_clusters[i]);
        want_result(c, "/frag/a.bin", EXFAT_E_BAD, "FAT entry not a cluster");
    }
    put32(fat_entry(c, second), c->clusters + 2);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "FAT entry one past the last cluster");
    put32(fat_entry(c, second), 0xffffffffu);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "chain ends before the file does");
    put32(fat_entry(c, second), 0xfffffff8u);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "chain ends (0xFFFFFFF8) before the file does");
    /* (what's before the damage still reads) */
    put32(fat_entry(c, second), 0);
    uint8_t *buf = malloc(cl), *want = expected("/frag/a.bin", cl, cl);
    CHECK(open_card(c) == 0 && exfat_read(&g_fs, &a, 0, buf, cl) == (int32_t)cl && !memcmp(buf, want, cl));
    free(buf);
    free(want);
    restore(c);
    /* the last cluster's entry is the end mark, and one cluster past the file isn't asked for */
    put32(fat_entry(c, c->clusters + 1), 0xffffffffu);
    want_result(c, "/frag/a.bin", 0, "FAT's last entry changed");

    /* folders that go round: the chained one (where /many is), and the root with no end marker */
    if (!(many.flags & EXFAT_F_CONTIG)) {
        put32(fat_entry(c, many.first), many.first);
        want_result(c, "/many/last-one.txt", EXFAT_E_BAD, "/many's chain back to itself");
        /* (a folder has a size: a chain that goes round is only followed that far) */
        uint32_t next = get32(fat_entry(c, many.first));
        put32(fat_entry(c, next), many.first);
        want_result(c, "/many/nope", many.size >= 4ull * cl ? EXFAT_E_BAD : EXFAT_E_NOENT, "/many's chain back to its start");
        put32(fat_entry(c, next), many.first);
        put64(find_set(c, &root, "many") + 32 + 24, 2ull * cl), put64(find_set(c, &root, "many") + 32 + 8, 2ull * cl);
        fix_set(find_set(c, &root, "many"));
        want_result(c, "/many/nope", EXFAT_E_NOENT, "/many's chain back to its start, its size two clusters");
        put32(fat_entry(c, many.first), 1);
        want_result(c, "/many/last-one.txt", EXFAT_E_BAD, "/many's chain to cluster 1");
        put32(fat_entry(c, many.first), 0xffffffffu);
        want_result(c, "/many/last-one.txt", EXFAT_E_NOENT, "/many's chain cut short");
    }
    for (uint32_t e = 0; e < cl; e += 32)   /* (every unused entry of the root's cluster: a deleted one) */
        if (!cluster(c, c->root)[e])
            cluster(c, c->root)[e] = 0x05;
    put32(fat_entry(c, c->root), c->root);
    want_result(c, "/nope", EXFAT_E_BAD, "the root's chain back to itself");
    for (uint32_t e = 0; e < cl; e += 32)
        if (!cluster(c, c->root)[e])
            cluster(c, c->root)[e] = 0x05;
    put32(fat_entry(c, c->root), c->root);
    want_result(c, "/uImage", 0, "the root going round, a file before the loop");
    /* the root's chain ended by 0xFFFFFFF8 (the end, as much as 0xFFFFFFFF) and no end marker */
    static const uint32_t ends[] = {0xfffffff8u, 0xfffffffeu, 0xffffffffu};
    for (unsigned i = 0; i < 3; i++) {
        for (uint32_t e = 0; e < cl; e += 32)
            if (!cluster(c, c->root)[e])
                cluster(c, c->root)[e] = 0x05;
        put32(fat_entry(c, c->root), ends[i]);
        want_result(c, "/uImage", 0, "the root's chain ended in its first cluster");
        for (uint32_t e = 0; e < cl; e += 32)
            if (!cluster(c, c->root)[e])
                cluster(c, c->root)[e] = 0x05;
        put32(fat_entry(c, c->root), ends[i]);
        want_result(c, "/no-such-file-anywhere", EXFAT_E_NOENT, "the root's chain ended in its first cluster, a file not in it");
    }

    /* a set whose checksum is wrong isn't there; the ones around it are */
    uint8_t *set = find_set(c, &d, "a.bin");
    CHECKF(set != NULL, "%s: /frag/a.bin's set not found by the test", n);
    if (!set)
        return;
    set[64 + 2] ^= 0x20;                    /* ("a.bin" becomes "A.bin": the same name to exFAT, another sum) */
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a name entry changed");
    set[64 + 2] ^= 0x20;
    fix_set(set);
    want_result(c, "/frag/a.bin", 0, "a name entry changed, checksum made right");
    set[8] ^= 1;                            /* (a time stamp) */
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "the File entry changed");
    set[2] ^= 1;
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "SetChecksum changed");
    set[32 + 24] ^= 1;
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "DataLength changed");
    set[2] ^= 1;
    want_result(c, "/frag/b.bin", 0, "the set before it torn");
    /* counts that don't fit the entries */
    set[1] = 1;
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "SecondaryCount 1");
    set[1] = 1, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "SecondaryCount 1, checksum right");
    set[1] = 0, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "SecondaryCount 0");
    set[1] = 9;
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "SecondaryCount 9");
    set[1] = 9;                             /* (it runs into the next set, which is still found) */
    want_result(c, "/frag/b.bin", 0, "SecondaryCount 9 in the set before");
    set[1] = 255;
    want_result(c, "/frag/b.bin", 0, "SecondaryCount 255 in the set before");
    set[32 + 3] = 0, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "NameLength 0");
    set[32 + 3] = 16, fix_set(set);         /* (two name entries needed, one there: not there under any name) */
    unsigned before = 0, after = 0;
    CHECK(open_card(c) == 0 && exfat_list(&g_fs, &d, count_names, &after) == 0);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "NameLength 16 with one name entry");
    CHECK(open_card(c) == 0 && exfat_list(&g_fs, &d, count_names, &before) == 0);
    CHECKF(after + 1 == before, "%s: NameLength 16 with one name entry: %u entries listed of %u", n, after, before);
    /* the name's units against the path's bytes: not Latin-1, not anything but ASCII */
    put16(set + 64 + 2, 0xe9), fix_set(set);
    want_result(c, "/frag/\xe9.bin", EXFAT_E_NOENT, "a name with U+00E9, asked for by the byte E9");
    put16(set + 64 + 2, 0x80), fix_set(set);
    want_result(c, "/frag/\x80.bin", EXFAT_E_NOENT, "a name with U+0080, asked for by the byte 80");
    put16(set + 64 + 2, 0x161), fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a name with U+0161, asked for as a");
    put16(set + 64 + 2, 'A'), put16(set + 64 + 4, '['), fix_set(set);        /* ("A[bin": only letters have two cases) */
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/a[BIN", &a) == 0 && exfat_find(&g_fs, "/frag/a{bin", &a) == EXFAT_E_NOENT &&
          exfat_find(&g_fs, "/frag/a.bin", &a) == EXFAT_E_NOENT);
    restore(c);
    put16(set + 64 + 2, '@'), put16(set + 64 + 4, '`'), fix_set(set);        /* (the characters next to A-Z and a-z) */
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/@`bin", &a) == 0 && exfat_find(&g_fs, "/frag/`@bin", &a) == EXFAT_E_NOENT);
    restore(c);
    put16(set + 64 + 2, 'Z'), put16(set + 64 + 4, 'z'), fix_set(set);
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/zZBIN", &a) == 0 && exfat_find(&g_fs, "/frag/Z{bin", &a) == EXFAT_E_NOENT);
    restore(c);
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/a.bin", &a) == 0);
    /* an entry of another kind with a File entry's count, a stream and a name after it: not a file */
    set[0] = 0x81, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "an allocation bitmap entry where the File entry was");
    set[0] = 0xa0, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a benign primary where the File entry was");
    set[32 + 3] = 255, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "NameLength 255 with one name entry");
    set[32] = 0xc1, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "no Stream Extension entry");
    set[64] = 0xc0, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "no File Name entry");
    set[64] = 0x41, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "the name entry not in use");
    set[0] = 0x05;
    want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "the File entry not in use");
    set[0] = 0x00;                          /* (the folder ends there: nothing after it is seen) */
    want_result(c, "/frag/b.bin", EXFAT_E_NOENT, "an end marker before it");

    /* after the name: a vendor's entry (a benign secondary) belongs to the
     * set, one more name entry is let pass as Linux lets it, and a critical
     * secondary nobody knows makes the set one not to be read. (Where the
     * entry after a.bin's is a deleted one to write these over.) */
    if (!(set[96] & 0x80)) {
        /* a deleted entry between the stream and the name: torn, though the
         * three entries still sum to the checksum */
        memcpy(set + 96, set + 64, 32), set[64] = 0x05;
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a deleted entry inside the set");
        static const uint8_t extra[] = {0xe0, 0xe1, 0xff, 0xc1};
        for (unsigned i = 0; i < sizeof extra; i++) {
            set[1] = 3, set[96] = extra[i], fix_set(set);
            want_result(c, "/frag/a.bin", 0, "a benign secondary or a spare name entry after the name");
        }
        set[1] = 3, set[96] = 0xe0, fix_set(set);
        want_result(c, "/frag/b.bin", 0, "a benign secondary in the set before");
        set[1] = 3, set[96] = 0xe0, fix_set(set), set[100] ^= 1;
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a benign secondary changed after the checksum");
        set[1] = 3, set[96] = 0xc2, fix_set(set);
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a critical secondary of an unknown kind");
        set[1] = 3, set[96] = 0xc0, fix_set(set);
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a second Stream Extension");
        set[1] = 3, set[96] = 0x85, fix_set(set);
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a File entry inside the set");
    } else {
        CHECKF(c->im->fill, "%s: no deleted entry after /frag/a.bin's set", n);
    }

    /* a whole set that says what the volume can't hold: EXFAT_E_BAD for that file only */
    put64(set + 32 + 24, ((uint64_t)c->clusters << g_fs.clus_shift) + 1), fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "DataLength past the volume");
    put64(set + 32 + 24, UINT64_MAX), fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "DataLength all ones");
    put64(set + 32 + 24, UINT64_MAX), fix_set(set);
    want_result(c, "/frag/b.bin", 0, "DataLength all ones in the set before");
    struct exfat_file x;
    put64(set + 32 + 8, a.size + 1), fix_set(set);
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/a.bin", &x) == EXFAT_E_BAD);      /* (said by find already) */
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "ValidDataLength past DataLength");
    static const uint32_t firsts[] = {0, 1, 0xffffffffu, 0xfffffff7u};
    for (unsigned i = 0; i < sizeof firsts / sizeof firsts[0]; i++) {
        put32(set + 32 + 20, firsts[i]), fix_set(set);
        CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/a.bin", &x) == EXFAT_E_BAD);
        want_result(c, "/frag/a.bin", EXFAT_E_BAD, "FirstCluster not a cluster");
    }
    put32(set + 32 + 20, c->clusters + 1), put64(set + 32 + 24, cl), put64(set + 32 + 8, cl), fix_set(set);
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/a.bin", &x) == 0 && x.first == c->clusters + 1);
    restore(c);
    put32(set + 32 + 20, c->clusters + 2), fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "FirstCluster one past the last");
    put32(set + 32 + 20, c->clusters + 1), set[32 + 1] = 3, fix_set(set);
    want_result(c, "/frag/a.bin", EXFAT_E_BAD, "a contiguous file running past the last cluster");
    /* ValidDataLength 0, and in the first cluster: zeros after it (fetch compares) */
    put64(set + 32 + 8, 0), fix_set(set);
    want_result(c, "/frag/a.bin", 0, "ValidDataLength 0");
    put64(set + 32 + 8, 700), fix_set(set);
    want_result(c, "/frag/a.bin", 0, "ValidDataLength 700");
    /* no clusters at all (AllocationPossible clear): an empty file, whatever the other fields say */
    set[32 + 1] = 0, fix_set(set);
    CHECK(open_card(c) == 0 && exfat_find(&g_fs, "/frag/a.bin", &a) == 0 && exfat_size(&a) == 0 && a.first == 0);
    restore(c);

    /* a folder's set: its first cluster out of range, and a file where a folder is asked */
    set = find_set(c, &root, "frag");
    CHECKF(set != NULL || cl == 512, "%s: /frag's set not found by the test", n);    /* (16 entries a cluster: it may lie across two) */
    if (set) {
        put32(set + 32 + 20, c->clusters + 2), fix_set(set);
        want_result(c, "/frag/a.bin", EXFAT_E_BAD, "a folder's FirstCluster past the last");
        put16(set + 4, get32(set + 4) & 0xffef), fix_set(set);
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a folder marked as a file");
        /* a folder as large as the volume, and chained where its FAT entries were never written:
         * what's in its first cluster is found, what isn't is EXFAT_E_BAD at the first FAT entry */
        put64(set + 32 + 24, (uint64_t)c->clusters << g_fs.clus_shift), set[32 + 1] = 1, fix_set(set);
        want_result(c, "/frag/a.bin", 0, "a folder the volume's size");
        put64(set + 32 + 24, (uint64_t)c->clusters << g_fs.clus_shift), set[32 + 1] = 1, fix_set(set);
        for (uint32_t e = 0; e < cl; e += 32)                    /* (no end marker in its cluster) */
            if (!cluster(c, d.first)[e])
                cluster(c, d.first)[e] = 0x05;
        want_result(c, "/frag/nope", get32(fat_entry(c, d.first)) == 0xffffffffu ? EXFAT_E_NOENT : EXFAT_E_BAD,
                    "a folder the volume's size, something not in it");
        put64(set + 32 + 24, 0), fix_set(set);
        want_result(c, "/frag/a.bin", EXFAT_E_NOENT, "a folder of no bytes");
    }

    /* a card cut short: what's before the cut reads, the rest is EXFAT_E_IO */
    c->fail_from = 0;
    want_result(c, "/uImage", EXFAT_E_IO, "no sector readable");
    c->fail_from = c->base + 1;
    want_result(c, "/uImage", EXFAT_E_IO, "only the boot sector readable");
    c->fail_from = c->fat;
    want_result(c, "/frag/a.bin", EXFAT_E_IO, "cut before the FAT");
    c->fail_from = c->heap + (uint64_t)(c->root - 2) * (cl / 512);
    want_result(c, "/uImage", EXFAT_E_IO, "cut before the root folder");
    if (open_card(c) == 0 && exfat_find(&g_fs, "/uImage", &a) == 0) {
        uint64_t mid = c->heap + (uint64_t)(a.first - 2) * (cl / 512) + c->im->big / 1024;
        c->fail_from = mid;
        want_result(c, "/uImage", EXFAT_E_IO, "cut in the middle of /uImage");
        c->fail_from = mid;
        buf = malloc(4096), want = expected("/uImage", 4096, 4096);
        CHECK(open_card(c) == 0 && exfat_read(&g_fs, &a, 0, buf, 4096) == 4096 && !memcmp(buf, want, 4096));
        CHECK(exfat_read(&g_fs, &a, c->im->big - 4096, buf, 4096) == EXFAT_E_IO);
        free(buf);
        free(want);
        restore(c);
    }
    /* every single read failing in turn, from the open to the file's end:
     * each time EXFAT_E_IO or, when the backup boot region covers for it, right */
    count_from_here(c);
    CHECK(open_card(c) == 0);
    /* (the backup covers for the main boot region's reads after the one that
     * found it: all an open's but the table's and that one) */
    long covered = (long)c->reads - (c->im->table == 0 ? 1 : c->im->table == 1 ? 2 : 4);
    count_from_here(c);
    CHECK(fetch(c, "/frag/b.bin") == 0);
    long reads = (long)c->reads;
    int ok = 0, io = 0, other = 0;
    for (long nth = 1; nth <= reads; nth++) {
        c->fail_nth = nth;
        r = fetch(c, "/frag/b.bin");
        ok += r == 0, io += r == EXFAT_E_IO, other += r != 0 && r != EXFAT_E_IO;
        c->fail_nth = 0;
    }
    CHECKF(!other && ok == covered && covered >= 3 && io == reads - covered,
           "%s: one read in %ld failing: %d right (%ld covered by the backup), %d EXFAT_E_IO, %d other", n, reads, ok,
           covered, io, other);

    /* made by hand, not by exfat_find: read all the same, or refused */
    CHECK(open_card(c) == 0);
    buf = malloc(8192);
    struct exfat_file h = {8192, 8192, 0, 0};
    CHECK(exfat_read(&g_fs, &h, 0, buf, 8192) == EXFAT_E_BAD);
    h.first = c->clusters + 2;
    CHECK(exfat_read(&g_fs, &h, 0, buf, 8192) == EXFAT_E_BAD);
    h.first = c->clusters + 1, h.flags = EXFAT_F_CONTIG, h.size = h.valid = 2ull * cl;
    CHECK(exfat_read(&g_fs, &h, cl, buf, 1) == EXFAT_E_BAD);
    CHECK(exfat_read(&g_fs, &h, cl - 1, buf, 1) == 1);           /* (the volume's last byte) */
    h.first = 2, h.size = h.valid = (uint64_t)c->clusters * cl;  /* (a file of every cluster there is) */
    CHECK(exfat_read(&g_fs, &h, h.size - 3, buf, 100) == 3 && exfat_read(&g_fs, &h, h.size, buf, 100) == 0);
    h.size = h.valid = (uint64_t)c->clusters * cl + 1;
    CHECK(exfat_read(&g_fs, &h, 0, buf, 1) == EXFAT_E_BAD);
    h.flags = 0;
    h.size = UINT64_MAX, h.valid = 1;
    CHECK(exfat_read(&g_fs, &h, 0, buf, 1) == EXFAT_E_BAD);
    h.size = 100, h.valid = 101, h.first = 2;
    CHECK(exfat_read(&g_fs, &h, 0, buf, 1) == EXFAT_E_BAD);
    CHECK(exfat_read(NULL, &h, 0, buf, 1) == EXFAT_E_INVAL && exfat_read(&g_fs, NULL, 0, buf, 1) == EXFAT_E_INVAL);
    h.size = h.valid = 100;
    CHECK(exfat_read(&g_fs, &h, 0, NULL, 1) == EXFAT_E_INVAL && exfat_read(&g_fs, &h, 0, NULL, 0) == 0);
    struct exfat_file hd = {cl, cl, 0xffffffffu, EXFAT_F_DIR};
    CHECK(exfat_list(&g_fs, &hd, list_one, NULL) == EXFAT_E_BAD);
    hd.first = c->clusters + 2;
    CHECK(exfat_list(&g_fs, &hd, list_one, NULL) == EXFAT_E_BAD);
    hd.first = c->clusters + 1, hd.size = 2ull * cl, hd.flags |= EXFAT_F_CONTIG;      /* (its second cluster past the last) */
    memset(cluster(c, hd.first), 0x05, cl);
    CHECK(open_card(c) == 0 && exfat_list(&g_fs, &hd, list_one, NULL) == EXFAT_E_BAD);
    restore(c);
    CHECK(open_card(c) == 0);
    hd.size = 0;
    CHECK(exfat_list(&g_fs, &hd, list_one, NULL) == 0);
    CHECK(exfat_list(&g_fs, &hd, NULL, NULL) == EXFAT_E_INVAL && exfat_list(&g_fs, NULL, list_one, NULL) == EXFAT_E_INVAL &&
          exfat_list(NULL, &hd, list_one, NULL) == EXFAT_E_INVAL);
    CHECK(exfat_find(&g_fs, NULL, &h) == EXFAT_E_INVAL && exfat_find(&g_fs, "/", NULL) == EXFAT_E_INVAL &&
          exfat_find(NULL, "/", &h) == EXFAT_E_INVAL);
    CHECK(exfat_open(NULL, card_read, c) == EXFAT_E_INVAL && exfat_open(&g_fs, NULL, c) == EXFAT_E_INVAL);
    CHECK(exfat_find(&g_fs, "/", &h) == EXFAT_E_INVAL);          /* (that open failed: the volume is closed) */
    c->fail_from = 0;
    CHECK(open_card(c) == EXFAT_E_IO && exfat_find(&g_fs, "/", &h) == EXFAT_E_INVAL);
    CHECK(exfat_read(&g_fs, &h, 0, buf, 1) == EXFAT_E_INVAL && exfat_list(&g_fs, &root, list_one, NULL) == EXFAT_E_INVAL);
    restore(c);
    free(buf);
    CHECKF(!c->odd, "%s: %lu reads of no sector or of more than %d", n, c->odd, EXFAT_RUN_SECTORS);
}

/* The second FAT (whole-512 has two, kept the same by macOS): VolumeFlags'
 * ActiveFat says which is read. Each one wrecked in turn shows it. */
static void two_fats(struct card *c)
{
    const char *n = c->im->name;
    uint8_t *b = c->img + c->base * 512, *first = c->img + c->fat * 512;
    size_t bytes = (size_t)c->fat_sectors * 512;
    int r;
    CHECKF(!memcmp(first, first + bytes, bytes), "%s: the two FATs differ", n);
    memset(first + bytes, 0x5a, bytes);
    CHECKF((r = fetch(c, "/frag/a.bin")) == 0, "%s: second FAT wrecked, the first active: %d", n, r);
    b[106] |= 1;
    CHECKF((r = fetch(c, "/frag/a.bin")) == EXFAT_E_BAD, "%s: second FAT wrecked and active: %d", n, r);
    restore(c);
    memset(first, 0x5a, bytes);
    CHECKF((r = fetch(c, "/frag/a.bin")) == EXFAT_E_BAD, "%s: first FAT wrecked and active: %d", n, r);
    b[106] |= 1;
    CHECKF((r = fetch(c, "/frag/a.bin")) == 0, "%s: first FAT wrecked, the second active: %d", n, r);
    CHECKF((r = fetch(c, "/many/last-one.txt")) == 0, "%s: a chained folder by the second FAT: %d", n, r);
    restore(c);
}

/* ---- partition tables ---- */

static const uint8_t BASIC[16] = {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
                                  0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};
static const uint8_t ESP[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
                                0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};

static void mbr_entry(struct card *c, int i, int type, uint32_t start)
{
    uint8_t *e = c->img + 446 + 16 * i;
    memset(e, 0, 16);
    e[4] = (uint8_t)type;
    put32(e + 8, start);
    put32(e + 12, 1000);
}

static void gpt_entry(struct card *c, int i, const uint8_t *type, uint64_t start)
{
    uint8_t *e = c->img + 2 * 512 + 128 * i;
    memset(e, 0, 128);
    memcpy(e, type, 16);
    put64(e + 32, start);
    put64(e + 40, start + 999);
}

static void tables_mbr(struct card *c)
{
    const char *n = c->im->name;
    uint32_t at = (uint32_t)c->base;
    int r;
    /* the entry moved: second, last, after an extended one and an unused one */
    mbr_entry(c, 0, 0, 0), mbr_entry(c, 1, 0x07, at);
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0, "%s: exFAT in the second entry: %d", n, r);
    restore(c);
    mbr_entry(c, 0, 0x05, 3), mbr_entry(c, 1, 0x0f, 5), mbr_entry(c, 2, 0, 9), mbr_entry(c, 3, 0x0c, at);
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0 && g_fs.base == at, "%s: exFAT in the last entry: %d", n, r);
    restore(c);
    /* the partition's type isn't what decides */
    mbr_entry(c, 0, 0x83, at);
    CHECKF((r = open_card(c)) == 0, "%s: type 0x83 holding exFAT: %d", n, r);
    restore(c);
    /* partitions before it that are something else, or out of reach */
    mbr_entry(c, 0, 0x0c, 9), mbr_entry(c, 1, 0x07, (uint32_t)c->sectors + 5), mbr_entry(c, 2, 0x07, at);
    CHECKF((r = open_card(c)) == 0 && g_fs.base == at, "%s: after FAT and an unreadable one: %d", n, r);
    restore(c);
    /* none: no entry, an extended one only, the table's signature gone */
    mbr_entry(c, 0, 0, at);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: entry unused: %d", n, r);
    mbr_entry(c, 0, 0x05, at);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: an extended partition: %d", n, r);
    mbr_entry(c, 0, 0x0f, at);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: an extended partition (LBA): %d", n, r);
    mbr_entry(c, 0, 0x07, at), c->img[446] = 0x80;
    CHECKF((r = open_card(c)) == 0, "%s: a partition marked active: %d", n, r);
    c->img[446] = 0x01;                     /* (not a table's entry: 0x00 or 0x80 starts one) */
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: an entry starting 0x01: %d", n, r);
    mbr_entry(c, 0, 0x07, 0);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: a partition at sector 0: %d", n, r);
    restore(c);
    c->img[511] = 0;
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: no 55 AA: %d", n, r);
    restore(c);
    mbr_entry(c, 0, 0x07, 7);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: a partition that isn't exFAT: %d", n, r);
    mbr_entry(c, 0, 0x07, (uint32_t)c->sectors + 5);
    CHECKF((r = open_card(c)) == EXFAT_E_IO, "%s: a partition past the card's end: %d", n, r);
    restore(c);
    /* one that says exFAT and isn't sound, then: nothing (EXFAT_E_BAD), or
     * the good one. The broken one: this volume's first sector alone, put
     * in /uImage's clusters (nothing else is there to overwrite). */
    struct exfat_file u;
    if (open_card(c) == 0 && exfat_find(&g_fs, "/uImage", &u) == 0) {
        uint32_t spare = (uint32_t)(c->heap + (uint64_t)(u.first - 2) * (c->im->cluster / 512) + 64);
        memcpy(c->img + (uint64_t)spare * 512, c->img + c->base * 512, 512);
        mbr_entry(c, 0, 0x07, spare), mbr_entry(c, 1, 0x07, at);
        CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0 && g_fs.base == at, "%s: a broken exFAT, then the good one: %d", n, r);
        mbr_entry(c, 1, 0x0c, 9);
        CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: a broken exFAT and a FAT: %d", n, r);
        mbr_entry(c, 2, 0x07, (uint32_t)c->sectors + 5);
        CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: a broken exFAT and an unreadable one: %d", n, r);
        restore(c);
    }
}

static void tables_gpt(struct card *c)
{
    const char *n = c->im->name;
    uint8_t *h = c->img + 512, *e0 = c->img + 1024;
    uint64_t at = c->base;
    int r;
    CHECKF(get64(h + 72) == 2 && get32(h + 84) == 128 && !memcmp(e0, BASIC, 16) && get64(e0 + 32) == at,
           "%s: not the GPT the test expects", n);
    /* as a Mac's Disk Utility makes a card: the EFI system partition first */
    gpt_entry(c, 0, ESP, 40), gpt_entry(c, 1, BASIC, at);
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0 && g_fs.base == at, "%s: EFI, then exFAT: %d", n, r);
    restore(c);
    /* in the entries' second sector, after basic data partitions that aren't exFAT */
    gpt_entry(c, 0, BASIC, 40), gpt_entry(c, 1, BASIC, 50), gpt_entry(c, 6, BASIC, at);
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0, "%s: the seventh entry: %d", n, r);
    restore(c);
    /* 512-byte entries: one a sector */
    put32(h + 84, 512);
    memset(e0, 0, 128);
    memcpy(c->img + 3 * 512, c->orig + 1024, 128);
    CHECKF((r = open_card(c)) == 0, "%s: entries of 512 bytes, the second: %d", n, r);
    restore(c);
    put32(h + 84, 256);                     /* (and of 256: two a sector) */
    memset(e0, 0, 128);
    memcpy(c->img + 3 * 512 + 256, c->orig + 1024, 128);
    CHECKF((r = open_card(c)) == 0, "%s: entries of 256 bytes, the fourth: %d", n, r);
    restore(c);
    /* one that says exFAT and isn't sound (this volume's first sector
     * alone, where the card has nothing): EXFAT_E_BAD if nothing after it
     * opens, whatever else fails after it */
    memcpy(c->img + 100 * 512, c->img + at * 512, 512);
    gpt_entry(c, 0, BASIC, 100), gpt_entry(c, 1, BASIC, c->sectors + 9), gpt_entry(c, 2, BASIC, 60);
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: a broken exFAT, an unreadable one, another: %d", n, r);
    gpt_entry(c, 3, BASIC, at);
    CHECKF((r = fetch(c, "/linux_cmdline.txt")) == 0 && g_fs.base == at, "%s: a broken exFAT, then the good one: %d", n, r);
    restore(c);
    /* not taken: another type, a flag set (Rockbox skips both), no entry, a start that can't be */
    memcpy(e0, ESP, 16);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: exFAT in an EFI-type entry: %d", n, r);
    restore(c);
    e0[48] = 1;
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: an entry with a flag: %d", n, r);
    restore(c);
    memset(e0, 0, 128);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: no entry: %d", n, r);
    gpt_entry(c, 0, BASIC, 33);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: a partition inside the table: %d", n, r);
    memcpy(c->img + 33 * 512, c->img + at * 512, 512), memcpy(c->img + 34 * 512, c->img + at * 512, 512);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: a partition inside the table that says exFAT: %d", n, r);
    gpt_entry(c, 0, BASIC, 34);             /* (the first sector after the table: tried, and it isn't sound) */
    CHECKF((r = open_card(c)) == EXFAT_E_BAD, "%s: a broken exFAT at sector 34: %d", n, r);
    restore(c);
    gpt_entry(c, 0, BASIC, 1ull << 41);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: a partition past any card: %d", n, r);
    gpt_entry(c, 0, BASIC, c->sectors + 9);
    CHECKF((r = open_card(c)) == EXFAT_E_IO, "%s: a partition past the card's end: %d", n, r);
    restore(c);
    /* more entries than are looked at: the 9th basic data one isn't tried */
    for (int i = 0; i < 8; i++)
        gpt_entry(c, i, BASIC, 40 + (uint64_t)i);
    gpt_entry(c, 8, BASIC, at);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: the ninth basic data partition: %d", n, r);
    gpt_entry(c, 3, ESP, 44);
    CHECKF((r = open_card(c)) == 0, "%s: the eighth basic data partition: %d", n, r);
    restore(c);
    /* a header that isn't one */
    h[0] = 'e';
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: no EFI PART: %d", n, r);
    restore(c);
    put32(h + 84, 96);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: entries of 96 bytes: %d", n, r);
    put32(h + 84, 0);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: entries of 0 bytes: %d", n, r);
    restore(c);
    put64(h + 72, c->sectors + 3);
    CHECKF((r = open_card(c)) == EXFAT_E_IO, "%s: entries past the card's end: %d", n, r);
    put64(h + 72, UINT64_MAX);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: entries at all ones: %d", n, r);
    put64(h + 72, 0);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: entries at 0: %d", n, r);
    restore(c);
    put32(h + 80, 0);
    CHECKF((r = open_card(c)) == EXFAT_E_NONE, "%s: no entries: %d", n, r);
    put32(h + 80, 0xffffffffu);
    CHECKF((r = open_card(c)) == 0, "%s: 4 billion entries: %d", n, r);
    restore(c);
    c->fail_from = 1;
    CHECKF((r = open_card(c)) == EXFAT_E_IO, "%s: the header unreadable: %d", n, r);
    restore(c);
}

/* ---- a folder with no end ---- */

/* A card that isn't in memory: 2 GB of 512-byte clusters, made up sector by
 * sector as it's asked for. The root folder's chain runs on from cluster to
 * cluster through the whole volume (to `chain_end`, where it has one), and
 * every cluster of it is full of deleted entries: no end marker, no loop,
 * nothing wrong with any one sector. Only the limit on a folder's size stops
 * the walk. One real file's set can be put in the root's cluster `deep`. */
struct endless {
    uint8_t boot[12 * 4096];                /* the boot region: 12 sectors of sec_bytes */
    unsigned sec_bytes;
    uint32_t fat_off, fat_len, heap, clusters;
    uint32_t chain_end;                     /* the root's last cluster (0: none) */
    uint32_t deep;                          /* the root's cluster number that holds /deep.bin (0: none) */
    uint8_t set[96];
    unsigned long reads, dir_reads;
};

static int endless_read(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    struct endless *v = ctx;
    uint8_t *out = buf;
    v->reads++;
    for (uint32_t k = 0; k < n; k++, lba++, out += 512) {
        if (lba * 512 < 24 * v->sec_bytes) {
            memcpy(out, v->boot + lba * 512 % (12 * v->sec_bytes), 512);
        } else if (lba >= v->fat_off && lba < v->fat_off + v->fat_len) {
            for (uint32_t j = 0; j < 128; j++) {
                uint32_t clu = (uint32_t)(lba - v->fat_off) * 128 + j;
                put32(out + 4 * j, clu < 2 || clu == v->chain_end ? 0xffffffffu : clu + 1);
            }
        } else if (lba >= v->heap && lba - v->heap < v->clusters) {
            v->dir_reads++;
            memset(out, 0x05, 512);
            if (v->deep && lba - v->heap == v->deep)
                memcpy(out + 64, v->set, 96);
        } else {
            memset(out, 0, 512);
        }
    }
    return 0;
}

/* the made-up card's boot region: these fields, and its checksum */
static void endless_boot(struct endless *v, unsigned sec_shift, unsigned spc_shift, uint64_t vol, uint32_t fat_off,
                         uint32_t fat_len, uint32_t heap, uint32_t count)
{
    uint8_t *b = v->boot;
    v->sec_bytes = 1u << sec_shift;
    memset(b, 0, sizeof v->boot);
    b[0] = 0xeb, b[1] = 0x76, b[2] = 0x90;
    memcpy(b + 3, "EXFAT   ", 8);
    put64(b + 72, vol);
    put32(b + 80, fat_off), put32(b + 84, fat_len), put32(b + 88, heap), put32(b + 92, count), put32(b + 96, 2);
    b[105] = 1, b[108] = (uint8_t)sec_shift, b[109] = (uint8_t)spc_shift, b[110] = 1, b[510] = 0x55, b[511] = 0xaa;
    uint32_t sum = 0;
    for (unsigned i = 0; i < 11 * v->sec_bytes; i++)
        if (i != 106 && i != 107 && i != 112)
            sum = (sum << 31 | sum >> 1) + b[i];
    for (unsigned i = 0; i < v->sec_bytes; i += 4)
        put32(b + 11 * v->sec_bytes + i, sum);
}

static void endless_folder(void)
{
    static struct endless v;
    static struct exfat fs;
    struct exfat_file f;
    v.fat_off = 128, v.fat_len = 32768, v.heap = 32896;
    v.clusters = (1u << 22) - v.heap;
    endless_boot(&v, 9, 0, 1u << 22, v.fat_off, v.fat_len, v.heap, v.clusters);

    /* no end: given up at 8 MB of folder (16384 clusters of 512 bytes), having read each once */
    int r = exfat_open(&fs, endless_read, &v);
    CHECKF(r == 0, "the made-up volume: open gave %d", r);
    if (r)
        return;
    double t = now();
    r = exfat_find(&fs, "/uImage", &f);
    t = now() - t;
    CHECKF(r == EXFAT_E_BAD && v.dir_reads == (8u << 20) / 512, "a root folder with no end: find gave %d after %lu of its clusters",
           r, v.dir_reads);
    printf("exfat_boot: a root folder with no end given up after %lu clusters, %lu reads, %.0f ms\n", v.dir_reads, v.reads, t * 1e3);
    /* an end to its chain: just a folder without the file */
    v.chain_end = 7000, v.dir_reads = 0;
    CHECK(exfat_open(&fs, endless_read, &v) == 0);
    CHECKF((r = exfat_find(&fs, "/uImage", &f)) == EXFAT_E_NOENT && v.dir_reads == 6999, "a root folder of 6999 clusters: %d after %lu",
           r, v.dir_reads);
    /* and a file far into it: found, and the walk stops there */
    memset(v.set, 0, sizeof v.set);
    v.set[0] = 0x85, v.set[1] = 2;
    v.set[32] = 0xc0, v.set[33] = 3, v.set[35] = 8;
    put64(v.set + 32 + 8, 1234), put32(v.set + 32 + 20, 100000), put64(v.set + 32 + 24, 1234);
    v.set[64] = 0xc1;
    for (int i = 0; i < 8; i++)
        v.set[66 + 2 * i] = (uint8_t)"deep.bin"[i];
    fix_set(v.set);
    v.deep = 6000 - 2, v.dir_reads = 0;
    CHECK(exfat_open(&fs, endless_read, &v) == 0);
    CHECKF((r = exfat_find(&fs, "/Deep.Bin", &f)) == 0 && exfat_size(&f) == 1234 && f.first == 100000 && (f.flags & EXFAT_F_CONTIG) &&
           v.dir_reads == 5999, "a file in a root folder's 5999th cluster: %d after %lu", r, v.dir_reads);
    /* the same on the way to a file in a folder: /deep.bin isn't one */
    CHECK(exfat_find(&fs, "/deep.bin/x", &f) == EXFAT_E_NOENT);
}

/* The boot sector's fields at the edges of what they may be: only numbers
 * (nothing but the boot region is read by an open). */
static void edges_of_geometry(void)
{
    static struct endless v;
    static struct exfat fs;
    static const struct {
        unsigned sec_shift, spc_shift;
        uint64_t vol;
        uint32_t fat_off, fat_len, heap, count;
        int want;
        const char *what;
    } t[] = {
        {9, 0, 24 + 1000 + 127998, 24, 1000, 1024, 127998, 0, "the FAT right after the boot regions, an entry for each cluster and no more"},
        {9, 0, 24 + 1000 + 127999, 24, 1000, 1024, 127999, EXFAT_E_BAD, "a cluster more than the FAT has entries for"},
        {9, 0, 23 + 1000 + 127998, 23, 1000, 1023, 127998, EXFAT_E_BAD, "the FAT a sector into the backup boot region"},
        {9, 0, 24 + (1ull << 25) + 0xfffffff5u, 24, 1u << 25, 24 + (1u << 25), 0xfffffff5u, 0, "as many clusters as exFAT has numbers for"},
        {9, 0, 24 + (1ull << 25) + 0xfffffff6u, 24, 1u << 25, 24 + (1u << 25), 0xfffffff6u, EXFAT_E_BAD, "one cluster more than that"},
        {9, 16, 2048 + 65536, 128, 128, 2048, 1, 0, "one cluster of 32 MB"},
        {9, 16, 2048 + 65535, 128, 128, 2048, 1, EXFAT_E_BAD, "one cluster of 32 MB, a sector short"},
        {9, 17, 2048 + 131072, 128, 128, 2048, 1, EXFAT_E_BAD, "a cluster of 64 MB"},
        {12, 13, 2048 + 8192 * 3, 128, 128, 2048, 3, 0, "4096-byte sectors, clusters of 32 MB"},
        {12, 14, 2048 + 16384 * 3, 128, 128, 2048, 3, EXFAT_E_BAD, "4096-byte sectors, clusters of 64 MB"},
        {9, 3, (1ull << 40) - 1, 128, 128, 2048, 5000, 0, "a volume a sector under 2^40"},
        {9, 3, 1ull << 40, 128, 128, 2048, 5000, EXFAT_E_BAD, "a volume of 2^40 sectors (the reader's own limit)"},
        {9, 3, 2048 + 8 * 5000, 128, 128, 128 + 128, 5000, 0, "the heap right after the FAT"},
        {9, 3, 2048 + 8 * 5000, 128, 128, 128 + 127, 5000, EXFAT_E_BAD, "the heap in the FAT's last sector"},
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        endless_boot(&v, t[i].sec_shift, t[i].spc_shift, t[i].vol, t[i].fat_off, t[i].fat_len, t[i].heap, t[i].count);
        int r = exfat_open(&fs, endless_read, &v);
        CHECKF(r == t[i].want, "%s: open gave %d, not %d", t[i].what, r, t[i].want);
    }
}

/* ---- damaged at random ---- */

struct region {
    uint64_t at;                            /* bytes into the image */
    uint32_t len;
    int kind;                               /* 0 tables and boot regions, 1 the FAT, 2 a folder's cluster */
};

#define REGIONS 64
#define UNDO    (256u << 10)

struct fuzz {
    struct card *c;
    struct region r[REGIONS];
    int n, n_boot;                          /* (the first n_boot are the tables and boot regions) */
    uint8_t undo[UNDO];                     /* (where, how many, the bytes) one after another */
    size_t undo_len;
    /* what the calls came to */
    long opens[6], finds[6], reads_ok, reads_short, reads_err[6], lists[6];
    double slowest;
    unsigned long most_sectors;
    const char *slowest_call, *most_call;
};

static void poke(struct fuzz *z, uint64_t at, const void *bytes, uint32_t len)
{
    if (at + len > z->c->sectors * 512 || z->undo_len + 12 + len > UNDO)
        return;
    memcpy(z->undo + z->undo_len, z->c->img + at, len);
    z->undo_len += len;
    memcpy(z->undo + z->undo_len, &at, 8);
    memcpy(z->undo + z->undo_len + 8, &len, 4);
    z->undo_len += 12;
    memcpy(z->c->img + at, bytes, len);
}

static void unpoke(struct fuzz *z)
{
    while (z->undo_len) {
        uint64_t at;
        uint32_t len;
        z->undo_len -= 12;
        memcpy(&at, z->undo + z->undo_len, 8);
        memcpy(&len, z->undo + z->undo_len + 8, 4);
        z->undo_len -= len;
        memcpy(z->c->img + at, z->undo + z->undo_len, len);
    }
}

static void add_region(struct fuzz *z, uint64_t at, uint64_t len, int kind)
{
    if (z->n < REGIONS && len)
        z->r[z->n++] = (struct region){at, (uint32_t)len, kind};
}

/* a folder's clusters (their first 8 KB: where its entries are) */
static void add_folder(struct fuzz *z, struct exfat *fs, const char *path)
{
    struct exfat_file d;
    struct card *c = z->c;
    if (exfat_find(fs, path, &d))
        return;
    uint32_t nth = 0;
    for (uint32_t clu = d.first; clu && nth < 6; clu = next_cluster(c, &d, clu, nth++)) {
        add_region(z, (uint64_t)(cluster(c, clu) - c->img), c->im->cluster < 8192 ? c->im->cluster : 8192, 2);
    }
}

static double g_t0;
static void call_begins(struct fuzz *z)
{
    count_from_here(z->c);
    g_t0 = now();
}

static void call_ends(struct fuzz *z, const char *what)
{
    double t = now() - g_t0;
    if (t > z->slowest)
        z->slowest = t, z->slowest_call = what;
    if (z->c->sectors_read > z->most_sectors)
        z->most_sectors = z->c->sectors_read, z->most_call = what;
}

static int kind_of(int r)
{
    return r >= 0 ? 0 : r >= -5 ? -r : 0;
}

static int count_entries(void *ctx, const uint16_t *name, unsigned len, const struct exfat_file *f)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < len; i++)
        sum += name[i];                     /* (every unit of the name read: the sanitizer sees a bad one) */
    *(unsigned *)ctx += sum + (unsigned)f->size;
    return 0;
}

static const uint32_t odd32[] = {0, 1, 2, 3, 0xffffffffu, 0xfffffff7u, 0xfffffff8u, 0x7fffffffu, 0x80000000u, 255, 256, 65536};

/* One damage: a bit, a byte, a 32-bit or 64-bit field given a value that
 * tests an edge, a folder entry copied over another or blanked, an entry's
 * type changed. Aligned as the fields are, half the time. */
static void damage(struct fuzz *z)
{
    struct card *c = z->c;
    /* (one damage in six to the tables and boot regions: they're few among
     * the regions. Here and below, never two rnd() in one expression where C
     * leaves their order open: the same damages whatever compiler built it) */
    unsigned among = (unsigned)(rnd() % 6 ? z->n : z->n_boot);
    const struct region *r = &z->r[rnd() % among];
    uint32_t at = rnd() % r->len;
    uint8_t b[32];
    uint32_t v;
    switch (rnd() % 8) {
    case 0:
        b[0] = c->img[r->at + at] ^ (uint8_t)(1u << rnd() % 8);
        poke(z, r->at + at, b, 1);
        break;
    case 1:
        b[0] = (uint8_t)rnd();
        poke(z, r->at + at, b, 1);
        break;
    case 2:
    case 3:
        /* a 32-bit value: an odd one, a cluster near the volume's ends, any
         * cluster, any number */
        v = rnd() % 4 == 0 ? odd32[rnd() % (sizeof odd32 / sizeof odd32[0])]
          : rnd() % 3 == 0 ? c->clusters + rnd() % 5
          : rnd() % 2 ? 2 + rnd() % c->clusters : rnd();
        put32(b, v);
        poke(z, r->at + (at & ~3u), b, 4);
        break;
    case 4:
        if (rnd() % 2) {
            uint64_t x = rnd();
            put64(b, x << (rnd() % 33));
        } else {
            put64(b, UINT64_MAX >> rnd() % 64);
        }
        poke(z, r->at + (at & ~7u), b, 8);
        break;
    case 5:
        if (r->kind == 2) {                 /* one entry over another */
            memcpy(b, c->img + r->at + (rnd() % r->len & ~31u), 32);
            poke(z, r->at + (at & ~31u), b, 32);
        } else {                            /* a FAT entry pointing a few clusters on, or back */
            put32(b, at / 4 + rnd() % 9 - 4);
            poke(z, r->at + (at & ~3u), b, 4);
        }
        break;
    case 6:
        if (r->kind == 2) {                 /* an entry's type */
            static const uint8_t types[] = {0x00, 0x05, 0x85, 0xc0, 0xc1, 0xe0, 0x81, 0x40, 0x41, 0xa0};
            b[0] = types[rnd() % sizeof types];
            poke(z, r->at + (at & ~31u), b, 1);
        } else {
            memset(b, (int)(rnd() % 2 * 255), 32);
            poke(z, r->at + (at & ~31u), b, 32);
        }
        break;
    default:
        if (r->kind == 2) {                 /* the counts of a set: SecondaryCount, NameLength, the flags */
            b[0] = (uint8_t)(rnd() % 4 ? rnd() % 20 : rnd());
            poke(z, r->at + (at & ~31u) + (rnd() % 2 ? 1 : 3), b, 1);
        } else {
            b[0] = (uint8_t)(rnd() % 32);
            poke(z, r->at + at, b, 1);
        }
        break;
    }
}

/* every set of the folder clusters made whole again (its checksum), so that
 * what the damage says gets past the checksum and is used */
static void fix_sets(struct fuzz *z)
{
    uint8_t set[32 * 256];
    for (int i = 0; i < z->n; i++) {
        const struct region *r = &z->r[i];
        if (r->kind != 2)
            continue;
        for (uint32_t e = 0; e + 32 <= r->len; e += 32) {
            const uint8_t *p = z->c->img + r->at + e;
            uint32_t n = 32u * (p[1] + 1u);
            if (p[0] != 0x85 || e + n > r->len)
                continue;
            memcpy(set, p, n);
            fix_set(set);
            if (memcmp(set + 2, p + 2, 2))
                poke(z, r->at + e + 2, set + 2, 2);
        }
    }
}

static void fix_boots(struct fuzz *z)
{
    struct card *c = z->c;
    unsigned bytes = 1u << c->im->sec_shift;
    uint8_t sums[4096];
    for (int backup = 0; backup < 2; backup++) {
        const uint8_t *r = c->img + c->base * 512 + (backup ? 12u * bytes : 0);
        uint32_t sum = 0;
        for (unsigned i = 0; i < 11 * bytes; i++)
            if (i != 106 && i != 107 && i != 112)
                sum = (sum << 31 | sum >> 1) + r[i];
        for (unsigned i = 0; i < bytes; i += 4)
            put32(sums + i, sum);
        poke(z, (uint64_t)(r - c->img) + 11 * bytes, sums, bytes);
    }
}

static const char *const fuzz_paths[] = {
    "/uImage", "/linux_cmdline.txt", "/fathom/boot-new", "/fathom/firmware", "/fathom/firmware/bcm43438.bin",
    "/frag/a.bin", "/frag/b.bin", "/many/last-one.txt", "/sizes/three-clusters", "/sparse.bin", "/nope", "/",
};

/* everything the boot would do with the card as it is now; nothing is
 * checked but that each call comes back, soon, and within its buffers */
static void exercise(struct fuzz *z)
{
    static struct exfat fs;
    struct card *c = z->c;
    struct exfat_file f;
    unsigned sum = 0;

    call_begins(z);
    int r = exfat_open(&fs, card_read, c);
    call_ends(z, "exfat_open");
    z->opens[kind_of(r)]++;
    if (r)
        return;
    for (unsigned p = 0; p < sizeof fuzz_paths / sizeof fuzz_paths[0]; p++) {
        call_begins(z);
        r = exfat_find(&fs, fuzz_paths[p], &f);
        call_ends(z, "exfat_find");
        z->finds[kind_of(r)]++;
        if (r)
            continue;
        if (exfat_is_dir(&f)) {
            call_begins(z);
            r = exfat_list(&fs, &f, count_entries, &sum);
            call_ends(z, "exfat_list");
            z->lists[kind_of(r)]++;
            continue;
        }
        /* its start, its end, and two places in it; then, now and again, all of a small one */
        uint64_t size = exfat_size(&f);
        for (int i = 0; i < 5; i++) {
            uint32_t len = i == 0 ? 4096 : i == 4 ? 300000 : rnd() % 70000 + 1;
            uint64_t off = i == 0 ? 0 : i == 1 && size > len ? size - len : 0;
            if (i > 1 && size) {
                uint64_t high = rnd();
                off = (high << 16 ^ rnd()) % size;
            }
            if (i == 4 && (size > 300000 || rnd() % 8))
                break;
            if (i == 4)
                off = 0;
            uint64_t fits = off >= size ? 0 : size - off < len ? size - off : len;
            uint8_t *buf = malloc(fits ? (size_t)fits : 1);
            call_begins(z);
            int32_t got = exfat_read(&fs, &f, off, buf, len);
            call_ends(z, "exfat_read");
            if (got < 0)
                z->reads_err[kind_of(got)]++;
            else if ((uint64_t)got == fits)
                z->reads_ok++;
            else
                z->reads_short++;
            free(buf);
        }
    }
    /* a file that no folder describes: any first cluster, sizes, flags */
    f.first = rnd() % 4 ? 2 + rnd() % (c->clusters + 4) : rnd();
    f.size = rnd();
    f.size = rnd() % 4 ? f.size % (8u << 20) : f.size << (rnd() % 33);
    f.valid = rnd() % 3 ? f.size : rnd() % 2 ? rnd() : UINT64_MAX;
    f.flags = rnd() % 2 ? EXFAT_F_CONTIG : 0;
    uint32_t len = rnd() % 20000 + 1;
    uint64_t off = f.size ? rnd() % f.size : 0;
    uint64_t fits = off >= f.size ? 0 : f.size - off < len ? f.size - off : len;
    uint8_t *buf = malloc(fits ? (size_t)fits : 1);
    call_begins(z);
    int32_t got = exfat_read(&fs, &f, off, buf, len);
    call_ends(z, "exfat_read (a made-up file)");
    if (got < 0)
        z->reads_err[kind_of(got)]++;
    free(buf);
}

static void fuzz(struct card *cards, long rounds)
{
    static struct fuzz zs[IMAGES];
    static struct exfat fs;
    long total[6] = {0}, found[6] = {0}, read_err[6] = {0}, listed[6] = {0}, read_ok = 0, read_short = 0;
    double slowest = 0;
    unsigned long most = 0, odd = 0;
    const char *slowest_call = "", *most_call = "";
    const char *slowest_on = "", *most_on = "";

    for (int i = 0; i < IMAGES; i++) {
        struct fuzz *z = &zs[i];
        struct card *c = &cards[i];
        z->c = c;
        if (!c->img || exfat_open(&fs, card_read, c))
            continue;
        if (c->im->table)                   /* the table: MBR, GPT header, GPT's first entries */
            add_region(z, 0, c->im->table == 2 ? 4 * 512 : 512, 0);
        add_region(z, c->base * 512, 24u << c->im->sec_shift, 0);
        add_region(z, c->base * 512, 512, 0);                    /* (the boot sector itself, as often again) */
        add_region(z, c->base * 512 + 64, 48, 0);                /* (and its fields) */
        z->n_boot = z->n;
        /* the FAT: the entries of the clusters in use (the volumes fill from the front) */
        uint32_t used = 0;
        for (uint32_t k = 0; k < c->clusters + 2; k++)
            if (get32(fat_entry(c, k)))
                used = k;
        add_region(z, c->fat * 512, (used + 8) * 4, 1);
        add_region(z, c->fat * 512, (used + 8) * 4, 1);
        if (c->im->fats == 2)
            add_region(z, (c->fat + c->fat_sectors) * 512, (used + 8) * 4, 1);
        static const char *const folders[] = {"/", "/", "/fathom", "/fathom/firmware", "/frag", "/frag", "/many", "/sizes"};
        for (unsigned k = 0; k < sizeof folders / sizeof folders[0]; k++)
            add_folder(z, &fs, folders[k]);
    }

    for (long round = 0; round < rounds; round++) {
        struct fuzz *z = &zs[round % IMAGES];
        struct card *c = z->c;
        if (!z->n)
            continue;
        int damages = 1 + (int)(rnd() % 4);
        for (int k = 0; k < damages; k++)
            damage(z);
        if (rnd() % 2)
            fix_sets(z);
        if (rnd() % 2)
            fix_boots(z);
        if (rnd() % 8 == 0)
            c->fail_nth = 1 + (long)(rnd() % 60);
        if (rnd() % 16 == 0)
            c->fail_from = rnd() % c->sectors;
        exercise(z);
        c->fail_nth = 0;
        c->fail_from = UINT64_MAX;
        unpoke(z);
    }

    for (int i = 0; i < IMAGES; i++) {
        struct fuzz *z = &zs[i];
        if (!z->n)
            continue;
        CHECKF(!memcmp(z->c->img, z->c->orig, z->c->sectors * 512), "%s: not as it was after the damage is undone",
               z->c->im->name);
        for (int k = 0; k < 6; k++)
            total[k] += z->opens[k], found[k] += z->finds[k], read_err[k] += z->reads_err[k], listed[k] += z->lists[k];
        read_ok += z->reads_ok, read_short += z->reads_short;
        odd += z->c->odd;
        if (z->slowest > slowest)
            slowest = z->slowest, slowest_call = z->slowest_call, slowest_on = z->c->im->name;
        /* no call reads more than the card holds (a walk that went round
         * would): told as a share of the card */
        CHECKF(z->most_sectors <= z->c->sectors, "%s: one %s read %lu sectors of a card of %llu", z->c->im->name,
               z->most_call, z->most_sectors, (unsigned long long)z->c->sectors);
        if (z->most_sectors > most)
            most = z->most_sectors, most_call = z->most_call, most_on = z->c->im->name;
    }
    printf("exfat_boot: %ld random damages: opened %ld (not exFAT %ld, I/O %ld, bad %ld); found %ld (I/O %ld, bad %ld, "
           "not there %ld); read %ld (I/O %ld, bad %ld, refused %ld); listed %ld (I/O %ld, bad %ld)\n",
           rounds, total[0], total[1], total[2], total[3], found[0], found[2], found[3], found[4], read_ok, read_err[2],
           read_err[3], read_err[5], listed[0], listed[2], listed[3]);
    printf("exfat_boot: the slowest call %.1f ms (%s, %s), the most read by one %lu sectors (%s, %s)\n", slowest * 1e3,
           slowest_call, slowest_on, most, most_call, most_on);
    /* the damage reaches every answer there is (or the loop tests little) */
    CHECKF(total[0] && total[1] && total[2] && total[3], "the damage never gave one of open's answers");
    CHECKF(found[0] && found[2] && found[3] && found[4], "the damage never gave one of find's answers");
    CHECKF(read_ok && read_err[2] && read_err[3], "the damage never gave one of read's answers");
    CHECKF(listed[0] && listed[3], "the damage never gave one of list's answers");
    CHECKF(!read_short, "%ld reads gave fewer bytes than the file had there", read_short);
    CHECKF(!odd, "%lu reads of no sector or of more than %d", odd, EXFAT_RUN_SECTORS);
    CHECKF(slowest < 2.0, "a call took %.2f s (%s, %s)", slowest, slowest_call, slowest_on);
}

int main(int argc, char **argv)
{
    static struct card cards[IMAGES];
    static char by_file[1100];
    long rounds = getenv("EXFAT_FUZZ_N") ? atol(getenv("EXFAT_FUZZ_N")) : 25000;

    /* the images: the folder given, the source folder's, or beside this file */
    if (argc > 1) {
        g_dir = argv[1];
    } else if (access("tests/data/exfat-boot/whole-4k.img.gz", R_OK)) {
        const char *slash = strrchr(__FILE__, '/');
        snprintf(by_file, sizeof by_file, "%.*s/data/exfat-boot", slash ? (int)(slash - __FILE__) : 1, slash ? __FILE__ : ".");
        g_dir = by_file;
    }

    CHECKF(sizeof(struct exfat) < 6000, "struct exfat is %zu bytes", sizeof(struct exfat));
    for (int i = 0; i < IMAGES; i++) {
        int r = load_card(&cards[i], &images[i]);
        CHECKF(r == 0, "%s/%s.img.gz: can't be read (gunzip), or holds no exFAT", g_dir, images[i].name);
        if (r) {
            cards[i].img = NULL;
            continue;
        }
        good_volume(&cards[i]);
        damaged_boot(&cards[i]);
        damaged_files(&cards[i]);
        if (images[i].fats == 2)
            two_fats(&cards[i]);
        if (images[i].table == 1)
            tables_mbr(&cards[i]);
        if (images[i].table == 2)
            tables_gpt(&cards[i]);
        CHECKF(!memcmp(cards[i].img, cards[i].orig, cards[i].sectors * 512), "%s: left changed by a test", images[i].name);
    }
    CHECKF(misplaced >= 3, "a misplaced boot region tried on %d volumes only", misplaced);
    endless_folder();
    edges_of_geometry();
    fuzz(cards, rounds);
    for (int i = 0; i < IMAGES; i++)
        if (cards[i].img)
            free_card(&cards[i]);
    return t_result();
}
