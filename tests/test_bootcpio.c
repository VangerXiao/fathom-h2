/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot's files for Linux, handed over in memory as a cpio archive
 * (bootloader/fathom/bootcpio.c): archives of several folders and files read
 * back three ways: as the kernel's unpacker reads them (init/initramfs.c's
 * steps, and what makes it skip an entry without a word), by this system's
 * own cpio and bsdtar when it has them, and byte by byte against what was put
 * in. Then every size of buffer around every entry's end, and the names that
 * can't be. */
#define _DEFAULT_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bootcpio.h"
#include "test_util.h"

/* ---------- what an archive should hold ---------- */

struct want {
    const char *name;
    int dir;
    unsigned mode;                   /* its permissions */
    const unsigned char *data;
    size_t len;
};

static uint32_t pad4(uint32_t n) { return (n + 3) & ~3u; }

/* what an entry takes: its header and name, then its bytes, each padded */
static uint32_t need(const struct want *w)
{
    return pad4(BOOTCPIO_HDR + (uint32_t)strlen(w->name) + 1) + pad4((uint32_t)w->len);
}

static int32_t put(struct bootcpio *c, const struct want *w)
{
    return w->dir ? bootcpio_dir(c, w->name, w->mode)
                  : bootcpio_file(c, w->name, w->data, (uint32_t)w->len, w->mode);
}

/* a file's bytes: no two places alike for long, none of it zeros for long */
static unsigned char *pattern(size_t n, unsigned seed)
{
    unsigned char *p = malloc(n ? n : 1);
    if (!p) { printf("FAIL: no memory\n"); exit(1); }
    for (size_t i = 0; i < n; i++) p[i] = (unsigned char)(i * 31 + (i >> 8) * 7 + (i >> 16) * 3 + seed);
    return p;
}

/* ---------- the kernel's reading (Linux 6.18, init/initramfs.c) ----------
 * An uncompressed archive given whole to unpack_to_rootfs(): the same steps,
 * do_header, do_name, do_copy, do_skip and do_reset, with what they'd leave in
 * the root file system kept in a list. Where the kernel says nothing and
 * skips (a name too long, a folder with bytes, a file whose folder isn't
 * there, a kind of entry it has no case for) this says what, since here
 * nothing may be skipped. */
#define K_PATH_MAX 4096
#define K_N_ALIGN(len) ((((len) + 1) & ~3) + 2)
#define K_IFMT 0170000ul
#define K_IFDIR 0040000ul
#define K_IFREG 0100000ul

struct seen {
    char name[BOOTCPIO_NAME_MAX + 1];
    unsigned long ino, mode, nlink, size;
    size_t at, data;                 /* where its header and its bytes are */
};
#define SEEN_MAX 64
static struct seen g_seen[SEEN_MAX];
static int g_seen_n;

static const struct seen *seen_find(const char *name, size_t n)
{
    for (int i = 0; i < g_seen_n; i++)
        if (strlen(g_seen[i].name) == n && !memcmp(g_seen[i].name, name, n)) return &g_seen[i];
    return NULL;
}

