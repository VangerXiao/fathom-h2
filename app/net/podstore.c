/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Podcasts: the files on the card (podcast.h): shows.txt, and each show's
 * folder with its details, episodes, state, chapters and downloads. Out of
 * podcast.c, which reads the feeds. */
#include "net/podcast.h"
#include "core/fsafe.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "net/neturl.h"

static int is_http(const char *s) { return !strncmp(s, "http://", 7) || !strncmp(s, "https://", 8); }

/* ---------- the card ---------- */

/* path written whole: beside, then moved over */
/* path's text, or NULL: there's no such file, or (*unread set, when given)
 * it's there and couldn't be read, all of it: it can't be opened, it's too
 * big, there's no memory for it, the read stopped short. A file that
 * couldn't be read isn't one that's empty: what reads it to write it again
 * (shows.txt, a show's state.txt) wrote the little it had over the rest. */
static char *read_file(const char *path, size_t *len, int *unread)
{
    return file_read_all(path, 4 * 1024 * 1024, len, unread);
}

static void show_dir(const char *dir, const char *id, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s", dir, id);
}

static void show_details(const char *dir, pod_show_t *s)
{
    char path[700];
    snprintf(path, sizeof path, "%s/%s/seen.txt", dir, s->id);
    char *seen = read_file(path, NULL, NULL);
    if (seen) { s->seen = strtoll(seen, NULL, 10); free(seen); }
    snprintf(path, sizeof path, "%s/%s/show.txt", dir, s->id);
    char *t = read_file(path, NULL, NULL);
    if (!t) return;
    for (char *save = NULL, *l = strtok_r(t, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *v = eq + 1;
        if (!strcmp(l, "author")) snprintf(s->author, sizeof s->author, "%s", v);
        else if (!strcmp(l, "image")) snprintf(s->image, sizeof s->image, "%s", v);
        else if (!strcmp(l, "refreshed")) s->refreshed = strtoll(v, NULL, 10);
        else if (!strcmp(l, "seen") && !s->seen) s->seen = strtoll(v, NULL, 10);
        else if (!strcmp(l, "latest")) s->latest = strtoll(v, NULL, 10);
        else if (!strcmp(l, "title") && !s->title[0]) snprintf(s->title, sizeof s->title, "%s", v);
    }
    free(t);
}

/* Where the feed's address starts on a line of shows.txt (one line, its
 * leading blanks passed), or NULL for a line with none; *first: the line's
 * first http(s)://.
 * "Title = URL": the last " = " before an address (titles can have one, or
 * be the address itself: an OPML outline without a name); a hand-written
 * "Title=URL" at an '=' before the line's first address; else a bare address
 * from its start (an address has no spaces, but can have "=http" in its
 * query) */
static char *line_address(char *l, char **first_out)
{
    char *h1 = strstr(l, "http://"), *h2 = strstr(l, "https://");
    char *first = !h1 ? h2 : !h2 ? h1 : h1 < h2 ? h1 : h2;
    if (first_out) *first_out = first;
    if (!first) return NULL;
    char *u = NULL;
    for (char *q = strstr(l, " = "); q; q = strstr(q + 1, " = "))
        if (is_http(q + 3)) u = q + 3;
    for (char *q = strchr(l, '='); !u && q && q < first; q = strchr(q + 1, '=')) {
        char *v = q + 1;
        while (*v == ' ' || *v == '\t') v++;
        if (is_http(v)) u = v;
    }
    return u ? u : first;
}

/* pod_shows_load, and *unread: shows.txt is there and couldn't be read (0 shows).
 * details: whose own files (show.txt, seen.txt: two reads a show) are read
 * too. NULL: every show's; "": nobody's (the list alone); an address: that
 * show's only. */
static int shows_load(const char *dir, pod_show_t *out, int max, int *unread, const char *details)
{
    char path[700];
    snprintf(path, sizeof path, "%s/shows.txt", dir);
    char *t = read_file(path, NULL, unread);
    if (!t) return 0;
    int n = 0;
    for (char *save = NULL, *l = strtok_r(t, "\n", &save); l && n < max; l = strtok_r(NULL, "\n", &save)) {
        while (*l == ' ' || *l == '\t') l++;
        if (*l == '#' || !*l) continue;
        char *first, *u = line_address(l, &first);
        if (!u) continue;
        pod_show_t s;
        memset(&s, 0, sizeof s);
        char *e = u + strlen(u);
        while (e > u && isspace((unsigned char)e[-1])) *--e = '\0';
        snprintf(s.url, sizeof s.url, "%s", u);
        char *te = u;
        while (te > l && (te[-1] == ' ' || te[-1] == '=' || te[-1] == '\t')) te--;
        snprintf(s.title, sizeof s.title, "%.*s", (int)(te - l), l);
        int dup = 0;
        for (int i = 0; i < n; i++) dup |= !strcmp(out[i].url, s.url);
        if (dup) continue;
        pod_hash(s.url, s.id);
        /* Before 0.13 the line's first http:// was taken for the address (an
         * address with another inside it: the inner one) and the show's
         * folder named after that: kept if it's the one there */
        const char *old = strstr(l, "http://");
        if (!old) old = first;
        if (strcmp(old, s.url)) {
            char oid[13], od[700], nd[700];
            struct stat sb;
            pod_hash(old, oid);
            show_dir(dir, oid, od, sizeof od);
            show_dir(dir, s.id, nd, sizeof nd);
            if (stat(nd, &sb) != 0 && stat(od, &sb) == 0) memcpy(s.id, oid, sizeof oid);
        }
        if (!details || !strcmp(details, s.url)) show_details(dir, &s);
        if (!s.title[0]) snprintf(s.title, sizeof s.title, "%s", s.url);
        out[n++] = s;
    }
    free(t);
    return n;
}

int pod_shows_load(const char *dir, pod_show_t *out, int max)
{
    return shows_load(dir, out, max, NULL, NULL);
}

int pod_shows_list(const char *dir, pod_show_t *out, int max)
{
    return shows_load(dir, out, max, NULL, "");
}

int pod_show_find(const char *dir, const char *url, pod_show_t *out)
{
    pod_show_t *all = calloc(POD_MAX_SHOWS, sizeof *all);
    if (!all || !url || !url[0]) { free(all); return 0; }
    int n = shows_load(dir, all, POD_MAX_SHOWS, NULL, url), found = 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].url, url)) { *out = all[i]; found = 1; }
    free(all);
    return found;
}

