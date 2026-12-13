/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Radio: your stations as the card has them, and the station directory's lists, requests and answers. */
#include "ui/ui_internal.h"

/* ---------- the station directory: what the lists show ---------- */

/* Your stations as the card has them (the hook's count: -1 none), into
 * S.radio made just their size (read through a buffer for RADIO_MAX that goes
 * at once). Without the hook: `none`, the list as it was; without memory to
 * read them: the list as it was. */
int radio_fetch(int none)
{
    if (!S.hooks.radio_stations) return none;
    radio_station_t *all = malloc(RADIO_MAX * sizeof *all);
    if (!all) return S.radio_n;
    int n = S.hooks.radio_stations(all, RADIO_MAX);
    radio_station_t *fit = n > 0 ? malloc((size_t)n * sizeof *fit) : NULL;
    if (fit) {
        memcpy(fit, all, (size_t)n * sizeof *fit);
        free(all);
        all = fit;
    } else if (n <= 0) {
        free(all);
        all = NULL;
    }
    free(S.radio);
    S.radio = all;
    return n;
}

/* Which picture each station's row shows: its own logo's, its site's icon's
 * or the directory's, whichever the card has. Asked again whenever an icon
 * arrives: a station whose logo was no use gets its site's icon then, under
 * another name (the row kept waiting for the logo's file until Radio was
 * left and opened again). */
void radio_keys(void)
{
    for (int i = 0; i < S.radio_n && i < RADIO_MAX; i++) {
        char id[13];
        ricon_station_id(&S.radio[i], id);       /* (its own logo, or its site's icon) */
        S.radio_key[i] = id[0] ? COV_RADIO | (int64_t)(strtoull(id, NULL, 16) & COV_KEY_BITS) : -1;
    }
}

/* Your stations as the card has them now (-1: none can be read), and their
 * icons: each one's place in the list's cache, and those not on the card yet
 * fetched meanwhile if the network's up (never a directory list's: only
 * stations of yours). */
void radio_read(void)
{
    S.radio_n = radio_fetch(-1);
    radio_keys();
    char why[96];
    int net = !S.hooks.radio_ready || S.hooks.radio_ready(why, sizeof why) == 0;
    ricon_sync(S.radio, S.radio_n, net);
    thumbs_reset(COV_RADIO);
}

/* This station is the one playing (or connecting). */
int rd_on_air(const radio_station_t *st)
{
    const radio_station_t *cur = S.now.radio && S.now.playing && S.player ? player_radio_station(S.player) : NULL;
    return cur && !strcmp(cur->url, st->url);
}

int radio_logo_read(const radio_station_t *st, uint16_t *px)
{
    char id[13] = "";
    if (st) ricon_station_id(st, id);          /* (its own logo, or its site's icon) */
    return id[0] && ricon_read(id, LIB_ART_LARGE, px);
}

/* Radio opened, the station playing selected, else your first (Home's item; Favourites' "Radio stations").
 * 0 if no level was free. Each caller as it always was with none free: Favourites' (level_checked 1) does
 * nothing more; Home's (0) selects the row all the same, in the level on top (Home is the only level open
 * when its item is chosen, so one is free). */
int radio_open(int level_checked)
{
    radio_read();
    int ok = push_ui(L_RADIO, "Radio", 0);
    if (!ok && level_checked) return 0;
    S.stack[S.depth - 1].sel = S.radio_n > 0 ? 1 : 0;
    for (int i = 0; i < S.radio_n; i++)
        if (rd_on_air(&S.radio[i])) { S.stack[S.depth - 1].sel = i + 1; break; }
    return ok;
}

/* What Random station plays from (settings key radio.random: "tag:jazz:Jazz",
 * "country:GB:United Kingdom", or "" for any station): 1 and its name (and
 * *q, may be NULL) for a genre or a country, 0 for any. */
int rd_random_filter(rdir_query_t *q, char *name, size_t cap)
{
    const char *v = settings_get("radio.random", "");
    const char *a = strchr(v, ':'), *b = a ? strchr(a + 1, ':') : NULL;
    rdir_by_t by = a && a - v == 3 && !strncmp(v, "tag", 3) ? RDIR_TAG
                 : a && a - v == 7 && !strncmp(v, "country", 7) ? RDIR_COUNTRY : RDIR_POPULAR;
    if (q) *q = (rdir_query_t){.by = RDIR_POPULAR, .random = 1};
    if (by == RDIR_POPULAR || !b || b == a + 1 || !b[1]) return 0;
    if (q) {
        q->by = by;
        snprintf(q->arg, sizeof q->arg, "%.*s", (int)(b - a - 1), a + 1);
    }
    snprintf(name, cap, "%s", b + 1);
    return 1;
}

