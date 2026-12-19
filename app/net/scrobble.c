/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Scrobbling to ListenBrainz and Libre.fm: signing in (Libre.fm by a QR code,
 * ListenBrainz by the user's token), and the plays the library keeps sent
 * when Wi-Fi is up (net/scrobble.h). */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "net/scrobble.h"
#include "core/clock.h"
#include "core/thread.h"
#include "library/library.h"
#include "net/json.h"
#include "net/netclock.h"
#include "sys/md5.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BATCH 50                       /* plays to a request: Libre.fm's most (ListenBrainz takes 1000) */
#define SIGN_IN_MS (5 * 60 * 1000)     /* a QR code waited on for this long */

typedef struct {
    const char *name;
    char api[160];                     /* the web service's address */
    char approve_fmt[160];             /* the page that allows an app's token: key, token */
    const char *key, *secret;          /* Libre.fm: the app's (any key does; its secret isn't checked) */
} def_t;

static def_t DEF[SCROB_N] = {
    [SCROB_LISTENBRAINZ] = {"ListenBrainz", "https://api.listenbrainz.org/1/", "", "", ""},
    [SCROB_LIBREFM] = {"Libre.fm", "https://libre.fm/2.0/", "https://libre.fm/api/auth/?api_key=%s&token=%s",
                       "f47a0b3c9e1d4a2b8c6e5f7a9b0c1d2e", "fathom"},
};

typedef struct {
    scrob_state_t state;
    char user[64], key[64];            /* the session (ListenBrainz: the user's token) */
    char token[64], approve[256];      /* signing in (ListenBrainz: the token being checked) */
    int64_t asked_ms, poll_ms;         /* WAITING: since when; ASKING, WAITING: the next try (clock_ms) */
    int pending;
    char problem[96];
    int64_t sent_at;
    int64_t retry_ms;                  /* no sending before this (clock_ms): a service busy, no network */
    int single;                        /* a batch turned away as malformed: one at a time, to find which */
    int64_t stuck_id;                  /* the oldest play of the batches refused "later" (busy, an error it doesn't name) */
    int stuck_n;                       /* how many in a row; from STUCK_TRIES the play after it is sent alone */
    int passed;                        /* ... and it was taken: the stuck play is tried alone, and let go if refused again */
    int forget;                        /* signed out: its plays let go (by the worker, which has the database);
                                        * 2: that failed, again at the next round */
    int fresh;                         /* signed in: the UI keeps the session (scrob_take_session) */
    int busy;
} svc_t;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t th;
    int started, stop, done;
    svc_t s[SCROB_N];
    char db[1024];
    int (*net_up)(void);
    int (*clock_sure)(void);
    unsigned seq;
    int send_now;
    int64_t up_since_ms;               /* the network up since (clock_ms; 0: down) */
    char np_artist[256], np_title[256], np_album[256];
    int np_dur;
    unsigned np_todo;                  /* services the song now playing is still to be told to */
    int round_ms, clock_ms_wait, poll_ms;
    http_send_fn post;
} G = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER,
       .round_ms = 30000, .clock_ms_wait = 120000, .poll_ms = 4000};

static volatile int g_abort;           /* (a request under way given up: the stop) */

const char *scrob_name(scrob_service_t s) { return s < SCROB_N ? DEF[s].name : ""; }

void scrob_set_post(http_send_fn fn) { G.post = fn; }

static long send_req(const char *url, const char *headers, const char *type, const char *body, char *buf, size_t cap, int *status)
{
    return (G.post ? G.post : http_send)(url, headers, type, body, buf, cap, &g_abort, status);
}

void scrob_json_add(char *out, size_t cap, size_t *len, const char *str)
{
    static const char hex[] = "0123456789abcdef";
    size_t n = *len;
    for (const unsigned char *c = (const unsigned char *)str; *c && n + 7 < cap; c++) {
        if (*c == '"' || *c == '\\') {
            out[n++] = '\\';
            out[n++] = (char)*c;
        } else if (*c < 0x20) {
            out[n++] = '\\', out[n++] = 'u', out[n++] = '0', out[n++] = '0';
            out[n++] = hex[*c >> 4], out[n++] = hex[*c & 15];
        } else {
            out[n++] = (char)*c;
        }
    }
    if (n < cap) out[n] = '\0';
    *len = n;
}

int scrob_token_find(const char *text, char out[37])
{
    for (const char *p = text; p && *p; p++) {
        int k = 0;
        while (k < 36 && p[k] && ((p[k] >= '0' && p[k] <= '9') || (p[k] >= 'a' && p[k] <= 'f') ||
                                  (p[k] >= 'A' && p[k] <= 'F') || p[k] == '-'))
            k++;
        if (k == 36) {
            memcpy(out, p, 36);
            out[36] = '\0';
            return 0;
        }
        if (k) p += k - 1;
    }
    return -1;
}

void scrob_set_waits(int round_ms, int clock_ms_wait, int poll_ms)
{
    G.round_ms = round_ms;
    G.clock_ms_wait = clock_ms_wait;
    G.poll_ms = poll_ms;
}

