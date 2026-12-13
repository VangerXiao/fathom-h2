/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The scan's playlists: their files read again and their entries matched
 * to the library's songs, and the playlists whose files are gone dropped.
 * (Playlists made and edited on the player: library_playlists.c.) Out of
 * library.c, as it was there. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "core/fsafe.h"
#include "library/keys.h"
#include "library/playlist.h"

/* ---------- playlists ---------- */

/* Entries no exact path found, looked for by looser keys in one pass over
 * the tracks: their last three path components folded, then two (a
 * playlist made on another computer, or names spelt in another Unicode
 * form), then the #EXTINF "Artist - Title" against the tags, nearest
 * duration first (the same music copied with other file names). The keys
 * held are the entries' (LOOSE_CHUNK at a time), not the library's: an
 * index of every track, three times over, took several MB on a big one. */
#define LOOSE_CHUNK 256

typedef struct { char *key; int k; } probe_t;

static int cmp_probe(const void *a, const void *b) { return strcmp(((const probe_t *)a)->key, ((const probe_t *)b)->key); }

/* The probes with this key: the first's index, *n of them (0: none). */
static int probe_range(const probe_t *v, int n, const char *key, int *count)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strcmp(v[mid].key, key) < 0) lo = mid + 1;
        else hi = mid;
    }
    int e = lo;
    while (e < n && !strcmp(v[e].key, key)) e++;
    *count = e - lo;
    return lo;
}

/* A step while a playlist is matched or written: what it returned, and
 * *bad set if it failed (a read the card didn't answer, no memory, busy).
 * That is not "no such song": the playlist is then left as it was, and read
 * at the next scan. (An entry whose lookup failed was "not in the library",
 * and the playlist was written without it, or with its songs cleared and not
 * all put back, under the file's new date and size: known, so it stayed.) */
static int g_test_pl_fail, g_test_pl_steps;
void library_test_playlists_fail(int at_step) { g_test_pl_fail = at_step; g_test_pl_steps = 0; }

static int pl_step(sqlite3_stmt *s, int *bad)
{
    int rc = g_test_pl_fail && ++g_test_pl_steps == g_test_pl_fail ? SQLITE_IOERR : sqlite3_step(s);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) *bad = 1;
    return rc;
}

/* Entries ent[0..n) of m (n <= LOOSE_CHUNK): their tracks into match[].
 * 0, or -1: the library couldn't be gone through to its end (no memory, a
 * step that failed), and nothing is said of them. */
static int loose_match(sqlite3 *db, const m3u_t *m, const int *ent, int n, int64_t *match)
{
    probe_t *p3 = calloc((size_t)n, sizeof *p3), *p2 = calloc((size_t)n, sizeof *p2), *pt = calloc((size_t)n, sizeof *pt);
    int64_t *best = calloc((size_t)n * 3, sizeof *best);   /* by entry: by 3 components, 2, tags */
    int *diff = calloc((size_t)n, sizeof *diff);
    sqlite3_stmt *q = prep(db, "SELECT id, path, artist, title, duration_ms FROM tracks");
    char key[1024], text[1024];
    int n3 = 0, n2 = 0, nt = 0, bad = 1;
    if (!p3 || !p2 || !pt || !best || !diff || !q) goto out;
    bad = 0;
    for (int k = 0; k < n; k++) {
        const int j = ent[k];
        path_loose_key(m->paths[j], 3, key, sizeof key);
        if (*key && (p3[n3].key = strdup(key))) p3[n3++].k = k;
        else if (*key) bad = 1;
        path_loose_key(m->paths[j], 2, key, sizeof key);
        if (*key && (p2[n2].key = strdup(key))) p2[n2++].k = k;
        else if (*key) bad = 1;
        if (m->infos[j]) {
            text_loose_key(m->infos[j], key, sizeof key);
            if (*key && (pt[nt].key = strdup(key))) pt[nt++].k = k;
            else if (*key) bad = 1;
        }
    }
    if (bad) goto out;
    qsort(p3, (size_t)n3, sizeof *p3, cmp_probe);
    qsort(p2, (size_t)n2, sizeof *p2, cmp_probe);
    qsort(pt, (size_t)nt, sizeof *pt, cmp_probe);
    while (pl_step(q, &bad) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(q, 0);
        const char *path = (const char *)sqlite3_column_text(q, 1);
        int c, at;
        path_loose_key(path ? path : "", 3, key, sizeof key);
        for (at = probe_range(p3, n3, key, &c); c-- > 0; at++)
            if (!best[p3[at].k * 3]) best[p3[at].k * 3] = id;
        path_loose_key(path ? path : "", 2, key, sizeof key);
        for (at = probe_range(p2, n2, key, &c); c-- > 0; at++)
            if (!best[p2[at].k * 3 + 1]) best[p2[at].k * 3 + 1] = id;
        if (!nt) continue;
        const unsigned char *a = sqlite3_column_text(q, 2), *t = sqlite3_column_text(q, 3);
        snprintf(text, sizeof text, "%s %s", a ? (const char *)a : "", t ? (const char *)t : "");
        text_loose_key(text, key, sizeof key);
        if (!*key) continue;
        int secs = (int)(sqlite3_column_int64(q, 4) / 1000);
        for (at = probe_range(pt, nt, key, &c); c-- > 0; at++) {
            int k = pt[at].k, want = m->secs[ent[k]];
            int d = want >= 0 ? abs(secs - want) : 0;
            if (!best[k * 3 + 2] || d < diff[k]) { best[k * 3 + 2] = id; diff[k] = d; }
        }
    }
    for (int k = 0; !bad && k < n; k++)
        match[ent[k]] = best[k * 3] ? best[k * 3] : best[k * 3 + 1] ? best[k * 3 + 1] : best[k * 3 + 2];
out:
    sqlite3_finalize(q);
    for (int i = 0; i < n3; i++) free(p3[i].key);
    for (int i = 0; i < n2; i++) free(p2[i].key);
    for (int i = 0; i < nt; i++) free(pt[i].key);
    free(p3);
    free(p2);
    free(pt);
    free(best);
    free(diff);
    return bad ? -1 : 0;
}

