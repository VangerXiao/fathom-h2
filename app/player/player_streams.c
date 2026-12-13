/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* What plays in place of the queue: internet radio (a station connected,
 * kept going and given up) and a podcast episode. Out of player.c, as it
 * was there. */
#include "player/player_int.h"
#include "core/clock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------- internet radio ---------- */

#define RADIO_STEADY_MS 30000   /* playing this long: a later drop starts the retries afresh */
#define RADIO_TRIES 6
/* A station that hasn't played yet since it was asked for (Play on it, Next,
 * Play again after it was given up) is given up sooner: one that fails at
 * once (its server refuses, its name doesn't exist) after the first
 * connection and three more, 6.5 s; one that takes its time to fail (nothing
 * answers: 10 s a connection) at the first failure 20 s or more after it was
 * asked for. It said "Connecting..." for a minute, and two, before. A station
 * that was playing and dropped keeps all its tries: that's where waiting
 * helps. */
#define RADIO_TRIES_NEW 3
#define RADIO_NEW_MS 20000
#define RADIO_HEARD_MS 5000     /* playing this long without a break: it has "played" */
/* With the network gone (player_radio_net) a station that's wanted waits for
 * it without trying, this long: then it's given up, so that the player counts
 * as idle and can turn itself off. It comes back with the network all the
 * same. */
#define RADIO_OFFLINE_MS (10 * 60000)
/* A station given up this soon before the network was seen to go was lost to
 * it too: the link is noticed gone some time after it stops carrying anything. */
#define RADIO_LAG_MS 120000
static int radio_pace = 1;      /* tests: all these waits so many times shorter */

static int radio_new_ms = RADIO_NEW_MS;   /* (not shortened with the waits: a test sets it) */

void player_radio_test_pace(int times) { radio_pace = times > 0 ? times : 1; }
void player_radio_test_new_ms(int ms) { radio_new_ms = ms > 0 ? ms : RADIO_NEW_MS; }

/* What was known of the station's song goes with the station */
static void radio_forget_song(player_t *p)
{
    p->r_meta[0] = p->r_meta_url[0] = p->r_artist[0] = p->r_title[0] = p->r_art[0] = '\0';
}

/* Radio: the station before or after; stopped by hand (not connected), only
 * chosen. One that was given up ("Can't reach the station") was wanted: the
 * next is played, as it would have been a moment before (it was only chosen,
 * "Stopped", and Play had to follow: seen on the H2, 2026-11-24). */
void radio_skip(player_t *p, int by)
{
    /* The only one (a station from a search that has been left, a list of
     * one): nothing to go to. It was connected again, a break in the sound
     * for nothing. One that was given up is still tried again. */
    if (p->rn == 1 && !p->r_failed) return;
    int i = (p->ri + p->rn + by) % p->rn;
    if (p->r_want || p->r_failed) { radio_station(p, i); return; }
    p->ri = i;
    p->r_tries = 0;
    p->r_failed = 0;
    p->r_lost = 0;
    radio_forget_song(p);
    p->seq++;
}

/* The station is asked for afresh (by the listener, or by the network coming
 * back to one not heard yet): its short patience starts now. */
void radio_asked(player_t *p, int afresh)
{
    if (afresh) p->r_heard = 0;
    p->r_asked_at = (uint64_t)clock_ms();
    p->r_sound_at = 0;
}

void radio_connect(player_t *p)
{
    const radio_station_t *s = &p->rst[p->ri];
    p->r_want = 1;
    p->r_failed = 0;
    p->r_lost = 0;
    p->r_parked_at = 0;
    p->r_began_down = p->r_down;
    p->r_sleep_at = p->sleep_at;
    p->r_retry_at = 0;
    p->r_since = (uint64_t)clock_ms();
    p->own_start = 1;
    p->r_eid = -2 - p->ri;
    engine_play(p->eng, s->url, p->r_eid);
    p->seq++;
}

void radio_station(player_t *p, int i)
{
    if (i < 0 || i >= p->rn) return;
    p->ri = i;
    p->r_tries = 0;
    radio_asked(p, 1);
    radio_forget_song(p);
    radio_connect(p);
}

/* The list Next and Previous go through: a copy of st[0..n) in place of the
 * one there was (st may be in that one: copied before it goes). 0, or -1 and
 * nothing changed (no memory). Which of them is on (ri) is the caller's. */