void scrob_set_root(scrob_service_t s, const char *api, const char *approve_fmt)
{
    if (s >= SCROB_N) return;
    if (api) snprintf(DEF[s].api, sizeof DEF[s].api, "%s", api);
    if (approve_fmt) snprintf(DEF[s].approve_fmt, sizeof DEF[s].approve_fmt, "%s", approve_fmt);
}

/* (mu held) */
static void changed(void) { G.seq++; }

/* (mu held) The services that want plays kept: signed in, or signed in and
 * waiting to be signed in again (the plays wait for it) */
static void want_update(void)
{
    unsigned bits = 0;
    for (int i = 0; i < SCROB_N; i++)
        if (G.s[i].state == SCROB_ON || G.s[i].state == SCROB_EXPIRED ||
            ((G.s[i].state == SCROB_ASKING || G.s[i].state == SCROB_WAITING) && G.s[i].key[0]))
            bits |= SCROB_BIT(i);
    library_scrobble_want(bits, G.clock_sure);
}

/* ---------- Libre.fm's requests (Last.fm's web service) ---------- */

typedef struct { const char *k, *v; } kv_t;

static int kv_cmp(const void *a, const void *b) { return strcmp(((const kv_t *)a)->k, ((const kv_t *)b)->k); }

void scrob_sign(const char *const *kv, int n, const char *secret, char out[33])
{
    kv_t *p = malloc((size_t)(n > 0 ? n : 1) * sizeof *p);
    md5_t m;
    md5_init(&m);
    if (p) {
        for (int i = 0; i < n; i++) p[i] = (kv_t){kv[2 * i], kv[2 * i + 1]};
        qsort(p, (size_t)n, sizeof *p, kv_cmp);
        for (int i = 0; i < n; i++) {
            md5_update(&m, p[i].k, strlen(p[i].k));
            md5_update(&m, p[i].v, strlen(p[i].v));
        }
        free(p);
    }
    md5_update(&m, secret, strlen(secret));
    uint8_t d[16];
    md5_final(&m, d);
    md5_hex(d, out);
}

void scrob_form_add(char *out, size_t cap, size_t *len, const char *name, const char *value)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = *len;
    const char *parts[2] = {name, value};
    if (n && n + 1 < cap) out[n++] = '&';
    for (int k = 0; k < 2; k++) {
        if (k && n + 1 < cap) out[n++] = '=';
        for (const unsigned char *c = (const unsigned char *)parts[k]; *c && n + 4 < cap; c++) {
            if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                *c == '-' || *c == '_' || *c == '.' || *c == '~') {
                out[n++] = (char)*c;
            } else {
                out[n++] = '%';
                out[n++] = hex[*c >> 4];
                out[n++] = hex[*c & 15];
            }
        }
    }
    if (n < cap) out[n] = '\0';
    *len = n;
}

typedef enum { RES_OK, RES_NET, RES_LATER, RES_AUTH, RES_BAD, RES_KEY } res_t;

/* A request: the method and its parameters (name, value pairs; api_key and
 * method are added), signed, sent; the answer in ans. What became of it. */
static res_t call(scrob_service_t s, const char *method, const char *const *kv, int n, char *ans, size_t cap)
{
    int total = n + 2;
    const char **all = malloc((size_t)total * 2 * sizeof *all);
    if (!all) return RES_LATER;
    all[0] = "api_key", all[1] = DEF[s].key, all[2] = "method", all[3] = method;
    size_t raw = strlen(DEF[s].key) + strlen(method) + 64;
    for (int i = 0; i < n; i++) {
        all[4 + 2 * i] = kv[2 * i];
        all[5 + 2 * i] = kv[2 * i + 1];
        raw += strlen(kv[2 * i]) + strlen(kv[2 * i + 1]) + 2;
    }
    char sig[33];
    scrob_sign(all, total, DEF[s].secret, sig);
    size_t fcap = raw * 3 + 128;
    char *form = malloc(fcap);
    if (!form) { free(all); return RES_LATER; }
    size_t len = 0;
    form[0] = '\0';
    for (int i = 0; i < total; i++) scrob_form_add(form, fcap, &len, all[2 * i], all[2 * i + 1]);
    scrob_form_add(form, fcap, &len, "api_sig", sig);
    scrob_form_add(form, fcap, &len, "format", "json");
    free(all);
    int status = 0;
    long got = send_req(DEF[s].api, NULL, NULL, form, ans, cap, &status);
    free(form);
    /* (answered, longer than ans: an error is a line; this is every play
     * taken, echoed back. Not to be sent again.) */
    if (got == -2 && status == 200) return RES_OK;
    if (got < 0) {
        if (status == 401 || status == 403) return RES_AUTH;   /* (errors can come as these, their text dropped) */
        if (status == 400) return RES_BAD;
        return status ? RES_LATER : RES_NET;
    }
    json_t root = json_root(ans, (size_t)got), e;
    if (json_type(root) != JSON_OBJECT) return RES_LATER;
    if (!json_member(root, "error", &e)) return RES_OK;
    switch ((int)json_int(e, 0)) {
    case 4: case 9: case 14: case 15: return RES_AUTH;     /* (14: a token not allowed yet) */
    case 10: case 13: case 26: return RES_KEY;
    case 6: case 7: return RES_BAD;
    default: return RES_LATER;                             /* (8, 11, 16, 29: busy, down, too many) */
    }
}

