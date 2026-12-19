/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * What the artist's half (artistinfo.c) and the album's (albuminfo.c) of the
 * lookups in net/artistinfo.h share: not for anyone else.
 */
#ifndef FATHOM_ARTISTINFO_INT_H
#define FATHOM_ARTISTINFO_INT_H

#include <stddef.h>

#include "net/json.h"

#define AI_LANG "en"                   /* the Wikipedia read, and the language of Wikidata's names */

/* s as a search's phrase: in quotes, its own quotes and backslashes escaped */
void ai_phrase(const char *s, char *out, size_t cap);
int  ai_mbid_ok(const char *s);        /* a MusicBrainz id's shape */
int  ai_qid_ok(const char *s);         /* a Wikidata entry's ("Q" and digits) */
/* The same name, as cf_norm compares (title: as album titles, edition notes apart) */
int  ai_same_name(const char *a, const char *b, int title);
/* A member's text as one line (no line breaks or tabs) into out; "" without it */
void ai_get_line(json_t obj, const char *member, char *out, size_t cap);
/* Whether name's words are in full's, in a row and whole; both as cf_norm gives them */
int  ai_words_in(const char *full, const char *name);
void ai_year_of(const char *date, char *out, size_t cap);   /* "1998-03" -> "1998"; "" when it has none */
/* A property's values in a Wikidata entry's claims, up to max, each under 40
 * bytes: those of its best rank, real values only. kind: 'q' an entry's id,
 * 's' a string, 't' a time's year, 'Q' as 'q' with the normal ones after the
 * preferred. How many. */
int  ai_claim_values(json_t claims, const char *prop, char kind, char out[][40], int max);
/* An entry's English name in a labels answer's "entities" ("": it has none) */
void ai_wd_label(json_t ents, const char *id, char *out, size_t cap);
/* MusicBrainz: the three genres most have named; the Wikidata entry named (24 bytes; "": none) */
void ai_mb_genres(json_t root, char *out, size_t cap);
void ai_mb_wikidata(json_t root, char *qid);

#endif
