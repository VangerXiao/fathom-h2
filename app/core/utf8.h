/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A character as UTF-8: written in one place (tags, cue sheets, playlists,
 * JSON, feeds, FAT's long names and the interface each had their own). */
#ifndef FATHOM_UTF8_H
#define FATHOM_UTF8_H

#include <stddef.h>
#include <stdint.h>

/* The code point c as 1 to 4 bytes at o (not ended with a 0); how many. What
 * may be written is the caller's business: a surrogate or a value past
 * U+10FFFF is encoded as it comes. */
static inline size_t utf8_encode(uint32_t c, char *o)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | ((c >> 6) & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* How much of s[0..n) to keep so that it doesn't end in a character cut
 * short (a lead byte whose following bytes didn't fit): n, or less by that
 * part of a character. For text cut to fit a buffer: a Japanese or accented
 * name cut in the middle of a character showed a broken one at its end.
 * Bytes that were never UTF-8 are left as they are. */
static inline size_t utf8_whole(const char *s, size_t n)
{
    size_t i = n;
    while (i > 0 && n - i < 3 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) i--;
    if (!i) return n;
    unsigned char c = (unsigned char)s[i - 1];
    size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    return n - (i - 1) < need ? i - 1 : n;
}

/* A text made one line, where it stands: its control characters (line
 * breaks, tabs: what taggers, CD databases and radio stations leave in
 * titles) as one space a run, none at the ends. */
static inline void utf8_one_line(char *s)
{
    size_t w = 0;
    int gap = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7F) { gap = 1; continue; }
        if (gap && w) s[w++] = ' ';
        gap = 0;
        s[w++] = (char)*p;
    }
    s[w] = '\0';
}

#endif