/* A ListenBrainz request: path under its API's address, the user's token in
 * the header, body JSON (NULL: a GET); the answer in ans */
static res_t lb_call(const char *path, const char *token, const char *body, char *ans, size_t cap)
{
    char url[256], auth[128];
    snprintf(url, sizeof url, "%s%s", DEF[SCROB_LISTENBRAINZ].api, path);
    snprintf(auth, sizeof auth, "Authorization: Token %s\r\n", token);
    int status = 0;
    long got = send_req(url, auth, body ? "application/json" : NULL, body, ans, cap, &status);
    if (got >= 0 || (got == -2 && status == 200)) return RES_OK;    /* (answered, longer than ans) */
    return status == 401 || status == 403 ? RES_AUTH : status == 400 ? RES_BAD : status ? RES_LATER : RES_NET;
}

/* ---------- signing in ---------- */

/* (unlocked) ListenBrainz, ASKING: the token checked, the user's name had */
static void lb_check(const char *token)
{
    char ans[1024], user[64] = "";
    int valid = 0;
    res_t r = lb_call("validate-token", token, NULL, ans, sizeof ans);
    if (r == RES_OK) {
        json_t root = json_root(ans, strlen(ans)), v;
        valid = json_member(root, "valid", &v) && json_bool(v, 0);
        json_get_string(root, "user_name", user, sizeof user);
    }
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[SCROB_LISTENBRAINZ];
    if (v->state == SCROB_ASKING && !strcmp(v->token, token)) {
        if (valid && user[0]) {
            int other = v->user[0] && strcmp(v->user, user);   /* (another account: the plays kept were the last one's) */
            snprintf(v->user, sizeof v->user, "%s", user);
            snprintf(v->key, sizeof v->key, "%s", token);
            v->state = SCROB_ON;
            v->token[0] = v->problem[0] = '\0';
            v->retry_ms = 0;
            v->fresh = 1;
            if (other) v->forget = 1;
            G.send_now = 1;
            pthread_cond_signal(&G.cv);
        } else {
            v->state = v->key[0] ? SCROB_EXPIRED : SCROB_OFF;
            v->token[0] = '\0';
            snprintf(v->problem, sizeof v->problem, "%s", r == RES_NET ? "Couldn't connect"
                     : r == RES_LATER ? "Couldn't check the token: try again later" : "ListenBrainz didn't accept the token");
        }
        want_update();
        changed();
    }
    pthread_mutex_unlock(&G.mu);
}

/* (unlocked) ASKING: a token, and the page that allows it */
static void ask_token(scrob_service_t s)
{
    char ans[1024], token[64] = "";
    res_t r = call(s, "auth.getToken", NULL, 0, ans, sizeof ans);
    if (r == RES_OK) json_get_string(json_root(ans, strlen(ans)), "token", token, sizeof token);
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    if (v->state == SCROB_ASKING) {
        if (r == RES_OK && token[0]) {
            snprintf(v->token, sizeof v->token, "%s", token);
            snprintf(v->approve, sizeof v->approve, DEF[s].approve_fmt, DEF[s].key, token);
            v->state = SCROB_WAITING;
            v->asked_ms = clock_ms();
            v->poll_ms = v->asked_ms + G.poll_ms;
            v->problem[0] = '\0';
        } else {
            v->state = v->key[0] ? SCROB_EXPIRED : SCROB_OFF;
            snprintf(v->problem, sizeof v->problem, "%s", r == RES_NET ? "Couldn't connect" : r == RES_KEY ? "Refused Fathom's key" : "Couldn't sign in: try again later");
            want_update();
        }
        changed();
    }
    pthread_mutex_unlock(&G.mu);
}

/* (unlocked) WAITING: allowed yet? */
static void ask_session(scrob_service_t s, const char *token)
{
    char ans[2048], user[64] = "", key[64] = "";
    const char *kv[] = {"token", token};
    res_t r = call(s, "auth.getSession", kv, 1, ans, sizeof ans);
    if (r == RES_OK) {
        json_t ses;
        if (json_member(json_root(ans, strlen(ans)), "session", &ses)) {
            json_get_string(ses, "name", user, sizeof user);
            json_get_string(ses, "key", key, sizeof key);
        }
    }
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    if (v->state == SCROB_WAITING && !strcmp(v->token, token)) {
        if (r == RES_OK && key[0]) {
            int other = v->user[0] && strcmp(v->user, user);   /* (another account: the plays kept were the last one's) */
            snprintf(v->user, sizeof v->user, "%s", user);
            snprintf(v->key, sizeof v->key, "%s", key);
            v->state = SCROB_ON;
            v->token[0] = v->approve[0] = v->problem[0] = '\0';
            v->retry_ms = 0;
            v->fresh = 1;
            if (other) v->forget = 1;
            G.send_now = 1;
            want_update();
            pthread_cond_signal(&G.cv);
        } else if (r == RES_KEY || clock_ms() - v->asked_ms >= SIGN_IN_MS) {
            v->state = v->key[0] ? SCROB_EXPIRED : SCROB_OFF;
            v->token[0] = v->approve[0] = '\0';
            snprintf(v->problem, sizeof v->problem, "%s", r == RES_KEY ? "Refused Fathom's key" : "Not allowed in time: sign in again");
            want_update();
        } else {
            v->poll_ms = clock_ms() + G.poll_ms;        /* (not allowed yet, or no answer: again shortly) */
        }
        changed();
    }
    pthread_mutex_unlock(&G.mu);
}

