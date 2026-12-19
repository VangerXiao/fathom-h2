/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A play written down: counted on its song and noted in the play log, at
 * once or, for the player, by a thread and a connection of its own so the
 * screen never waits for the card. Out of library.c, as it was there. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"
#include "core/thread.h"
#include "net/netclock.h"   /* (NETCLOCK_FLOOR: only the constant) */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- scrobbling: plays kept for ListenBrainz and Libre.fm (net/scrobble.h) ----
 * A play heard long enough (library_scrobble_counts) goes into the table
 * scrobbles as well, with the song's names as they are now (a rescan that
 * renames it later changes nothing sent), for each service signed in (todo:
 * their bits), until each has taken it. Its time is when it started: the
 * play's end less what was heard of it.
 *
 * The H2 has no clock while it's off: a start begins at the last shutdown's
 * time until the network gives the time (netclock), so a play then is dated
 * days early. Each play keeps which start it was in (the kernel's boot id)
 * and the monotonic clock's reading, which runs from that start whatever the
 * wall clock does, and whether the time was known then (sure). Once the time
 * is known in that same start, its unsure plays are dated again from the
 * monotonic clock (library_scrobble_fix); those of a start that never got
 * the time keep their guess. */
static volatile unsigned g_scrobble_want;            /* (the services' bits: library_scrobble_want) */
static int (*g_clock_sure)(void);
static char g_boot[40];

static void boot_id_read(void)
{
    if (g_boot[0]) return;
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "re");
    if (f) {
        if (!fgets(g_boot, sizeof g_boot, f)) g_boot[0] = '\0';
        fclose(f);
        g_boot[strcspn(g_boot, "\r\n")] = '\0';
    }
    if (!g_boot[0])                                  /* (not Linux: this program's run stands for the start) */
        snprintf(g_boot, sizeof g_boot, "p%ld-%lld", (long)getpid(), (long long)time(NULL));
}

static int64_t mono_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec;
}

void library_scrobble_want(unsigned services, int (*clock_sure)(void))
{
    boot_id_read();
    g_clock_sure = clock_sure;
    __atomic_store_n(&g_scrobble_want, services, __ATOMIC_RELEASE);
}

const char *library_scrobble_boot(void)
{
    boot_id_read();
    return g_boot;
}

int64_t library_scrobble_mono(void) { return mono_s(); }

int library_scrobble_counts(int64_t duration_ms, int64_t heard_ms)
{
    if (duration_ms < 30000 || heard_ms < 0) return 0;
    int64_t need = duration_ms / 2 < 240000 ? duration_ms / 2 : 240000;
    return heard_ms >= need;
}

/* The play's row in scrobbles, when it counts: in the play's transaction. */
static int scrobble_put(sqlite3 *db, int64_t track_id, int64_t now, int64_t heard_ms, int64_t mono, int sure)
{
    unsigned want = __atomic_load_n(&g_scrobble_want, __ATOMIC_ACQUIRE);
    if (!want || heard_ms < 0) return SQLITE_DONE;
    int64_t heard = heard_ms / 1000;
    sqlite3_stmt *q = prep(db,
        "INSERT INTO scrobbles(at, sure, boot, mono, artist, title, album, album_artist, track, duration, todo)"
        " SELECT ?1 - ?3, ?4, ?5, ?6 - ?3, artist, title, album, album_artist, track, duration_ms / 1000, ?7"
        " FROM tracks WHERE id=?2 AND COALESCE(artist, '') <> '' AND COALESCE(title, '') <> ''"
        " AND scrobble_counts(duration_ms, ?8)");
    if (!q) {
        int e = sqlite3_errcode(db);
        return e != SQLITE_OK && e != SQLITE_ROW && e != SQLITE_DONE ? e : SQLITE_ERROR;
    }
    sqlite3_bind_int64(q, 1, now);
    sqlite3_bind_int64(q, 2, track_id);
    sqlite3_bind_int64(q, 3, heard);
    sqlite3_bind_int(q, 4, sure);
    sqlite3_bind_text(q, 5, g_boot, -1, SQLITE_STATIC);
    sqlite3_bind_int64(q, 6, mono);
    sqlite3_bind_int64(q, 7, (sqlite3_int64)want);
    sqlite3_bind_int64(q, 8, heard_ms);
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    /* (kept to the newest SCROBBLE_KEEP: a player never on Wi-Fi doesn't fill the card) */
    if (rc == SQLITE_DONE && sqlite3_changes(db) > 0) {
        q = prep(db, "DELETE FROM scrobbles WHERE id <= (SELECT MAX(id) FROM scrobbles) - ?1");
        if (q) {
            sqlite3_bind_int(q, 1, LIB_SCROBBLE_KEEP);
            rc = sqlite3_step(q);
            sqlite3_finalize(q);
        }
    }
    return rc;
}

