/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* file_unreadable (app/core/fsafe.c): a file that is there and can't be read
 * just now, told from one that reads, is empty, or isn't there. */
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/fsafe.h"
#include "test_util.h"

int main(void)
{
    char tmpl[600], p[700];
    char *dir = t_mkdtemp(tmpl, sizeof tmpl, "fathom-fsafe");

    /* the ".tmp" name: refused when it doesn't fit, not cut to another name (or path's own) */
    {
        char t[16];
        CHECK(file_tmp_name(t, sizeof t, "a/b.txt") == 0 && !strcmp(t, "a/b.txt.tmp"));
        CHECK(file_tmp_name(t, sizeof t, "a/bcdefghijk") == -1);   /* (16 with its .tmp and end) */
        CHECK(file_tmp_name(t, sizeof t, "a/bcdefghij") == 0);     /* (15: fits) */
        char longp[1200];
        memset(longp, 'x', sizeof longp - 1);
        longp[sizeof longp - 1] = '\0';
        CHECK(file_write_whole(longp, "x", 1, NULL, 0) == -1);
    }
    /* it reads: no */
    snprintf(p, sizeof p, "%s/song.flac", dir);
    t_write_text(p, "fLaC and then some");
    CHECK(file_unreadable(p) == 0);
    /* shorter than what is asked for: it still reads */
    t_write_text(p, "x");
    CHECK(file_unreadable(p) == 0);
    /* empty: nothing to read, and no error */
    t_write_text(p, "");
    CHECK(file_unreadable(p) == 0);
    unlink(p);
    /* not there: no (gone is not "later") */
    CHECK(file_unreadable(p) == 0);
    /* nor under a name that isn't a folder */
    snprintf(p, sizeof p, "%s/file", dir);
    t_write_text(p, "x");
    snprintf(p, sizeof p, "%s/file/song.flac", dir);
    CHECK(file_unreadable(p) == 0);
    snprintf(p, sizeof p, "%s/file", dir);
    unlink(p);
    /* there, and reading it fails (a folder opens, and can't be read): yes */
    snprintf(p, sizeof p, "%s/folder.flac", dir);
    CHECK(mkdir(p, 0755) == 0);
    CHECK(file_unreadable(p) == 1);
    rmdir(p);
    /* there, and it can't be opened (not as root, who opens anything) */
    snprintf(p, sizeof p, "%s/closed.flac", dir);
    t_write_text(p, "fLaC");
    if (chmod(p, 0) == 0 && geteuid() != 0 && access(p, R_OK) != 0) CHECK(file_unreadable(p) == 1);   /* (FAT keeps no modes) */
    unlink(p);

    /* file_dedupe: a folder where no name is there twice (all a computer's
     * file system can hold; the double one is tried on the H2, on an exFAT
     * image made for it: tools/exfat/dedupe.c) is listed and left as it is,
     * what an earlier mend set aside included (".dup" before, now the name
     * with its last letter ~); no folder: nothing */
    {
        char a[700], b[700], c[700];
        snprintf(a, sizeof a, "%s/settings.ini", dir);
        snprintf(b, sizeof b, "%s/settings.ini.dup", dir);
        snprintf(c, sizeof c, "%s/settings.in~", dir);
        t_write_text(a, "one");
        t_write_text(b, "spare");
        t_write_text(c, "aside");
        for (int i = 0; i < 700; i++) {     /* (more names than it looks at: it stops, it doesn't fail) */
            snprintf(p, sizeof p, "%s/f%03d", dir, i);
            t_write_text(p, "");
        }
        CHECK(file_dedupe(dir) == 0);
        size_t len = 0;
        char *t = file_read_all(a, 100, &len, NULL);
        CHECK(t && !strcmp(t, "one"));
        free(t);
        t = file_read_all(b, 100, &len, NULL);
        CHECK(t && !strcmp(t, "spare"));
        free(t);
        t = file_read_all(c, 100, &len, NULL);
        CHECK(t && !strcmp(t, "aside"));
        free(t);
        unlink(c);
        for (int i = 0; i < 700; i++) {
            snprintf(p, sizeof p, "%s/f%03d", dir, i);
            CHECK(unlink(p) == 0);
        }
        unlink(a);
        unlink(b);
        snprintf(p, sizeof p, "%s/none", dir);
        CHECK(file_dedupe(p) == 0);
    }

    rmdir(dir);
    return t_result();
}