/* ---------- the plays ---------- */

/* (unlocked) Libre.fm: the plays as track.scrobble's form. Each play:
 * artist, track, timestamp, album, albumArtist, trackNumber, duration */
static res_t libre_send(scrob_service_t s, const char *sk, const lib_scrobble_t *p, int n)
{
    const char **kv = malloc((size_t)(1 + 7 * n) * 2 * sizeof *kv);
    char (*names)[7][20] = malloc((size_t)n * sizeof *names);
    char (*nums)[3][24] = malloc((size_t)n * sizeof *nums);
    if (!kv || !names || !nums) { free(kv); free(names); free(nums); return RES_LATER; }
    int k = 0;
    kv[k++] = "sk", kv[k++] = sk;
    static const char *const F[7] = {"artist", "track", "timestamp", "album", "albumArtist", "trackNumber", "duration"};
    for (int i = 0; i < n; i++) {
        const char *val[7];
        snprintf(nums[i][0], sizeof nums[i][0], "%lld", (long long)p[i].at);
        snprintf(nums[i][1], sizeof nums[i][1], "%d", p[i].track);
        snprintf(nums[i][2], sizeof nums[i][2], "%d", p[i].duration_s);
        val[0] = p[i].artist, val[1] = p[i].title, val[2] = nums[i][0], val[3] = p[i].album;
        val[4] = p[i].album_artist, val[5] = nums[i][1], val[6] = nums[i][2];
        for (int f = 0; f < 7; f++) {
            if (!val[f][0] || ((f == 5 || f == 6) && !strcmp(val[f], "0"))) continue;   /* (left out: unknown) */
            snprintf(names[i][f], sizeof names[i][f], "%s[%d]", F[f], i);
            kv[k++] = names[i][f];
            kv[k++] = val[f];
        }
    }
    size_t cap = 64 * 1024;
    char *ans = malloc(cap);
    res_t r = ans ? call(s, "track.scrobble", kv, k / 2, ans, cap) : RES_LATER;
    free(ans);
    free(kv);
    free(names);
    free(nums);
    return r;
}

/* (unlocked) ListenBrainz: the plays as submit-listens' JSON ("single" for
 * one, "import" for more) */
static void lb_meta(char *out, size_t cap, size_t *o, const char *artist, const char *title, const char *album,
                    const char *album_artist, int track, int duration_s)
{
    *o += (size_t)snprintf(out + *o, cap - *o, "\"track_metadata\":{\"artist_name\":\"");
    scrob_json_add(out, cap, o, artist);
    *o += (size_t)snprintf(out + *o, cap - *o, "\",\"track_name\":\"");
    scrob_json_add(out, cap, o, title);
    *o += (size_t)snprintf(out + *o, cap - *o, "\"");
    if (album && album[0]) {
        *o += (size_t)snprintf(out + *o, cap - *o, ",\"release_name\":\"");
        scrob_json_add(out, cap, o, album);
        *o += (size_t)snprintf(out + *o, cap - *o, "\"");
    }
    *o += (size_t)snprintf(out + *o, cap - *o, ",\"additional_info\":{\"submission_client\":\"Fathom\",\"media_player\":\"Fathom\"");
    if (album_artist && album_artist[0]) {
        *o += (size_t)snprintf(out + *o, cap - *o, ",\"release_artist_name\":\"");
        scrob_json_add(out, cap, o, album_artist);
        *o += (size_t)snprintf(out + *o, cap - *o, "\"");
    }
    if (track > 0) *o += (size_t)snprintf(out + *o, cap - *o, ",\"tracknumber\":%d", track);
    if (duration_s > 0) *o += (size_t)snprintf(out + *o, cap - *o, ",\"duration_ms\":%lld", (long long)duration_s * 1000);
    *o += (size_t)snprintf(out + *o, cap - *o, "}}");
}

static res_t lb_send(const char *token, const lib_scrobble_t *p, int n)
{
    size_t cap = 128;
    for (int i = 0; i < n; i++)               /* (room for every byte escaped as \u00XX, and the rest) */
        cap += 6 * (strlen(p[i].artist) + strlen(p[i].title) + strlen(p[i].album) + strlen(p[i].album_artist)) + 400;
    char *body = malloc(cap), ans[2048];
    if (!body) return RES_LATER;
    size_t o = (size_t)snprintf(body, cap, "{\"listen_type\":\"%s\",\"payload\":[", n == 1 ? "single" : "import");
    int i = 0;
    for (; i < n && o + 400 < cap; i++) {
        o += (size_t)snprintf(body + o, cap - o, "%s{\"listened_at\":%lld,", i ? "," : "", (long long)p[i].at);
        lb_meta(body, cap, &o, p[i].artist, p[i].title, p[i].album, p[i].album_artist, p[i].track, p[i].duration_s);
        o += (size_t)snprintf(body + o, cap - o, "}");
    }
    if (i < n || o + 3 > cap) { free(body); return RES_LATER; }   /* (never: the room is counted above; but not one taken unsent) */
    snprintf(body + o, cap - o, "]}");
    res_t r = lb_call("submit-listens", token, body, ans, sizeof ans);
    free(body);
    return r;
}

