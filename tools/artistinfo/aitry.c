/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * An artist looked up from the computer as the player does it (net/artistinfo.h:
 * the same addresses, the same reading of the answers, the same files kept),
 * with curl doing the fetching: the desktop build has no HTTPS of its own.
 * For trying a name that comes out wrong on the player, and for seeing what
 * the services answer today.
 *
 *   build/aitry "Artist" ["An album of theirs"] [folder to keep it in]
 *   build/aitry --again ...   (Look up again: asked though it's kept)
 *   build/aitry --not ...     (Not the right one: the one kept is passed over)
 *
 * Prints what the screen would show and how long each request took; the
 * picture, cut and faded as the screen has it, is left as picture.ppm in the
 * folder. Asks Wikidata, Wikipedia and (when Wikidata doesn't say) MusicBrainz for real: one artist at a
 * time, by hand.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/clock.h"
#include "net/artistinfo.h"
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

static int64_t download(const char *url, const char *path, http_progress_fn progress, void *ctx, const volatile int *abort)
{
    (void)progress; (void)ctx; (void)abort;
    char cmd[2400], host[128];
    struct stat st;
    if (strchr(url, '\'') || strchr(path, '\'')) return -1;
    snprintf(cmd, sizeof cmd, "curl -s -f -m 60 -A '" UA "' -o '%s' '%s'", path, url);
    int64_t t0 = clock_ms();
    int rc = system(cmd);
    http_host(url, host, sizeof host);
    if (rc || stat(path, &st)) { fprintf(stderr, "  %-22s (failed)\n", host); return -1; }
    fprintf(stderr, "  %-22s %6lld bytes  %4lld ms  (the picture)\n", host, (long long)st.st_size, (long long)(clock_ms() - t0));
    return (int64_t)st.st_size;
}

int main(int argc, char **argv)
{
    /* (--album first: the album itself is looked up, by that artist; "" for one by various) */
    /* (--again, --not before it: Look up again, and Not the right one, of what the folder has kept) */
    const char *me = argv[0];
    int how = AI_KEPT;
    if (argc > 1 && !strcmp(argv[1], "--again")) { how = AI_AGAIN; argv++; argc--; }
    else if (argc > 1 && !strcmp(argv[1], "--not")) { how = AI_NOT_THIS; argv++; argc--; }
    int album = argc > 1 && !strcmp(argv[1], "--album");
    if (album) { argv++; argc--; }
    if (argc < 2 || (album && argc < 3)) {
        fprintf(stderr, "usage: %s [--again | --not] ARTIST [ALBUM] [FOLDER]\n       %s [--again | --not] --album ARTIST ALBUM [FOLDER]\n", me, me);
        return 2;
    }
    const char *dir = argc > 3 ? argv[3] : "aitry-kept";
    ai_req_t r;
    memset(&r, 0, sizeof r);
    r.is_album = album;
    snprintf(r.name, sizeof r.name, "%s", argv[1]);
    snprintf(r.album, sizeof r.album, "%s", argc > 2 ? argv[2] : "");
    r.w = 320;
    r.h = 128;
    r.fade_from = 32;
    r.bg = 0x0f1413;
    ai_set_fetch(get);
    ai_set_download(download);
    if (ai_start(dir)) { fprintf(stderr, "can't start in %s\n", dir); return 1; }
    int kept = album ? ai_album_kept(r.name, r.album) : ai_kept(r.name);
    int64_t t0 = clock_ms();
    ai_ask(&r, how);
    int st;
    while ((st = ai_state()) == 0) usleep(20000);
    printf("%s in %lld ms%s\n", st == 1 ? "answered" : st == -3 ? (album ? "no album of that name" : "nobody of that name") : "couldn't be looked up",
           (long long)(clock_ms() - t0), kept && how == AI_KEPT ? " (from what was kept)" : "");
    if (ai_skipped()) printf("passed over: %d\n", ai_skipped());
    static ai_info_t in;
    static uint16_t px[320 * 128];
    if (st == 1 && ai_get(&in) == 0) {
        if (in.album) printf("by       %s\nlabel    %s\n", in.by, in.label);
        printf("name     %s\nkind     %s\nabout    %s\narea     %s\nyears    %s-%s\ngenres   %s\nfacts    %s\nid       %s %s\n"
               "article  %s (%s)\npicture  %s\ncredit   %s | %s\nfetched  %s\ntext     %zu bytes\n\n%s\n",
               in.name, in.kind, in.about, in.area, in.begin, in.end, in.genres, in.facts[0] ? in.facts : "musicbrainz", in.mbid, in.qid, in.title, in.lang,
               in.has_picture ? "yes" : "no", in.credit, in.licence, in.fetched, strlen(in.text), in.text);
        if (ai_picture(px) == 1) {
            char path[700];
            snprintf(path, sizeof path, "%s/picture.ppm", dir);
            FILE *f = fopen(path, "wb");
            if (f) {
                fprintf(f, "P6\n320 128\n255\n");
                for (int i = 0; i < 320 * 128; i++) {
                    unsigned char c[3] = {(unsigned char)((px[i] >> 11) << 3), (unsigned char)(((px[i] >> 5) & 63) << 2),
                                          (unsigned char)((px[i] & 31) << 3)};
                    fwrite(c, 1, 3, f);
                }
                fclose(f);
                printf("\nits picture as the screen has it: %s\n", path);
            }
        }
    }
    ai_stop_ask();
    ai_stop_wait(5000);
    return st == 1 ? 0 : 1;
}
