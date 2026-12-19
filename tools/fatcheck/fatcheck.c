/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * fathom-fatcheck (on the H2): list a folder with fatwalk (reading the FAT
 * directly) and with readdir + stat (as the kernel shows it), and compare
 * every path, date and size. Checks fatwalk on real cards, FAT32 or exFAT.
 *
 *   fathom-fatcheck /dev/mmcblk0p1 /mnt/sd Music
 *
 * The two listings on their own, to keep or to diff: one line a file,
 * "path<TAB>mtime<TAB>size", sorted by path (bytes), a control character or
 * backslash in a name written \xNN.
 *
 *   fathom-fatcheck --list-direct /dev/mmcblk0p1 /mnt/sd Music    read from the partition (or a card image)
 *   fathom-fatcheck --list-kernel /mnt/sd Music                   readdir() + lstat() of /mnt/sd/Music
 *
 * ("" for the card's root. Both leave out names starting with '.' and what
 * lies more than 16 folders down, as the library's own walk does.) The direct
 * one exits 2 and prints nothing when the walk gives up (-1: the player would
 * walk the folder the ordinary way), saying why on an exFAT card.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "library/exfatwalk.h"
#include "library/fatwalk.h"

typedef struct { char *p; long long mt, sz; } ent_t;
typedef struct { ent_t *v; int n, cap; } list_t;

static void add(list_t *l, const char *p, long long mt, long long sz)
{
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 4096; l->v = realloc(l->v, (size_t)l->cap * sizeof *l->v); }
    l->v[l->n].p = strdup(p); l->v[l->n].mt = mt; l->v[l->n].sz = sz; l->n++;
}

static int on_file(const char *p, int64_t mt, int64_t sz, void *ctx) { add(ctx, p, mt, sz); return 0; }
static int no_file(const char *p, int64_t mt, int64_t sz, void *ctx) { (void)p; (void)mt; (void)sz; (void)ctx; return 0; }

static void walk(const char *dir, list_t *l)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    char p[2048];
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(p, l);
        else add(l, p, (long long)st.st_mtime, (long long)st.st_size);
    }
    closedir(d);
}

static int cmp(const void *a, const void *b) { return strcmp(((const ent_t *)a)->p, ((const ent_t *)b)->p); }

/* --list-kernel: the folder as the library's walk() goes through it (library.c):
 * names starting with '.' left out, 16 folders down and no further, what can't
 * be looked up passed over. */
static void walk_as_library(const char *dir, list_t *l, int depth)
{
    if (depth > 16) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    char p[4096 + 1024];
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk_as_library(p, l, depth + 1);
        else if (S_ISREG(st.st_mode)) add(l, p, (long long)st.st_mtime, (long long)st.st_size);
    }
    closedir(d);
}

static void print_list(list_t *l)
{
    qsort(l->v, (size_t)l->n, sizeof *l->v, cmp);
    for (int i = 0; i < l->n; i++) {
        for (const unsigned char *c = (const unsigned char *)l->v[i].p; *c; c++) {
            if (*c < 0x20 || *c == 0x7f || *c == '\\') printf("\\x%02X", *c);
            else putchar(*c);
        }
        printf("\t%lld\t%lld\n", l->v[i].mt, l->v[i].sz);
    }
}

static int is_exfat(const char *dev)
{
    unsigned char bs[16] = {0};
    int fd = open(dev, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, bs, sizeof bs);
    close(fd);
    return n == (ssize_t)sizeof bs && !memcmp(bs + 3, "EXFAT   ", 8);
}

