/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * An album's cover looked for from the computer as Menu > Find cover does it
 * (net/coverfind.h: the same addresses, the same order of who is asked, the
 * same reading of the answers), with curl doing the fetching: the desktop
 * build has no HTTPS of its own. For trying an album whose covers come out
 * wrong on the player, and for seeing who answers today.
 *
 *   build/cftry "Artist" "Album" [YEAR] [folder for its files]
 *
 * Prints each request and how long it took, then the matches as the screen
 * would turn through them: whose it is, and whether its picture is there (one
 * without a picture leaves the list). Asks Apple and, when Apple has nothing
 * like the album, MusicBrainz and the Cover Art Archive, for real: one album
 * at a time, by hand.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/clock.h"
#include "library/library.h"
#include "net/coverfind.h"
#include "net/http.h"

#define UA "Fathom/dev (HiFi Walker H2; https://github.com/raparc0r/fathom-h2)"

/* (the addresses are percent-encoded: no quote in them to end the shell's) */
static long get(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    char cmd[2400], host[128];
    if (strchr(url, '\'')) return -1;
    snprintf(cmd, sizeof cmd, "curl -s -f -m 30 -A '" UA "' '%s'", url);
    int64_t t0 = clock_ms();
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t n = fread(buf, 1, cap - 1, p);
    int more = fgetc(p) != EOF;
    int rc = pclose(p);
    buf[n] = '\0';
    http_host(url, host, sizeof host);
    fprintf(stderr, "  %-22s %6zu bytes  %4lld ms%s\n", host, n, (long long)(clock_ms() - t0), rc ? "  (failed)" : "");
    if (rc) return -1;
    return more ? -2 : (long)n;
}

/* (-3: the server says it isn't there, curl's 22 with a 404; as http_download) */
static int64_t download(const char *url, const char *path, http_progress_fn progress, void *ctx, const volatile int *abort)
{
    (void)progress; (void)ctx; (void)abort;
    char cmd[2400], host[128], code[16] = "";
    struct stat st;
    if (strchr(url, '\'') || strchr(path, '\'')) return -1;
    snprintf(cmd, sizeof cmd, "curl -s -L -m 60 -A '" UA "' -o '%s' -w '%%{http_code}' '%s'", path, url);
    int64_t t0 = clock_ms();
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t n = fread(code, 1, sizeof code - 1, p);
    code[n] = '\0';
    int rc = pclose(p);
    http_host(url, host, sizeof host);
    int ok = !rc && !strcmp(code, "200") && stat(path, &st) == 0;
    if (!ok) {
        remove(path);
        fprintf(stderr, "  %-22s (%s)  %4lld ms\n", host, !strcmp(code, "404") ? "no picture: 404" : "failed", (long long)(clock_ms() - t0));
        return !strcmp(code, "404") ? -3 : -1;
    }
    fprintf(stderr, "  %-22s %6lld bytes  %4lld ms  (a picture)\n", host, (long long)st.st_size, (long long)(clock_ms() - t0));
    return (int64_t)st.st_size;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s ARTIST ALBUM [YEAR] [FOLDER]\n", argv[0]); return 2; }
    const char *dir = argc > 4 ? argv[4] : "cftry-kept";
    cf_album_t a;
    memset(&a, 0, sizeof a);
    a.id = 1;
    snprintf(a.artist, sizeof a.artist, "%s", argv[1]);
    snprintf(a.title, sizeof a.title, "%s", argv[2]);
    snprintf(a.key, sizeof a.key, "%s\x1f%s", argv[1], argv[2]);
    a.year = argc > 3 ? atoi(argv[3]) : 0;
    mkdir(dir, 0755);
    library_set_found_covers(dir);
    cf_set_fetch(get);
    cf_set_download(download);
    if (cf_start(dir)) { fprintf(stderr, "can't start in %s\n", dir); return 1; }
    int64_t t0 = clock_ms();
    cf_find(&a);
    int n = 0, st;
    while ((st = cf_find_state(&n)) == 0) usleep(20000);
    printf("%s in %lld ms: %d to turn through\n", st == 1 ? "answered" : "couldn't be looked up", (long long)(clock_ms() - t0), st == 1 ? n : 0);
    static uint16_t large[LIB_ART_LARGE * LIB_ART_LARGE];
    int shown = 0, gone = 0;
    for (int k = 0; st == 1 && cf_find_state(&n) == 1 && k < n; k++) {
        cf_match_t m;
        int r, before = n;
        while ((r = cf_find_show(k, &m, large)) == 0) {
            usleep(20000);
            cf_find_state(&n);
            if (n < before) { gone += before - n; before = n; }   /* (one without a picture left the list) */
        }
        if (r == -1) break;
        printf("%d  %-12s %4d  %s  %s / %s  %s\n", ++shown, m.source == CF_APPLE ? "Apple" : "MusicBrainz", m.year,
               r == 1 ? "picture" : "COULDN'T FETCH", m.artist, m.title, m.sure ? "(sure)" : "");
    }
    if (st == 1) printf("%d shown, %d without a picture left out, %lld ms in all\n", shown, gone, (long long)(clock_ms() - t0));
    cf_find_close();
    cf_stop();
    return st == 1 ? 0 : 1;
}