static void sql_scrobble_counts(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
    (void)argc;
    sqlite3_result_int(ctx, library_scrobble_counts(sqlite3_value_int64(argv[0]), sqlite3_value_int64(argv[1])));
}

void scrobble_register(sqlite3 *db)
{
    sqlite3_create_function(db, "scrobble_counts", 2, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, sql_scrobble_counts, NULL, NULL);
}

int library_scrobble_fix(library_t *lib, int64_t now, int64_t mono)
{
    boot_id_read();
    sqlite3_stmt *q = prep(lib->db, "UPDATE scrobbles SET at = ?1 - (?2 - mono), sure = 1 WHERE sure = 0 AND boot = ?3");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, now);
    sqlite3_bind_int64(q, 2, mono);
    sqlite3_bind_text(q, 3, g_boot, -1, SQLITE_STATIC);
    int rc = sqlite3_step(q);
    int n = sqlite3_changes(lib->db);
    sqlite3_finalize(q);
    return rc == SQLITE_DONE ? n : -1;
}

int library_scrobble_take(library_t *lib, unsigned service, lib_scrobble_t *out, int max)
{
    sqlite3_stmt *q = prep(lib->db,
        "SELECT id, at, artist, title, COALESCE(album, ''), COALESCE(album_artist, ''), COALESCE(track, 0),"
        " COALESCE(duration, 0) FROM scrobbles WHERE todo & ?1 ORDER BY id LIMIT ?2");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, (sqlite3_int64)service);
    sqlite3_bind_int(q, 2, max);
    int n = 0, rc;
    while (n < max && (rc = sqlite3_step(q)) == SQLITE_ROW) {
        lib_scrobble_t *s = &out[n++];
        s->id = sqlite3_column_int64(q, 0);
        s->at = sqlite3_column_int64(q, 1);
        static const size_t caps[] = {sizeof s->artist, sizeof s->title, sizeof s->album, sizeof s->album_artist};
        char *dst[] = {s->artist, s->title, s->album, s->album_artist};
        for (int c = 0; c < 4; c++) {
            const unsigned char *t = sqlite3_column_text(q, 2 + c);
            snprintf(dst[c], caps[c], "%s", t ? (const char *)t : "");
        }
        s->track = sqlite3_column_int(q, 6);
        s->duration_s = sqlite3_column_int(q, 7);
    }
    sqlite3_finalize(q);
    return n;
}

int library_scrobble_done(library_t *lib, unsigned service, const int64_t *ids, int n)
{
    if (n <= 0) return 0;
    int tx = sqlite3_get_autocommit(lib->db) && sqlite3_exec(lib->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
    sqlite3_stmt *q = prep(lib->db, "UPDATE scrobbles SET todo = todo & ~?1 WHERE id = ?2");
    int rc = q ? SQLITE_DONE : SQLITE_ERROR;
    for (int i = 0; q && i < n && rc == SQLITE_DONE; i++) {
        sqlite3_reset(q);
        sqlite3_bind_int64(q, 1, (sqlite3_int64)service);
        sqlite3_bind_int64(q, 2, ids[i]);
        rc = sqlite3_step(q);
    }
    if (q) sqlite3_finalize(q);
    if (rc == SQLITE_DONE) rc = sqlite3_exec(lib->db, "DELETE FROM scrobbles WHERE todo = 0", NULL, NULL, NULL) == SQLITE_OK ? SQLITE_DONE : SQLITE_ERROR;
    /* (the card refusing the write shows at COMMIT, in WAL: then nothing was kept) */
    if (tx && rc == SQLITE_DONE && sqlite3_exec(lib->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) rc = SQLITE_ERROR;
    if (tx && !sqlite3_get_autocommit(lib->db)) sqlite3_exec(lib->db, "ROLLBACK", NULL, NULL, NULL);
    return rc == SQLITE_DONE ? 0 : -1;
}

int library_scrobble_forget(library_t *lib, unsigned service)
{
    sqlite3_stmt *q = prep(lib->db, "UPDATE scrobbles SET todo = todo & ~?1 WHERE todo & ?1");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, (sqlite3_int64)service);
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    if (rc == SQLITE_DONE) rc = sqlite3_exec(lib->db, "DELETE FROM scrobbles WHERE todo = 0", NULL, NULL, NULL) == SQLITE_OK ? SQLITE_DONE : SQLITE_ERROR;
    return rc == SQLITE_DONE ? 0 : -1;
}

int library_scrobble_count(library_t *lib, unsigned service)
{
    sqlite3_stmt *q = prep(lib->db, "SELECT COUNT(*) FROM scrobbles WHERE todo & ?1");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, (sqlite3_int64)service);
    int n = sqlite3_step(q) == SQLITE_ROW ? sqlite3_column_int(q, 0) : -1;
    sqlite3_finalize(q);
    return n;
}