/* A play the service keeps refusing with "later" (a 5xx, an error it doesn't
 * name) holds back every one after it. After STUCK_TRIES such answers with the
 * same oldest play, the play after it goes alone: taken, the stuck one is tried
 * alone once more and let go if refused again (the service takes others, so
 * it is that play); refused too, the service is down, and nothing is let go. */
#define STUCK_TRIES 3

/* (unlocked) One request of plays for the service: 1 when there may be more
 * to send at once, 0 otherwise */
static int send_some(library_t *lib, scrob_service_t s, const char *sk, int single)
{
    pthread_mutex_lock(&G.mu);
    int64_t stuck_id = G.s[s].stuck_id;
    int stuck = G.s[s].stuck_n >= STUCK_TRIES, passed = G.s[s].passed;
    pthread_mutex_unlock(&G.mu);
    int max = single ? 1 : stuck && !passed ? 2 : BATCH;
    lib_scrobble_t *p = calloc((size_t)max, sizeof *p);
    if (!p) return 0;
    int n = library_scrobble_take(lib, SCROB_BIT(s), p, max);
    if (n <= 0) {
        free(p);
        pthread_mutex_lock(&G.mu);
        if (n == 0) G.s[s].pending = 0, G.s[s].stuck_n = G.s[s].passed = 0;
        pthread_mutex_unlock(&G.mu);
        return 0;
    }
    /* which: the play after the stuck one alone (probe), the stuck one alone (alone), or the oldest n */
    int probe = stuck && !passed && !single && n == 2 && p[0].id == stuck_id;
    int alone = stuck && passed && p[0].id == stuck_id;
    lib_scrobble_t *send = probe ? p + 1 : p;
    int k = probe || alone ? 1 : n;
    int64_t first = p[0].id;
    res_t r = s == SCROB_LISTENBRAINZ ? lb_send(sk, send, k) : libre_send(s, sk, send, k);
    int64_t *ids = malloc((size_t)k * sizeof *ids);
    for (int i = 0; ids && i < k; i++) ids[i] = send[i].id;
    free(p);
    int let_go = alone && r == RES_LATER;
    int more = 0, gone = r == RES_OK || (r == RES_BAD && (single || probe || alone)) || let_go, unsaved = 0;
    /* (taken: accepted, or turned away for good, as Libre.fm may with plays it won't have; a single
     * play the service calls malformed is let go, so it doesn't hold back the rest for ever, and so is
     * one it keeps refusing while it takes the play after it) */
    if (gone && ids && library_scrobble_done(lib, SCROB_BIT(s), ids, k) == 0) more = k == max || probe || alone;
    else if (gone) unsaved = 1;       /* (sent, and the card wouldn't keep that: not again at once) */
    if (gone && r == RES_BAD) fprintf(stderr, "scrobble: %s turned a play away as malformed: dropped\n", DEF[s].name);
    if (gone && let_go)
        fprintf(stderr, "scrobble: %s kept refusing a play while it took the one after it: dropped\n", DEF[s].name);
    free(ids);
    int left = library_scrobble_count(lib, SCROB_BIT(s));
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    v->pending = left;
    int64_t now = clock_ms();
    /* (the stuck play: counted while the oldest is refused "later"; past it once the one after it is
     * taken; forgotten once it is gone, or taken) */
    if (probe && r == RES_OK) v->passed = 1;
    else if ((alone && (r == RES_OK || r == RES_BAD || let_go)) || (r == RES_OK && !probe)) v->stuck_n = v->passed = 0;
    else if (r == RES_LATER && !probe) {
        if (v->stuck_n && v->stuck_id == first) v->stuck_n++;
        else v->stuck_id = first, v->stuck_n = 1, v->passed = 0;
    }
    if (let_go) r = RES_OK;           /* (the rest go on at once) */
    switch (r) {
    case RES_OK: v->sent_at = (int64_t)time(NULL); v->problem[0] = '\0'; v->single = 0; break;
    case RES_NET: v->retry_ms = now + 60000; snprintf(v->problem, sizeof v->problem, "Couldn't connect"); break;
    case RES_LATER: v->retry_ms = now + 10 * 60000; snprintf(v->problem, sizeof v->problem, "Busy: trying again later"); break;
    case RES_KEY: v->retry_ms = now + 6 * 3600000LL; snprintf(v->problem, sizeof v->problem, "Refused Fathom's key"); break;
    case RES_BAD:                       /* (one at a time, from the oldest; a play sent alone is let go above) */
        if (!probe && !alone) v->single = !single, more = more || !single;
        break;
    case RES_AUTH:
        if (v->state == SCROB_ON) v->state = SCROB_EXPIRED;
        snprintf(v->problem, sizeof v->problem, "%s", s == SCROB_LISTENBRAINZ ? "ListenBrainz didn't accept the token" : "Sign in again");
        break;
    }
    if (unsaved) {
        more = 0;
        v->retry_ms = now + 10 * 60000;
        snprintf(v->problem, sizeof v->problem, "Couldn't save on the card");
    }
    if (r == RES_OK && !let_go) fprintf(stderr, "scrobble: %d play%s sent to %s\n", k, k == 1 ? "" : "s", DEF[s].name);
    else if (r != RES_OK && r != RES_BAD) fprintf(stderr, "scrobble: %s: %s\n", DEF[s].name, v->problem);
    changed();
    pthread_mutex_unlock(&G.mu);
    return more;
}

