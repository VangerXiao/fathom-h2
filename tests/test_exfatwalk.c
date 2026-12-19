/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The quick card walk on exFAT (app/library/exfatwalk.c), on volumes that a
 * Mac made (tests/data/exfat-walk, from tools/exfat/make-walk-test-images.sh:
 * what is on them is said there): every file's path, date and size against
 * the lists kept beside them, which say what Linux's exfat driver shows; then
 * the same volumes damaged here, a few bytes at a time, in the ways the walk
 * must refuse (-1: the library then walks the folder the ordinary way) or
 * must read as the driver does. The test finds what it patches by reading the
 * volume itself (set_off below), with code of its own. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#include "library/exfatwalk.h"
#include "library/fatwalk.h"
#include "test_util.h"

enum { MANY = 3000, CHAINED = 300 };               /* as the script's */

/* ---------- a listing: what a walk gave, or what it must give ---------- */

typedef struct { char *p; int64_t mt, sz; } ent_t;
typedef struct { ent_t *v; int n, cap; } list_t;

static void add(list_t *l, const char *p, int64_t mt, int64_t sz)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->v = realloc(l->v, (size_t)l->cap * sizeof *l->v);
        if (!l->v) exit(1);
    }
    l->v[l->n].p = strdup(p);
    l->v[l->n].mt = mt;
    l->v[l->n++].sz = sz;
}

static void clear(list_t *l)
{
    for (int i = 0; i < l->n; i++) free(l->v[i].p);
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int cmp_ent(const void *a, const void *b) { return strcmp(((const ent_t *)a)->p, ((const ent_t *)b)->p); }

static const ent_t *look(const list_t *l, const char *p)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].p, p)) return &l->v[i];
    return NULL;
}

/* The files of tests/data/exfat-walk/NAME.expected ("path<TAB>mtime<TAB>size", paths from the volume's root) */
static void load_expected(list_t *l, const char *name)
{
    char path[256], line[2048];
    snprintf(path, sizeof path, "tests/data/exfat-walk/%s.expected", name);
    FILE *f = fopen(path, "r");
    CHECKF(f != NULL, "no %s (the tests run from the source folder)", path);
    while (f && fgets(line, sizeof line, f)) {
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (!t2) { CHECKF(0, "%s: a line that is no entry", path); continue; }
        *t1 = '\0';
        add(l, line, strtoll(t1 + 1, NULL, 10), strtoll(t2 + 1, NULL, 10));
    }
    if (f) fclose(f);
}

/* walk.img's whole list: the file's, and the two large folders' by their rule */
static void walk_expected(list_t *l)
{
    char p[64];
    load_expected(l, "walk");
    for (int i = 1; i <= MANY; i++) {
        snprintf(p, sizeof p, "/Music/Many/t%04d.mp3", i);
        add(l, p, 1500000000 + 1001 * (int64_t)i, i % 100 == 0 ? i : 0);
    }
    for (int i = 1; i <= CHAINED; i++) {
        snprintf(p, sizeof p, "/Music/Chained/c%03d.mp3", i);
        add(l, p, 1600000000 + 7 * (int64_t)i, 0);
    }
}

static int on_file(const char *path, int64_t mtime, int64_t size, void *ctx)
{
    add(ctx, path, mtime, size);
    return 0;
}

/* What a walk from `rel` gave against what the volume holds (all): the files
 * under that folder and no more than 16 folders below it, each with its path
 * under `mount`, date and size, and nothing else. How many differ. */
static int g_quiet;

static int differs(list_t *got, const list_t *all, const char *mount, const char *rel)
{
    list_t want = {0};
    char pre[1024], p[4096];
    int bad = 0;
    snprintf(pre, sizeof pre, *rel ? "/%s/" : "/", rel);
    for (int i = 0; i < all->n; i++) {
        const char *q = all->v[i].p;
        int below = 0;
        if (strncmp(q, pre, strlen(pre))) continue;
        for (const char *c = q + strlen(pre); *c; c++) below += *c == '/';
        if (below > 16) continue;
        snprintf(p, sizeof p, "%s%s", mount, q);
        add(&want, p, all->v[i].mt, all->v[i].sz);
    }
    qsort(got->v, (size_t)got->n, sizeof *got->v, cmp_ent);
    qsort(want.v, (size_t)want.n, sizeof *want.v, cmp_ent);
    for (int i = 0, j = 0; i < got->n || j < want.n;) {
        int c = i >= got->n ? 1 : j >= want.n ? -1 : strcmp(got->v[i].p, want.v[j].p);
        if (c == 0 && got->v[i].mt == want.v[j].mt && got->v[i].sz == want.v[j].sz) { i++; j++; continue; }
        if (bad++ < 5 && !g_quiet) {
            if (c == 0) printf("  differs: %s: %lld %lld, expected %lld %lld\n", got->v[i].p, (long long)got->v[i].mt,
                               (long long)got->v[i].sz, (long long)want.v[j].mt, (long long)want.v[j].sz);
            else if (c < 0) printf("  not expected: %s\n", got->v[i].p);
            else printf("  missing: %s\n", want.v[j].p);
        }
        if (c <= 0) i++;
        if (c >= 0) j++;
    }
    if (!want.n) bad++;                                /* (a list of nothing proves nothing) */
    clear(&want);
    return bad;
}

/* ---------- the volume under test, read and patched here ---------- */

static char g_dir[400], g_img[512];
static int g_fd = -1;
static unsigned g_sec, g_csize;
static uint64_t g_fat_off, g_heap_off;
static uint32_t g_nclu, g_root;                       /* g_nclu: clusters are 2 .. g_nclu - 1 */

static void rd(uint64_t off, void *b, size_t n)
{
    if (pread(g_fd, b, n, (off_t)off) != (ssize_t)n) { printf("FAIL: the image can't be read at %llu\n", (unsigned long long)off); exit(1); }
}
static uint32_t rd16(uint64_t off) { uint8_t b[2]; rd(off, b, 2); return b[0] | (uint32_t)b[1] << 8; }
static uint32_t rd32(uint64_t off) { return rd16(off) | rd16(off + 2) << 16; }
static uint64_t rd64(uint64_t off) { return rd32(off) | (uint64_t)rd32(off + 4) << 32; }