/* A play that couldn't be written (a card full or read-only, a damaged
 * file): said in the log, each kind of failure once in a row (a full card
 * would say it at every song's end), -2. They went unsaid: plays lost and
 * nothing in the log to tell why. A play written since: said again when it
 * fails again (a card filled once more later in the day). */
static int played_said;                              /* (the failure said last; 0 once one was written) */

static int played_lost(int rc, int64_t track_id)
{
    int said = played_said;
    if (rc != said) {
        played_said = rc;
        fprintf(stderr, "library: a play of track %lld not written: %s (nor any more while it lasts)\n",
                (long long)track_id, sqlite3_errstr(rc));
    }
    return -2;
}

/* 0; -1 when the database was busy and nothing of it was written (another
 * connection writing for longer than this one waits): whoever asked may try
 * again; -2 when it couldn't be written (said in the log: played_lost) */
static int played_write(library_t *lib, int64_t track_id, int skipped_early, int64_t now, int64_t heard_ms, int64_t mono, int sure)
{
    /* a play: counted, and logged (On repeat), the log kept to a year. One
     * commit for the lot (they were three, and the year-old plays were looked
     * for at every track's end: once since the library was opened is enough),
     * all of it or none. */
    sqlite3 *db = lib->db;
    int tx = 0, rc = SQLITE_DONE;
    /* The clock not set yet (no clock of its own until Wi-Fi gives the time:
     * 1970 and the time since it started): the play counted, but not when.
     * Its date was 1970, and the song's last play with it: first among those
     * not heard for longest, and Not heard in a while. (The log only takes
     * plays with their time: On repeat counts those of the last month.) */
    int dated = now >= NETCLOCK_FLOOR;
    /* (a play kept for scrobbling is a second write: with the count, in one
     * transaction, dated or not, or a busy one after the count went in alone
     * had the play counted again when tried again) */
    int scrobbling = heard_ms >= 0 && __atomic_load_n(&g_scrobble_want, __ATOMIC_ACQUIRE);
    if (!skipped_early && (dated || scrobbling) && sqlite3_get_autocommit(db)) {
        /* Busy here is busy: nothing written, tried again by whoever asked.
         * (Going on without the transaction waited the ten seconds a second
         * time at the UPDATE, and if the other connection let go in between,
         * the count went in alone and the log's line could be refused.) */
        int b = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
        if (b == SQLITE_BUSY || b == SQLITE_LOCKED) return -1;
        tx = b == SQLITE_OK;
    }
    const char *sql[3] = {skipped_early ? "UPDATE tracks SET skip_count=skip_count+1 WHERE id=?2"
                          : !dated ? "UPDATE tracks SET play_count=play_count+1 WHERE id=?2"
                                   : "UPDATE tracks SET play_count=play_count+1, last_played=?1 WHERE id=?2"};
    if (!skipped_early && dated) {
        sql[1] = "INSERT INTO plays(track_id, at) VALUES(?2, ?1)";
        if (!lib->plays_trimmed) sql[2] = "DELETE FROM plays WHERE at<?1-366*86400";
    }
    for (int i = 0; i < 3 && sql[i] && rc == SQLITE_DONE; i++) {
        sqlite3_stmt *s = prep(db, sql[i]);
        if (!s) {
            int e = sqlite3_errcode(db);
            rc = e != SQLITE_OK && e != SQLITE_ROW && e != SQLITE_DONE ? e : SQLITE_ERROR;
            break;
        }
        sqlite3_bind_int64(s, 1, now);
        if (i < 2) sqlite3_bind_int64(s, 2, track_id);
        rc = sqlite3_step(s);
        sqlite3_finalize(s);
        if (i == 2 && rc == SQLITE_DONE) lib->plays_trimmed = 1;
    }
    /* The play kept for scrobbling: not at the play's cost. One that can't
     * be (no scrobbles table, the card full) is lost alone, the play counted
     * and logged all the same; busy is busy, as above. */
    if (rc == SQLITE_DONE && !skipped_early && scrobbling) {
        int sp = tx && sqlite3_exec(db, "SAVEPOINT scrobble", NULL, NULL, NULL) == SQLITE_OK;
        int r = scrobble_put(db, track_id, now, heard_ms, mono, sure);
        if (r == SQLITE_BUSY || r == SQLITE_LOCKED) rc = r;
        else if (r != SQLITE_DONE) {
            fprintf(stderr, "library: a play not kept for scrobbling (%d)\n", r);
            if (sp) sqlite3_exec(db, "ROLLBACK TO scrobble", NULL, NULL, NULL);
        }
        if (sp) sqlite3_exec(db, "RELEASE scrobble", NULL, NULL, NULL);
    }
    if (rc == SQLITE_DONE && tx) {
        int c = sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
        if (c != SQLITE_OK) rc = c;
    }
    if (rc == SQLITE_DONE) { played_said = 0; return 0; }
    if (tx && !sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) return -1;   /* (nothing written: whoever asked may try again) */
    return played_lost(rc, track_id);
}