/* NULL when the kernel would unpack it all, or what it would trip on */
static const char *kernel_reads(const unsigned char *buf, size_t len)
{
    static char why[200];
    size_t at = 0;
    int trailer = 0;
    g_seen_n = 0;
    while (at < len) {
        if (!buf[at]) { at++; continue; }                         /* (unpack_to_rootfs, do_reset: zeros between) */
        if (trailer) return "something after the trailer";
        if (buf[at] != '0') return "junk: neither a header nor a zero";
        if (at & 3) return "broken padding: a header not on a multiple of 4";
        if (len - at < BOOTCPIO_HDR) return "a header cut short";
        if (memcmp(buf + at, "070701", 6)) return "no cpio magic";
        unsigned long f[13];                                       /* parse_header */
        for (int i = 0; i < 13; i++) {
            char num[9];
            memcpy(num, buf + at + 6 + 8 * i, 8);
            num[8] = '\0';
            char *end;
            f[i] = strtoul(num, &end, 16);
            if (end != num + 8) return "a number that isn't 8 hex digits";
        }
        unsigned long ino = f[0], mode = f[1], uid = f[2], gid = f[3], nlink = f[4], mtime = f[5], body = f[6];
        unsigned long name_len = f[11];
        size_t name_at = at + BOOTCPIO_HDR;
        size_t next = (name_at + K_N_ALIGN(name_len) + body + 3) & ~(size_t)3;   /* do_header */
        if (!name_len || name_len > K_PATH_MAX) return "skipped: a name's length out of range";
        if (next > len) return "an entry that runs past the end";
        if ((mode & K_IFMT) != K_IFREG && body) return "skipped: bytes in what isn't a file";
        const char *name = (const char *)buf + name_at;
        if (name[name_len - 1] != '\0') return "malformed archive: a name without its 0";   /* do_name */
        if (strlen(name) != name_len - 1) return "a 0 inside a name";
        for (unsigned long i = name_len; i < (unsigned long)K_N_ALIGN(name_len); i++)
            if (name[i]) return "a name not padded with zeros";
        size_t data = name_at + K_N_ALIGN(name_len);
        for (size_t i = data + body; i < next; i++)
            if (buf[i]) return "bytes not padded with zeros";
        if (uid || gid || mtime || f[7] || f[8] || f[9] || f[10] || f[12]) return "an owner, time, device or checksum";
        if (!strcmp(name, "TRAILER!!!")) {
            if (body || ino || mode) return "a trailer with something in it";
            trailer = 1;
            at = next;
            continue;
        }
        if ((mode & K_IFMT) != K_IFREG && (mode & K_IFMT) != K_IFDIR) return "an entry that is neither file nor folder";
        if ((mode & K_IFMT) == K_IFREG && nlink >= 2) return "a file the kernel would look up as a hard link";
        if (name[0] == '/') return "a name from the root";
        if (seen_find(name, name_len - 1)) return "the same name twice";
        for (int i = 0; i < g_seen_n; i++)
            if (g_seen[i].ino == ino) return "an inode number used twice";
        const char *slash = strrchr(name, '/');                    /* filp_open, init_mkdir: no folder, no entry */
        if (slash) {
            const struct seen *in = seen_find(name, (size_t)(slash - name));
            if (!in || (in->mode & K_IFMT) != K_IFDIR) {
                snprintf(why, sizeof why, "skipped: %s comes before its folder", name);
                return why;
            }
        }
        if (g_seen_n == SEEN_MAX || name_len > sizeof g_seen[0].name) return "more than the test holds";
        struct seen *s = &g_seen[g_seen_n++];
        memcpy(s->name, name, name_len);
        s->ino = ino, s->mode = mode, s->nlink = nlink, s->size = body, s->at = at, s->data = data;
        at = next;
    }
    return trailer ? NULL : "no trailer";
}

/* the kernel's reading against what was put in: the first n of want, in their order */
static void check_reads(const unsigned char *buf, size_t len, const struct want *want, int n, const char *what)
{
    const char *why = kernel_reads(buf, len);
    CHECKF(!why, "%s: the kernel's reading: %s", what, why ? why : "");
    if (why) return;
    CHECKF(g_seen_n == n, "%s: %d entries, want %d", what, g_seen_n, n);
    for (int i = 0; i < n && i < g_seen_n; i++) {
        const struct seen *s = &g_seen[i];
        const struct want *w = &want[i];
        CHECKF(!strcmp(s->name, w->name), "%s: entry %d is %s, want %s", what, i, s->name, w->name);
        CHECKF(s->mode == ((w->dir ? K_IFDIR : K_IFREG) | w->mode), "%s: %s has mode %lo", what, w->name, s->mode);
        CHECKF(s->size == w->len, "%s: %s is %lu bytes, want %zu", what, w->name, s->size, w->len);
        CHECKF(s->size != w->len || !w->len || !memcmp(buf + s->data, w->data, w->len), "%s: %s's bytes differ", what, w->name);
        CHECKF(!(s->at & 3) && !(s->data & 3), "%s: %s isn't on a multiple of 4", what, w->name);
        CHECKF(s->nlink == (w->dir ? 2u : 1u), "%s: %s has %lu links", what, w->name, s->nlink);
    }
}