/* Random station's row: what it plays from in its name ("Random Jazz station"), or "Random station" for any */
void rd_random_row(char *main, size_t mn)
{
    char name[128];
    if (rd_random_filter(NULL, name, sizeof name)) tr_fill(main, mn, "Random %s station", tr(name), NULL);
    else snprintf(main, mn, "%s", tr("Random station"));
}

/* ---------- the station directory: requests ---------- */

/* Asked only when a list is opened, a search is made or Random station is
 * chosen; the answers come in on ui_tick (rd_poll). */

static void radio_list_left(void);

/* The open list's stations go (its level closed, or another search asked in
 * it): a station on air that was started from them has lost its list. */
void rd_free_list(void)
{
    if (S.radio_from > 0) radio_list_left();
    free(S.rd_st);
    free(S.rd_meta);
    S.rd_st = NULL;
    S.rd_meta = NULL;
    S.rd_n = -1;            /* nothing asked yet */
    S.rd_state = RD_IDLE;
}

void rd_free_countries(void)
{
    free(S.rd_cty);
    S.rd_cty = NULL;
    S.rd_cty_n = 0;
}

void rd_stop(void)
{
    rdir_cancel();
    S.rd_job = RD_JOB_NONE;
}

/* The directory can be asked now (Wi-Fi is connected); else why not. */
int rd_ready(char *why, size_t cap)
{
    why[0] = '\0';
    if (!S.hooks.radio_ready || S.hooks.radio_ready(why, cap) == 0) return 1;
    if (!why[0]) snprintf(why, cap, "The radio needs Wi-Fi");
    return 0;
}

/* ...to play a station: Wi-Fi asked for, or why not said */
static int rd_net(void) { return net_or_ask(WT_OK, "The radio needs Wi-Fi"); }

#define RD_UNREACHABLE "Couldn't reach the station directory. <Play> tries again."
/* (an HTTPS request that failed: the clock, while it isn't set, netclock.h) */
#define RD_FAILED_WHY() netclock_why(RD_UNREACHABLE)

/* Ask for the list on top: stations for q, or (NULL) the countries. */
void rd_ask(const rdir_query_t *q)
{
    rd_stop();
    S.rd_state = RD_IDLE;
    if (!rd_ready(S.rd_msg, sizeof S.rd_msg)) {
        S.rd_state = RD_FAILED;
        int asked = wifi_ask_if_off(WT_RDIR);
        if (asked) {
            snprintf(S.rd_msg, sizeof S.rd_msg, "%s", tr(asked == 2 ? "Waiting for Wi-Fi" : "Wi-Fi is off"));
            S.wifi_then.q_null = !q;
            if (q) S.wifi_then.q = *q;
        }
        return;
    }
    if (rdir_start(q)) {
        S.rd_state = RD_FAILED;
        snprintf(S.rd_msg, sizeof S.rd_msg, "%s", RD_UNREACHABLE);
        return;
    }
    S.rd_job = RD_JOB_LIST;
    S.rd_job_depth = S.depth;
}

/* Open a list of stations (a genre, a country, Popular); a genre or a country
 * is what Random station plays from next (by: "tag", "country"; NULL: any);
 * ui: the title is the UI's own words (Popular, a genre), not a country. */
void rd_open_results(const char *title, int ui, const rdir_query_t *q, const char *by)
{
    if (!push_as(L_RDIR_RESULTS, title, 0, ui, 0)) return;   /* (a genre's kept in English: shown translated) */
    rd_free_list();
    S.rd_q = *q;
    char v[160] = "";
    if (by) snprintf(v, sizeof v, "%s:%s:%s", by, q->arg, title);
    settings_set("radio.random", v);
    rd_ask(q);
}

/* Play station i of a list from the directory: Next and Previous then go
 * through the list. (radio-browser counts the play.) */
void rd_play(const radio_station_t *st, const rdir_meta_t *meta, int n, int i)
{
    if (!S.player || !st || i < 0 || i >= n) return;
    if (!rd_net()) return;
    if (rd_on_air(&st[i])) {
        /* On already: shown, and this list is its list from now on (playing
         * by itself since the list it was started from was left, it stayed
         * alone: no Next, though it was chosen in a list again). */
        player_radio_relist(S.player, st, n, i);
        S.radio_from = S.depth;
        S.now_playing_view = 1;
        return;
    }
    player_radio_play(S.player, st, n, i);
    S.radio_from = S.depth;                    /* (the list's level is the one on top) */
    if (meta) rdir_count_click(meta[i].uuid);
    S.now_playing_view = 1;
}

/* Random station: the directory's stations for q in random order, played
 * from the first; Next goes on to another. */
void rd_random(const rdir_query_t *q)
{
    if (!S.player) return;
    if (!rd_net()) return;
    if (S.rd_job == RD_JOB_RANDOM) return;            /* already looking */
    rdir_query_t r = *q;
    r.random = 1;
    rd_stop();
    if (rdir_start(&r)) { ui_toast("Couldn't reach the station directory", 2500); return; }
    S.rd_job = RD_JOB_RANDOM;
    S.rd_job_depth = S.depth;
}