static int radio_list_set(player_t *p, const radio_station_t *st, int n)
{
    radio_station_t *copy = malloc((size_t)n * sizeof *copy);
    if (!copy) return -1;
    memcpy(copy, st, (size_t)n * sizeof *copy);
    free(p->rst);
    p->rst = copy;
    p->rn = n;
    return 0;
}

void player_radio_play(player_t *p, const radio_station_t *st, int n, int i)
{
    shuffle_all_rest(p);                /* (the queue it comes back to: whole) */
    if (n <= 0 || i < 0 || i >= n) return;
    if (n > RADIO_MAX) {                /* a longer list: the RADIO_MAX of it that hold station i */
        int from = i < RADIO_MAX ? 0 : i - RADIO_MAX / 2;   /* (the first ones as before; past them, i in the middle) */
        if (from > n - RADIO_MAX) from = n - RADIO_MAX;
        st += from;
        i -= from;
        n = RADIO_MAX;
    }
    if (radio_list_set(p, st, n)) return;   /* (before anything is left or parked: without memory, nothing changes) */
    pod_leave(p);
    queue_park(p, !p->radio && p->have_cur);
    p->radio = 1;
    radio_station(p, i);
}

/* The list Next and Previous go through changes under the station that's on
 * (the search it was found in has been left: the user's own stations if it is
 * one of them, else that station alone). st[i] must be that station; nothing
 * is stopped or connected again, and what's known of the song stays. */
void player_radio_relist(player_t *p, const radio_station_t *st, int n, int i)
{
    if (!p->radio || !st || n <= 0 || n > RADIO_MAX || i < 0 || i >= n) return;
    if (strcmp(st[i].url, p->rst[p->ri].url)) return;
    if (radio_list_set(p, st, n)) return;
    p->ri = i;
    p->seq++;
}

void radio_leave(player_t *p)
{
    if (!p->radio) return;
    p->radio = 0;
    p->r_want = 0;
    p->r_lost = 0;
    p->r_retry_at = 0;
    p->seq++;
}

/* The network came or went. Gone, a station that's wanted waits (radio_tick);
 * back, it connects at once with its tries afresh, and so does one that was
 * given up for want of the network. One stopped by hand, or given up with the
 * network there (a dead address), stays as it is. */
void player_radio_net(player_t *p, int up)
{
    if (p->r_down == !up) return;
    p->r_down = !up;
    if (!p->radio) return;
    if (!up) {
        if (p->r_failed && !p->r_want && (uint64_t)clock_ms() - p->r_failed_at <= (uint64_t)(RADIO_LAG_MS / radio_pace)) p->r_lost = 1;
        if (p->r_want || p->r_lost) fprintf(stderr, "radio: the network went: the station waits for it\n");
        return;
    }
    if (!p->r_want && !p->r_lost) return;
    fprintf(stderr, "radio: the network is back%s\n", p->r_lost ? ": the station given up without it is tried again" : "");
    p->r_tries = 0;
    radio_asked(p, 0);                  /* (one that was playing before it went keeps all its tries) */
    eng_status_t st;
    engine_status(p->eng, &st);
    int on_its_way = st.starting || (st.state != ENG_STOPPED && st.connecting);
    if (p->r_want && st.state != ENG_STOPPED && !on_its_way) return;   /* it never stopped: what it had lasted */
    if (p->r_want && on_its_way && !p->r_began_down) return;           /* begun with the network there: left to it */
    radio_connect(p);                   /* (one begun while the network was gone is begun again) */
}

int player_radio(const player_t *p) { return p->radio; }

const radio_station_t *player_radio_station(const player_t *p)
{
    return p->radio ? &p->rst[p->ri] : NULL;
}

const radio_station_t *player_radio_at(const player_t *p, int i)
{
    return p->radio && i >= 0 && i < p->rn ? &p->rst[i] : NULL;
}

void player_radio_set_info(player_t *p, const char *artist, const char *title, const char *art_url)
{
    if (!p->radio) return;
    const char *a = artist ? artist : "", *t = title ? title : "", *u = art_url ? art_url : "";
    if (!strcmp(a, p->r_artist) && !strcmp(t, p->r_title) && !strcmp(u, p->r_art)) return;
    snprintf(p->r_artist, sizeof p->r_artist, "%s", a);
    snprintf(p->r_title, sizeof p->r_title, "%s", t);
    snprintf(p->r_art, sizeof p->r_art, "%s", u);
    p->seq++;
}

