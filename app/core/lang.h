/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Translations of the UI's own text (not the music's). A language is a UTF-8
 * file, fathom/lang/NAME.txt on the card, its name the one shown in Settings >
 * Interface > Language, with one line per text:
 *
 *     # comments start with '#'
 *     Now playing = Reproduciendo
 *     Settings = Ajustes
 *
 * The English text, " = ", the translation; "\n" in either is a line break.
 * Text with no line stays in English, so a partial translation works.
 * tools/lang/strings.py lists the texts to translate.
 */
#ifndef FATHOM_LANG_H
#define FATHOM_LANG_H

#include <stddef.h>

/* The languages in dir (the files' names without ".txt"), sorted; how many. */
int  lang_list(const char *dir, char names[][64], int max);
/* Use the translations in path; NULL or "" goes back to English. 0 on success. */
int  lang_load(const char *path);
/* The translation of en, or en itself. */
const char *tr(const char *en);
/* How many texts the loaded language translates (0: English). */
int  lang_count(void);
/* fmt with each %s filled in, a then b: tr("%s of %s") with the numbers or
 * names in a translation's own order of words. Only %s: a translation is
 * never used as a printf format. */
void lang_fill(char *out, size_t cap, const char *fmt, const char *a, const char *b);
/* A key's name in a hint is written between angle brackets, here and in a language's
 * file: "<Play>: 7 days", "Hold <Back>". On the screen the brackets aren't shown and the
 * name is in the theme's accent: keys_mark puts KEY_MARK_ON and KEY_MARK_OFF in the
 * brackets' places (in s itself: the same length), which the labels draw as nothing and
 * colour the letters between (patches/lvgl/0009). The keys' names only (Play, Back, Menu,
 * Prev, Next, Power): any other text in brackets stays as it is. How many it marked. */
#define KEY_MARK_ON  '\x01'
#define KEY_MARK_OFF '\x02'
int keys_mark(char *s);
/* tr(en) with its keys' names marked: the same text every time for the same en, kept
 * for good (a few dozen hints). For the UI's own texts, never a song's or an album's
 * name: one that reads "<Play>" keeps its brackets. Without the memory for the copy,
 * or longer than a hint is: tr(en), brackets and all. */
const char *tr_keys(const char *en);
/* The translation of en with its %s filled in (lang_fill). */
void tr_fill(char *out, size_t cap, const char *en, const char *a, const char *b);
/* A text for tools/lang/strings.py's list, translated later (tables) */
#define N_(s) s

#endif