static void rd_to_np(void)
{
    if (S.now_playing_view) return;
    if (!S.asleep) capture();                          /* (Now Playing slides up, as after a key) */
    S.now_playing_view = 1;
}

static void rd_random_done(rdir_result_t *r)
{
    if (r->n > 0) {
        player_radio_play(S.player, r->st, r->n, 0);
        S.radio_from = 0;
        rdir_count_click(r->meta[0].uuid);
        rd_to_np();
        return;
    }
    if (r->n == 0) { ui_toast("No stations found", 2000); return; }
    /* the directory didn't answer (Wi-Fi is on: it was asked): one of your own stations, at random */
    radio_read();
    radio_station_t *mix = S.radio_n > 0 ? malloc((size_t)S.radio_n * sizeof *mix) : NULL;
    if (!mix) { ui_toast(netclock_why("Couldn't reach the station directory"), 2500); return; }
    static rng_t rng;
    static int seeded;
    if (!seeded) { rng_seed(&rng, rng_os_seed(), 11); seeded = 1; }
    memcpy(mix, S.radio, (size_t)S.radio_n * sizeof *mix);
    for (int i = S.radio_n - 1; i > 0; i--) {
        int j = (int)rng_below(&rng, (uint32_t)i + 1);
        radio_station_t t = mix[i];
        mix[i] = mix[j];
        mix[j] = t;
    }
    player_radio_play(S.player, mix, S.radio_n, 0);
    S.radio_from = 0;
    free(mix);
    ui_toast(netclock_why("Couldn't reach the directory: one of your stations"), 3000);
    rd_to_np();
}

static void rd_list_done(rdir_result_t *r, int depth)
{
    level_t *l = &S.stack[depth - 1];
    if (l->kind == L_RDIR_COUNTRIES) {
        rd_free_countries();
        S.rd_cty = r->countries;
        S.rd_cty_n = r->n > 0 ? r->n : 0;
        r->countries = NULL;
    } else {
        rd_free_list();
        S.rd_st = r->st;
        S.rd_meta = r->meta;
        S.rd_n = r->n;
        r->st = NULL;
        r->meta = NULL;
        /* Search: still on the letters after asking, the selection goes to the
         * first station; not for a search that came by itself while typing */
        if (l->kind == L_RDIR_SEARCH && S.find_jump && l->sel == 0 && S.rd_n > 0 && depth == S.depth) l->sel = 1;
        if (l->kind == L_RDIR_SEARCH) S.find_jump = 0;
    }
    if (r->n < 0) {
        S.rd_state = RD_FAILED;
        snprintf(S.rd_msg, sizeof S.rd_msg, "%s", RD_FAILED_WHY());
    }
    int n = list_count(l);
    if (l->sel >= n) l->sel = n ? n - 1 : 0;
}

/* The answer to a request, once it's in: 1 while one is still running. */
int rd_poll(void)
{
    if (!S.rd_job) return 0;
    rdir_result_t r;
    int p = rdir_poll(&r);
    if (p == 0) return 1;
    int job = S.rd_job, depth = S.rd_job_depth;
    S.rd_job = RD_JOB_NONE;
    if (p == 1) {
        if (job == RD_JOB_RANDOM) rd_random_done(&r);
        else if (depth >= 1 && depth <= S.depth) rd_list_done(&r, depth);
        rdir_result_free(&r);
    }
    render(R_ANIMATE);
    return 0;
}

/* The station on air is one of the user's (as last read from the card): Next
 * and Previous go through theirs from it. 1 if it is. */
int radio_to_yours(void)
{
    const radio_station_t *cur = S.player ? player_radio_station(S.player) : NULL;
    for (int i = 0; cur && i < S.radio_n; i++)
        if (!strcmp(S.radio[i].url, cur->url)) {
            player_radio_relist(S.player, S.radio, S.radio_n, i);
            return 1;
        }
    return 0;
}

/* The list of the directory a station was started from has been left (Back
 * out of it, or another search typed in its place: rd_free_list; the screen
 * going dark, or Now Playing over it, isn't that). Next
 * and Previous went on through a search no longer there to be seen: now the
 * user's own stations if the one on air is theirs, and else nothing, the
 * station playing on by itself (the owner's rule, 2026-11-25). */
static void radio_list_left(void)
{
    S.radio_from = 0;
    const radio_station_t *cur = S.player ? player_radio_station(S.player) : NULL;
    if (!cur || radio_to_yours()) return;
    radio_station_t one = *cur;
    player_radio_relist(S.player, &one, 1, 0);
    S.radio_from = -1;
}