/* How a playlist sorts: by its file's name. */
void playlist_sort_key(const char *path, char *sort, size_t cap)
{
    const char *base = strrchr(path, '/');
    sort_key(base ? base + 1 : path, sort, cap);
}

/* Re-read playlists and match their entries to tracks: the exact path,
 * else a path the song had before it was moved or renamed (library_moves.c),
 * else the tracks of a file a CUE sheet splits, else loose_match's. Read
 * again when their file changed, or when tracks did (an entry may now be
 * found, or gone); otherwise kept as they are, with nothing written. Each
 * one read is written in its batch, whole or not at all: a step that failed
 * while it was matched or written (pl_step) leaves it as it was. Returns how
 * many were left so: the scan is then not finished, and the next one reads
 * them again. */
int scan_playlists(library_t *lib, pathvec_t *plv, int tracks_changed, batch_t *b, int64_t pl_before)
{
    sqlite3 *db = lib->db;
    qsort(plv->v, (size_t)plv->n, sizeof *plv->v, cmp_pent);
    sqlite3_stmt *exact = prep(db, "SELECT id FROM tracks WHERE path=?");
    sqlite3_stmt *was = prep(db, "SELECT id FROM moved WHERE path=?");
    /* an entry naming a file a CUE sheet splits (a playlist made before, or
     * elsewhere): its tracks, in order */
    sqlite3_stmt *parts = prep(db, "SELECT id FROM tracks WHERE path>=?1||'::' AND path<?1||':;' AND cue>0 ORDER BY path");
    /* (a playlist with a song being moved on the player, its file not written until the
     * move ends: kept as its rows are, not read back from the file as it was before) */
    sqlite3_stmt *known = prep(db, "SELECT 1 FROM playlists WHERE path=?1 AND ((mtime=?2 AND size=?3)"
                                   " OR id=(SELECT value FROM meta WHERE key='playlist_unsaved'))");
    sqlite3_stmt *upl = prep(db,
        "INSERT INTO playlists(path, name, sort, seen, writable, mtime, size) VALUES(?,?,?,1,?,?,?)"
        " ON CONFLICT(path) DO UPDATE SET name=excluded.name, sort=excluded.sort, seen=1, writable=excluded.writable,"
        " mtime=excluded.mtime, size=excluded.size");
    sqlite3_stmt *pid = prep(db, "SELECT id FROM playlists WHERE path=?");
    sqlite3_stmt *clear = prep(db, "DELETE FROM playlist_items WHERE playlist_id=?");
    sqlite3_stmt *clearm = prep(db, "DELETE FROM playlist_missing WHERE playlist_id=?");
    sqlite3_stmt *add = prep(db, "INSERT INTO playlist_items(playlist_id, pos, track_id) VALUES(?,?,?)");
    sqlite3_stmt *addm = prep(db, "INSERT INTO playlist_missing(playlist_id, pos, path, info, secs) VALUES(?,?,?,?,?)");
    sqlite3_stmt *count = prep(db, "UPDATE playlists SET ntracks=?, nmissing=? WHERE id=?");
    int ok = exact && was && parts && known && upl && pid && clear && clearm && add && addm && count, left = !ok;

    for (int i = 0; ok && i < plv->n && !lib->cancel; i++) {
        pent_t *pe = &plv->v[i];
        if (!tracks_changed) {
            sqlite3_reset(known);
            sqlite3_bind_text(known, 1, pe->p, -1, SQLITE_STATIC);
            sqlite3_bind_int64(known, 2, pe->mtime);
            sqlite3_bind_int64(known, 3, pe->size);
            int same = sqlite3_step(known) == SQLITE_ROW;
            sqlite3_reset(known);
            if (same) { pe->kept = 1; continue; }   /* as it was */
        }
        m3u_t m;
        if (m3u_read(pe->p, &m)) {
            /* There, and not read just now (the card): as it was, and read
             * at the next scan. (Dropped with the lists that are gone, it
             * came back at the next scan as another playlist, under a new
             * number.) One that is read and refused (too long, not a list)
             * does go. */
            if (file_unreadable(pe->p)) {
                pe->kept = 1;
                left++;
            }
            continue;
        }
        /* each entry's track (> 0), -1 for a split file's tracks, 0 not found */
        int64_t *match = calloc((size_t)m.n + 1, sizeof *match);
        int *ent = malloc(LOOSE_CHUNK * sizeof *ent);
        int nl = 0, bad = !match || !ent;       /* (bad: not matched or not written, and left as it was) */
        for (int j = 0; !bad && j < m.n; j++) {
            sqlite3_reset(exact);
            sqlite3_bind_text(exact, 1, m.paths[j], -1, SQLITE_STATIC);
            match[j] = pl_step(exact, &bad) == SQLITE_ROW ? sqlite3_column_int64(exact, 0) : 0;
            sqlite3_reset(exact);
            if (!match[j]) {
                sqlite3_reset(was);
                sqlite3_bind_text(was, 1, m.paths[j], -1, SQLITE_STATIC);
                match[j] = pl_step(was, &bad) == SQLITE_ROW ? sqlite3_column_int64(was, 0) : 0;
                sqlite3_reset(was);
            }
            if (!match[j]) {
                sqlite3_reset(parts);
                sqlite3_bind_text(parts, 1, m.paths[j], -1, SQLITE_STATIC);
                if (pl_step(parts, &bad) == SQLITE_ROW) match[j] = -1;
                sqlite3_reset(parts);
            }
            if (!match[j]) ent[nl++] = j;
            if (nl == LOOSE_CHUNK || (nl && j == m.n - 1)) {
                if (loose_match(db, &m, ent, nl, match)) bad = 1;
                nl = 0;
            }
        }
        char sort[256];
        playlist_sort_key(pe->p, sort, sizeof sort);
        /* (from a step that failed on, none: SQLite may have ended the batch
         * itself by then, and each further write would stay) */
        if (!bad) {
            batch_write(b);
            bad = !b->open;                     /* (no batch: nothing to take back) */
        }
        if (!bad) {
            sqlite3_reset(upl);
            sqlite3_bind_text(upl, 1, pe->p, -1, SQLITE_STATIC);
            sqlite3_bind_text(upl, 2, m.name, -1, SQLITE_STATIC);
            sqlite3_bind_text(upl, 3, sort, -1, SQLITE_STATIC);
            size_t dl = strlen(lib->pl_dir);
            sqlite3_bind_int(upl, 4, dl && !strncmp(pe->p, lib->pl_dir, dl) && pe->p[dl] == '/');
            sqlite3_bind_int64(upl, 5, pe->mtime);
            sqlite3_bind_int64(upl, 6, pe->size);
            pl_step(upl, &bad);
            sqlite3_reset(upl);
        }
        int64_t id = 0;
        if (!bad) {
            sqlite3_reset(pid);
            sqlite3_bind_text(pid, 1, pe->p, -1, SQLITE_STATIC);
            if (pl_step(pid, &bad) == SQLITE_ROW) id = sqlite3_column_int64(pid, 0);
            sqlite3_reset(pid);
        }
        if (id && !bad) {
            pe->kept = 1;
            sqlite3_reset(clear);
            sqlite3_bind_int64(clear, 1, id);
            pl_step(clear, &bad);
            sqlite3_reset(clearm);
            sqlite3_bind_int64(clearm, 1, id);
            pl_step(clearm, &bad);
            int found = 0, missing = 0;
            for (int j = 0; !bad && j < m.n; j++) {
                if (match[j] < 0) {             /* a split file: its tracks */
                    sqlite3_reset(parts);
                    sqlite3_bind_text(parts, 1, m.paths[j], -1, SQLITE_STATIC);
                    while (!bad && pl_step(parts, &bad) == SQLITE_ROW) {
                        sqlite3_reset(add);
                        sqlite3_bind_int64(add, 1, id);
                        sqlite3_bind_int(add, 2, found++);
                        sqlite3_bind_int64(add, 3, sqlite3_column_int64(parts, 0));
                        pl_step(add, &bad);
                    }
                    sqlite3_reset(parts);
                    continue;
                }
                if (!match[j]) {               /* kept, to be written back with the list (library_playlists.c) */
                    if (missing < 3) fprintf(stderr, "playlist %s: not in the library: %s\n", m.name, m.paths[j]);
                    sqlite3_reset(addm);
                    sqlite3_bind_int64(addm, 1, id);
                    sqlite3_bind_int(addm, 2, missing++);
                    sqlite3_bind_text(addm, 3, m.paths[j], -1, SQLITE_STATIC);
                    if (m.infos[j]) sqlite3_bind_text(addm, 4, m.infos[j], -1, SQLITE_STATIC); else sqlite3_bind_null(addm, 4);
                    sqlite3_bind_int(addm, 5, m.secs[j]);
                    pl_step(addm, &bad);
                    sqlite3_reset(addm);
                    continue;
                }
                sqlite3_reset(add);
                sqlite3_bind_int64(add, 1, id);
                sqlite3_bind_int(add, 2, found++);
                sqlite3_bind_int64(add, 3, match[j]);
                pl_step(add, &bad);
            }
            sqlite3_reset(add);
            if (missing && !bad) fprintf(stderr, "playlist %s: %d of %d entries not found\n", m.name, missing, m.n);
            if (!bad) {
                sqlite3_reset(count);
                sqlite3_bind_int(count, 1, found);
                sqlite3_bind_int(count, 2, missing);
                sqlite3_bind_int64(count, 3, id);
                pl_step(count, &bad);
                sqlite3_reset(count);
            }
        }
        if (bad) batch_undo(b);
        if (batch_end(b)) bad = 1;              /* (before the next is read) */
        if (bad) {                              /* its row as it was, and not gone (below) */
            fprintf(stderr, "playlist %s: couldn't be matched or written: as it was, again next scan\n", m.name);
            pe->kept = 1;
            left++;
        }
        free(match);
        free(ent);
        m3u_free(&m);
    }
    sqlite3_finalize(exact); sqlite3_finalize(was); sqlite3_finalize(parts); sqlite3_finalize(known); sqlite3_finalize(upl); sqlite3_finalize(pid);
    sqlite3_finalize(clear); sqlite3_finalize(clearm); sqlite3_finalize(add); sqlite3_finalize(addm); sqlite3_finalize(count);
    if (!ok || plv->failed || lib->cancel) return left;   /* (stopped: not all of them looked at) */
    /* Playlists gone: not found by the walk, or found and no longer
     * readable. One the walk didn't see whose file is there was made on the
     * player meanwhile (after the walk): it stays; and so does one made
     * since the scan began, its file perhaps not written yet (the player
     * adds its row first): the next scan sees it. */
    sqlite3_stmt *all = prep(db, "SELECT id, path FROM playlists");
    int64_t *gone = NULL;
    int ng = 0, cap = 0;
    while (all && sqlite3_step(all) == SQLITE_ROW) {
        const char *path = (const char *)sqlite3_column_text(all, 1);
        int j = path ? pv_find(plv, path) : -1;
        struct stat st;
        if (j >= 0 ? plv->v[j].kept : (path && stat(path, &st) == 0)) continue;
        if (j < 0 && sqlite3_column_int64(all, 0) > pl_before) continue;
        if (ids_push(&gone, &ng, &cap, 16, sqlite3_column_int64(all, 0))) break;
    }
    sqlite3_finalize(all);
    if (ng) {
        batch_write(b);
        for (int k = 0; k < ng; k++) playlist_rows_drop(db, gone[k]);
        batch_end(b);
    }
    free(gone);
    return left;
}
