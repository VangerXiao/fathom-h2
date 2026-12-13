/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A path's extension, found in one place (the tags' reader, the playlists',
 * the CUE sheets' and the library each looked for it their own way). In a
 * header: some of those files are built on their own (a test, a tool). */
#ifndef FATHOM_PATH_H
#define FATHOM_PATH_H

#include <string.h>
#include <strings.h>

/* What follows the last '.' of the path's last part ("flac" of
 * "/music/a.b/song.flac"): "" if that part has no '.'. */
static inline const char *path_ext(const char *path)
{
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    return (dot && (!slash || dot > slash)) ? dot + 1 : "";
}

/* 1 if s ends with suffix (path_ends_ci: whatever the case of its letters),
 * the lengths counted here and not by hand at each place. A string that is
 * the suffix and nothing else ends with it too: a caller that wants a name
 * before ".log" refuses the names that start with '.' itself. */
static inline int path_ends(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

static inline int path_ends_ci(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcasecmp(s + a - b, suffix);
}

#endif