void library_played(library_t *lib, int64_t track_id, int skipped_early, int64_t now)
{
    if (played_write(lib, track_id, skipped_early, now, -1, 0, 0) == -1) played_write(lib, track_id, skipped_early, now, -1, 0, 0);   /* (busy: once more) */
}

static void played_heard_now(library_t *lib, int64_t track_id, int skipped_early, int64_t now, int64_t heard_ms, int64_t mono,
                             int sure)
{
    if (played_write(lib, track_id, skipped_early, now, heard_ms, mono, sure) == -1)
        played_write(lib, track_id, skipped_early, now, heard_ms, mono, sure);   /* (busy: once more) */
}

/* ---- a play written off the caller's thread ----
 * The player takes up a song's end on the UI's thread, and writing the play
 * there held the screen: 51 ms measured on the H2 (an UPDATE, an INSERT and a
 * commit on the card), up to this connection's ten seconds of patience when a
 * scan's connection was writing, and any animation under way stood still for
 * it (2026-11-25: the cover flow's slide, 0.6 s once). library_played_later
 * hands the play to one thread for the whole program, which writes it
 * through a connection of its own to the same file (WAL: the caller's reads
 * go on meanwhile, and see it once it is in). The plays are written in the
 * order given; library_plays_wait waits until all are in; closing a library
 * does that for its file. A database with no file of its own (":memory:"),
 * no thread to be had, or more waiting than there is room for: written at
 * once, by the caller, as before. */
typedef struct { char db[1024]; int64_t id, now, heard_ms, mono; int early, sure; } play_t;
static struct {
    pthread_mutex_t mu;
    pthread_cond_t more, idle;
    play_t q[32];
    int n, busy, started;
    library_t *conn;        /* the thread's own connection, to the file last written to */
} PW = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER, {{{0}, 0, 0, 0, 0, 0, 0}}, 0, 0, 0, NULL};

static _Thread_local int t_plays_own;      /* this thread is the plays' own */

/* The plays' own connection: the file, and nothing else of a library. Not
 * library_open, which does what a library's first user wants done: it builds
 * the indexes a first scan set aside when it finds them waiting (so a song
 * that ended during a first scan in the background had them built over the
 * half-filled table, and the rest of the scan paid for every one), opens the
 * cover store, and readies nineteen statements this connection never runs.
 * Its page cache is small and given back after each play: an UPDATE touches
 * a few pages of the songs and their indexes, different ones each song, and
 * the usual half megabyte filled within a few songs and stayed for the
 * session. A file that isn't there is not made (the card may be out). */