/* ---------- this system's own tools ---------- */

static int have(const char *tool)
{
    char cmd[100];
    snprintf(cmd, sizeof cmd, "command -v %s > /dev/null 2>&1", tool);
    return system(cmd) == 0;
}

/* a folder the archive was unpacked into, against what was put in */
static void check_unpacked(const char *dir, const struct want *want, int n, const char *tool)
{
    for (int i = 0; i < n; i++) {
        char p[2 * PATH_MAX];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, want[i].name);
        if (stat(p, &st)) { CHECKF(0, "%s: no %s", tool, want[i].name); continue; }
        CHECKF(want[i].dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode), "%s: %s isn't a %s", tool, want[i].name, want[i].dir ? "folder" : "file");
        CHECKF((st.st_mode & 07777) == want[i].mode, "%s: %s has mode %o, want %o", tool, want[i].name, (unsigned)(st.st_mode & 07777), want[i].mode);
        if (want[i].dir) continue;
        size_t len = 0;
        char *got = t_slurp(p, &len);
        CHECKF(got && len == want[i].len && (!len || !memcmp(got, want[i].data, len)), "%s: %s's bytes differ (%zu, want %zu)", tool, want[i].name, len, want[i].len);
        free(got);
    }
}

/* a list of names as a tool printed it, against what was put in, in its order */
static void check_listed(const char *list, const struct want *want, int n, const char *tool)
{
    char *text = t_slurp(list, NULL);
    CHECKF(text != NULL, "%s: no list", tool);
    if (!text) return;
    char *line = text;
    for (int i = 0; i < n; i++) {
        char *end = line ? strchr(line, '\n') : NULL;
        if (end) *end = '\0';
        size_t l = line ? strlen(line) : 0;
        if (l && line[l - 1] == '/') line[l - 1] = '\0';       /* (bsdtar marks a folder so) */
        CHECKF(line && !strcmp(line, want[i].name), "%s: lists \"%s\" where %s is", tool, line ? line : "", want[i].name);
        line = end ? end + 1 : NULL;
    }
    CHECKF(!line || !*line, "%s: lists more than was put in: \"%s\"", tool, line ? line : "");
    free(text);
}

static void system_reads(const unsigned char *buf, size_t len, const struct want *want, int n)
{
    char dir[PATH_MAX], file[PATH_MAX + 128], out[PATH_MAX + 128], cmd[4 * PATH_MAX + 1024];
    t_mkdtemp(dir, sizeof dir, "fathom-bootcpio");
    snprintf(file, sizeof file, "%s/handover.cpio", dir);
    FILE *f = fopen(file, "wb");
    CHECK(f && fwrite(buf, 1, len, f) == len);
    if (f) CHECK(fclose(f) == 0);

    /* cpio: without -d it makes no folder by itself, as the kernel makes
     * none: every folder has to come from its own entry, before what's in it */
    if (have("cpio")) {
        snprintf(out, sizeof out, "%s/cpio.list", dir);
        snprintf(cmd, sizeof cmd, "cpio -it --quiet < '%s' > '%s' 2> '%s/cpio.err'", file, out, dir);
        CHECKF(system(cmd) == 0, "cpio -it failed");
        check_listed(out, want, n, "cpio -it");
        snprintf(out, sizeof out, "%s/by-cpio", dir);
        snprintf(cmd, sizeof cmd, "mkdir '%s' && cd '%s' && cpio -i --quiet < '%s' 2> '%s/cpio-i.err'", out, out, file, dir);
        CHECKF(system(cmd) == 0, "cpio -i failed");
        check_unpacked(out, want, n, "cpio -i");
    } else {
        printf("bootcpio: no cpio here: not read by it\n");
    }
    if (have("bsdtar")) {
        snprintf(out, sizeof out, "%s/bsdtar.list", dir);
        snprintf(cmd, sizeof cmd, "bsdtar -tf '%s' > '%s' 2> '%s/bsdtar.err'", file, out, dir);
        CHECKF(system(cmd) == 0, "bsdtar -tf failed");
        check_listed(out, want, n, "bsdtar -tf");
        snprintf(out, sizeof out, "%s/by-bsdtar", dir);
        snprintf(cmd, sizeof cmd, "mkdir '%s' && bsdtar -xf '%s' -C '%s' 2> '%s/bsdtar-x.err'", out, file, out, dir);
        CHECKF(system(cmd) == 0, "bsdtar -xf failed");
        check_unpacked(out, want, n, "bsdtar -xf");
    } else {
        printf("bootcpio: no bsdtar here: not read by it\n");
    }
    snprintf(cmd, sizeof cmd, "chmod -R u+rwX '%s'", dir);          /* (the read-only file, for rm) */
    if (system(cmd)) {}
    CHECK(t_rm_rf(dir) == 0);
}

