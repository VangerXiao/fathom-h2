/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * What layout.c (the tables, and a layout at work), layout_parse.c (the reader) and
 * layout_check.c (a theme's folder checked) have for each other, and nothing else includes.
 * The interface is layout.h.
 */
#ifndef FATHOM_LAYOUT_INTERNAL_H
#define FATHOM_LAYOUT_INTERNAL_H

#include "ui/layout.h"

/* Which screens each is for */
/* (Now Playing's calls and states are the footer's and the header's too: what plays, under a
 * list and over every screen) */
enum { WHERE_ANY = 0xFFFF, WHERE_FTR = 1 << LAYOUT_FOOTER, WHERE_HDR = 1 << LAYOUT_HEADER, WHERE_NP = 1 << LAYOUT_NOWPLAYING | WHERE_FTR | WHERE_HDR,
       WHERE_NPONLY = 1 << LAYOUT_NOWPLAYING,
       WHERE_HDRFTR = WHERE_HDR | WHERE_FTR,      /* (the screen's name: the footer's too, for a theme with no header) */
       WHERE_LIST = 1 << LAYOUT_LIST | 1 << LAYOUT_HOME | 1 << LAYOUT_ALBUMS | 1 << LAYOUT_SONGS | 1 << LAYOUT_SETTINGS |
                    1 << LAYOUT_ARTISTS | 1 << LAYOUT_STATIONS };
extern const uint16_t LAYOUT_CALL_WHERE[LC_N], LAYOUT_FLAG_WHERE[LF_N], LAYOUT_KIND_WHERE[LK_N];

/* The call a text names where s is, a "{" that opens one (not "{{", a brace: the caller's to pass
 * over): its number (LC_*), or -1 if no call has that name. *end is its "}"; NULL (and -1) when the
 * "{" is never closed. */
int layout_call_at(const char *s, const char **end);

/* The names of a list, for a message: "left, center, right" */
const char *layout_words(const char *const *opts, int n);

/* The first element of a kind among the first n (-1: none), and how many of it they have */
static inline int first_kind(const layout_t *l, int kind, int n)
{
    for (int k = 0; k < n; k++) if (l->el[k].kind == kind) return k;
    return -1;
}

static inline int count_kind(const layout_t *l, int kind, int n)
{
    int c = 0;
    for (int k = 0; k < n; k++) c += l->el[k].kind == kind;
    return c;
}

#endif
