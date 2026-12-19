/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "core/fsafe.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int file_replace(const char *tmp, const char *path)
{
    if (rename(tmp, path)) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);       /* its entry, where it is now, and the FAT */
    if (fd >= 0) { fsync(fd); close(fd); }
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) *slash = '\0';
    else snprintf(dir, sizeof dir, "%s", slash ? "/" : ".");
    fd = open(dir, O_RDONLY | O_CLOEXEC);            /* (tmp's entry gone) */
    if (fd >= 0) { fsync(fd); close(fd); }
    return 0;
}

int file_put_small(const char *path, const char *text, int sync)
{
    char rec[64];
    size_t n = strlen(text);
    if (n > sizeof rec - 2) return -1;
    memset(rec, ' ', sizeof rec);
    memcpy(rec, text, n);
    rec[sizeof rec - 1] = '\n';
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int ok = pwrite(fd, rec, sizeof rec, 0) == (ssize_t)sizeof rec;
    if (ok && sync) fdatasync(fd);
    if (close(fd)) ok = 0;
    return ok ? 0 : -1;
}

int file_unreadable(const char *path)
{
    FILE *f = fopen(path, "rbe");
    if (!f) return errno != ENOENT && errno != ENOTDIR;
    char b[16];
    int bad = fread(b, 1, sizeof b, f) == 0 && ferror(f);
    fclose(f);
    return bad;
}

int file_commit(FILE *f, int ok, const char *tmp, const char *path)
{
    ok = !ferror(f) && ok;
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || file_replace(tmp, path)) { unlink(tmp); return -1; }
    return 0;
}

int file_tmp_name(char *out, size_t cap, const char *path)
{
    int n = snprintf(out, cap, "%s.tmp", path);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

int file_write_whole(const char *path, const void *a, size_t an, const void *b, size_t bn)
{
    char tmp[1100];
    if (file_tmp_name(tmp, sizeof tmp, path)) return -1;
    FILE *f = fopen(tmp, "wbe");
    if (!f) return -1;
    int ok = (!an || fwrite(a, 1, an, f) == an) && (!b || !bn || fwrite(b, 1, bn, f) == bn);
    return file_commit(f, ok, tmp, path);
}

char *file_read_all(const char *path, size_t max, size_t *len, int *unread)
{
    if (unread) *unread = 0;
    FILE *f = fopen(path, "rbe");
    if (!f) {
        if (unread) *unread = errno != ENOENT;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = n < 0 || (size_t)n > max ? NULL : malloc((size_t)n + 1);
    size_t got = b ? fread(b, 1, (size_t)n, f) : 0;
    fclose(f);
    if (!b || got != (size_t)n) {
        if (unread) *unread = 1;
        free(b);
        return NULL;
    }
    b[got] = '\0';
    if (len) *len = got;
    return b;
}

/* a's contents were written after b's */
static int written_later(const struct stat *a, const struct stat *b)
{
#ifdef __APPLE__
    const struct timespec *ta = &a->st_mtimespec, *tb = &b->st_mtimespec;
#else
    const struct timespec *ta = &a->st_mtim, *tb = &b->st_mtim;
#endif
    return ta->tv_sec != tb->tv_sec ? ta->tv_sec > tb->tv_sec : ta->tv_nsec > tb->tv_nsec;
}

/* The first name dir lists twice, into name (256 bytes): 1, or 0 (none; or
 * the folder has more names than are looked at here, 512: the data folder
 * has a few dozen). */
static int listed_twice(const char *dir, char *name)
{
    enum { MOST = 512 };
    DIR *d = opendir(dir);
    if (!d) return 0;
    char (*seen)[256] = NULL;
    size_t n = 0, cap = 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || strlen(e->d_name) > 255) continue;
        for (size_t i = 0; i < n && !found; i++) found = !strcmp(seen[i], e->d_name);
        if (found) { snprintf(name, 256, "%s", e->d_name); break; }
        if (n == cap) {
            if (cap >= MOST) break;
            size_t want = cap ? cap * 2 : 64;
            void *grown = realloc(seen, want * sizeof *seen);
            if (!grown) break;
            seen = grown; cap = want;
        }
        snprintf(seen[n++], 256, "%s", e->d_name);
    }
    closedir(d);
    free(seen);
    return found;
}

int file_dedupe(const char *dir)
{
    int mended = 0;
    char name[256];
    /* (a name can be there three times after two cuts: one pair a round) */
    for (int round = 0; round < 16 && listed_twice(dir, name); round++) {
        char path[1024], aside[1024];
        /* The name set aside is as long as the name, its last letter ~ (#
         * for a ~): exFAT renames that in place. A longer one (".dup") can
         * need more entries, written as a new set before the old one goes,
         * and a cut between leaves two names on one file's clusters: the
         * unlink below, at the next start, would then free a live file's. */
        if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path ||
            snprintf(aside, sizeof aside, "%s/%s", dir, name) >= (int)sizeof aside) break;
        char *last = aside + strlen(aside) - 1;
        *last = *last == '~' ? '#' : '~';
        struct stat first, other;
        /* (two folders of one name: nothing a save here leaves, left alone) */
        if (lstat(path, &first) || !S_ISREG(first.st_mode)) break;
        /* The one the name finds moved aside: the name then finds the other.
         * Each step leaves every file under a name of its own or under the
         * one it had; a cut after any of them, the next start goes on (a
         * .dup beside a single file of the name is a spare copy: left). */
        unlink(aside);
        if (rename(path, aside)) break;                 /* (a card that can't be written) */
        if (lstat(path, &other)) { rename(aside, path); break; }   /* no other after all: back */
        if (!S_ISREG(other.st_mode)) break;
        if (written_later(&first, &other)) {
            if (unlink(path) || rename(aside, path)) break;
        } else if (unlink(aside)) break;
        fprintf(stderr, "card: %s was there twice (a power cut while it was saved): the later one kept\n", path);
        mended++;
    }
    if (mended) {
        int fd = open(dir, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { fsync(fd); close(fd); }
    }
    return mended;
}
