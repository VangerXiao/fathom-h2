/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A song moved or renamed on a computer keeps what the library knows of it
 * (review-full-library.md F3). A song is known by its path: a folder renamed
 * ("Abbey Road (1969)" to "Abbey Road"), or sorted into Artist/Album, was
 * songs gone and songs new, and the gone ones' plays, skips, favourite,
 * resume place, measured levelling and play log went with their rows.
 *
 * A scan that ends with songs gone (their paths not found) matches each to a
 * song it added, one to one:
 *   - the same size, length, codec and file name (a folder renamed or moved), or
 *   - the same title, artist, album and length (a file renamed; or moved and
 *     its tags edited, which changes its size).
 * A gone song with more than one candidate, or whose candidate has more than
 * one gone song as its own (two copies of a file), gets nothing: a wrong
 * match would move counts to another song, where none moves them nowhere.
 *
 * The new row then takes the gone one's id (the gone row removed first), with
 * its plays, skips, last play, favourite, resume place and measured levelling
 * (as a retagged file keeps it: library.c's FILE_KEEP_RG). What names a song by
 * its id follows by itself: the play log, playlists' entries, the player's
 * saved queue. The old path is kept (`moved`): a playlist file that still
 * names it finds the song (scan_playlists), and so does the queue's check of a
 * few of its songs' paths (player_restore). Out of library.c, as
 * library_plays.c. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/clock.h"
#include "core/hash.h"

/* A song's two keys (0: none) */
typedef struct {
    uint64_t k1, k2;
    int64_t id;
} mkey_t;

#define MOVE_COLS "path, size, duration_ms, codec, title, artist, album"

/* The keys of the row at q's columns from `at` (MOVE_COLS) */
static void move_keys(sqlite3_stmt *q, int at, mkey_t *k)
{
    const char *path = (const char *)sqlite3_column_text(q, at);
    const char *base = path ? strrchr(path, '/') : NULL;
    base = base ? base + 1 : path ? path : "";
    int64_t size = sqlite3_column_int64(q, at + 1), ms = sqlite3_column_int64(q, at + 2);
    const char *codec = (const char *)sqlite3_column_text(q, at + 3);
    uint64_t h = fnv64(FNV64_START, "F", 1);
    h = fnv64(h, &size, sizeof size);
    h = fnv64(h, &ms, sizeof ms);
    h = fnv64(h, codec ? codec : "", codec ? strlen(codec) + 1 : 1);
    h = fnv64(h, base, strlen(base));
    k->k1 = h | 1;
    /* by its tags: a title (else it's named after its file: the first key's) and a length */
    const char *title = (const char *)sqlite3_column_text(q, at + 4);
    k->k2 = 0;
    if (title && *title && ms > 0) {
        h = fnv64(FNV64_START, "T", 1);
        for (int c = 4; c <= 6; c++) {
            const char *s = (const char *)sqlite3_column_text(q, at + c);
            h = fnv64(h, s ? s : "", s ? strlen(s) + 1 : 1);
        }
        h = fnv64(h, &ms, sizeof ms);
        k->k2 = h | 1;
    }
}

static const mkey_t *g_sort_v;   /* (qsort has no context: the array the indexes are into) */
static int g_sort_k2;

static int cmp_idx(const void *a, const void *b)
{
    const mkey_t *x = &g_sort_v[*(const int *)a], *y = &g_sort_v[*(const int *)b];
    uint64_t p = g_sort_k2 ? x->k2 : x->k1, q = g_sort_k2 ? y->k2 : y->k1;
    return p < q ? -1 : p > q;
}

/* v's entries (those with the key), sorted by key k1 or k2: n of them */
static int *by_key(const mkey_t *v, int nv, int k2, int *n)
{
    int *ix = malloc((size_t)(nv ? nv : 1) * sizeof *ix);
    *n = 0;
    if (!ix) return NULL;
    for (int i = 0; i < nv; i++)
        if (k2 ? v[i].k2 : v[i].k1) ix[(*n)++] = i;
    g_sort_v = v;
    g_sort_k2 = k2;
    qsort(ix, (size_t)*n, sizeof *ix, cmp_idx);
    return ix;
}

/* How many of ix (by k1 or k2) have key `key`, and the first's id */
static int with_key(const mkey_t *v, const int *ix, int n, int k2, uint64_t key, int64_t *id)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        uint64_t m = k2 ? v[ix[mid]].k2 : v[ix[mid]].k1;
        if (m < key) lo = mid + 1;
        else hi = mid;
    }
    int c = 0;
    for (int i = lo; i < n && (k2 ? v[ix[i]].k2 : v[ix[i]].k1) == key && c < 2; i++, c++)
        if (!c) *id = v[ix[i]].id;
    return c;
}