static library_t *plays_open(const char *db_path)
{
    library_t *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->art_fd[0] = c->art_fd[1] = c->tiny_fd = -1;
    c->plays_conn = 1;
    snprintf(c->db_path, sizeof c->db_path, "%s", db_path);
    if (sqlite3_open_v2(db_path, &c->db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK ||
        (LIB_SIDE_LOOKASIDE(c->db), sqlite3_busy_timeout(c->db, 10000) != SQLITE_OK) ||
        sqlite3_exec(c->db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; " LIB_WAL_LIMIT_PRAGMA " PRAGMA cache_size=-64;", NULL, NULL, NULL) != SQLITE_OK) {
        fprintf(stderr, "library: the plays' connection to %s: %s\n", db_path, c->db ? sqlite3_errmsg(c->db) : "no memory");
        library_close(c);
        return NULL;
    }
    scrobble_register(c->db);
    return c;
}

library_t *library_open_side(const char *db_path) { return plays_open(db_path); }

static void *plays_thread(void *arg)
{
    (void)arg;
    t_plays_own = 1;
    pthread_mutex_lock(&PW.mu);
    for (;;) {
        while (!PW.n) {
            PW.busy = 0;
            pthread_cond_broadcast(&PW.idle);
            pthread_cond_wait(&PW.more, &PW.mu);
        }
        play_t it = PW.q[0];
        memmove(&PW.q[0], &PW.q[1], (size_t)--PW.n * sizeof PW.q[0]);
        PW.busy = 1;
        library_t *c = PW.conn;
        if (c && strcmp(c->db_path, it.db)) {       /* another library's play: its own file */
            PW.conn = NULL;
            pthread_mutex_unlock(&PW.mu);
            library_close(c);
            c = NULL;
            pthread_mutex_lock(&PW.mu);
        }
        pthread_mutex_unlock(&PW.mu);
        if (!c) c = plays_open(it.db);
        int rc = -1;
        /* (another connection writing: this one waits its ten seconds each time; a scan commits far more often) */
        for (int tries = 0; c && rc == -1 && tries < 6; tries++) rc = played_write(c, it.id, it.early, it.now, it.heard_ms, it.mono, it.sure);
        if (c) sqlite3_db_release_memory(c->db);
        if (rc == -1) fprintf(stderr, "library: a play of track %lld couldn't be written (%s)\n", (long long)it.id, c ? "the database stayed busy" : "no connection");
        pthread_mutex_lock(&PW.mu);
        PW.conn = c;
    }
    return NULL;
}

void library_played_later(library_t *lib, int64_t track_id, int skipped_early, int64_t now)
{
    library_played_heard(lib, track_id, skipped_early, now, -1);
}

void library_played_heard(library_t *lib, int64_t track_id, int skipped_early, int64_t now, int64_t heard_ms)
{
    int64_t mono = mono_s();                         /* (the play's end: the queue may write it a moment later) */
    int sure = g_clock_sure ? g_clock_sure() : 0;    /* (now's: a clock put right before it's written isn't this one) */
    int later = lib->db_path[0] && lib->db_path[0] != ':' && !lib->plays_conn;
    pthread_mutex_lock(&PW.mu);
    if (later && !PW.started) {
        PW.started = thread_detached(plays_thread, NULL, 0) == 0;
    }
    later = later && PW.started && PW.n < (int)(sizeof PW.q / sizeof PW.q[0]);
    if (later) {
        play_t *it = &PW.q[PW.n++];
        snprintf(it->db, sizeof it->db, "%s", lib->db_path);
        it->id = track_id;
        it->now = now;
        it->early = skipped_early;
        it->heard_ms = heard_ms;
        it->mono = mono;
        it->sure = sure;
        PW.busy = 1;                                 /* (until the thread has said it is idle again) */
        pthread_cond_signal(&PW.more);
    }
    pthread_mutex_unlock(&PW.mu);
    if (!later) played_heard_now(lib, track_id, skipped_early, now, heard_ms, mono, sure);
}

void library_plays_wait(void)
{
    pthread_mutex_lock(&PW.mu);
    while (PW.started && (PW.n || PW.busy)) pthread_cond_wait(&PW.idle, &PW.mu);
    pthread_mutex_unlock(&PW.mu);
}

/* A library is being closed: the plays given for later are written first, and
 * the thread's connection to its file is closed with it (the card may be
 * about to be unmounted: nothing of ours may hold a file on it open). */
void plays_release(const library_t *lib)
{
    if (t_plays_own) return;                         /* (its own connection that didn't open: nothing to wait for) */
    pthread_mutex_lock(&PW.mu);
    while (PW.started && (PW.n || PW.busy)) pthread_cond_wait(&PW.idle, &PW.mu);
    library_t *c = PW.conn && !strcmp(PW.conn->db_path, lib->db_path) ? PW.conn : NULL;
    if (c) PW.conn = NULL;
    pthread_mutex_unlock(&PW.mu);
    if (c) library_close(c);
}
