/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * About an album (net/artistinfo.h): the addresses asked and the reading of
 * their answers. The asking itself is artistinfo.c's worker.
 */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE

#include "net/artistinfo.h"
#include "net/artistinfo_int.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/coverfind.h"     /* cf_norm */
#include "net/neturl.h"

/* ---------- Wikidata's way ---------- */

void ai_wd_album_url(const char *title, const char *artist, char *out, size_t cap)
{
    char ph[600], by[600] = "", q[1300];
    ai_phrase(title, ph, sizeof ph);
    if (artist && artist[0]) ai_phrase(artist, by, sizeof by);
    /* P436: has a MusicBrainz release group id (an album, an EP, a single) */
    snprintf(q, sizeof q, "haswbstatement:P436 %s%s%s", ph, by[0] ? " " : "", by);
    size_t o = (size_t)snprintf(out, cap, "https://www.wikidata.org/w/api.php?action=query&generator=search&gsrlimit=20"
                                          "&prop=entityterms&wbetterms=label%%7Calias%%7Cdescription&wbetlanguage=" AI_LANG
                                          "&format=json&formatversion=2&gsrsearch=");
    if (o >= cap) return;
    net_url_put(out, o, cap, q, 0);
}

/* What Wikidata's few words call a song put out alone ("1977 single by ...",
 * "song by ..."; not "album by singer-songwriter ...") */
static int says_single(const char *about)
{
    char l[96];
    size_t i = 0;
    for (; about[i] && i < sizeof l - 1; i++) l[i] = (char)tolower((unsigned char)about[i]);
    l[i] = '\0';
    return !strstr(l, "album") && (strstr(l, "single") || strstr(l, "song"));
}

int ai_wd_albums(const char *json, size_t len, const char *title, ai_cand_t *out, int max)
{
    ai_cand_t all[8];
    int n = ai_wd_matches(json, len, title, 1, all, 8), kept = 0;
    int have = n > 8 ? 8 : n;
    /* a single of the album's name comes after the albums, whatever its rank */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < have && kept < max; i++)
            if (says_single(all[i].about) == pass) out[kept++] = all[i];
    return n;
}

int ai_wd_parse_album(const char *json, size_t len, const char *qid, ai_info_t *info, ai_wd_album_refs_t *refs,
                      char *title, size_t tcap)
{
    json_t root = json_root(json, len), ents, ent, claims, v, w;
    char val[4][40];
    memset(info, 0, sizeof *info);
    memset(refs, 0, sizeof *refs);
    if (tcap) title[0] = '\0';
    if (!json_member(root, "entities", &ents) || !json_member(ents, qid, &ent) || !json_member(ent, "claims", &claims))
        return -1;
    info->album = 1;
    if (json_member(ent, "labels", &v) && json_member(v, AI_LANG, &w)) ai_get_line(w, "value", info->name, sizeof info->name);
    if (json_member(ent, "sitelinks", &v) && json_member(v, AI_LANG "wiki", &w)) {
        char raw[400] = "";
        json_get_string(w, "title", raw, sizeof raw);
        net_one_line(title, tcap, raw);
    }
    if (ai_claim_values(claims, "P436", 's', val, 1) && ai_mbid_ok(val[0])) snprintf(info->mbid, sizeof info->mbid, "%s", val[0]);
    /* what it is: its form ("studio album", "live album": P7937) before its kind ("album": P31) */
    int k = 0, n = ai_claim_values(claims, "P7937", 'q', val, 2);
    for (int i = 0; i < n && k < 3; i++) snprintf(refs->kind[k++], sizeof refs->kind[0], "%.23s", val[i]);
    n = ai_claim_values(claims, "P31", 'q', val, 2);
    for (int i = 0; i < n && k < 3; i++) snprintf(refs->kind[k++], sizeof refs->kind[0], "%.23s", val[i]);
    /* who it's by (two at most), when it came out (the first of its dates), on what label, its genres */
    n = ai_claim_values(claims, "P175", 'q', val, 2);
    for (int i = 0; i < n; i++) snprintf(refs->by[i], sizeof refs->by[0], "%.23s", val[i]);
    n = ai_claim_values(claims, "P577", 't', val, 4);
    for (int i = 0; i < n; i++)
        if (!info->begin[0] || strcmp(val[i], info->begin) < 0) snprintf(info->begin, sizeof info->begin, "%.7s", val[i]);
    if (ai_claim_values(claims, "P264", 'q', val, 1)) snprintf(refs->label, sizeof refs->label, "%.23s", val[0]);
    n = ai_claim_values(claims, "P136", 'q', val, 3);
    for (int i = 0; i < n; i++) snprintf(refs->genre[i], sizeof refs->genre[0], "%.23s", val[i]);
    return 0;
}