/* e's one candidate among v (by either key): its id; 0 none; -1 more than one */
static int64_t candidate(const mkey_t *e, const mkey_t *v, const int *i1, int n1, const int *i2, int n2)
{
    int64_t a = 0, b = 0;
    int c1 = with_key(v, i1, n1, 0, e->k1, &a);
    int c2 = e->k2 ? with_key(v, i2, n2, 1, e->k2, &b) : 0;
    if (c1 > 1 || c2 > 1) return -1;
    if (c1 && c2) return a == b ? a : -1;
    return c1 ? a : c2 ? b : 0;
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

static int cmp_mkey_id(const void *a, const void *b) { return cmp_i64(&((const mkey_t *)a)->id, &((const mkey_t *)b)->id); }

int moves_find(sqlite3 *db, const int64_t *gone, int ngone, int64_t new_from, int64_t **pairs)
{
    *pairs = NULL;
    if (ngone <= 0) return 0;
    double t0 = clock_fsec();
    mkey_t *G = NULL, *N = NULL;
    int ng = 0, nn = 0, cap = 0, rc = -1, n = 0;
    int *g1 = NULL, *g2 = NULL, *n1 = NULL, *n2 = NULL, ng1, ng2, nn1, nn2;
    int64_t *sorted = malloc((size_t)ngone * sizeof *sorted), *out = NULL;
    sqlite3_stmt *qn = prep(db, "SELECT id, " MOVE_COLS " FROM tracks WHERE id>=? ORDER BY id");
    sqlite3_stmt *qg = prep(db, "SELECT " MOVE_COLS " FROM tracks WHERE id=?");
    if (!sorted || !qn || !qg) goto out;
    memcpy(sorted, gone, (size_t)ngone * sizeof *sorted);
    qsort(sorted, (size_t)ngone, sizeof *sorted, cmp_i64);
    /* the songs this scan added (and one stopped before it: scan_new_from), not gone themselves */
    sqlite3_bind_int64(qn, 1, new_from);
    int st;
    while ((st = sqlite3_step(qn)) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(qn, 0);
        if (bsearch(&id, sorted, (size_t)ngone, sizeof *sorted, cmp_i64)) continue;
        mkey_t *more = vec_room(N, nn, &cap, 256, sizeof *N);
        if (!more) goto out;
        N = more;
        N[nn].id = id;
        move_keys(qn, 1, &N[nn++]);
    }
    if (st != SQLITE_DONE) goto out;
    rc = 0;
    if (!nn) goto out;                         /* (songs removed, none added: the usual case) */
    rc = -1;
    if (!(G = malloc((size_t)ngone * sizeof *G))) goto out;
    for (int k = 0; k < ngone; k++) {
        sqlite3_reset(qg);
        sqlite3_bind_int64(qg, 1, sorted[k]);
        if (sqlite3_step(qg) != SQLITE_ROW) goto out;
        G[ng].id = sorted[k];
        move_keys(qg, 0, &G[ng++]);
    }
    g1 = by_key(G, ng, 0, &ng1);
    g2 = by_key(G, ng, 1, &ng2);
    n1 = by_key(N, nn, 0, &nn1);
    n2 = by_key(N, nn, 1, &nn2);
    out = malloc((size_t)(ng < nn ? ng : nn) * 2 * sizeof *out);
    if (!g1 || !g2 || !n1 || !n2 || !out) goto out;
    int unsure = 0;
    for (int k = 0; k < ng; k++) {
        int64_t to = candidate(&G[k], N, n1, nn1, n2, nn2);
        if (to < 0) unsure++;
        if (to <= 0) continue;
        mkey_t probe = {.id = to};
        const mkey_t *e = bsearch(&probe, N, (size_t)nn, sizeof *N, cmp_mkey_id);
        int64_t back = e ? candidate(e, G, g1, ng1, g2, ng2) : 0;
        if (back != G[k].id) {                 /* (that new song has another gone one as well) */
            unsure++;
            continue;
        }
        out[2 * n] = G[k].id;
        out[2 * n + 1] = to;
        n++;
    }
    rc = n;
    fprintf(stderr, "library: %d songs gone, %d new: %d moved or renamed, %d not sure (left as they are), %.0f ms\n",
            ngone, nn, n, unsure, (clock_fsec() - t0) * 1e3);
out:
    if (rc < 0) fprintf(stderr, "library: songs moved or renamed couldn't be looked for (memory, or the library's read)\n");
    sqlite3_finalize(qn);
    sqlite3_finalize(qg);
    free(sorted);
    free(G);
    free(N);
    free(g1);
    free(g2);
    free(n1);
    free(n2);
    if (rc > 0) *pairs = out;
    else free(out);
    return rc;
}

/* As library.c's FILE_KEEP_RG: the old row's measured levelling (o) over the new's
 * (tracks), its sound the same as far as can be told and no gains in its tags */
#define MOVE_KEEP_RG "(o.rg_state=2 AND tracks.rg_state=0 AND o.duration_ms IS tracks.duration_ms" \
                     " AND o.rate IS tracks.rate AND o.channels IS tracks.channels AND o.codec IS tracks.codec)"

int moves_apply(sqlite3 *db, const int64_t *pairs, int n)
{
    if (n <= 0) return 0;
    if (sqlite3_exec(db, "SAVEPOINT moves; CREATE TEMP TABLE IF NOT EXISTS mv(new INTEGER PRIMARY KEY, old INTEGER NOT NULL);"
                         " DELETE FROM temp.mv", NULL, NULL, NULL) != SQLITE_OK)
        return -1;
    sqlite3_stmt *ins = prep(db, "INSERT INTO temp.mv(new, old) VALUES(?, ?)");
    int rc = ins ? 0 : -1;
    for (int k = 0; !rc && k < n; k++) {
        sqlite3_reset(ins);
        sqlite3_bind_int64(ins, 1, pairs[2 * k + 1]);
        sqlite3_bind_int64(ins, 2, pairs[2 * k]);
        if (sqlite3_step(ins) != SQLITE_DONE) rc = -1;
    }
    sqlite3_finalize(ins);
    /* The old paths kept (a playlist naming one, the queue's check); a new one's path
     * no longer an old one (moved back). The new row gets what the old one had
     * (a new song played already, after a scan stopped part way: its plays added),
     * the old row goes, and the new one takes its id; what a new song had by its
     * own id (the play log, playlists: the same case) goes with it. */
    if (!rc && sqlite3_exec(db,
            "INSERT OR REPLACE INTO main.moved(path, id) SELECT t.path, m.old FROM temp.mv m JOIN main.tracks t ON t.id=m.old;"
            "DELETE FROM main.moved WHERE path IN (SELECT t.path FROM temp.mv m JOIN main.tracks t ON t.id=m.new);"
            "UPDATE main.tracks SET play_count=tracks.play_count+o.play_count, skip_count=tracks.skip_count+o.skip_count,"
            " last_played=MAX(tracks.last_played, o.last_played), favourite=MAX(tracks.favourite, o.favourite),"
            " resume_ms=CASE WHEN tracks.resume_ms>0 THEN tracks.resume_ms ELSE o.resume_ms END,"
            RG_KEEP_SET_SQL(MOVE_KEEP_RG, "o.", "tracks.")
            " FROM temp.mv m JOIN main.tracks o ON o.id=m.old WHERE tracks.id=m.new;"
            "DELETE FROM main.tracks WHERE id IN (SELECT old FROM temp.mv);"
            "UPDATE main.tracks SET id=(SELECT old FROM temp.mv WHERE new=tracks.id) WHERE id IN (SELECT new FROM temp.mv);"
            "UPDATE main.plays SET track_id=(SELECT old FROM temp.mv WHERE new=plays.track_id)"
            " WHERE track_id IN (SELECT new FROM temp.mv);"
            "UPDATE main.playlist_items SET track_id=(SELECT old FROM temp.mv WHERE new=playlist_items.track_id)"
            " WHERE track_id IN (SELECT new FROM temp.mv);",
            NULL, NULL, NULL) != SQLITE_OK) {
        fprintf(stderr, "library: songs moved or renamed: not carried over (%s)\n", sqlite3_errmsg(db));
        rc = -1;
    }
    if (rc) sqlite3_exec(db, "ROLLBACK TO moves", NULL, NULL, NULL);
    sqlite3_exec(db, "RELEASE moves; DELETE FROM temp.mv", NULL, NULL, NULL);
    return rc;
}

int library_track_old_path(library_t *lib, int64_t id, int k, char *path, size_t cap)
{
    sqlite3_stmt *q = prep(lib->db, "SELECT path FROM moved WHERE id=? ORDER BY path LIMIT 1 OFFSET ?");
    int rc = -1;
    if (q) {
        sqlite3_bind_int64(q, 1, id);
        sqlite3_bind_int(q, 2, k);
        if (sqlite3_step(q) == SQLITE_ROW) {
            copy_col(q, 0, path, cap);
            rc = 0;
        }
    }
    sqlite3_finalize(q);
    return rc;
}