/* what was written over, to be put back (undo) */
static struct { uint64_t off; uint8_t was[64]; size_t n; } g_undo[64];
static int g_nundo;

static void wr(uint64_t off, const void *b, size_t n)
{
    if (g_nundo == 64 || n > 64) { printf("FAIL: too many patches\n"); exit(1); }
    g_undo[g_nundo].off = off;
    g_undo[g_nundo].n = n;
    rd(off, g_undo[g_nundo++].was, n);
    if (pwrite(g_fd, b, n, (off_t)off) != (ssize_t)n) { printf("FAIL: the image can't be written\n"); exit(1); }
}
static void wr8(uint64_t off, unsigned v) { uint8_t b = (uint8_t)v; wr(off, &b, 1); }
static void wr16(uint64_t off, uint32_t v) { uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; wr(off, b, 2); }
static void wr32(uint64_t off, uint32_t v) { uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; wr(off, b, 4); }
static void wr64(uint64_t off, uint64_t v) { wr32(off, (uint32_t)v); wr32(off + 4, (uint32_t)(v >> 32)); }

static void undo(void)
{
    while (g_nundo) {
        g_nundo--;
        if (pwrite(g_fd, g_undo[g_nundo].was, g_undo[g_nundo].n, (off_t)g_undo[g_nundo].off) != (ssize_t)g_undo[g_nundo].n) exit(1);
    }
}

/* tests/data/exfat-walk/NAME.img.gz unpacked into the scratch folder and opened */
static void image(const char *name)
{
    char gz[256];
    static uint8_t buf[65536], zero[65536];
    if (g_fd >= 0) close(g_fd);
    if (g_img[0]) unlink(g_img);
    snprintf(gz, sizeof gz, "tests/data/exfat-walk/%s.img.gz", name);
    snprintf(g_img, sizeof g_img, "%s/%s.img", g_dir, name);
    gzFile z = gzopen(gz, "rb");
    g_fd = open(g_img, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (!z || g_fd < 0) { printf("FAIL: no %s (the tests run from the source folder), or no %s\n", gz, g_img); exit(1); }
    off_t at = 0;
    for (int n; (n = gzread(z, buf, sizeof buf)) > 0; at += n)
        if (memcmp(buf, zero, (size_t)n) && pwrite(g_fd, buf, (size_t)n, at) != n) exit(1);   /* (zeros: left unwritten) */
    gzclose(z);
    if (ftruncate(g_fd, at)) exit(1);
    g_sec = 1u << rd16(108) % 256;
    g_csize = g_sec << (rd16(109) % 256);
    g_fat_off = (uint64_t)rd32(80) * g_sec;
    g_heap_off = (uint64_t)rd32(88) * g_sec;
    g_nclu = rd32(92) + 2;
    g_root = rd32(96);
}

static uint64_t cluster_off(uint32_t c) { return g_heap_off + (uint64_t)(c - 2) * g_csize; }
static uint64_t fat_off(uint32_t c) { return g_fat_off + 4 * (uint64_t)c; }

/* A folder's clusters, in order: `flags` 3, `size` bytes in a row from `start`; else through the FAT */
static int clusters(uint32_t start, uint64_t size, int flags, uint32_t *out, int cap)
{
    int n = 0;
    if (flags == 3) {
        for (uint64_t k = 0; k < size / g_csize && n < cap; k++) out[n++] = start + (uint32_t)k;
    } else {
        for (uint32_t c = start; c >= 2 && c < g_nclu && n < cap; c = rd32(fat_off(c))) out[n++] = c;
    }
    return n;
}

/* Where entry k (0: the File entry, 1: the Stream entry, 2 on: the name) of
 * the set named `path` ("Music/Many", names in ASCII) lies in the image, with
 * the folder it is in gone through here: its clusters one after the other,
 * so a set that runs over two of them is found whole. */
static uint64_t set_off(const char *path, int k)
{
    static uint32_t cl[4096];
    uint32_t start = g_root;
    uint64_t size = 0;
    int flags = 1;
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *save = NULL, *part = strtok_r(tmp, "/", &save); part;) {
        char *next = strtok_r(NULL, "/", &save);
        int n = clusters(start, size, flags, cl, 4096), per = (int)(g_csize / 32), found = -1;
        size_t len = strlen(part);
#define ENTRY(i) (cluster_off(cl[(i) / per]) + (uint64_t)((i) % per) * 32)
        for (int i = 0; i < n * per && found < 0; i++) {
            uint8_t e[32], s[32];
            rd(ENTRY(i), e, 32);
            if (e[0] == 0) break;
            if (e[0] != 0x85 || i + 2 >= n * per) continue;
            rd(ENTRY(i + 1), s, 32);
            if (s[3] != len) continue;
            found = i;
            for (size_t u = 0; u < len && found >= 0; u++)
                if (rd16(ENTRY(i + 2 + (int)(u / 15)) + 2 + 2 * (u % 15)) != (unsigned char)part[u]) found = -1;
        }
        if (found < 0) { printf("FAIL: no %s on the volume\n", path); exit(1); }
        if (!next) return ENTRY(found + k);
        flags = (int)rd16(ENTRY(found + 1)) >> 8 == 3 ? 3 : 1;       /* (the Stream entry's second byte) */
        start = rd32(ENTRY(found + 1) + 20);
        size = rd64(ENTRY(found + 1) + 24);
        part = next;
#undef ENTRY
    }
    return 0;
}

/* The boot region's checksum, after a boot sector patched here: the walk is to
 * refuse what was patched, not the sum that no longer fits */