/* A walk of an exFAT card that gave up: why (walked once more, for that alone) */
static void say_why(const char *dev, const char *mount, const char *rel)
{
    exfatwalk_stats_t st = {0};
    exfatwalk_opts_t o = {0};
    if (!is_exfat(dev)) return;
    if (exfatwalk_mount_opts(mount, &o)) {
        fprintf(stderr, "exfat: %s is mounted sys_tz or without iocharset=utf8: not walked directly\n", mount);
        return;
    }
    o.stats = &st;
    if (exfatwalk_opts(dev, mount, rel, &o, no_file, NULL) && st.why) fprintf(stderr, "exfat: %s\n", st.why);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* --dangling: entries whose first cluster the FAT says is free, or that isn't
 * one: what a rename over a file leaves on the card for up to 30 s (and a power
 * cut then for good), unless the card is mounted dirsync or the file is fsynced
 * after (core/fsafe.h). Reads the card only. */
static int dangling;
static void on_entry(const char *path, uint32_t start, uint32_t fat, uint32_t size, void *ctx)
{
    (void)ctx;
    if (!size) return;                                 /* (an empty file has no cluster) */
    if (start < 2 || fat == 0 || fat == 0xFFFFFFFFu) {
        printf("DANGLING %s: %u bytes, first cluster %u, FAT says %s\n", path, size, start,
               fat == 0 ? "free" : "no such cluster");
        dangling++;
    }
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "--list-direct")) {
        list_t a = {0};
        sync();                                        /* (as the library does before it reads the card itself) */
        if (fatwalk(argv[2], argv[3], argv[4], on_file, &a)) {
            fprintf(stderr, "the direct walk of %s gave up (-1)\n", argv[2]);
            say_why(argv[2], argv[3], argv[4]);
            return 2;
        }
        print_list(&a);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--list-kernel")) {
        list_t b = {0};
        char root[1024];
        snprintf(root, sizeof root, argv[3][0] ? "%s/%s" : "%s", argv[2], argv[3]);
        walk_as_library(root, &b, 0);
        print_list(&b);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "--dangling")) {
        if (is_exfat(argv[2])) { fprintf(stderr, "--dangling is for FAT32 cards: %s is exFAT\n", argv[2]); return 2; }
        fatwalk_set_entry_hook(on_entry, NULL);
        if (fatwalk(argv[2], argv[3], argv[4], no_file, NULL)) { fprintf(stderr, "can't read %s\n", argv[2]); return 2; }
        printf("%d dangling\n", dangling);
        return dangling ? 1 : 0;
    }
    if (argc != 4) {
        fprintf(stderr, "usage: %s DEV MOUNT FOLDER\n"
                        "       %s --list-direct DEV MOUNT FOLDER\n"
                        "       %s --list-kernel MOUNT FOLDER\n"
                        "       %s --dangling DEV MOUNT FOLDER\n", argv[0], argv[0], argv[0], argv[0]);
        return 2;
    }
    list_t a = {0}, b = {0};
    char root[1024];
    snprintf(root, sizeof root, "%s/%s", argv[2], argv[3]);
    double t0 = now();
    int rc = fatwalk(argv[1], argv[2], argv[3], on_file, &a);
    double t1 = now();
    walk(root, &b);
    double t2 = now();
    printf("fatwalk: rc %d, %d files, %.2f s; readdir: %d files, %.2f s\n", rc, a.n, t1 - t0, b.n, t2 - t1);
    if (rc) say_why(argv[1], argv[2], argv[3]);
    qsort(a.v, (size_t)a.n, sizeof *a.v, cmp);
    qsort(b.v, (size_t)b.n, sizeof *b.v, cmp);
    int i = 0, j = 0, diffs = 0;
    while (i < a.n || j < b.n) {
        int c = i >= a.n ? 1 : j >= b.n ? -1 : strcmp(a.v[i].p, b.v[j].p);
        if (c == 0) {
            if (a.v[i].mt != b.v[j].mt || a.v[i].sz != b.v[j].sz)
                if (diffs++ < 20) printf("differs: %s  fat %lld %lld  stat %lld %lld\n", a.v[i].p, a.v[i].mt, a.v[i].sz, b.v[j].mt, b.v[j].sz);
            i++; j++;
        } else if (c < 0) {
            if (diffs++ < 20) printf("only fatwalk: %s\n", a.v[i].p);
            i++;
        } else {
            if (diffs++ < 20) printf("only readdir: %s\n", b.v[j].p);
            j++;
        }
    }
    printf("%d differences\n", diffs);
    return diffs ? 1 : 0;
}