/* (unlocked) The song now playing, to the service */
static void tell_now(scrob_service_t s, const char *sk, const char *artist, const char *title, const char *album, int dur)
{
    if (s == SCROB_LISTENBRAINZ) {
        size_t cap = 6 * (strlen(artist) + strlen(title) + strlen(album)) + 400, o;
        char *body = malloc(cap), ans[1024];
        if (!body) return;
        o = (size_t)snprintf(body, cap, "{\"listen_type\":\"playing_now\",\"payload\":[{");
        lb_meta(body, cap, &o, artist, title, album, NULL, 0, dur);
        snprintf(body + o, cap - o, "}]}");
        lb_call("submit-listens", sk, body, ans, sizeof ans);   /* (once: what it says isn't kept) */
        free(body);
        return;
    }
    char d[16];
    snprintf(d, sizeof d, "%d", dur);
    const char *kv[10] = {"sk", sk, "artist", artist, "track", title};
    int n = 3;
    if (album[0]) kv[2 * n] = "album", kv[2 * n + 1] = album, n++;
    if (dur > 0) kv[2 * n] = "duration", kv[2 * n + 1] = d, n++;
    char ans[2048];
    call(s, "track.updateNowPlaying", kv, n, ans, sizeof ans);   /* (once: what it says isn't kept) */
}

/* ---------- the worker ---------- */

