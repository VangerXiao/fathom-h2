/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* What the player's own files share (player.c and the player_*.c cut out of
 * it): the player itself, and the few functions that cross between them.
 * Nothing outside app/player includes this: player.h is the player's face. */
#ifndef FATHOM_PLAYER_INT_H
#define FATHOM_PLAYER_INT_H

#include "player/player.h"

#include <string.h>

struct player {
    library_t *lib;
    engine_t *eng;
    waver_t *waver;        /* the playing song's waveform (player_set_waves; NULL: not kept) */

    int64_t *ctx;          /* track ids; the context, then anything queued (append-only); 0: one
                              taken out of Up next (gone at the next build_order) */
    int      n, cap_ctx;
    int      n_base;       /* ctx[0..n_base): the context; after it, what was queued by hand */
    int     *order;        /* play order: indices into ctx */
    int      n_order, cap_order;
    int      pos;          /* index into order */
    int      user_start;   /* order positions user_start .. user_end-1 were queued by hand and */
    int      user_end;     /*   are still to come (none: both pos+1); only user_end is saved */
    int      shuffle;
    repeat_t repeat;
    int      stop_after;
    levelling_t levelling;    /* volume levelling: off (bit-perfect), track or album */

    uint32_t eng_seq;      /* engine seq we last acted on */
    unsigned eng_stop;     /* engine stop_seq we last acted on */
    int      own_start;    /* we asked the engine to start a track: its next seq is ours */
    int      fails;        /* tracks in a row that couldn't be played */
    unsigned fail_seq;     /* player_now_t's: one more for each passed over */
    int64_t  fail_track;
    int      fail_output, fail_memory, fail_cover, fail_all, fail_end;
    uint32_t seq;          /* our track-change counter (for the UI) */
    uint64_t saved_hash;   /* player_save: the queue as last written (0: not yet) */
    uint32_t qgen;         /* one more at every change of the queue (QCHANGED): its hash only when it moved */
    uint32_t saved_qgen;   /* (...as last written) */
    unsigned hash_skips;   /* saves that took qgen's word for it (the hash every HASH_EVERY anyway) */
    char     saved_rec[64];   /* the place's record as last written (or handed to the writer), "" = none, */
    uint32_t saved_rec_path;  /* ...to which file (path_hash): the same again isn't written */
    struct { int pos; uint32_t tag; } ahead[ENGINE_AHEAD];   /* lined up in the engine: order positions */
    int      n_ahead;
    uint32_t last_tag;
    char     next_path[sizeof ((lib_track_t *)0)->path];   /* the first lined up (n_ahead > 0): its file, */
    int64_t  next_id;                                      /* ...and what of it was read ahead (warm_next) */
    uint32_t warm_seq;
    int64_t  warm_id;
    int      warm_level;
    lib_track_t cur;
    int      have_cur;
    uint32_t resume_ms;    /* cued track: start here (restored queue) */

    int      sleep_min;    /* sleep timer setting, 0 = off, PLAYER_SLEEP_END_ALBUM */
    int64_t  sleep_album;  /* end of album: the album playing when it was set */
    uint64_t sleep_at;     /* monotonic ms when it pauses */
    player_shuffle_prefs_t sprefs;   /* Settings > Playback */
    int      ctx_chosen;      /* the context was chosen to shuffle (an album, an artist):
                                 spoken tracks stay in; ctx_albums: whole albums shuffled, each
                                 in order (Shuffle all albums, Shuffle albums), not songs;
                                 ctx_all: short ones too (they were all it had) */
    int      ctx_albums, ctx_all;
    int      all_pending;     /* Shuffle all started on one song: the whole order follows (shuffle_all_rest) */
    struct shuf_job *job;     /* ...being made by its worker (NULL: built here at the next tick) */

    /* internet radio */
    int      radio;        /* on: the engine plays rst[ri] */
    radio_station_t *rst;
    int      rn, ri;
    int64_t  r_eid;        /* the engine's id for the station it was last asked to play (its place in
                            * the list then: the list can change under it, player_radio_relist) */
    int      r_want;       /* it should be playing (reconnect if it stops) */
    int      r_tries;      /* reconnects since it last played steadily */
    int      r_heard;      /* it has played since it was asked for: a drop gets all the tries (else: RADIO_TRIES_NEW) */
    uint64_t r_asked_at;   /* when it was asked for (Play, Next, the network back) */
    uint64_t r_sound_at;   /* since when it has been playing without a break, 0 = it isn't */
    int      r_failed;
    uint64_t r_retry_at;   /* monotonic ms of the next reconnect, 0 = none */
    uint64_t r_since;      /* when the stream last (re)started */
    int      r_down;       /* the network is gone (player_radio_net): nothing is tried */
    int      r_began_down; /* ...and was when the last connection was begun */
    uint64_t r_parked_at;  /* ...since when a station wanted has waited for it, 0 = it isn't */
    uint64_t r_failed_at;  /* when it was given up with the network there */
    int      r_lost;       /* given up for want of the network: it comes back with it */
    uint64_t r_sleep_at;   /* the sleep timer's time at the last look (radio_tick) */
    unsigned r_meta_seq;
    char     r_meta[256], r_meta_url[512];
    char     r_artist[256], r_title[256], r_art[512];   /* player_radio_set_info; title "" = none */

    /* a podcast episode */
    int      pod;          /* on: the engine plays ep */
    player_episode_t ep;
    uint32_t ep_pos;       /* where it was last seen (playing), or cued */
    uint32_t ep_from;      /* where its last start was to be (pod_start) */
    int      ep_ended;     /* it played to its end: said once */
    int      ep_failed;    /* a streamed one couldn't be started: why (PLAYER_STREAM_*), until it's tried again */
    unsigned ep_fail_seq;  /* ...+1 each time */
    int      speed;        /* episodes' speed, percent */
};

/* The queue (its songs, order, shuffle or repeat) changed: player_save writes it whole
 * next time, without hashing 50,000 songs every 10 s to find out (14 ms on the H2) */
#define QCHANGED(p) ((p)->qgen++)
#define HASH_EVERY 6                     /* (a change not marked is still found within a minute) */

#define POD_ENGINE_ID (-1000)   /* the engine's id for an episode */

/* An address on the network (http or https), not a file */
static inline int is_http(const char *u) { return !strncmp(u, "http://", 7) || !strncmp(u, "https://", 8); }

/* ---- player.c ---- */
void stream_stop(player_t *p);             /* (the radio or an episode, if one is on, stopped and left) */
void shuffle_all_rest_soon(player_t *p);   /* (a Shuffle all's whole order taken, if its worker has made it) */
void shuffle_all_rest(player_t *p);         /* (...waited for: the queue whole) */
void queue_park(player_t *p, int was_on);   /* (a stream takes over: the queue cued where it was, none of it lined up) */

/* ---- player_streams.c: the radio and podcast episodes ---- */
void radio_asked(player_t *p, int afresh);
void radio_connect(player_t *p);
void radio_station(player_t *p, int i);
void radio_skip(player_t *p, int by);
void radio_leave(player_t *p);
void radio_tick(player_t *p, const eng_status_t *st);
int image_url(const char *u);
void pod_start(player_t *p);
void pod_leave(player_t *p);
void pod_tick(player_t *p, const eng_status_t *st);

#endif
