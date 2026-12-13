/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The logs kept in RAM, kept short (logtrim.h). */
#include "core/logtrim.h"
#include "core/path.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int log_trim(const char *path, long cap, long keep)
{
    if (keep <= 0 || keep > cap) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= cap) {
        close(fd);
        return 0;
    }
    /* (the tail in memory for a moment, and the byte before it: 64 KB at
     * most, given back at once) */
    size_t want = (size_t)keep + 1;
    char *buf = malloc(want);
    if (!buf) { close(fd); return -1; }
    off_t from = st.st_size - keep - 1;
    size_t n = 0;
    while (n < want) {
        ssize_t r = pread(fd, buf + n, want - n, from + (off_t)n);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    if (n < 2) { free(buf); return -1; }   /* (cut meanwhile by someone else) */
    /* From the first whole line on (not a line cut in two at the top): at
     * once if the byte before ends a line, else after the first line end in
     * what's kept, if there's one before its last byte */
    size_t start = 1;
    if (buf[0] != '\n') {
        char *nl = memchr(buf + 1, '\n', n - 1);
        if (nl && (size_t)(nl + 1 - buf) < n) start = (size_t)(nl + 1 - buf);
    }
    /* In place: emptied, then the tail written back. O_APPEND as the writers
     * have it, so a line one of them adds meanwhile is kept, not overwritten. */
    int w = open(path, O_WRONLY | O_TRUNC | O_APPEND | O_CLOEXEC);
    int rc = w < 0 ? -1 : 1;
    for (size_t i = start; w >= 0 && i < n;) {
        ssize_t r = write(w, buf + i, n - i);
        if (r <= 0) { rc = -1; break; }
        i += (size_t)r;
    }
    if (w >= 0) close(w);
    free(buf);
    return rc;
}

int log_trim_dir(const char *dir, const char *own, const char *extra)
{
    int cut = 0;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.' || !path_ends(e->d_name, ".log")) continue;   /* (as the shell's *.log) */
        char path[512];
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        int mine = own && !strcmp(e->d_name, own);
        if (log_trim(path, mine ? LOGTRIM_PLAYER_CAP : LOGTRIM_OTHER_CAP,
                     mine ? LOGTRIM_PLAYER_KEEP : LOGTRIM_OTHER_KEEP) == 1) cut++;
    }
    if (d) closedir(d);
    if (extra && log_trim(extra, LOGTRIM_OTHER_CAP, LOGTRIM_OTHER_KEEP) == 1) cut++;
    return cut;
}