static void *worker(void *arg)
{
    (void)arg;
    thread_nice(19);
    library_t *lib = NULL;
    int64_t round_at = 0;              /* the next round of sending (clock_ms) */
    pthread_mutex_lock(&G.mu);
    while (!G.stop) {
        /* until the next thing due: a round, a sign-in's look, a token to ask for */
        int64_t now = clock_ms(), due = round_at;
        int active = 0;                /* (signed in, or signing in: else nothing to do until asked) */
        for (int i = 0; i < SCROB_N; i++) active |= G.s[i].state != SCROB_OFF;
        if (!active) due = now + 3600000;
        for (int i = 0; i < SCROB_N; i++) {
            if ((G.s[i].state == SCROB_ASKING || G.s[i].state == SCROB_WAITING) && G.s[i].poll_ms < due) due = G.s[i].poll_ms;
            if (G.s[i].forget == 1) due = now;
        }
        if (G.send_now || G.np_todo) due = now;
        if (due > now) {
            int64_t w = due - now;     /* (a sign-in, a song, Send now or the stop wake it sooner) */
            cond_wait_ms(&G.cv, &G.mu, (int)(w > 3600000 ? 3600000 : w));
            continue;
        }
        int now_send = G.send_now;
        G.send_now = 0;
        pthread_mutex_unlock(&G.mu);

        int up = G.net_up ? G.net_up() : 0;
        now = clock_ms();
        if (!up) G.up_since_ms = 0;
        else if (!G.up_since_ms) G.up_since_ms = now;
        if (!lib && G.db[0]) lib = library_open_side(G.db);

        /* signing out: the plays kept for it let go. And any kept for a
         * service with no key at all (signed out at a start that ended before
         * this could be done; a forget that failed): none is kept for one, and
         * the next account signed in to would get them. */
        for (int i = 0; i < SCROB_N; i++) {
            pthread_mutex_lock(&G.mu);
            int f = G.s[i].forget, orphans = !G.s[i].key[0];
            G.s[i].forget = 0;
            pthread_mutex_unlock(&G.mu);
            if (orphans && !f) orphans = lib && library_scrobble_count(lib, SCROB_BIT(i)) > 0;   /* (a read: no write lock) */
            if ((f || orphans) && (!lib || library_scrobble_forget(lib, SCROB_BIT(i)) != 0) && f) {
                pthread_mutex_lock(&G.mu);
                G.s[i].forget = 2;     /* (nothing sent for it meanwhile: see go) */
                pthread_mutex_unlock(&G.mu);
            }
        }

        /* signing in */
        for (int i = 0; i < SCROB_N; i++) {
            pthread_mutex_lock(&G.mu);
            scrob_state_t st = G.s[i].state;
            char token[64];
            snprintf(token, sizeof token, "%s", G.s[i].token);
            int look = (st == SCROB_ASKING || st == SCROB_WAITING) && G.s[i].poll_ms <= now;
            if (look && st == SCROB_ASKING && !up && !G.s[i].problem[0]) {
                snprintf(G.s[i].problem, sizeof G.s[i].problem, "Waiting for Wi-Fi");
                changed();
            }
            if (look && !up) G.s[i].poll_ms = now + (st == SCROB_ASKING ? 1000 : G.poll_ms);   /* (a token as soon as there's a network) */
            if (!look) st = SCROB_OFF;
            pthread_mutex_unlock(&G.mu);
            if (st == SCROB_ASKING && up && i == SCROB_LISTENBRAINZ) lb_check(token);
            else if (st == SCROB_ASKING && up) ask_token((scrob_service_t)i);
            else if (st == SCROB_WAITING && up) ask_session((scrob_service_t)i, token);
        }

        /* the song now playing */
        pthread_mutex_lock(&G.mu);
        unsigned np = up ? G.np_todo : 0;
        G.np_todo = 0;
        char na[256], nt[256], nal[256], sk[SCROB_N][64];
        snprintf(na, sizeof na, "%s", G.np_artist);
        snprintf(nt, sizeof nt, "%s", G.np_title);
        snprintf(nal, sizeof nal, "%s", G.np_album);
        int nd = G.np_dur;
        for (int i = 0; i < SCROB_N; i++) snprintf(sk[i], sizeof sk[i], "%s", G.s[i].state == SCROB_ON ? G.s[i].key : "");
        pthread_mutex_unlock(&G.mu);
        for (int i = 0; i < SCROB_N; i++)
            if ((np & SCROB_BIT(i)) && sk[i][0]) tell_now((scrob_service_t)i, sk[i], na, nt, nal, nd);

        /* the plays: each round, and at once when asked */
        if (active && (now >= round_at || now_send)) {
            round_at = now + G.round_ms;
            int clock_ok = !G.clock_sure || G.clock_sure();
            /* (the time not known yet: this start's plays dated right first, if the network gives it
             * soon; counted meanwhile all the same) */
            int hold = up && !clock_ok && now - G.up_since_ms < G.clock_ms_wait;
            if (hold) {
                netclock_want();
                if (G.round_ms > 5000) round_at = now + 5000;
            }
            if (lib) {
                if (clock_ok && G.clock_sure) library_scrobble_fix(lib, (int64_t)time(NULL), library_scrobble_mono());
                for (int i = 0; i < SCROB_N; i++) {
                    pthread_mutex_lock(&G.mu);
                    svc_t *v = &G.s[i];
                    int go = up && !hold && v->state == SCROB_ON && !v->forget && (now_send || now >= v->retry_ms);
                    int single = v->single;
                    pthread_mutex_unlock(&G.mu);
                    int more = go;
                    for (int rounds = 0; more && rounds < 20 && !flag_get(&G.stop); rounds++) {
                        pthread_mutex_lock(&G.mu);
                        if (v->state != SCROB_ON || v->forget) {    /* (signed out meanwhile: not one more with its key) */
                            pthread_mutex_unlock(&G.mu);
                            break;
                        }
                        v->busy = 1;
                        single = v->single;
                        changed();
                        pthread_mutex_unlock(&G.mu);
                        more = send_some(lib, (scrob_service_t)i, sk[i], single);
                        pthread_mutex_lock(&G.mu);
                        v->busy = 0;
                        changed();
                        pthread_mutex_unlock(&G.mu);
                    }
                    if (!go) {                         /* (counted all the same: Settings shows it) */
                        int left = library_scrobble_count(lib, SCROB_BIT(i));
                        pthread_mutex_lock(&G.mu);
                        if (left != v->pending) { v->pending = left; changed(); }
                        pthread_mutex_unlock(&G.mu);
                    }
                }
            }
        }
        pthread_mutex_lock(&G.mu);
    }
    G.done = 1;
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.mu);
    if (lib) library_close(lib);
    return NULL;
}

int scrob_start(const char *db_path, int (*net_up)(void), int (*clock_sure)(void))
{
    pthread_mutex_lock(&G.mu);
    if (G.started) { pthread_mutex_unlock(&G.mu); return 0; }
    snprintf(G.db, sizeof G.db, "%s", db_path ? db_path : "");
    G.net_up = net_up;
    G.clock_sure = clock_sure;
    G.stop = G.done = 0;
    flag_set(&g_abort, 0);
    for (int i = 0; i < SCROB_N; i++) {
        G.s[i].pending = -1;
    }
    want_update();
    cond_init_mono(&G.cv);                           /* (no one waits on it yet) */
    pthread_mutex_unlock(&G.mu);
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    int r = pthread_create(&G.th, &at, worker, NULL);
    pthread_attr_destroy(&at);
    pthread_mutex_lock(&G.mu);
    G.started = r == 0;
    pthread_mutex_unlock(&G.mu);
    return r == 0 ? 0 : -1;
}

void scrob_stop_ask(void)
{
    pthread_mutex_lock(&G.mu);
    G.stop = 1;
    flag_set(&g_abort, 1);
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.mu);
}