int pod_shows_add(const char *dir, const pod_show_t *s)
{
    if (!net_url_ok(s->url, sizeof s->url, 0)) return -1;   /* (one line of shows.txt: never two) */
    pod_show_t *have = calloc(POD_MAX_SHOWS, sizeof *have);
    if (!have) return -1;
    int unread = 0;
    int n = shows_load(dir, have, POD_MAX_SHOWS, &unread, "");   /* (their addresses are all this asks) */
    for (int i = 0; i < n; i++)
        if (!strcmp(have[i].url, s->url)) { free(have); return 0; }
    free(have);
    if (unread) return -1;                           /* (not "none yet": a list of this one show would go over it) */
    if (n >= POD_MAX_SHOWS) return -2;
    mkdir(dir, 0755);
    char path[700];
    snprintf(path, sizeof path, "%s/shows.txt", dir);
    size_t len = 0;
    char *t = read_file(path, &len, &unread);
    if (!t && unread) return -1;
    if (!t) {
        t = strdup("# Podcasts: one show a line, Title = the feed's address (Fathom adds them here)\n");
        if (!t) return -1;
        len = strlen(t);
    }
    char title[128], line[700];
    net_one_line(title, sizeof title, s->title[0] ? s->title : "Podcast");
    for (char *c = title; *c; c++) if (*c == '#') *c = ' ';
    int ln = snprintf(line, sizeof line, "%s%s = %s\n", len && t[len - 1] != '\n' ? "\n" : "", title, s->url);
    char *all = malloc(len + (size_t)ln + 1);
    if (!all) { free(t); return -1; }
    memcpy(all, t, len);
    memcpy(all + len, line, (size_t)ln + 1);
    free(t);
    int r = file_write_whole(path, all, len + (size_t)ln, NULL, 0);
    free(all);
    if (r) return -1;
    pod_show_t copy = *s;
    pod_hash(s->url, copy.id);
    pod_show_save(dir, &copy);
    return 1;
}

