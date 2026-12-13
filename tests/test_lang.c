/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Translations of the UI (app/core/lang.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/lang.h"
#include "test_util.h"

int main(void)
{
    char dir[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-lang");
    char path[300], other[300];
    snprintf(path, sizeof path, "%s/Espa\xC3\xB1ol.txt", dir);
    snprintf(other, sizeof other, "%s/Deutsch.txt", dir);
    FILE *f = fopen(path, "w");
    fputs("\xEF\xBB\xBF# a comment\n"
          "Now playing = Reproduciendo\n"
          "  Settings = Ajustes   \r\n"
          "Two\\nlines = Dos\\nl\xC3\xADneas\n"
          "no separator here\n"
          "A = B = C\n"                   /* the first \" = \" splits */
          "Empty = \n"
          "%s songs = %s canciones\n"
          "%s of %s = %s de %s\n"
          "Bad %s = %d %n %s\n", f);
    fclose(f);
    f = fopen(other, "w");
    fputs("Settings = Einstellungen\n", f);
    fclose(f);

    CHECK(!strcmp(tr("Settings"), "Settings"));            /* English to start with */
    CHECK(lang_load(path) == 0);
    CHECK(!strcmp(tr("Now playing"), "Reproduciendo"));
    CHECK(!strcmp(tr("Settings"), "Ajustes"));
    CHECK(!strcmp(tr("Two\nlines"), "Dos\nl\xC3\xADneas"));
    CHECK(!strcmp(tr("A"), "B = C"));
    CHECK(!strcmp(tr("Empty"), "Empty"));                 /* no translation: English */
    CHECK(!strcmp(tr("Albums"), "Albums"));
    CHECK(tr(NULL) == NULL && !strcmp(tr(""), ""));
    CHECK(lang_count() == 7);

    char names[8][64];
    CHECK(lang_list(dir, names, 8) == 2);
    CHECK(!strcmp(names[0], "Deutsch") && !strcmp(names[1], "Espa\xC3\xB1ol"));

    /* Texts with numbers or names: each %s filled in, in the translation's
     * own order; nothing else in a translation is a format (a "%d" stays) */
    char out[64];
    tr_fill(out, sizeof out, "%s songs", "12", NULL);
    CHECK(!strcmp(out, "12 canciones"));
    tr_fill(out, sizeof out, "%s of %s", "3", "40");
    CHECK(!strcmp(out, "3 de 40"));
    tr_fill(out, sizeof out, "Untranslated %s", "x", NULL);
    CHECK(!strcmp(out, "Untranslated x"));                /* English, filled in */
    tr_fill(out, sizeof out, "Bad %s", "x", NULL);
    CHECK(!strcmp(out, "%d %n x"));                       /* (never handed to printf) */
    lang_fill(out, 8, "%s and %s", "abcdef", "ghi");
    CHECK(!strcmp(out, "abcdef "));                       /* cut to the buffer */
    lang_fill(out, sizeof out, "%s %s %s", "a", NULL);
    CHECK(!strcmp(out, "a  "));                           /* a missing one: empty */
    /* Cut to the buffer between characters, never inside one (a Japanese
     * name, an emoji, or the translation's own text) */
    lang_fill(out, 6, "%s", "ab\xE3\x81\x82\xE3\x81\x84", NULL);
    CHECK_STR(out, "ab\xE3\x81\x82");                     /* (it fits whole) */
    lang_fill(out, 7, "%s", "ab\xE3\x81\x82\xE3\x81\x84", NULL);
    CHECK_STR(out, "ab\xE3\x81\x82");                     /* (one byte of the next: dropped) */
    lang_fill(out, 8, "%s", "ab\xE3\x81\x82\xE3\x81\x84", NULL);
    CHECK_STR(out, "ab\xE3\x81\x82");                     /* (two of its three) */
    lang_fill(out, 5, "x%s!", "\xF0\x9F\x8E\xB5", NULL);
    CHECK_STR(out, "x");                                  /* (three of an emoji's four) */
    lang_fill(out, 6, "x%s!", "\xF0\x9F\x8E\xB5", NULL);
    CHECK_STR(out, "x\xF0\x9F\x8E\xB5");
    lang_fill(out, 3, "\xE6\x9B\xB2 %s", "1", NULL);
    CHECK_STR(out, "");                                   /* (the format's own character) */
    lang_fill(out, 5, "%s", "\xC3\xA9\xC3\xA9\xC3\xA9", NULL);
    CHECK_STR(out, "\xC3\xA9\xC3\xA9");
    lang_fill(out, 4, "%s", "\x80\x80\x80\x80\x80", NULL);
    CHECK_STR(out, "\x80\x80\x80");                       /* (never UTF-8: cut as it comes) */
    lang_fill(out, 4, "%s", "ab\xE3\x81\x82", NULL);
    CHECK_STR(out, "ab");

    CHECK(lang_load(other) == 0 && !strcmp(tr("Settings"), "Einstellungen") && !strcmp(tr("Now playing"), "Now playing"));
    CHECK(lang_load(NULL) == 0 && !strcmp(tr("Settings"), "Settings") && lang_count() == 0);
    CHECK(lang_load("/nonexistent/x.txt") == -1 && !strcmp(tr("Settings"), "Settings"));

    /* ---- a key's name in a hint: its brackets become the marks the labels colour between ---- */
    {
        char k[] = "<Play> or <Back>: done. <Menu>, <Prev>, <Next>, hold <Power>";
        size_t len = strlen(k);
        CHECK(keys_mark(k) == 6 && strlen(k) == len);
        CHECK_STR(k, "\x01Play\x02 or \x01" "Back\x02: done. \x01Menu\x02, \x01Prev\x02, \x01Next\x02, hold \x01Power\x02");
        CHECK(keys_mark(k) == 0);                          /* (marked already: nothing more) */
        /* anything else in brackets is somebody's text, and stays */
        char not[] = "<Untitled> a < b > c <Play <play> <Player> <> <Play >Back> 1<2";
        char was[sizeof not];
        memcpy(was, not, sizeof not);
        CHECK(keys_mark(not) == 0 && !strcmp(not, was));
        char end[] = "<Play", empty[] = "";
        CHECK(keys_mark(end) == 0 && keys_mark(empty) == 0);

        /* tr_keys: the translation, marked; the same text each time */
        const char *a = tr_keys("<Play>: 7 days"), *b = tr_keys("<Play>: 7 days");
        CHECK_STR(a, "\x01Play\x02: 7 days");
        CHECK(a == b);
        const char *plain = "Nothing queued after this track";
        CHECK(tr_keys(plain) == plain);                    /* (no key in it: as tr gives it) */
        const char *other_brackets = "<Untitled>";
        CHECK(tr_keys(other_brackets) == other_brackets);
        CHECK(tr_keys(NULL) == NULL && !strcmp(tr_keys(""), ""));
        static char longer[700];                           /* longer than a hint is: left as it is */
        memset(longer, 'a', sizeof longer - 1);
        memcpy(longer + 10, "<Play>", 6);
        CHECK(tr_keys(longer) == longer);
        /* a language's line keeps the brackets on both sides, and its translation is marked */
        FILE *kf = fopen(path, "w");
        fputs("<Play>: 7 days = <Play>: 7 d\xC3\xAD" "as\n<Back>: done = Listo: <Back>\n", kf);
        fclose(kf);
        CHECK(lang_load(path) == 0);
        CHECK_STR(tr_keys("<Play>: 7 days"), "\x01Play\x02: 7 d\xC3\xAD" "as");
        CHECK_STR(tr_keys("<Back>: done"), "Listo: \x01" "Back\x02");
        CHECK_STR(tr("<Play>: 7 days"), "<Play>: 7 d\xC3\xAD" "as");      /* (tr itself: untouched) */
        CHECK_STR(tr_keys("<Menu>: Move"), "\x01Menu\x02: Move");     /* (no line for it: English, marked) */
        CHECK(lang_load(NULL) == 0);
        CHECK(tr_keys("<Play>: 7 days") == a);             /* English again: the text kept from before */
    }

    unlink(path);
    unlink(other);
    rmdir(dir);
    return t_result();
}