static void boot_sum(void)
{
    static uint8_t b[4096];
    uint32_t sum = 0;
    for (unsigned sn = 0; sn < 11; sn++) {
        rd((uint64_t)sn * g_sec, b, g_sec);
        for (unsigned i = 0; i < g_sec; i++)
            if (sn || (i != 106 && i != 107 && i != 112)) sum = ((sum << 31) | (sum >> 1)) + b[i];
    }
    for (unsigned i = 0; i < g_sec; i += 64) {
        uint8_t s[64];
        for (int k = 0; k < 64; k += 4) s[k] = (uint8_t)sum, s[k + 1] = (uint8_t)(sum >> 8), s[k + 2] = (uint8_t)(sum >> 16), s[k + 3] = (uint8_t)(sum >> 24);
        if (pwrite(g_fd, s, 64, (off_t)(11 * (uint64_t)g_sec + i)) != 64) exit(1);
    }
}

/* An ASCII name's hash, as the Stream entry keeps it: over the name in capitals, two bytes a character */
static uint32_t ascii_hash(const char *name)
{
    uint32_t h = 0;
    for (; *name; name++) {
        unsigned c = (unsigned char)*name;
        if (c >= 'a' && c <= 'z') c -= 32;
        h = (((h << 15) | (h >> 1)) + c) & 0xffff;
        h = ((h << 15) | (h >> 1)) & 0xffff;
    }
    return h;
}

/* The set at `path` renamed (the same length, ASCII), hash and all */
static void rename_set(const char *path, const char *name)
{
    uint64_t stream = set_off(path, 1), at[2] = {set_off(path, 2), strlen(name) > 15 ? set_off(path, 3) : 0};
    if (strlen(name) != rd16(stream + 2) >> 8 || strlen(name) > 30) { printf("FAIL: %s can't be renamed %s here\n", path, name); exit(1); }
    for (size_t u = 0; name[u]; u++) wr16(at[u / 15] + 2 + 2 * (u % 15), (unsigned char)name[u]);
    wr16(stream + 4, ascii_hash(name));
}

/* Whether an entry set of the folder whose clusters are cl runs over from cluster k into the next */
static int set_over(const uint32_t *cl, int k)
{
    int per = (int)(g_csize / 32);
    for (int i = 0; i < (k + 1) * per;) {
        uint8_t e[2];
        rd(cluster_off(cl[i / per]) + (uint64_t)(i % per) * 32, e, 2);
        if (e[0] != 0x85) { i++; continue; }
        if (i + e[1] >= (k + 1) * per) return 1;
        i += 1 + e[1];
    }
    return 0;
}

/* n clusters that the volume's bitmap calls free, into out: how many were found */
static int free_clusters(uint32_t *out, int n)
{
    uint64_t map = 0;
    int got = 0;
    for (uint64_t e = cluster_off(g_root);; e += 32) {
        uint8_t b[2];
        rd(e, b, 2);
        if (b[0] == 0x81 && b[1] == 0) { map = cluster_off(rd32(e + 20)); break; }
        if (!b[0]) return 0;
    }
    for (uint32_t k = 0; k < g_nclu - 2 && got < n; k++)
        if (!(rd16(map + k / 8) >> (k % 8) & 1)) out[got++] = k + 2;
    return got;
}

static exfatwalk_stats_t g_st;
static list_t g_got;

/* The volume walked from `rel`, as mounted at /card with these options: the walk's answer, its files in g_got */
static int walk(const char *rel, int time_offset, int keep_last_dots)
{
    exfatwalk_opts_t o = {time_offset, keep_last_dots, &g_st};
    clear(&g_got);
    return exfatwalk_opts(g_img, "/card", rel, &o, on_file, &g_got);
}

/* The volume as patched must be refused, for the reason that has `why` in it; then put back */
#define REFUSED(why_part) do { \
    int rc_ = walk("", 0, 0); \
    CHECKF(rc_ == -1 && g_st.why && strstr(g_st.why, (why_part)), "rc %d, why: %s (wanted: %s)", rc_, g_st.why ? g_st.why : "-", (why_part)); \
    undo(); } while (0)

static int64_t mtime_of(const char *path)
{
    const ent_t *e = look(&g_got, path);
    return e ? e->mt : -1;
}

static int stop_at_first(const char *path, int64_t mtime, int64_t size, void *ctx)
{
    (void)path, (void)mtime, (void)size;
    ++*(int *)ctx;
    return 1;
}