static void remove_folder(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *e;
    char f[1200];
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(f, sizeof f, "%s/%s", path, e->d_name);
        unlink(f);
    }
    if (d) closedir(d);
    rmdir(path);
}

int pod_shows_remove(const char *dir, const char *url)
{
    char id[13];                                     /* its folder: as loaded (an older show's may be named otherwise) */
    pod_hash(url, id);
    pod_show_t *have = calloc(POD_MAX_SHOWS, sizeof *have);
    int nh = have ? pod_shows_list(dir, have, POD_MAX_SHOWS) : 0;
    for (int i = 0; i < nh; i++)
        if (!strcmp(have[i].url, url)) memcpy(id, have[i].id, sizeof id);
    free(have);
    char path[700];
    snprintf(path, sizeof path, "%s/shows.txt", dir);
    size_t len;
    char *t = read_file(path, &len, NULL);
    if (!t) return -1;                               /* (none, or not read whole: nothing written, its folder left) */
    char *out = malloc(len + 1);
    if (!out) { free(t); return -1; }
    size_t w = 0;
    int found = 0;
    for (char *l = t; *l;) {
        char *nl = strchr(l, '\n');
        size_t ll = nl ? (size_t)(nl - l + 1) : strlen(l);
        /* this line's address is url: the address as the list is read
         * (pod_shows_load), not the first place url's text is found in the
         * line (a show named by its address has it twice, and another's
         * address can end with this one) */
        int match = 0;
        char *copy = malloc(ll + 1);
        if (copy) {
            memcpy(copy, l, ll);
            copy[ll] = '\0';
            char *c = copy;
            while (*c == ' ' || *c == '\t') c++;
            char *u = *c == '#' ? NULL : line_address(c, NULL);
            if (u) {
                char lu[sizeof ((pod_show_t *)0)->url];
                char *e = u + strlen(u);
                while (e > u && isspace((unsigned char)e[-1])) *--e = '\0';
                snprintf(lu, sizeof lu, "%s", u);
                match = !strcmp(lu, url);
            }
            free(copy);
        }
        if (match) found = 1;
        else { memcpy(out + w, l, ll); w += ll; }
        l += ll;
    }
    int r = found ? file_write_whole(path, out, w, NULL, 0) : 0;
    free(out);
    free(t);
    if (r) return -1;
    char sd[700];
    show_dir(dir, id, sd, sizeof sd);
    remove_folder(sd);
    return 0;
}

/* The path of a show's file `name`, for writing: its folder is made if it
 * isn't there (and dir before it), as each of the three savers began. */
static void show_file_made(const char *dir, const char *id, const char *name, char *path, size_t cap)
{
    char sd[700];
    show_dir(dir, id, sd, sizeof sd);
    mkdir(dir, 0755);
    mkdir(sd, 0755);
    snprintf(path, cap, "%s/%s", sd, name);
}

int pod_show_save(const char *dir, const pod_show_t *s)
{
    char path[760], t[1400], title[128], author[96], image[384];
    show_file_made(dir, s->id, "show.txt", path, sizeof path);
    net_one_line(title, sizeof title, s->title);
    net_one_line(author, sizeof author, s->author);
    net_one_line(image, sizeof image, s->image);
    int n = snprintf(t, sizeof t, "title=%s\nurl=%s\nauthor=%s\nimage=%s\nrefreshed=%lld\nlatest=%lld\n",
                     title, s->url, author, image, (long long)s->refreshed, (long long)s->latest);
    return file_write_whole(path, t, (size_t)(n < (int)sizeof t ? n : (int)sizeof t - 1), NULL, 0);
}