/* ---------- the tests ---------- */

/* Folders in folders and files of the sizes around a multiple of 4 and of a
 * page, as the bootloader would hand over the chip's firmware and a note. */
static void whole_archives(void)
{
    static const size_t sizes[] = {0, 1, 3, 4, 5, 4095, 4096, 600 * 1024};
    unsigned char *d[8];
    for (int i = 0; i < 8; i++) d[i] = pattern(sizes[i], (unsigned)(17 * i + 1));
    const struct want want[] = {
        {"fathom-boot", 1, 0755, NULL, 0},
        {"fathom-boot/empty", 0, 0644, d[0], sizes[0]},
        {"fathom-boot/firmware", 1, 0755, NULL, 0},
        {"fathom-boot/firmware/brcm", 1, 0700, NULL, 0},
        {"fathom-boot/firmware/brcm/BCM43430A1.hcd", 0, 0644, d[5], sizes[5]},
        {"fathom-boot/firmware/brcm/brcmfmac43430-sdio.bin", 0, 0600, d[7], sizes[7]},
        {"fathom-boot/firmware/brcm/brcmfmac43430-sdio.txt", 0, 0644, d[6], sizes[6]},
        {"fathom-boot/firmware/brcm/.not-copied", 0, 0644, d[1], sizes[1]},
        {"fathom-boot/notes", 1, 0755, NULL, 0},
        {"fathom-boot/notes/stock-version", 0, 0444, d[2], sizes[2]},
        {"fathom-boot/notes/four", 0, 0755, d[3], sizes[3]},
        {"other", 1, 0755, NULL, 0},
        {"other/five", 0, 0640, d[4], sizes[4]},
        {"top.txt", 0, 0644, (const unsigned char *)"at the top\n", 11},
    };
    const int n = (int)(sizeof want / sizeof want[0]);

    static const uint32_t blocks[] = {4, 512, 4096};
    for (int b = 0; b < 3; b++) {
        uint32_t block = blocks[b], cap = 1024 * 1024, used = 0;
        unsigned char *buf = malloc(cap);
        struct bootcpio c;
        if (!buf) { printf("FAIL: no memory\n"); exit(1); }
        memset(buf, 0xa5, cap);
        CHECK(bootcpio_begin(&c, buf, cap, block) == 0);
        for (int i = 0; i < n; i++) {
            used += need(&want[i]);
            CHECKF(put(&c, &want[i]) == (int32_t)used, "block %u: %s: not %u bytes so far", block, want[i].name, used);
        }
        uint32_t total = (used + BOOTCPIO_TRAILER + block - 1) & ~(block - 1);
        CHECKF(bootcpio_end(&c) == (int32_t)total, "block %u: the end isn't at %u", block, total);
        CHECK(c.len == total && total % block == 0 && total % 4 == 0);
        CHECK(bootcpio_end(&c) == (int32_t)total);               /* (asked again: the same) */
        CHECK(bootcpio_dir(&c, "late", 0755) == BOOTCPIO_BAD);     /* nothing after the end */
        CHECK(bootcpio_file(&c, "late.txt", "x", 1, 0644) == BOOTCPIO_BAD);
        for (uint32_t i = total; i < cap; i++)
            if (buf[i] != 0xa5) { CHECKF(0, "block %u: byte %u, past the end, written", block, i); break; }
        check_reads(buf, total, want, n, "whole");
        if (block == 4096) system_reads(buf, total, want, n);
        free(buf);
    }

    /* The first entry's header, to the letter: inode 1, a folder's 040755,
     * root's, 2 links, no time, no bytes, no devices, 12 for "fathom-boot" and
     * its 0, no checksum; then the name and a 0 up to a multiple of 4. */
    unsigned char small[512];
    struct bootcpio c;
    CHECK(bootcpio_begin(&c, small, sizeof small, 4) == 0);
    CHECK(bootcpio_dir(&c, "fathom-boot", 0755) == 124);
    CHECK(!memcmp(small, "070701" "00000001" "000041ED" "00000000" "00000000" "00000002" "00000000" "00000000"
                         "00000000" "00000000" "00000000" "00000000" "0000000C" "00000000" "fathom-boot\0\0\0", 124));
    /* a file's: inode 2, 0100644, 1 link, 3 bytes */
    CHECK(bootcpio_file(&c, "fathom-boot/n", "abc", 3, 0644) == 124 + 124 + 4);
    CHECK(!memcmp(small + 124, "070701" "00000002" "000081A4" "00000000" "00000000" "00000001" "00000000" "00000003"
                               "00000000" "00000000" "00000000" "00000000" "0000000E" "00000000" "fathom-boot/n\0" "abc\0", 128));
    /* and the trailer's */
    CHECK(bootcpio_end(&c) == 252 + 124);
    CHECK(!memcmp(small + 252, "070701" "00000000" "00000000" "00000000" "00000000" "00000001" "00000000" "00000000"
                               "00000000" "00000000" "00000000" "00000000" "0000000B" "00000000" "TRAILER!!!\0\0\0\0", 124));
    /* only the permissions of a mode are taken: the kind is the call's */
    CHECK(bootcpio_begin(&c, small, sizeof small, 4) == 0);
    CHECK(bootcpio_dir(&c, "d", 0100000 | 0750) > 0 && bootcpio_file(&c, "d/f", "x", 1, 0040000 | 0640) > 0);
    CHECK(bootcpio_end(&c) > 0 && !kernel_reads(small, c.len) && g_seen_n == 2);
    CHECK(g_seen[0].mode == (K_IFDIR | 0750) && g_seen[1].mode == (K_IFREG | 0640));

    for (int i = 0; i < 8; i++) free(d[i]);
}