int main(void)
{
    list_t all = {0};
    t_mkdtemp(g_dir, sizeof g_dir, "fathom-test-exfatwalk");

    /* ---------- the volume as the Mac made it ---------- */
    image("walk");
    walk_expected(&all);

    /* through fatwalk(), as the library calls it: the boot sector says exFAT */
    clear(&g_got);
    CHECK(fatwalk(g_img, "/card", "", on_file, &g_got) == 0);
    CHECK(differs(&g_got, &all, "/card", "") == 0);
    CHECK(g_got.n > MANY + CHAINED + 40);

    CHECK(walk("", 0, 0) == 0);
    CHECK(differs(&g_got, &all, "/card", "") == 0);
    CHECK(g_st.why == NULL);
    /* what the volume was made to hold is there, by the walk's account and by this test's own reading:
     * a folder found through the FAT whose clusters lie apart, one of many clusters in a row, deleted entries */
    CHECKF(g_st.chained_dirs >= 1 && g_st.split_dirs >= 1 && g_st.max_clusters >= 50 && g_st.deleted >= 9,
           "%u chained, %u split, %u clusters, %u deleted", g_st.chained_dirs, g_st.split_dirs, g_st.max_clusters, g_st.deleted);
    {
        static uint32_t cl[4096];
        uint64_t s = set_off("Music/Chained", 1);
        int flags = (int)(rd16(s) >> 8), n = clusters(rd32(s + 20), rd64(s + 24), 1, cl, 4096), apart = 0;
        for (int i = 1; i < n; i++) apart += cl[i] != cl[i - 1] + 1;
        CHECKF(flags == 1 && n >= 4 && apart >= 1, "Music/Chained: flags %d, %d clusters, %d apart", flags, n, apart);
        CHECK((uint64_t)n * g_csize == rd64(s + 24));
        s = set_off("Music/Many", 1);
        CHECKF(rd16(s) >> 8 == 3 && rd64(s + 24) >= 50 * (uint64_t)g_csize, "Music/Many: flags %u, %llu bytes", rd16(s) >> 8,
               (unsigned long long)rd64(s + 24));
        /* a file made long and never written: its size is DataLength (ValidDataLength is 0) */
        s = set_off("Music/Made long.flac", 1);
        CHECK(rd64(s + 8) == 0 && rd64(s + 24) == 3000000);
        CHECK(look(&g_got, "/card/Music/Made long.flac") && look(&g_got, "/card/Music/Made long.flac")->sz == 3000000);
        /* hidden by its attribute: shown, as the driver shows it; by a dot: not */
        CHECK(rd16(set_off("Music/Hidden attribute.mp3", 0) + 4) & 0x02);
        CHECK(look(&g_got, "/card/Music/Hidden attribute.mp3") != NULL);
        CHECK(set_off("Music/.hidden-by-name.mp3", 0) && !look(&g_got, "/card/Music/.hidden-by-name.mp3"));
        CHECK(set_off("Music/.dotfolder/inside.mp3", 0) && !look(&g_got, "/card/Music/.dotfolder/inside.mp3"));
        /* macOS wrote the dates with their offset from UTC, marked valid */
        CHECK(rd16(set_off("Music/01 Plain.flac", 0) + 22) >> 8 & 0x80);
    }
    /* said here too, the names that matter most: case as stored; a surrogate pair as one character; 255 units
     * of three bytes each; macOS's stand-in for a last dot */
    CHECK(look(&g_got, "/card/Music/UPPER lower MiXeD.Mp3") != NULL);
    CHECK(look(&g_got, "/card/Music/Emoji \xf0\x9f\x8e\xb5/\xf0\x9d\x84\x9e.mp3") != NULL);
    CHECK(look(&g_got, "/card/Music/R.E.M\xef\x80\xa9/Up/01 Airportman.mp3") != NULL);
    {
        int longest = 0;
        for (int i = 0; i < g_got.n; i++)
            if ((int)strlen(g_got.v[i].p) > longest) longest = (int)strlen(g_got.v[i].p);
        CHECKF(longest == (int)strlen("/card/Music/Long/") + 251 * 3 + 4, "the longest path: %d bytes", longest);
    }
    CHECK(mtime_of("/card/Music/01 Plain.flac") == 1700000001);     /* (an odd second: the 10 ms field's) */
    CHECK(mtime_of("/card/Music/Deep/1/2/3/4/5/6/7/8/9/10/11/12/13/14/level 14.mp3") > 0);   /* 16 folders down */
    CHECK(!look(&g_got, "/card/Music/Deep/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/level 15.mp3"));

    /* from a folder: that folder's files only, and 16 folders below it */
    CHECK(walk("Music", 0, 0) == 0);
    CHECK(differs(&g_got, &all, "/card", "Music") == 0);
    CHECK(look(&g_got, "/card/Music/Deep/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/level 15.mp3") != NULL);
    CHECK(!look(&g_got, "/card/Podcasts/episode.mp3"));
    CHECK(walk("Music/Bj\xc3\xb6rk/Homog\xc3\xa9nic", 0, 0) == 0);
    CHECK(differs(&g_got, &all, "/card", "Music/Bj\xc3\xb6rk/Homog\xc3\xa9nic") == 0 && g_got.n == 3);
    CHECK(walk("Music/Emoji \xf0\x9f\x8e\xb5", 0, 0) == 0);
    CHECK(differs(&g_got, &all, "/card", "Music/Emoji \xf0\x9f\x8e\xb5") == 0 && g_got.n == 2);
    CHECK(walk("Music/Deep/1/2/3", 0, 0) == 0);
    CHECK(differs(&g_got, &all, "/card", "Music/Deep/1/2/3") == 0 && g_got.n == 17);
    CHECK(walk("Music/Chained", 0, 0) == 0 && g_got.n == CHAINED);
    CHECK(walk("Music/Empty", 0, 0) == 0 && g_got.n == 0);
    CHECK(walk("/Music//Deleted/", 0, 0) == 0 && g_got.n == 5);
    /* no such folder; its name in other case (the driver would find it, the walk doesn't try); a file */
    CHECK(walk("Music/nope", 0, 0) == -1 && g_got.n == 0);
    CHECK(walk("music", 0, 0) == -1);
    CHECK(walk("Music/01 Plain.flac", 0, 0) == -1);
    {
        /* a callback that says stop: stopped, and no failure */
        exfatwalk_opts_t o = {0};
        int calls = 0;
        CHECK(exfatwalk_opts(g_img, "/card", "", &o, stop_at_first, &calls) == 0 && calls == 1);
    }

    /* ---------- dates ---------- */
    {
        uint64_t e = set_off("Music/01 Plain.flac", 0);
        const char *p = "/card/Music/01 Plain.flac";
        /* the offset marked not valid: the time as written is taken as UTC, or as the mount's time_offset= says */
        unsigned tz = rd16(e + 22) >> 8 & 0x7f;
        int64_t local = 1700000001 + (int64_t)(tz < 64 ? (int)tz : (int)tz - 128) * 900;
        wr8(e + 23, tz);
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == local);
        CHECK(walk("", 120, 0) == 0 && mtime_of(p) == local - 7200);
        CHECK(walk("", -300, 0) == 0 && mtime_of(p) == local + 18000);
        g_quiet = 1;
        CHECK(differs(&g_got, &all, "/card", "") == 1);               /* (that file alone) */
        g_quiet = 0;
        undo();
        /* 2024-02-29 23:59:58 */
        wr16(e + 12, 23u << 11 | 59u << 5 | 29);
        wr16(e + 14, 44u << 9 | 2u << 5 | 29);
        wr8(e + 21, 0);
        wr8(e + 23, 0x80);
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251198);
        CHECK(walk("", 600, 0) == 0 && mtime_of(p) == 1709251198);     /* (its own offset: the mount's not used) */
        wr8(e + 21, 199);                                               /* the 10 ms field: 1.99 s */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251199);
        wr8(e + 21, 255);                                               /* more than it can mean: the driver adds 2 s */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251200);
        wr8(e + 21, 0);
        wr8(e + 23, 0x80 | 4);                                          /* UTC+1:00 */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251198 - 3600);
        wr8(e + 23, 0x80 | 0x7c);                                       /* UTC-1:00 */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251198 + 3600);
        wr8(e + 23, 0x80 | 0x3f);                                       /* UTC+15:45 */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251198 - 56700);
        wr8(e + 23, 0x80 | 0x40);                                       /* UTC-16:00 */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251198 + 57600);
        wr8(e + 23, 0x7f);                                              /* not valid, whatever else it says */
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 1709251198);
        /* dates that are none, as the driver's arithmetic has them: month 0 day 0 of 2000; month 15, 31:63:62 */
        wr16(e + 12, 0);
        wr16(e + 14, 20u << 9);
        wr8(e + 23, 0x80);
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 943920000);
        wr16(e + 12, 0xffff);
        wr16(e + 14, 20u << 9 | 15u << 5 | 31);
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 986285042);
        /* the first and the last the format holds */
        wr16(e + 12, 0);
        wr16(e + 14, 1u << 5 | 1);
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 315532800);
        wr16(e + 12, 23u << 11 | 59u << 5 | 29);
        wr16(e + 14, 127u << 9 | 12u << 5 | 31);
        CHECK(walk("", 0, 0) == 0 && mtime_of(p) == 4354819198);
        undo();
    }

    /* ---------- sizes ---------- */
    {
        uint64_t s = set_off("Music/Made long.flac", 1);
        const char *p = "/card/Music/Made long.flac";
        /* as many clusters as the card has in use, counted here from its bitmap: the most the driver takes */
        uint64_t used = 0, map = 0;
        for (uint64_t e = cluster_off(g_root);; e += 32) {
            uint8_t b[32];
            rd(e, b, 32);
            if (b[0] == 0x81 && b[1] == 0) { map = cluster_off(rd32(e + 20)); break; }
            if (!b[0]) break;
        }
        CHECK(map != 0);
        for (uint32_t k = 0; map && k < g_nclu - 2; k++) used += rd16(map + k / 8) >> (k % 8) & 1;
        CHECK(used > 800 && used < g_nclu - 2);
        wr64(s + 24, used * g_csize);
        CHECK(walk("", 0, 0) == 0 && look(&g_got, p) && look(&g_got, p)->sz == (int64_t)(used * g_csize));
        undo();
        wr64(s + 24, used * g_csize + 1);
        REFUSED("more clusters than the card has in use");
        wr64(s + 24, 5368709127ull);                                    /* 5 GB on a card of 16 MB */
        REFUSED("more clusters than the card has in use");
        wr64(s + 24, 0x8000000000000000ull);
        REFUSED("a size the driver would not take");
        wr64(s + 8, 3000001);                                           /* ValidDataLength past DataLength */
        REFUSED("a size the driver would not take");
        wr64(s + 8, 3000000);                                           /* ... up to it: fine */
        CHECK(walk("", 0, 0) == 0 && look(&g_got, p) && look(&g_got, p)->sz == 3000000);
        undo();
        wr32(s + 20, 0);                                                /* a size and no first cluster */
        REFUSED("a size and no first cluster");
        wr32(s + 20, g_nclu);                                           /* ... or one past the card's last */
        REFUSED("a size and no first cluster");
        wr32(s + 20, g_nclu - 1);                                       /* the last: a cluster (where a file's clusters go isn't the walk's to ask) */
        CHECK(walk("", 0, 0) == 0);
        undo();
        wr64(s + 24, 0);                                                /* no size: its first cluster isn't looked at */
        wr64(s + 8, 0);
        wr32(s + 20, 0xdeadbeef);
        CHECK(walk("", 0, 0) == 0 && look(&g_got, p) && look(&g_got, p)->sz == 0);
        undo();
    }

    /* ---------- names ---------- */
    {
        const char *f = "Music/UPPER lower MiXeD.Mp3";
        uint64_t n1 = set_off(f, 2), s = set_off(f, 1);
        wr16(n1 + 2 + 2 * 5, '/');
        REFUSED("'/'");
        wr16(n1 + 2 + 2 * 5, 0xd800);                                   /* half a pair, either half, and a pair the wrong way round */
        REFUSED("surrogate");
        wr16(n1 + 2 + 2 * 5, 0xdc00);
        REFUSED("surrogate");
        wr16(n1 + 2 + 2 * 5, 0xdc00);
        wr16(n1 + 2 + 2 * 6, 0xd800);
        REFUSED("surrogate");
        wr16(n1 + 2 + 2 * 5, 0);                                        /* the name ends before its length */
        REFUSED("shorter than its length");
        wr8(s + 3, 20);                                                 /* a shorter length (as many entries): the name goes on past it */
        REFUSED("longer than its length");
        wr8(s + 3, 15);                                                 /* a length of fewer entries than there are */
        REFUSED("isn't a Stream entry and its name's entries");
        wr8(s + 3, 0);
        REFUSED("isn't a Stream entry and its name's entries");
        wr16(s + 4, rd16(s + 4) ^ 1);                                   /* a hash that isn't the name's: stat() can't find the file */
        REFUSED("hash");
        wr16(n1 + 2, 'X');                                              /* another name without its hash: the same */
        REFUSED("hash");
        rename_set(f, "upper LOWER mixed.mP3");                         /* case only: the same hash, the name as stored */
        CHECK(rd16(s + 4) == ascii_hash("UPPER lower MiXeD.Mp3"));
        CHECK(walk("", 0, 0) == 0 && look(&g_got, "/card/Music/upper LOWER mixed.mP3") && !look(&g_got, "/card/Music/UPPER lower MiXeD.Mp3"));
        undo();
        rename_set(f, "characters: \x01\"*:<>?\\|");                    /* what the driver won't put in a new name: fine in one that's there */
        CHECK(walk("", 0, 0) == 0 && look(&g_got, "/card/Music/characters: \x01\"*:<>?\\|"));
        undo();
        /* a name ending in a dot: stat() looks it up without, unless mounted keep_last_dots */
        rename_set(f, "UPPER lower MiXeD.Mp.");
        CHECK(walk("", 0, 1) == 0 && look(&g_got, "/card/Music/UPPER lower MiXeD.Mp."));
        REFUSED("ending in '.'");
        /* two entries of one name in a folder, to the letter and but for case */
        rename_set("Music/Deleted/d.mp3", "a.mp3");
        REFUSED("same name");
        rename_set("Music/Deleted/d.mp3", "A.Mp3");
        REFUSED("same name");
        rename_set("Music/Many/t2999.mp3", "T0007.MP3");
        REFUSED("same name");
        rename_set("Music/Deleted/d.mp3", "g.mp3");                     /* (and a new one: fine) */
        CHECK(walk("", 0, 0) == 0 && look(&g_got, "/card/Music/Deleted/g.mp3"));
        undo();
        /* a folder hidden by a dot may hold what it likes: not gone into */
        wr16(set_off("Music/.dotfolder/inside.mp3", 1) + 4, 0);
        CHECK(walk("", 0, 0) == 0);
        undo();
    }

    /* ---------- entry sets ---------- */
    {
        const char *f = "Music/Deleted/d.mp3", *p = "/card/Music/Deleted/d.mp3";
        uint64_t e = set_off(f, 0);
        int had;
        CHECK(walk("", 0, 0) == 0);
        had = g_got.n;
        wr16(e + 2, rd16(e + 2) ^ 0x5555);                              /* the set's checksum wrong: the driver doesn't look, nor the walk */
        CHECK(walk("", 0, 0) == 0 && g_got.n == had && look(&g_got, p));
        undo();
        wr8(e, 0x05);                                                   /* its File entry deleted, the rest left: no file to the driver */
        CHECK(walk("", 0, 0) == 0 && g_got.n == had - 1 && !look(&g_got, p));
        undo();
        wr8(e + 1, 1);                                                  /* too few entries */
        REFUSED("isn't a Stream entry and its name's entries");
        wr8(e + 1, 0);
        REFUSED("isn't a Stream entry and its name's entries");
        wr8(e + 1, 3);                                                  /* one too many: the next file's */
        REFUSED("isn't a Stream entry and its name's entries");
        wr8(e + 1, 255);
        REFUSED("runs past its folder's end");
        wr8(e + 32, 0x40);                                              /* its Stream entry deleted */
        REFUSED("isn't a Stream entry and its name's entries");
        wr8(e + 64, 0xc2);                                              /* a name entry that is something else */
        REFUSED("isn't a Stream entry and its name's entries");
        wr8(e + 64, 0x00);                                              /* the folder's end mark inside the set */
        REFUSED("runs past its folder's end");
        wr8(e, 0x00);                                                   /* ... and in the set's place: the folder ends there, to the driver too */
        CHECK(walk("", 0, 0) == 0 && g_got.n < had && look(&g_got, "/card/Music/Deleted/a.mp3") && !look(&g_got, p));
        undo();
    }

    /* ---------- folders ---------- */
    {
        static uint32_t cl[4096];
        uint64_t s = set_off("Music/Chained", 1);
        int n = clusters(rd32(s + 20), 0, 1, cl, 4096);
        CHECK(n >= 4);
        wr32(fat_off(cl[n - 2]), cl[0]);                                /* its chain comes round to its start */
        REFUSED("loops");
        wr32(fat_off(cl[1]), cl[1]);                                    /* ... a cluster that is its own next */
        REFUSED("loops");
        wr32(fat_off(cl[n - 2]), cl[1]);                                /* ... round to one in the middle */
        REFUSED("loops");
        wr32(fat_off(cl[n - 1]), cl[0]);                                /* ... from its last, after the end mark: never followed, by the driver either */
        CHECK(walk("Music/Chained", 0, 0) == 0 && g_got.n == CHAINED);
        undo();
        wr32(fat_off(cl[1]), 0);                                        /* into a free cluster, a bad one, one that isn't */
        REFUSED("free cluster");
        wr32(fat_off(cl[1]), 0xfffffff7);
        REFUSED("bad cluster");
        wr32(fat_off(cl[1]), g_nclu);
        REFUSED("leaves the card");
        wr32(fat_off(cl[1]), 1);
        REFUSED("leaves the card");
        wr32(fat_off(cl[1]), 0xfffffff8);                               /* an end: the folder stops there, as it does for the driver, */
        if (set_over(cl, 1)) REFUSED("runs past its folder's end");     /* unless that cuts a file's entries in two */
        else CHECK(walk("Music/Chained", 0, 0) == 0 && g_got.n > 0 && g_got.n < CHAINED);
        undo();
        wr32(s + 20, 1);                                                /* its first cluster none */
        REFUSED("no first cluster");
        wr8(s + 1, 0);                                                  /* allocation flags that are neither kind */
        REFUSED("neither kind");
        wr64(s + 24, rd64(s + 24) + 512);                               /* a size that isn't whole clusters */
        wr64(s + 8, rd64(s + 8) + 512);
        REFUSED("whole clusters");
        wr64(s + 24, 0);                                                /* no size: an empty folder to the driver */
        wr64(s + 8, 0);
        CHECK(walk("", 0, 0) == 0 && g_got.n == all.n - 6 - CHAINED);   /* (6: those more than 16 folders down) */
        undo();
        /* the folder of 3,000, in a row: started so that it runs past the card's end; cut off by the image's */
        s = set_off("Music/Many", 1);
        wr32(s + 20, g_nclu - 3);
        REFUSED("past the card's end");
        wr8(s + 1, 1);                                                  /* through the FAT instead, which says nothing of it */
        REFUSED("free cluster");
        /* ... cut to clusters that are full to their last entry (no end mark): of two or more, refused; of
         * one, its files and no more */
        {
            static uint32_t mc[4096];
            int nm = clusters(rd32(s + 20), rd64(s + 24), 3, mc, 4096), m = 0;
            for (int k = 2; k < nm && !m; k++)
                if (!set_over(mc, k - 1)) m = k;
            CHECKF(m >= 2, "no cluster of Music/Many ends with a file's entries (%d clusters)", nm);
            wr64(s + 24, (uint64_t)m * g_csize);
            wr64(s + 8, (uint64_t)m * g_csize);
            REFUSED("full to its last entry");
            if (!set_over(mc, 0)) {
                wr64(s + 24, g_csize);
                wr64(s + 8, g_csize);
                CHECK(walk("Music/Many", 0, 0) == 0 && g_got.n > 20 && g_got.n < 64 && look(&g_got, "/card/Music/Many/t0001.mp3"));
                undo();
            } else {
                wr64(s + 24, g_csize);
                wr64(s + 8, g_csize);
                REFUSED("runs past its folder's end");
            }
        }
        /* the root (its chain's end taken away); the boot sector naming no cluster for it */
        wr32(fat_off(g_root), 0);
        REFUSED("free cluster");
        wr32(fat_off(g_root), g_root);
        REFUSED("root folder's chain of clusters loops");
        wr32(96, g_nclu + 7);
        boot_sum();
        REFUSED("root folder is at no cluster");
        boot_sum();
        /* more entries than a folder is read for: 513 clusters of deleted entries, chained, in the card's free space */
        {
            static uint8_t junk[4096];
            static uint32_t fr[513];
            off_t was = lseek(g_fd, 0, SEEK_END);
            int have = free_clusters(fr, 513);
            CHECK(g_csize == sizeof junk && have == 513);
            if (g_csize != sizeof junk || have != 513) exit(1);
            for (unsigned i = 0; i < sizeof junk; i += 32) junk[i] = 0x05;
            for (int i = 0; i < 513; i++) {
                uint32_t nx = i < 512 ? fr[i + 1] : 0xffffffff;
                uint8_t b[4] = {(uint8_t)nx, (uint8_t)(nx >> 8), (uint8_t)(nx >> 16), (uint8_t)(nx >> 24)};
                if (pwrite(g_fd, junk, sizeof junk, (off_t)cluster_off(fr[i])) != (ssize_t)sizeof junk) exit(1);
                if (pwrite(g_fd, b, 4, (off_t)fat_off(fr[i])) != 4) exit(1);
            }
            s = set_off("Music/Chained", 1);
            wr32(s + 20, fr[0]);
            REFUSED("65,536 entries");
            wr32(s + 20, fr[1]);                                        /* 512 clusters: as many entries as are read, all deleted */
            CHECK(walk("Music/Chained", 0, 0) == 0 && g_got.n == 0);
            undo();
            memset(junk, 0, sizeof junk);
            for (int i = 0; i < 513; i++) {
                if (pwrite(g_fd, junk, sizeof junk, (off_t)cluster_off(fr[i])) != (ssize_t)sizeof junk) exit(1);
                if (pwrite(g_fd, junk, 4, (off_t)fat_off(fr[i])) != 4) exit(1);
            }
            CHECK(was == lseek(g_fd, 0, SEEK_END));
        }
        CHECK(walk("", 0, 0) == 0 && differs(&g_got, &all, "/card", "") == 0);   /* (all put back) */
    }

    /* ---------- the boot region, the upcase table, the bitmap ---------- */
    {
        static const struct { int at; unsigned v; const char *why; } boot[] = {
            {108, 8, "sector size"}, {108, 13, "sector size"}, {109, 22, "cluster size"}, {109, 255, "cluster size"},
            {110, 0, "FAT"}, {110, 3, "FAT"}, {11, 1, "not an exFAT"}, {63, 0x80, "not an exFAT"},
            {510, 0, "not an exFAT"},
        };
        for (size_t i = 0; i < sizeof boot / sizeof *boot; i++) {
            wr8((uint64_t)boot[i].at, boot[i].v);
            boot_sum();
            REFUSED(boot[i].why);
            boot_sum();
        }
        wr32(84, (g_nclu * 4 - 1) / g_sec);                             /* a FAT one sector short of its clusters */
        boot_sum();
        REFUSED("too short a FAT");
        wr32(88, rd32(80) + rd32(84) - 1);                              /* the clusters starting inside the FAT */
        boot_sum();
        REFUSED("inside the FAT");
        wr32(92, 0xfffffffe);                                           /* more clusters than there can be (and than its FAT has) */
        boot_sum();
        REFUSED("more clusters than there can be");
        wr32(92, 0);                                                    /* none */
        boot_sum();
        REFUSED("root folder is at no cluster");
        boot_sum();
        wr8(100, rd16(100) + 1);                                        /* any other byte: the checksum no longer fits */
        REFUSED("wrong checksum");
        wr8((uint64_t)11 * g_sec + 508, rd16((uint64_t)11 * g_sec + 508) ^ 0xff);   /* ... or one copy of it in its sector */
        REFUSED("wrong checksum");
        wr8(3, 'e');                                                    /* not exFAT by its name: no walk of either kind */
        clear(&g_got);
        CHECK(fatwalk(g_img, "/card", "", on_file, &g_got) == -1 && g_got.n == 0);
        REFUSED("not an exFAT");

        /* the root's entries for the upcase table and the bitmap: the first three, as newfs_exfat wrote them */
        uint64_t r = cluster_off(g_root), up = 0, map = 0;
        for (int i = 0; i < 8; i++) {
            uint8_t b[2];
            rd(r + 32 * (uint64_t)i, b, 2);
            if (b[0] == 0x82) up = r + 32 * (uint64_t)i;
            if (b[0] == 0x81 && !b[1]) map = r + 32 * (uint64_t)i;
        }
        CHECK(up && map);
        wr32(up + 4, rd32(up + 4) + 1);                                 /* its checksum wrong: the driver would use a table of its own */
        REFUSED("upcase table the driver would not load");
        wr8(cluster_off(rd32(up + 20)) + 0xc2, rd16(cluster_off(rd32(up + 20)) + 0xc2) ^ 0xff);   /* one character of it other */
        REFUSED("upcase table the driver would not load");
        wr64(up + 24, 0);
        REFUSED("upcase table of no size");
        wr64(up + 24, 1u << 30);
        REFUSED("upcase table of no size");
        wr32(up + 20, g_nclu);
        REFUSED("upcase table outside the card");
        wr8(up, 0x02);                                                  /* deleted */
        REFUSED("no upcase table");
        wr8(map, 0x01);
        REFUSED("no allocation bitmap");
        wr8(map + 1, 1);                                                /* the second FAT's bitmap, and no first */
        REFUSED("no allocation bitmap");
        wr64(map + 24, rd64(map + 24) - 1);                             /* shorter than the card's clusters */
        REFUSED("bitmap the driver would not load");
        wr32(map + 20, 0);
        REFUSED("bitmap the driver would not load");
        /* the image cut short: in the middle of the folder of 3,000, and before the root */
        off_t whole = lseek(g_fd, 0, SEEK_END);
        CHECK(ftruncate(g_fd, (off_t)cluster_off(rd32(set_off("Music/Many", 1) + 20) + 20) + 100) == 0);
        CHECK(walk("", 0, 0) == -1 && g_st.why && strstr(g_st.why, "can't be read"));
        CHECK(ftruncate(g_fd, 8192) == 0);
        CHECK(walk("", 0, 0) == -1);
        CHECK(ftruncate(g_fd, 100) == 0);
        CHECK(walk("", 0, 0) == -1);
        clear(&g_got);
        CHECK(fatwalk(g_img, "/card", "", on_file, &g_got) == -1);
        (void)whole;
    }
    clear(&all);

    /* ---------- 4096-byte sectors, 32 KB clusters, two FATs ---------- */
    image("geom");
    load_expected(&all, "geom");
    CHECK(g_sec == 4096 && g_csize == 32768 && rd16(110) % 256 == 2);
    clear(&g_got);
    CHECK(fatwalk(g_img, "/card", "", on_file, &g_got) == 0);
    CHECK(differs(&g_got, &all, "/card", "") == 0 && g_got.n == 42);
    CHECK(walk("Music/Sub folder", 0, 0) == 0 && differs(&g_got, &all, "/card", "Music/Sub folder") == 0 && g_got.n == 40);
    wr8(108, 9);                                                        /* its sectors said to be 512 bytes: the checksum is over other bytes */
    REFUSED("wrong checksum");
    clear(&all);

    /* ---------- a file of 5 GB and 7 bytes (the volume's first 3 MB: the walk reads no more of it) ---------- */
    image("big");
    load_expected(&all, "big");
    clear(&g_got);
    CHECK(fatwalk(g_img, "/mnt/sd", "", on_file, &g_got) == 0);
    CHECK(differs(&g_got, &all, "/mnt/sd", "") == 0 && g_got.n == 2);
    CHECK(look(&g_got, "/mnt/sd/Big/five gigabytes.flac") && look(&g_got, "/mnt/sd/Big/five gigabytes.flac")->sz == 5368709127ll);
    CHECK(rd64(set_off("Big/five gigabytes.flac", 1) + 24) == 5368709127ull && rd64(set_off("Big/five gigabytes.flac", 1) + 8) == 0);
    wr64(set_off("Big/five gigabytes.flac", 1) + 24, (uint64_t)(g_nclu - 2) * g_csize + 1);    /* larger than the card */
    REFUSED("more clusters than the card has in use");
    clear(&all);
    clear(&g_got);
    close(g_fd);
    unlink(g_img);

    /* ---------- the mount's options, as /proc/mounts has them ---------- */
    {
        char m[512];
        exfatwalk_opts_t o = {0};
        snprintf(m, sizeof m, "%s/mounts", g_dir);
        CHECK(t_write_text(m,
            "/dev/root / squashfs ro,relatime 0 0\n"
            "/dev/mmcblk0p1 /mnt/sd exfat rw,dirsync,noatime,gid=33,fmask=0002,dmask=0002,allow_utime=0020,iocharset=utf8,errors=continue 0 0\n"
            "/dev/sda1 /mnt/off exfat rw,fmask=0022,dmask=0022,iocharset=utf8,errors=remount-ro,keep_last_dots,time_offset=-330 0 0\n"
            "/dev/sda2 /mnt/tz exfat rw,iocharset=utf8,errors=remount-ro,sys_tz 0 0\n"
            "/dev/sda3 /mnt/latin exfat rw,iocharset=iso8859-1,errors=remount-ro 0 0\n"
            "/dev/sda4 /mnt/fat vfat rw,iocharset=iso8859-1,utf8 0 0\n"
            "/dev/sda5 /mnt/twice exfat rw,iocharset=utf8,time_offset=60 0 0\n"
            "/dev/sda6 /mnt/twice exfat rw,iocharset=utf8,errors=continue 0 0\n") == 0);
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/sd", &o) == 0 && o.time_offset == 0 && !o.keep_last_dots);
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/off", &o) == 0 && o.time_offset == -330 && o.keep_last_dots);
        memset(&o, 0, sizeof o);
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/tz", &o) == -1);
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/latin", &o) == -1);
        memset(&o, 0, sizeof o);
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/fat", &o) == 0 && o.time_offset == 0);      /* (not exFAT there: nothing to say) */
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/none", &o) == 0 && o.time_offset == 0);
        CHECK(exfatwalk_mount_opts_from(m, "/mnt/twice", &o) == 0 && o.time_offset == 0);    /* the later mount is the one in sight */
        CHECK(exfatwalk_mount_opts_from("/no/such/file", "/mnt/sd", &o) == 0);
        unlink(m);
    }

    rmdir(g_dir);
    return t_result();
}