/* A URL that names an image (http(s), ending .jpg/.jpeg/.png before any query). */
int image_url(const char *u)
{
    if (!is_http(u)) return 0;
    size_t n = strcspn(u, "?#");
    static const char *const ext[] = {".jpg", ".jpeg", ".png"};
    for (int i = 0; i < 3; i++) {
        size_t k = strlen(ext[i]);
        if (n > k && !strncasecmp(u + n - k, ext[i], k)) return 1;
    }
    return 0;
}

void radio_tick(player_t *p, const eng_status_t *st)
{
    p->eng_seq = st->seq;
    p->eng_stop = st->stop_seq;
    p->own_start = 0;
    if (st->meta_seq != p->r_meta_seq) {
        p->r_meta_seq = st->meta_seq;
        if (strcmp(st->meta, p->r_meta) || strcmp(st->meta_url, p->r_meta_url)) {
            snprintf(p->r_meta, sizeof p->r_meta, "%s", st->meta);
            snprintf(p->r_meta_url, sizeof p->r_meta_url, "%s", st->meta_url);
            p->seq++;
        }
    }
    uint64_t now = (uint64_t)clock_ms();
    /* The sleep timer ran out (it wasn't taken off): with the stream stopped,
     * between tries or waiting for the network, pausing the engine did
     * nothing, and the station came back later. */
    int slept = !p->sleep_at && p->r_sleep_at && now >= p->r_sleep_at;
    p->r_sleep_at = p->sleep_at;
    if (slept) p->r_lost = 0;
    if (!p->r_want) return;
    if (st->state == ENG_PAUSED || slept) {   /* the sleep timer, or the output went away */
        p->r_want = 0;
        p->r_retry_at = 0;
        engine_stop(p->eng);
        engine_set_fade(p->eng, 1.0f);
        p->seq++;
        return;
    }
    if (st->state == ENG_PLAYING && now - p->r_since > (uint64_t)(RADIO_STEADY_MS / radio_pace)) p->r_tries = 0;
    if (st->state == ENG_PLAYING && !st->connecting && !st->starting) {
        if (!p->r_sound_at) p->r_sound_at = now ? now : 1;
        else if (now - p->r_sound_at >= (uint64_t)(RADIO_HEARD_MS / radio_pace)) p->r_heard = 1;
    } else {
        p->r_sound_at = 0;
    }
    if (st->state != ENG_STOPPED || st->starting) return;
    /* the stream stopped (it dropped, or it couldn't connect) */
    if (p->r_down) {
        /* no network: nothing to try, and no try counted. It waits (shown as
         * connecting) for player_radio_net, though not for ever. */
        p->r_retry_at = 0;
        if (!p->r_parked_at) p->r_parked_at = now ? now : 1;
        else if (now - p->r_parked_at >= (uint64_t)(RADIO_OFFLINE_MS / radio_pace)) {
            p->r_want = 0;
            p->r_failed = 1;
            p->r_lost = 1;
            p->seq++;
            fprintf(stderr, "radio: no network for %d s: given up until it's back\n", RADIO_OFFLINE_MS / radio_pace / 1000);
        }
        return;
    }
    p->r_parked_at = 0;
    /* try again, waiting longer each time */
    if (!p->r_retry_at) {
        static const int wait_ms[RADIO_TRIES] = {500, 2000, 4000, 8000, 15000, 30000};
        int over = p->r_heard ? p->r_tries >= RADIO_TRIES
                              : p->r_tries >= RADIO_TRIES_NEW || now - p->r_asked_at >= (uint64_t)radio_new_ms;
        if (over) {
            p->r_want = 0;
            p->r_failed = 1;
            p->r_failed_at = now;
            p->seq++;
            return;
        }
        p->r_retry_at = now + (uint64_t)(wait_ms[p->r_tries++] / radio_pace);
    } else if (now >= p->r_retry_at) {
        radio_connect(p);
    }
}

/* ---------- podcast episodes ---------- */

void pod_start(player_t *p)
{
    engine_set_speed(p->eng, p->speed ? p->speed : 100);
    p->own_start = 1;
    p->ep_ended = 0;
    p->ep_failed = 0;
    p->ep_from = p->ep_pos;
    engine_play_at(p->eng, p->ep.path, POD_ENGINE_ID, 1.0f, p->ep_pos, 0);   /* (from there: nothing before it heard; streamed too) */
    p->seq++;
}