int pod_show_seen(const char *dir, const char *id, int64_t seen)
{
    char path[760], t[32];
    show_file_made(dir, id, "seen.txt", path, sizeof path);
    int n = snprintf(t, sizeof t, "%lld\n", (long long)seen);
    return file_write_whole(path, t, (size_t)n, NULL, 0);
}

int pod_episodes_save(const char *dir, const char *id, const pod_episode_t *eps, int n)
{
    char path[760];
    show_file_made(dir, id, "episodes.txt", path, sizeof path);
    size_t cap = (size_t)(n + 1) * 1200, w = 0;
    char *t = malloc(cap);
    if (!t) return -1;
    for (int i = 0; i < n; i++) {
        char title[160], url[640], type[32], ch[256];
        net_one_line(title, sizeof title, eps[i].title);
        net_one_line(url, sizeof url, eps[i].url);
        net_one_line(type, sizeof type, eps[i].type);
        net_one_line(ch, sizeof ch, eps[i].chapters);
        w += (size_t)snprintf(t + w, cap - w, "%s\t%lld\t%d\t%lld\t%s\t%s\t%s\t%s\n", eps[i].key, (long long)eps[i].date,
                              eps[i].dur_s, (long long)eps[i].size, type, url, ch, title);
        if (w >= cap) { w = cap - 1; break; }
    }
    int r = file_write_whole(path, t, w, NULL, 0);
    free(t);
    return r;
}

/* the next tab-separated field of a line (moving *p past it) */
static char *field(char **p)
{
    char *s = *p;
    if (!s) return (char *)"";
    char *tab = strchr(s, '\t');
    if (tab) { *tab = '\0'; *p = tab + 1; }
    else *p = NULL;
    return s;
}

int pod_episodes_load(const char *dir, const char *id, pod_episode_t *eps, int max)
{
    char path[760];
    snprintf(path, sizeof path, "%s/%s/episodes.txt", dir, id);
    char *t = read_file(path, NULL, NULL);
    if (!t) return 0;
    int n = 0;
    for (char *save = NULL, *l = strtok_r(t, "\n", &save); l && n < max; l = strtok_r(NULL, "\n", &save)) {
        pod_episode_t e;
        memset(&e, 0, sizeof e);
        char *p = l;
        snprintf(e.key, sizeof e.key, "%s", field(&p));
        e.date = strtoll(field(&p), NULL, 10);
        e.dur_s = atoi(field(&p));
        e.size = strtoll(field(&p), NULL, 10);
        snprintf(e.type, sizeof e.type, "%s", field(&p));
        snprintf(e.url, sizeof e.url, "%s", field(&p));
        snprintf(e.chapters, sizeof e.chapters, "%s", field(&p));
        snprintf(e.title, sizeof e.title, "%s", p ? p : "");
        /* (the key names files: twelve hex digits, nothing else, from a file
         * that may have been edited by hand) */
        int hex = strlen(e.key) == 12;
        for (int k = 0; hex && k < 12; k++) hex = isxdigit((unsigned char)e.key[k]) != 0;
        if (hex && e.url[0]) eps[n++] = e;
    }
    free(t);
    return n;
}

/* pod_state_load, and *unread: state.txt is there and couldn't be read (0 states) */
static int state_load(const char *dir, const char *id, pod_state_t *st, int max, int *unread)
{
    char path[760];
    snprintf(path, sizeof path, "%s/%s/state.txt", dir, id);
    char *t = read_file(path, NULL, unread);
    if (!t) return 0;
    int n = 0;
    for (char *save = NULL, *l = strtok_r(t, "\n", &save); l && n < max; l = strtok_r(NULL, "\n", &save)) {
        pod_state_t s;
        memset(&s, 0, sizeof s);
        char *p = l;
        snprintf(s.key, sizeof s.key, "%s", field(&p));
        s.pos_ms = (uint32_t)strtoul(field(&p), NULL, 10);
        s.len_ms = (uint32_t)strtoul(field(&p), NULL, 10);
        s.played = atoi(field(&p));
        s.played_at = strtoll(field(&p), NULL, 10);
        if (strlen(s.key) == 12) st[n++] = s;
    }
    free(t);
    return n;
}