int scrob_stop_wait(int ms)
{
    if (!G.started) return 1;
    scrob_stop_ask();
    pthread_mutex_lock(&G.mu);
    int64_t until = clock_ms() + ms;
    while (!G.done && (ms < 0 || clock_ms() < until)) cond_wait_ms(&G.cv, &G.mu, 100);
    int back = G.done;
    G.started = 0;
    pthread_mutex_unlock(&G.mu);
    if (back) pthread_join(G.th, NULL);
    else pthread_detach(G.th);
    return back;
}

void scrob_set_session(scrob_service_t s, const char *user, const char *key)
{
    if (s >= SCROB_N) return;
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    snprintf(v->user, sizeof v->user, "%s", user ? user : "");
    snprintf(v->key, sizeof v->key, "%s", key ? key : "");
    v->state = v->key[0] ? SCROB_ON : SCROB_OFF;
    want_update();
    changed();
    pthread_mutex_unlock(&G.mu);
}

int scrob_sign_in(scrob_service_t s, const char *token)
{
    if (s >= SCROB_N || (s == SCROB_LISTENBRAINZ && (!token || !token[0]))) return -1;
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    v->state = SCROB_ASKING;
    v->token[0] = v->approve[0] = v->problem[0] = '\0';
    if (s == SCROB_LISTENBRAINZ) snprintf(v->token, sizeof v->token, "%s", token);
    v->poll_ms = 0;
    want_update();
    changed();
    pthread_cond_signal(&G.cv);
    int ok = G.started;
    pthread_mutex_unlock(&G.mu);
    return ok ? 0 : -1;
}

void scrob_sign_in_cancel(scrob_service_t s)
{
    if (s >= SCROB_N) return;
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    if (v->state == SCROB_ASKING || v->state == SCROB_WAITING) {
        v->state = v->key[0] ? SCROB_EXPIRED : SCROB_OFF;
        v->token[0] = v->approve[0] = v->problem[0] = '\0';
        if (v->key[0]) snprintf(v->problem, sizeof v->problem, "Sign in again");
        want_update();
        changed();
    }
    pthread_mutex_unlock(&G.mu);
}

void scrob_sign_out(scrob_service_t s)
{
    if (s >= SCROB_N) return;
    pthread_mutex_lock(&G.mu);
    svc_t *v = &G.s[s];
    v->state = SCROB_OFF;
    v->user[0] = v->key[0] = v->token[0] = v->approve[0] = v->problem[0] = '\0';
    v->pending = 0;
    v->single = 0;
    v->stuck_n = v->passed = 0;
    v->retry_ms = 0;
    v->fresh = 0;
    v->forget = 1;
    want_update();
    changed();
    pthread_cond_signal(&G.cv);
    pthread_mutex_unlock(&G.mu);
}

void scrob_send_now(void)
{
    pthread_mutex_lock(&G.mu);
    G.send_now = 1;
    pthread_cond_signal(&G.cv);
    pthread_mutex_unlock(&G.mu);
}

void scrob_now_playing(const char *artist, const char *title, const char *album, int duration_s)
{
    if (!artist || !artist[0] || !title || !title[0]) return;
    pthread_mutex_lock(&G.mu);
    unsigned bits = 0;
    for (int i = 0; i < SCROB_N; i++)
        if (G.s[i].state == SCROB_ON) bits |= SCROB_BIT(i);
    if (bits) {
        snprintf(G.np_artist, sizeof G.np_artist, "%s", artist);
        snprintf(G.np_title, sizeof G.np_title, "%s", title);
        snprintf(G.np_album, sizeof G.np_album, "%s", album ? album : "");
        G.np_dur = duration_s;
        G.np_todo = bits;
        pthread_cond_signal(&G.cv);
    }
    pthread_mutex_unlock(&G.mu);
}

void scrob_status(scrob_service_t s, scrob_status_t *out)
{
    memset(out, 0, sizeof *out);
    if (s >= SCROB_N) return;
    pthread_mutex_lock(&G.mu);
    const svc_t *v = &G.s[s];
    out->state = v->state;
    snprintf(out->user, sizeof out->user, "%s", v->user);
    snprintf(out->approve, sizeof out->approve, "%s", v->approve);
    out->pending = v->pending;
    out->sending = v->busy;
    snprintf(out->problem, sizeof out->problem, "%s", v->problem);
    out->sent_at = v->sent_at;
    out->unsaved = v->fresh;
    pthread_mutex_unlock(&G.mu);
}

unsigned scrob_seq(void)
{
    pthread_mutex_lock(&G.mu);
    unsigned q = G.seq;
    pthread_mutex_unlock(&G.mu);
    return q;
}

int scrob_take_session(scrob_service_t *s, char *user, size_t un, char *key, size_t kn)
{
    pthread_mutex_lock(&G.mu);
    for (int i = 0; i < SCROB_N; i++)
        if (G.s[i].fresh) {
            G.s[i].fresh = 0;
            *s = (scrob_service_t)i;
            snprintf(user, un, "%s", G.s[i].user);
            snprintf(key, kn, "%s", G.s[i].key);
            pthread_mutex_unlock(&G.mu);
            return 1;
        }
    pthread_mutex_unlock(&G.mu);
    return 0;
}
