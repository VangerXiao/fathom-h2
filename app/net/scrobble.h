/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Scrobbling: the songs you play, sent to ListenBrainz and to Libre.fm
 * (Settings > Library > Scrobbling).
 *
 * Libre.fm speaks Last.fm's web service (2.0). Signing in, without typing on
 * the wheel: the player asks it for a token (auth.getToken) and shows the
 * page that approves it as a QR code; you open it on your phone and allow
 * Fathom. Meanwhile the player asks every few seconds whether it's allowed
 * yet (auth.getSession): then it has a session key, which doesn't expire,
 * and your user name. The password never reaches the player. Libre.fm takes
 * any app key.
 *
 * ListenBrainz has no such sign-in: each user has a token of their own
 * (listenbrainz.org/settings), which they put in a file on the card
 * (fathom/listenbrainz.txt, ui_scrobble.c reads it); the player checks it
 * (validate-token), which gives the user's name. Plays go as JSON with the
 * token in a header (submit-listens).
 *
 * The keys are kept in the settings (on the card, like the Wi-Fi passwords).
 *
 * The plays: kept by the library as they're played (library_scrobble_*: a
 * song of 30 s or more, heard for half of it or 4 minutes), with or without
 * a network, and sent when Wi-Fi is up, 50 to a request, oldest first. One
 * worker thread does it all, with a connection of its own to the library's
 * file. While the clock isn't known yet (the H2 has none while off) the
 * sending waits up to two minutes for the network to give it, so this
 * start's plays can be dated right first; after that what there is is sent
 * as it is.
 *
 * What's sent, and only to the services you signed in to: each play's
 * artist, title, album, album artist, track number, length and when it
 * started; with Wi-Fi up, the song now playing too.
 *
 * (Last.fm was the first of them, dropped before it shipped: from December
 * 2026 an app's key there needs a paid subscription.)
 */
#ifndef FATHOM_SCROBBLE_H
#define FATHOM_SCROBBLE_H

#include <stddef.h>
#include <stdint.h>
#include "net/http.h"

/* (the numbers are the library's bits for each service's plays: Libre.fm's stays 1) */
typedef enum { SCROB_LISTENBRAINZ, SCROB_LIBREFM, SCROB_N } scrob_service_t;
#define SCROB_BIT(s) (1u << (s))

typedef enum {
    SCROB_OFF,          /* not signed in */
    SCROB_ASKING,       /* Libre.fm: asking for a token, to show its QR code; ListenBrainz: checking the token */
    SCROB_WAITING,      /* Libre.fm: the QR code shown, waiting for you to allow Fathom */
    SCROB_ON,           /* signed in */
    SCROB_EXPIRED,      /* signed in, but the service no longer takes the key: sign in again (the plays wait) */
} scrob_state_t;

typedef struct {
    scrob_state_t state;
    char user[64];        /* signed in as */
    char approve[256];    /* WAITING: the page that allows Fathom (the QR code's) */
    int  pending;         /* plays waiting to be sent (-1: not known yet) */
    int  sending;         /* a request under way */
    char problem[96];     /* why plays aren't going (English, tr() it): "" none */
    int64_t sent_at;      /* when plays last went (UTC s; 0: not since the start) */
    int  unsaved;         /* signed in, the session not yet taken (scrob_take_session) */
} scrob_status_t;

/* The service's name, as shown ("ListenBrainz", "Libre.fm"). */
const char *scrob_name(scrob_service_t s);

/* Start the worker: the library's file (its plays), whether the network can
 * be used now, whether the clock is known (netclock_confirmed); either
 * function may be NULL (never; always). 0, -1. */
int  scrob_start(const char *db_path, int (*net_up)(void), int (*clock_sure)(void));
void scrob_stop_ask(void);
int  scrob_stop_wait(int ms);      /* 1: back; 0: still inside a request (left: it ends with the player) */

/* A session kept from before (the settings), given at start: user "" or key "": none. */
void scrob_set_session(scrob_service_t s, const char *user, const char *key);
/* Sign in: Libre.fm, a token asked for (Wi-Fi needed), then its approval
 * waited for, up to 5 minutes; ListenBrainz, the user's token (token) checked.
 * 0, -1 (not started, or no token for ListenBrainz). */
int  scrob_sign_in(scrob_service_t s, const char *token);
void scrob_sign_in_cancel(scrob_service_t s);
/* Signed out: the key forgotten, and the plays kept for this service let go. */
void scrob_sign_out(scrob_service_t s);
/* Send what's waiting now (Wi-Fi permitting), rather than at the next round. */
void scrob_send_now(void);
/* A song began (music, not the radio or a podcast): told to the services
 * signed in, as now playing, if Wi-Fi is up. */
void scrob_now_playing(const char *artist, const char *title, const char *album, int duration_s);

void scrob_status(scrob_service_t s, scrob_status_t *out);
/* Goes up whenever something shown changed. */
unsigned scrob_seq(void);
/* A sign-in finished since the last call: its user and key, to keep (1), or
 * nothing new (0). One service at a time. */
int scrob_take_session(scrob_service_t *s, char *user, size_t un, char *key, size_t kn);

/* ---- apart for the tests ---- */
/* Libre.fm's (Last.fm's) signature: the parameters (name, value pairs, n of them) sorted
 * by name, each name then its value, then the secret; its MD5 in hex. */
void scrob_sign(const char *const *kv, int n, const char *secret, char out[33]);
/* A form's value encoded (application/x-www-form-urlencoded) onto out. */
void scrob_form_add(char *out, size_t cap, size_t *len, const char *name, const char *value);
/* Requests through these instead of http_send (NULL: http_send again). */
void scrob_set_post(http_send_fn fn);
/* A string as a JSON string's inside (quotes, backslashes and controls escaped) onto out. */
void scrob_json_add(char *out, size_t cap, size_t *len, const char *s);
/* How long the worker waits between rounds, and for the clock (ms; tests: small). */
void scrob_set_waits(int round_ms, int clock_ms, int poll_ms);
/* Service addresses (tests: a local server); NULL keeps the real one. */
void scrob_set_root(scrob_service_t s, const char *api, const char *approve_fmt);
/* A ListenBrainz token as found in a file's text: its first 36 characters of
 * hex digits and dashes (a UUID); 0, -1 none. */
int scrob_token_find(const char *text, char out[37]);

#endif