void player_episode_play(player_t *p, const player_episode_t *e)
{
    shuffle_all_rest(p);                /* (the queue it comes back to: whole) */
    int from_queue = !p->radio && !p->pod && p->have_cur;
    if (p->radio) radio_leave(p);
    queue_park(p, from_queue);
    eng_status_t now;
    engine_status(p->eng, &now);
    p->eng_stop = now.stop_seq;                   /* (a stop before this one isn't its end) */
    p->pod = 1;
    p->ep = *e;
    p->ep_pos = e->start_ms;
    pod_start(p);
}

void pod_leave(player_t *p)
{
    if (!p->pod) return;
    engine_set_speed(p->eng, 100);                /* music as it is */
    p->pod = 0;
    p->ep_ended = 0;
    p->ep_failed = 0;
    p->seq++;
}

const player_episode_t *player_episode(player_t *p, uint32_t *pos_ms, uint32_t *len_ms)
{
    if (!p->pod) return NULL;
    if (!pos_ms && !len_ms) return &p->ep;        /* (which episode, only: the engine isn't asked) */
    eng_status_t st;
    engine_status(p->eng, &st);
    int theirs = st.state != ENG_STOPPED && !st.starting && st.track_id == POD_ENGINE_ID;
    if (pos_ms) *pos_ms = theirs ? st.pos_ms : p->ep_pos;
    if (len_ms) *len_ms = theirs && st.len_ms ? st.len_ms : p->ep.len_ms;
    return &p->ep;
}

void player_set_speed(player_t *p, int pct)
{
    p->speed = pct < 50 ? 50 : pct > 300 ? 300 : pct;
    if (p->pod) engine_set_speed(p->eng, p->speed);
}

int player_speed(const player_t *p) { return p->speed ? p->speed : 100; }

uint32_t player_episode_start_missed(player_t *p)
{
    if (!p->pod || !is_http(p->ep.path)) return 0;
    eng_status_t st;
    engine_status(p->eng, &st);
    return st.track_id == POD_ENGINE_ID && st.start_missed ? p->ep_from : 0;
}

int player_episode_ended(player_t *p)
{
    if (!p->pod || !p->ep_ended) return 0;
    p->ep_ended = 0;
    return 1;
}

int player_stream_why(int net_down, int decoder_why)
{
    if (net_down) return PLAYER_STREAM_NO_NET;        /* (whatever the decoder made of it) */
    if (decoder_why == DECODER_WHY_NET) return PLAYER_STREAM_UNREACHABLE;
    if (decoder_why == DECODER_WHY_REFUSED) return PLAYER_STREAM_REFUSED;
    return PLAYER_STREAM_FAILED;
}

int player_stream_waiting(int playing, int starting, int connecting)
{
    return starting || (playing && connecting);
}

void pod_tick(player_t *p, const eng_status_t *st)
{
    p->eng_seq = st->seq;
    p->own_start = 0;
    if (st->starting) return;
    /* a streamed one that couldn't be opened: stopped with an error, as the
     * radio finds its station's (no stop counted: it never started). Said
     * why, where it showed as stopped and nothing more. */
    if (is_http(p->ep.path) && !p->ep_failed && st->state == ENG_STOPPED && st->error && !st->connecting) {
        p->ep_failed = player_stream_why(p->r_down, st->error_why);
        p->ep_fail_seq++;
        p->seq++;
        return;
    }
    if (st->state != ENG_STOPPED && st->track_id == POD_ENGINE_ID) {
        p->ep_pos = st->pos_ms;
        if (st->len_ms) p->ep.len_ms = st->len_ms;
    }
    if (st->stop_seq == p->eng_stop || st->state != ENG_STOPPED) return;
    p->eng_stop = st->stop_seq;
    if (st->track_id != POD_ENGINE_ID) return;    /* (what played before it) */
    if (st->error) { p->seq++; return; }          /* (it couldn't be played: it stays cued) */
    /* Not its end: the connection went (Wi-Fi gone past FFmpeg's reconnects),
     * or a start that couldn't jump ended before its place (a failed jump can
     * leave FFmpeg at the end). It was marked played and its place lost; it
     * stays cued where it was, and says why. */
    int short_of = st->start_missed && p->ep_pos < p->ep_from;
    if (st->net_lost || short_of) {
        if (short_of) p->ep_pos = p->ep_from;
        p->ep_failed = player_stream_why(p->r_down, DECODER_WHY_NET);
        p->ep_fail_seq++;
        p->seq++;
        return;
    }
    p->ep_pos = 0;                                /* played to its end */
    p->ep_ended = 1;
    p->seq++;
}