/* Every size of buffer from none to more than enough, in a buffer of exactly
 * that size (a byte written past it is the sanitizer's to see) and in one
 * with marked bytes after it (seen here): each entry goes in whole or not at
 * all, the end always fits, and what's there reads back. */
static void every_boundary(void)
{
    static const unsigned char bytes[8] = "1234567";
    const struct want want[] = {
        {"d", 1, 0755, NULL, 0},
        {"d/a", 0, 0644, bytes, 1},
        {"d/bb", 0, 0644, bytes, 5},
        {"d/e", 1, 0755, NULL, 0},
        {"d/e/f", 0, 0644, bytes, 0},
        {"g", 0, 0644, bytes, 4},
    };
    const int n = (int)(sizeof want / sizeof want[0]);
    static const int parent[] = {-1, 0, 0, 0, 3, -1};              /* the folder each is in */
    static const uint32_t blocks[] = {4, 512};
    int refused[8] = {0}, too_small = 0, whole = 0;
    uint32_t all = 0;
    for (int i = 0; i < n; i++) all += need(&want[i]);

    for (int b = 0; b < 2; b++) {
        uint32_t block = blocks[b];
        for (uint32_t cap = 0; cap <= all + BOOTCPIO_TRAILER + 2 * block + 3; cap++) {
            for (int marked = 0; marked < 2; marked++) {
                unsigned char *buf = malloc(marked ? cap + 32 : cap ? cap : 1);   /* (unmarked: exactly cap bytes) */
                unsigned char *before = malloc(cap + 1);
                if (!buf || !before) { printf("FAIL: no memory\n"); exit(1); }
                if (marked) memset(buf + cap, 0x5a, 32);
                uint32_t room = cap & ~(block - 1), used = 0;
                struct bootcpio c;
                int in[8] = {0}, kept = 0;
                struct want got[8];
                int32_t r = bootcpio_begin(&c, buf, cap, block);
                if (room < BOOTCPIO_TRAILER) {
                    too_small++;
                    CHECKF(r == BOOTCPIO_FULL, "cap %u: began with no room for the trailer", cap);
                    CHECK(bootcpio_dir(&c, "d", 0755) == BOOTCPIO_BAD && bootcpio_end(&c) == BOOTCPIO_BAD);
                } else {
                    CHECKF(r == 0 && c.cap == room, "cap %u block %u: begin", cap, block);
                    for (int i = 0; i < n; i++) {
                        memcpy(before, buf, used);
                        r = put(&c, &want[i]);
                        if (parent[i] >= 0 && !in[parent[i]]) {
                            CHECKF(r == BOOTCPIO_BAD, "cap %u: %s went in without its folder", cap, want[i].name);
                        } else if (used + need(&want[i]) + BOOTCPIO_TRAILER <= room) {
                            used += need(&want[i]);
                            CHECKF(r == (int32_t)used, "cap %u block %u: %s should fit", cap, block, want[i].name);
                            in[i] = 1;
                            got[kept++] = want[i];
                            continue;
                        } else {
                            CHECKF(r == BOOTCPIO_FULL, "cap %u block %u: %s shouldn't fit", cap, block, want[i].name);
                            refused[i]++;
                        }
                        /* refused: nothing of it left behind */
                        CHECKF(c.len == used && !memcmp(before, buf, used), "cap %u: %s refused, but the archive changed", cap, want[i].name);
                    }
                    uint32_t total = (used + BOOTCPIO_TRAILER + block - 1) & ~(block - 1);
                    r = bootcpio_end(&c);
                    CHECKF(r == (int32_t)total && total <= cap && total % block == 0, "cap %u block %u: the end at %d, want %u", cap, block, r, total);
                    if (r > 0) check_reads(buf, (size_t)r, got, kept, "boundary");
                    if (kept == n) whole++;
                }
                if (marked)
                    for (int i = 0; i < 32; i++)
                        if (buf[cap + i] != 0x5a) { CHECKF(0, "cap %u block %u: byte %d past the buffer written", cap, block, i); break; }
                free(buf);
                free(before);
            }
        }
    }
    /* (the loop did meet every case: each entry refused for room at some
     * size, sizes with no room at all, sizes with room for everything) */
    for (int i = 0; i < n; i++) CHECKF(refused[i] > 0, "%s was never refused for room", want[i].name);
    CHECK(too_small > 0 && whole > 0);

    /* the exact byte: room for an entry and the trailer, and one short of it */
    unsigned char buf[1024];
    struct bootcpio c;
    uint32_t one = pad4(BOOTCPIO_HDR + 2) + 8;                      /* "f" with 8 bytes */
    CHECK(bootcpio_begin(&c, buf, one + BOOTCPIO_TRAILER, 4) == 0);
    CHECK(bootcpio_file(&c, "f", bytes, 8, 0644) == (int32_t)one && bootcpio_end(&c) == (int32_t)(one + BOOTCPIO_TRAILER));
    CHECK(bootcpio_begin(&c, buf, one + BOOTCPIO_TRAILER - 1, 4) == 0);   /* (3 of them are rounded away) */
    CHECK(bootcpio_file(&c, "f", bytes, 8, 0644) == BOOTCPIO_FULL);
    CHECK(bootcpio_file(&c, "f", bytes, 4, 0644) == (int32_t)one - 4);    /* (a smaller one still goes in) */
    CHECK(bootcpio_end(&c) == (int32_t)one - 4 + (int32_t)BOOTCPIO_TRAILER);
    /* lengths no buffer holds, the sums of which would wrap round */
    CHECK(bootcpio_begin(&c, buf, sizeof buf, 4) == 0);
    CHECK(bootcpio_file(&c, "huge", bytes, 0xffffffffu, 0644) == BOOTCPIO_FULL);
    CHECK(bootcpio_file(&c, "huge", bytes, 0xfffffffdu, 0644) == BOOTCPIO_FULL);
    CHECK(bootcpio_file(&c, "huge", bytes, 0x80000000u, 0644) == BOOTCPIO_FULL);
    CHECK(bootcpio_file(&c, "huge", bytes, sizeof buf, 0644) == BOOTCPIO_FULL && c.len == 0);
    /* a buffer that isn't a multiple of the block: the whole blocks of it */
    static unsigned char pages[3 * 4096 + 100];
    CHECK(bootcpio_begin(&c, pages, sizeof pages, 4096) == 0 && c.cap == 3 * 4096);
    CHECK(bootcpio_file(&c, "f", bytes, 8, 0644) > 0 && bootcpio_end(&c) == 4096);
    CHECK(bootcpio_begin(&c, pages, 4095, 4096) == BOOTCPIO_FULL);
    CHECK(bootcpio_begin(&c, pages, 123, 4) == BOOTCPIO_FULL && bootcpio_begin(&c, pages, 124, 4) == 0);
    CHECK(bootcpio_end(&c) == 124 && !kernel_reads(pages, 124) && g_seen_n == 0);   /* an archive of nothing */
}