int pod_state_load(const char *dir, const char *id, pod_state_t *st, int max)
{
    return state_load(dir, id, st, max, NULL);
}

#define POD_MAX_STATES 400   /* kept per show (an old episode's goes once it's long gone) */

int pod_state_put(const char *dir, const char *id, const pod_state_t *s)
{
    pod_state_t *st = calloc(POD_MAX_STATES, sizeof *st);
    if (!st) return -1;
    int unread = 0;
    int n = state_load(dir, id, st, POD_MAX_STATES, &unread), i;
    if (unread) { free(st); return -1; }             /* (not "none yet": this one episode's would go over every other's) */
    for (i = 0; i < n && strcmp(st[i].key, s->key); i++) {}
    if (i < n) st[i] = *s;
    else if (n < POD_MAX_STATES) st[n++] = *s;
    else { memmove(st, st + 1, (size_t)(n - 1) * sizeof *st); st[n - 1] = *s; }   /* the oldest goes */
    char sd[700], path[760];
    show_dir(dir, id, sd, sizeof sd);
    struct stat sb;
    if (stat(sd, &sb)) { free(st); return -1; }   /* unsubscribed (its folder gone): not made again for this */
    snprintf(path, sizeof path, "%s/state.txt", sd);
    enum { LINE = 12 + 1 + 10 + 1 + 10 + 1 + 11 + 1 + 20 + 1 };   /* the longest (numbers read back from a damaged file) */
    size_t cap = (size_t)n * LINE + 1, w = 0;
    char *t = malloc(cap);
    if (!t) { free(st); return -1; }
    for (int k = 0; k < n; k++) {
        if (!st[k].pos_ms && !st[k].played) continue;          /* nothing to keep */
        int l = snprintf(t + w, cap - w, "%s\t%u\t%u\t%d\t%lld\n", st[k].key, st[k].pos_ms, st[k].len_ms,
                         st[k].played, (long long)st[k].played_at);
        if (l < 0 || (size_t)l >= cap - w) break;
        w += (size_t)l;
    }
    int r = file_write_whole(path, t, w, NULL, 0);
    free(t);
    free(st);
    return r;
}

void pod_state_find(const pod_state_t *st, int n, const char *key, pod_state_t *out)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(st[i].key, key)) { *out = st[i]; return; }
    memset(out, 0, sizeof *out);
    snprintf(out->key, sizeof out->key, "%s", key);
}

void pod_chapters_path(const char *dir, const char *id, const char *key, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s/%s.json", dir, id, key);
}

void pod_cover_path(const char *dir, const char *id, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s/cover.565", dir, id);
}

void pod_thumb_path(const char *dir, const char *id, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s/thumb.565", dir, id);
}

int pod_chapters(const char *dir, const char *id, const pod_episode_t *e, pod_chapter_t *out, int max)
{
    char p[800];
    size_t len = 0;
    pod_chapters_path(dir, id, e->key, p, sizeof p);
    char *t = read_file(p, &len, NULL);
    int n = t ? pod_parse_chapters(t, len, out, max) : 0;
    free(t);
    if (n > 0) return n;
    pod_episode_path(dir, id, e, p, sizeof p);
    return pod_file_chapters(p, out, max);
}

void pod_episode_path(const char *dir, const char *id, const pod_episode_t *e, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s/%s%s", dir, id, e->key, pod_ext(e));
}

int pod_downloaded(const char *dir, const char *id, const pod_episode_t *e)
{
    char p[800];
    struct stat st;
    pod_episode_path(dir, id, e, p, sizeof p);
    return stat(p, &st) == 0 && st.st_size > 0;
}

int pod_delete_download(const char *dir, const char *id, const pod_episode_t *e)
{
    char p[800], part[820];
    pod_chapters_path(dir, id, e->key, p, sizeof p);
    unlink(p);
    pod_episode_path(dir, id, e, p, sizeof p);
    snprintf(part, sizeof part, "%s.part", p);
    unlink(part);
    return unlink(p) == 0 || errno == ENOENT ? 0 : -1;   /* (gone already: deleted all the same) */
}