int ai_wd_album_labels_url(const ai_wd_album_refs_t *refs, char *out, size_t cap)
{
    const char *ids[9];
    int n = 0;
    for (int i = 0; i < 2; i++) if (refs->by[i][0]) ids[n++] = refs->by[i];
    if (refs->label[0]) ids[n++] = refs->label;
    for (int i = 0; i < 3; i++) if (refs->genre[i][0]) ids[n++] = refs->genre[i];
    for (int i = 0; i < 3; i++) if (refs->kind[i][0]) ids[n++] = refs->kind[i];
    if (cap) out[0] = '\0';
    if (!n) return 0;
    size_t o = (size_t)snprintf(out, cap, "https://www.wikidata.org/w/api.php?action=wbgetentities&props=labels&languages=" AI_LANG
                                          "&languagefallback=1&format=json&ids=");
    for (int i = 0; i < n && o < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%s%s", i ? "%7C" : "", ids[i]);
    return n;
}

int ai_by_matches(const char *by, const char *artist)
{
    char x[320], y[320];
    cf_norm(by, 0, x, sizeof x);
    cf_norm(artist, 0, y, sizeof y);
    if (!x[0] || !y[0]) return 0;
    return !strcmp(x, y) || ai_words_in(x, y) || ai_words_in(y, x);
}

/* "studio album" as the screen says it: "Studio album"; "extended play": "EP" */
static void kind_text(const char *label, char *out, size_t cap)
{
    char l[64];
    size_t i = 0;
    for (; label[i] && i < sizeof l - 1; i++) l[i] = (char)tolower((unsigned char)label[i]);
    l[i] = '\0';
    if (!strcmp(l, "extended play")) snprintf(out, cap, "EP");
    else {
        net_one_line(out, cap, label);
        if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
    }
}

int ai_wd_apply_album_labels(const char *json, size_t len, const ai_wd_album_refs_t *refs, ai_info_t *info, const char *artist)
{
    json_t root = json_root(json ? json : "{}", json ? len : 2), ents;
    int have = json_member(root, "entities", &ents);
    int named = 0, theirs = 0;
    size_t o = 0;
    info->by[0] = info->label[0] = info->genres[0] = info->kind[0] = '\0';
    for (int i = 0; have && i < 2; i++) {
        char who[160];
        ai_wd_label(ents, refs->by[i], who, sizeof who);
        if (!who[0]) continue;
        named++;
        if (artist && artist[0] && ai_by_matches(who, artist)) theirs = 1;
        int w = snprintf(info->by + o, sizeof info->by - o, "%s%s", o ? ", " : "", who);
        if (w < 0 || (size_t)w >= sizeof info->by - o) { info->by[o] = '\0'; continue; }
        o += (size_t)w;
    }
    if (have) ai_wd_label(ents, refs->label, info->label, sizeof info->label);
    o = 0;
    for (int i = 0; have && i < 3; i++) {
        char g[40];
        ai_wd_label(ents, refs->genre[i], g, sizeof g);
        if (!g[0]) continue;
        int w = snprintf(info->genres + o, sizeof info->genres - o, "%s%s", o ? ", " : "", g);
        if (w < 0 || (size_t)w >= sizeof info->genres - o) { info->genres[o] = '\0'; break; }
        o += (size_t)w;
    }
    for (int i = 0; have && i < 3 && !info->kind[0]; i++) {
        char l[64];
        ai_wd_label(ents, refs->kind[i], l, sizeof l);
        if (l[0] && strlen(l) < sizeof info->kind) kind_text(l, info->kind, sizeof info->kind);
    }
    /* theirs unless it names who it's by and none of them is the artist asked for */
    return theirs ? 2 : !named || !artist || !artist[0];
}

/* ---------- MusicBrainz's way ---------- */

void ai_rg_url(const char *rgid, char *out, size_t cap)
{
    snprintf(out, cap, "https://musicbrainz.org/ws/2/release-group/%s?inc=url-rels+genres&fmt=json", rgid);
}

/* An album search's answer (ai_album_url's): the album of that title by that
 * artist (credited by that name, or by the first of a name of several, or
 * with the name's words in theirs; anyone's when artist is ""), the surest
 * first. Its facts into info, its id into rgid (40 bytes). 0, -1 (none). */
int ai_pick_album(const char *json, size_t len, const char *artist, const char *album, ai_info_t *info, char *rgid)
{
    return ai_pick_album_not(json, len, artist, album, NULL, info, rgid);
}

int ai_pick_album_not(const char *json, size_t len, const char *artist, const char *album, const ai_skip_t *skip,
                      ai_info_t *info, char *rgid)
{
    json_t root = json_root(json, len), groups, g, credits, c, a, sec, s;
    if (!json_member(root, "release-groups", &groups)) return -1;
    char lead[256], want[320], want_lead[320] = "";
    cf_norm(artist ? artist : "", 0, want, sizeof want);
    if (want[0] && ai_lead_name(artist, lead, sizeof lead) == 0) cf_norm(lead, 0, want_lead, sizeof want_lead);
    /* (each way an album first, then an EP or a single of that title) */
    for (int round = 0; round < (want[0] ? 6 : 2); round++) {
        int pass = round / 2;
        const char *w = pass == 1 ? want_lead : want;
        if (want[0] && !w[0]) continue;
        size_t at = 0;
        while (json_next(groups, &at, &g)) {
            char title[300] = "", id[64] = "", by[160] = "", prim[24] = "";
            json_get_string(g, "title", title, sizeof title);
            json_get_string(g, "id", id, sizeof id);
            ai_get_line(g, "primary-type", prim, sizeof prim);
            if (!ai_same_name(title, album, 1) || !ai_mbid_ok(id) || (round % 2 == 0) != !strcmp(prim, "Album")) continue;
            if (ai_skip_has(skip, id)) continue;         /* (said not to be the album meant) */
            int theirs = !want[0];
            size_t ac = 0, bo = 0;
            if (json_member(g, "artist-credit", &credits))
                while (json_next(credits, &ac, &c)) {
                    char as[300] = "", own[300] = "", join[40] = "", x[320], y[320];
                    json_get_string(c, "name", as, sizeof as);
                    json_get_string(c, "joinphrase", join, sizeof join);
                    if (json_member(c, "artist", &a)) json_get_string(a, "name", own, sizeof own);
                    cf_norm(as, 0, x, sizeof x);
                    cf_norm(own, 0, y, sizeof y);
                    if (want[0] && (pass < 2 ? !strcmp(x, w) || !strcmp(y, w) : ai_words_in(x, w) || ai_words_in(y, w))) theirs = 1;
                    int n = snprintf(by + bo, sizeof by - bo, "%s%s", as[0] ? as : own, join);
                    if (n > 0 && (size_t)n < sizeof by - bo) bo += (size_t)n;
                }
            /* (all it credits together, as the library names them: "Ana Brisa con Farol Quartet") */
            if (!theirs && pass == 0 && ai_same_name(by, artist, 0)) theirs = 1;
            if (!theirs) continue;
            memset(info, 0, sizeof *info);
            info->album = 1;
            net_one_line(info->name, sizeof info->name, title);
            net_one_line(info->by, sizeof info->by, by);
            snprintf(info->mbid, sizeof info->mbid, "%s", id);
            snprintf(rgid, 40, "%s", id);
            char date[32] = "", second[24] = "";
            json_get_string(g, "first-release-date", date, sizeof date);
            ai_year_of(date, info->begin, sizeof info->begin);
            size_t sa = 0;
            if (json_member(g, "secondary-types", &sec) && json_next(sec, &sa, &s)) {
                char raw[64] = "";
                json_string(s, raw, sizeof raw);
                net_one_line(second, sizeof second, raw);
            }
            /* "Album" and "Live": "Live album"; an EP, a single: as they are */
            if (second[0] && !strcmp(prim, "Album") && strlen(second) + 7 < sizeof info->kind)
                snprintf(info->kind, sizeof info->kind, "%s album", second);
            else snprintf(info->kind, sizeof info->kind, "%s", prim);
            return 0;
        }
    }
    return -1;
}

int ai_parse_rg(const char *json, size_t len, ai_info_t *info, char *qid)
{
    json_t root = json_root(json, len);
    char id[64] = "";
    qid[0] = '\0';
    if (json_type(root) != JSON_OBJECT || json_get_string(root, "id", id, sizeof id) < 0 || !ai_mbid_ok(id)) return -1;
    ai_mb_genres(root, info->genres, sizeof info->genres);
    ai_mb_wikidata(root, qid);
    return 0;
}
