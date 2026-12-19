/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Files replaced so that a power cut leaves the old one or the new one, on
 * the card's FAT too.
 *
 * rename() over a file there only changes the entry in memory: on the card it
 * goes on naming the old file's clusters, which the next fsync of anything
 * frees (the kernel writes the entry with the renamed file's inode, up to 30 s
 * later; replaced again within that, as the queue was every 10 s, never). A
 * cut then leaves an entry naming freed clusters: the next save frees them
 * again, the kernel calls the card damaged ("deleting FAT entry beyond EOF")
 * and, mounted the usual way, makes it read-only: nothing is saved that
 * session, nor in any after it, until the card is repaired on a computer.
 * (The card is mounted dirsync as well, which makes rename itself write the
 * entry: usr/lib/fathom/card.sh. This is for a kernel that doesn't.)
 */
#ifndef FATHOM_FSAFE_H
#define FATHOM_FSAFE_H

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/* rename(tmp, path), then the entry and the folder written to the card: 0, or
 * -1 if the rename failed (tmp is still there: the caller's to remove). tmp's
 * contents are the caller's to fsync before. */
int file_replace(const char *tmp, const char *path);

/* A whole file from memory, safely: written beside it (path + ".tmp"), on
 * the card (fsync), then put in its place with file_replace. a, then b if
 * there is one (two pieces without joining them first; b NULL or bn 0: one).
 * 0; or -1 with the file that was there untouched and nothing left beside it.
 * The folder must exist. (Leftovers of a cut are swept by their ".tmp".) */
int file_write_whole(const char *path, const void *a, size_t an, const void *b, size_t bn);

/* path's ".tmp" name, the one the writers here use, into out (cap bytes).
 * -1 when it doesn't fit: cut short it was another file's name, or path's
 * own (opened to write, path was emptied before anything was replaced). */
int file_tmp_name(char *out, size_t cap, const char *path);

/* The end of the same for a file written a line at a time: f, open on tmp, is
 * flushed, put on the card and closed, then tmp takes path's place. ok: what
 * the caller's own writing came to (0: nothing is replaced). 0; or -1 with
 * tmp removed and path as it was. f is closed either way. */
int file_commit(FILE *f, int ok, const char *tmp, const char *path);

/* A name that dir holds twice made one again, the file written last kept:
 * how many names were mended (0: none was double, the usual; one listing of
 * the folder). For the data folder at the player's start, before anything in
 * it is read.
 * On an exFAT card rename() onto a name that exists writes the new entry and
 * then deletes the old one (Linux's fs/exfat; FAT32's turns the one entry to
 * the new file instead), and a power cut between the two leaves both. Linux
 * mounts that without a word and reads whichever comes first in the folder,
 * which can be the old file; the other stays for good, and after a later
 * save it can be the one that comes first: settings or a queue from the day
 * of the cut are back. (Seen on the H2, 6.18: the name listed twice, the
 * first read, the second there once the first is renamed away.) */
int file_dedupe(const char *dir);

/* A whole file into memory, malloc'd, a NUL after its last byte (*len, when
 * given: its length, which may be 0). NULL: there's no such file, or (*unread
 * set, when given) it's there and couldn't be read, all of it: it can't be
 * opened, it's longer than max bytes, there's no memory for it, the read
 * stopped short. A file that couldn't be read isn't one that's empty: what
 * reads it to write it again wrote the little it had over the rest. */
char *file_read_all(const char *path, size_t max, size_t *len, int *unread);

/* A small text (a number or two, under 60 bytes) kept in a file of its own,
 * written over itself in place: no cluster or entry changes after the first
 * time, so nothing a cut can leave dangling. Read it back with fscanf: the
 * rest of its 64 bytes are spaces. sync: on the card before returning (one
 * sector), else within the kernel's half minute. 0, or -1. */
int file_put_small(const char *path, const char *text, int sync);

/* A file that is there and can't be read just now: it can't be opened for a
 * reason other than not being there, or its first bytes give an error (the
 * card). 1 then; 0 if it reads, is empty, or isn't there. For telling "try
 * again later" from "this file is no good". */
int file_unreadable(const char *path);

/* n bytes of f from its byte `at` into buf: 0, or -1 if it couldn't be
 * sought to or fewer came (a zip's directory, a DSD file's chunks). Here in
 * the header: the decoders are also built into tools without fsafe.c. */
static inline int file_read_at(FILE *f, uint64_t at, void *buf, size_t n)
{
    return fseeko(f, (off_t)at, SEEK_SET) == 0 && fread(buf, 1, n, f) == n ? 0 : -1;
}

/* The first line of a small text file into buf (cap bytes), without its line
 * end ("\n" or "\r\n"; a longer line is cut at cap - 1): 0, or -1 with buf
 * "" when there is no such file or nothing in it. Opened close-on-exec. In
 * the header: uninstall.c is also built without fsafe.c (a test, the fuzzer). */
static inline int file_first_line(const char *path, char *buf, size_t cap)
{
    buf[0] = '\0';
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    int ok = fgets(buf, (int)cap, f) != NULL;
    fclose(f);
    if (!ok) { buf[0] = '\0'; return -1; }
    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

/* There is something at path (a file, a folder: whatever stat() finds). */
static inline int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* What was read or written of fd leaves the page cache (len bytes from off;
 * 0, 0: all of it): tens of megabytes of an update or a download would
 * otherwise push out the music's cached pages and the player's own code, in
 * the H2's little RAM. Where the system can't be told, nothing. */
static inline void file_drop_cache(int fd, off_t off, off_t len)
{
#ifdef POSIX_FADV_DONTNEED
    posix_fadvise(fd, off, len, POSIX_FADV_DONTNEED);
#else
    (void)fd; (void)off; (void)len;
#endif
}

#endif