/* Names that can't be, and the order the kernel needs. */
static void names(void)
{
    unsigned char buf[4096];
    struct bootcpio c;
    char longest[BOOTCPIO_NAME_MAX + 2];
    CHECK(bootcpio_begin(&c, buf, sizeof buf, 4) == 0);
    static const char *const bad[] = {"", "/", "/abs", "abs/", "a//b", ".", "..", "a/.", "a/..", "./a", "../a", "a/./b", "a/../b", "TRAILER!!!"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECKF(bootcpio_dir(&c, bad[i], 0755) == BOOTCPIO_BAD, "a folder named \"%s\"", bad[i]);
        CHECKF(bootcpio_file(&c, bad[i], "x", 1, 0644) == BOOTCPIO_BAD, "a file named \"%s\"", bad[i]);
    }
    CHECK(bootcpio_dir(&c, NULL, 0755) == BOOTCPIO_BAD && bootcpio_file(&c, NULL, "x", 1, 0644) == BOOTCPIO_BAD);
    CHECK(c.len == 0);
    /* a dot in a name, or at its start, is a name like any other */
    CHECK(bootcpio_file(&c, ".hidden", "x", 1, 0644) > 0 && bootcpio_file(&c, "..x", "x", 1, 0644) > 0);
    CHECK(bootcpio_file(&c, "a.b", "x", 1, 0644) > 0 && bootcpio_file(&c, "TRAILER!!!!", "x", 1, 0644) > 0);
    /* the folder first: a file in none, in one not added yet, in a file */
    CHECK(bootcpio_file(&c, "d/f", "x", 1, 0644) == BOOTCPIO_BAD);
    CHECK(bootcpio_dir(&c, "d/e", 0755) == BOOTCPIO_BAD);
    CHECK(bootcpio_file(&c, "a.b/f", "x", 1, 0644) == BOOTCPIO_BAD && bootcpio_dir(&c, "a.b/d", 0755) == BOOTCPIO_BAD);
    CHECK(bootcpio_dir(&c, "d", 0755) > 0 && bootcpio_file(&c, "d/f", "x", 1, 0644) > 0);
    CHECK(bootcpio_file(&c, "d/e/f", "x", 1, 0644) == BOOTCPIO_BAD);          /* (d is there, d/e isn't) */
    CHECK(bootcpio_dir(&c, "d/e", 0755) > 0 && bootcpio_file(&c, "d/e/f", "x", 1, 0644) > 0);
    CHECK(bootcpio_file(&c, "dd/f", "x", 1, 0644) == BOOTCPIO_BAD);           /* (not d's: a name is compared whole) */
    CHECK(bootcpio_file(&c, "d/e/ff", "x", 1, 0644) > 0);
    /* the same name twice, as file or folder */
    CHECK(bootcpio_file(&c, "d/f", "y", 1, 0644) == BOOTCPIO_BAD && bootcpio_dir(&c, "d/f", 0755) == BOOTCPIO_BAD);
    CHECK(bootcpio_dir(&c, "d", 0755) == BOOTCPIO_BAD && bootcpio_file(&c, "d", "y", 1, 0644) == BOOTCPIO_BAD);
    /* bytes that aren't there */
    CHECK(bootcpio_file(&c, "none", NULL, 1, 0644) == BOOTCPIO_BAD && bootcpio_file(&c, "none", NULL, 0, 0644) > 0);
    /* the longest name, and one more */
    memset(longest, 'n', sizeof longest);
    longest[BOOTCPIO_NAME_MAX + 1] = '\0';
    CHECK(bootcpio_file(&c, longest, "x", 1, 0644) == BOOTCPIO_BAD);
    longest[BOOTCPIO_NAME_MAX] = '\0';
    CHECK(bootcpio_file(&c, longest, "x", 1, 0644) > 0);
    CHECK(bootcpio_end(&c) > 0);
    const char *why = kernel_reads(buf, c.len);
    CHECKF(!why && g_seen_n == 11, "the kernel's reading: %s (%d entries)", why ? why : "all", g_seen_n);

    /* what can't begin */
    CHECK(bootcpio_begin(NULL, buf, sizeof buf, 4) == BOOTCPIO_BAD);
    CHECK(bootcpio_begin(&c, NULL, sizeof buf, 4) == BOOTCPIO_BAD);
    static const uint32_t no_block[] = {0, 1, 2, 3, 6, 12, 4097};
    for (size_t i = 0; i < sizeof no_block / sizeof no_block[0]; i++)
        CHECKF(bootcpio_begin(&c, buf, sizeof buf, no_block[i]) == BOOTCPIO_BAD, "a block of %u", no_block[i]);
    /* ...and after a begin that didn't, nothing goes anywhere */
    CHECK(bootcpio_dir(&c, "d", 0755) == BOOTCPIO_BAD && bootcpio_file(&c, "f", "x", 1, 0644) == BOOTCPIO_BAD);
    CHECK(bootcpio_end(&c) == BOOTCPIO_BAD && bootcpio_end(NULL) == BOOTCPIO_BAD);
    CHECK(bootcpio_dir(NULL, "d", 0755) == BOOTCPIO_BAD);

    /* the kernel's reading does notice what it's there to notice: an archive
     * made by hand with a file before its folder, a file with two links, a
     * header off the multiple of 4 */
    CHECK(bootcpio_begin(&c, buf, sizeof buf, 4) == 0);
    CHECK(bootcpio_dir(&c, "d", 0755) == 112 && bootcpio_file(&c, "d/f", "x", 1, 0644) > 0 && bootcpio_end(&c) > 0);
    CHECK(!kernel_reads(buf, c.len));
    unsigned char twisted[4096];
    memcpy(twisted, buf + 112, c.len - 112);                       /* (without the folder's entry) */
    why = kernel_reads(twisted, c.len - 112);
    CHECKF(why && strstr(why, "before its folder"), "a file before its folder: %s", why ? why : "read");
    memcpy(twisted, buf, c.len);
    twisted[112 + 6 + 8 * 4 + 7] = '2';                            /* (the file's links) */
    why = kernel_reads(twisted, c.len);
    CHECKF(why && strstr(why, "hard link"), "a file with two links: %s", why ? why : "read");
    twisted[0] = 0;
    memcpy(twisted + 1, buf, c.len);
    why = kernel_reads(twisted, c.len + 1);
    CHECKF(why && strstr(why, "multiple of 4"), "a header one byte on: %s", why ? why : "read");
}

int main(void)
{
    umask(022);
    whole_archives();
    every_boundary();
    names();
    return t_result();
}
