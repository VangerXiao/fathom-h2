/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The context menu (Menu on a row, or on Now Playing): what it offers for its subject, and what each action does. */
#include "ui/ui_internal.h"
#include "library/keys.h"   /* key_is_various */
#include "net/scrobble.h"     /* scrob_name */

/* The tracks a context menu acts on (one track, an album, a playlist). */
static int subject_tracks(lib_list_t *out)
{
    memset(out, 0, sizeof *out);
    if (S.ctx_playlist < 0) return library_list(S.lib, LIB_SMART, -S.ctx_playlist, out);
    if (S.ctx_playlist) return library_list(S.lib, LIB_PLAYLIST_TRACKS, S.ctx_playlist, out);
    if (S.ctx_group) return library_group_tracks(S.lib, (lib_view_t)S.ctx_group, S.ctx_group_id, out);
    if (S.ctx_track) {
        out->ids = malloc(sizeof *out->ids);
        if (!out->ids) return -1;
        out->ids[0] = S.ctx_track;
        out->n = 1;
        return 1;
    }
    if (S.ctx_album) return library_list(S.lib, LIB_ALBUM_TRACKS, S.ctx_album, out);
    if (S.ctx_artist) return library_artist_tracks(S.lib, S.ctx_artist, S.ctx_credited, out);   /* (album by album) */
    return -1;
}

/* (never past the list's end: a queue row's menu filled all 12 places, so one
 * more action would have written past them; 16 now, and a 17th is left off) */
#define CTX_ADD(a) ((void)(S.ctx_n < (int)(sizeof S.ctx / sizeof S.ctx[0]) ? (S.ctx[S.ctx_n++] = (a)) : 0))

/* What a set of songs (an album, an artist's, a playlist, a genre's...) can do: play it, add it.
 * Several albums (an artist's, a genre's...): its songs shuffled, or its albums, each in order. */
static void ctx_add_play_set(int several)
{
    CTX_ADD(CTX_PLAY);
    if (several) { CTX_ADD(CTX_SHUFFLE_SONGS); CTX_ADD(CTX_SHUFFLE_ALBUMS); }
    else CTX_ADD(CTX_SHUFFLE);
    CTX_ADD(CTX_PLAY_NEXT); CTX_ADD(CTX_ADD_QUEUE); CTX_ADD(CTX_ADD_PLAYLIST);
}

static int g_ctx_home;      /* the Home item a Menu was opened on (H_*) */

/* More than one album in view (LIB_ARTIST_ALBUMS, LIB_GENRE_ALBUMS... of id): counted, not listed */
static int albums_several(lib_view_t v, int64_t id)
{
    return library_count(S.lib, v, id) > 1;
}

/* A folder's songs, and those of the folders in it: from more than one album?
 * *album: the first album found (0: none yet). Stops at the second one; each
 * folder's own songs, then the folders in it. (Not "has folders in it": an
 * artist's folder with one album in it, an album's CD1 and CD2, are one album;
 * a folder of many albums' songs, side by side, is several.) */
static int folder_several(int64_t folder, int64_t *album, int depth)
{
    lib_list_t f;
    int several = 0;
    if (depth > 32 || library_list(S.lib, LIB_FOLDER, folder, &f) < 0) return 0;
    for (int i = 0; i < f.n && !several; i++) {
        if (f.ids[i] <= 0) continue;
        int64_t a = library_track_album(S.lib, f.ids[i]);
        if (!a) continue;
        if (!*album) *album = a;
        else several = a != *album;
    }
    for (int i = 0; i < f.n && !several; i++)
        if (f.ids[i] < 0) several = folder_several(-f.ids[i], album, depth + 1);
    library_list_free(&f);
    return several;
}

/* A genre's, a composer's, a year's, a folder's songs, or a kind of favourite's (S.ctx_group):
 * from more than one album? */
static int group_several(void)
{
    switch (S.ctx_group) {
    case LIB_GENRES: return albums_several(LIB_GENRE_ALBUMS, S.ctx_group_id);
    case LIB_COMPOSERS: return albums_several(LIB_COMPOSER_ALBUMS, S.ctx_group_id);
    case LIB_YEARS: return albums_several(LIB_YEAR_ALBUMS, S.ctx_group_id);
    case LIB_FAV_ALBUMS: return albums_several(LIB_FAV_ALBUMS, 0);
    case LIB_FAV_ARTISTS: {                          /* several artists, or the one with several albums (theirs as Artists has them) */
        lib_list_t a;
        int n = library_list(S.lib, LIB_FAV_ARTISTS, 0, &a);
        int several = n > 1 || (n == 1 && albums_several(LIB_CREDIT_ALBUMS, a.ids[0]));
        library_list_free(&a);
        return several;
    }
    case LIB_FOLDER: {
        int64_t album = 0;
        return folder_several(S.ctx_group_id, &album, 0);
    }
    default: return 0;                               /* (favourite songs, favourite playlists: songs) */
    }
}

/* An album's covers found online: Find cover where it has none; where it has
 * one (its own, or found), Find another cover; and a found one can go */
static void ctx_add_cover(int64_t album)
{
    int cov = library_album_cover(S.lib, album);
    if (cov == LIB_COVER_NONE) CTX_ADD(CTX_FIND_COVER);
    else if (cov != LIB_COVER_UNKNOWN) CTX_ADD(CTX_FIND_ANOTHER);
    if (cov == LIB_COVER_FOUND || cov == LIB_COVER_PICKED) CTX_ADD(CTX_REMOVE_COVER);
}

/* Context menu for the playing track (Now Playing), a queue row, or the selected row. */
int open_context(void)
{
    level_t *l = &S.stack[S.depth - 1];
    S.ctx_n = 0;
    S.ctx_track = S.ctx_album = S.ctx_artist = S.ctx_playlist = 0;
    S.ctx_credited = 0;
    S.ctx_group = 0;
    S.ctx_group_id = 0;
    S.ctx_qidx = -1;
    S.ctx_plpos = -1;
    S.delete_armed = 0;     /* ("Press again to delete" was said in another menu: within 3 s, one press here deleted this playlist) */
    S.clear_armed = S.forget_armed = 0;
    char title[128] = "";
    int on_np = S.now_playing_view;
    /* A menu or quick settings left open under Now Playing (long Back): put
     * it away first, or a second menu went on top and the first, uncovered
     * later, showed one item's title with the other's actions. */
    while (on_np && S.depth > 1 &&
           (S.stack[S.depth - 1].kind == L_CONTEXT || S.stack[S.depth - 1].kind == L_QUICK))
        pop_level(1);
    if (on_np) np_levels_close();
    l = &S.stack[S.depth - 1];
    if (l->kind == L_ARTIST_INFO && !on_np) {  /* Artist info, Album info: look it up again; not the right one */
        int n = artist_info_menu(NULL);
        if (!n) return -1;                     /* (looking: nothing to do yet) */
        CTX_ADD(CTX_AI_AGAIN);
        if (n > 1) CTX_ADD(CTX_AI_NOT_THIS);
        push_from_here(L_CONTEXT, l->title, 0, 0);
        return 0;
    }
    if (l->kind == L_BLUETOOTH && !on_np) {   /* Settings > Bluetooth: forget a paired device */
        int d = l->sel - BT_DEV_ROW;
        if (d < 0 || d >= S.bt_n || !S.bt[d].paired) return -1;
        snprintf(S.ctx_bt, sizeof S.ctx_bt, "%s", S.bt[d].addr);
        CTX_ADD(CTX_BT_FORGET);
        push_from_here(L_CONTEXT, S.bt[d].name[0] ? S.bt[d].name : S.bt[d].addr, 0, 0);
        return 0;
    }
    if (l->kind == L_SCROBBLE && !on_np) {    /* Settings > Library > Scrobbling: a sign-in run out, signed in again or out */
        int s = scrobble_menu_svc(l->sel);
        if (s < 0) return -1;
        S.ctx_scrob = s;
        CTX_ADD(CTX_SCROB_SIGN_IN);
        CTX_ADD(CTX_SCROB_SIGN_OUT);
        push_from_here(L_CONTEXT, scrob_name((scrob_service_t)s), 0, 0);
        return 0;
    }
    if (l->kind == L_WIFI && !on_np) {        /* Settings > Wi-Fi: forget a saved network, or the one joined (its row at the top) */
        int w, row = wifi_row(l->sel, &w);
        if (S.wifi_st.usb) return -1;         /* (the USB network can't be forgotten) */
        if (row == WR_LINK && S.wifi_st.state == UI_WIFI_CONNECTED && S.wifi_st.ssid[0])
            snprintf(S.ctx_wifi, sizeof S.ctx_wifi, "%s", S.wifi_st.ssid);
        else if (row == WR_NET && w < S.wifi_n && S.wifi[w].saved)
            snprintf(S.ctx_wifi, sizeof S.ctx_wifi, "%s", S.wifi[w].ssid);
        else
            return -1;
        CTX_ADD(CTX_WIFI_FORGET);
        push_from_here(L_CONTEXT, S.ctx_wifi, 0, 0);
        return 0;
    }
    if (on_np && S.now.podcast) {             /* an episode playing: its chapters, its speed */
        const player_episode_t *pe = S.player ? player_episode(S.player, NULL, NULL) : NULL;
        if (!pe) return -1;
        if (S.pod_nch && !strcmp(pe->key, S.pod_ch_key)) CTX_ADD(CTX_POD_CHAPTERS);
        CTX_ADD(CTX_POD_SPEED);
        push_from_here(L_CONTEXT, pe->title, 0, 0);
        return 0;
    }
    if (l->kind == L_PODCASTS && !on_np) {    /* Podcasts: check for new episodes (all, or a show's); unsubscribe */
        if (l->sel > S.pod_n) return -1;
        S.pod_ctx = l->sel - 1;
        snprintf(S.pod_ctx_url, sizeof S.pod_ctx_url, "%s", S.pod_ctx >= 0 ? S.pod_shows[S.pod_ctx].url : "");
        S.pod_ctx_key[0] = '\0';
        S.pod_del_armed = 0;
        CTX_ADD(CTX_POD_REFRESH);
        if (S.pod_ctx >= 0) CTX_ADD(CTX_POD_UNSUB);
        push_from_here(L_CONTEXT, S.pod_ctx >= 0 ? S.pod_shows[S.pod_ctx].title : tr("Podcasts"), 0, 0);
        return 0;
    }
    if (l->kind == L_POD_SHOW && !on_np && S.pod_ci >= 0) {   /* an episode: download it or not, played or not */
        S.pod_ctx = S.pod_ne ? l->sel : -1;
        snprintf(S.pod_ctx_key, sizeof S.pod_ctx_key, "%s", S.pod_ctx >= 0 ? S.pod_eps[S.pod_ctx].key : "");
        S.pod_ctx_url[0] = '\0';
        if (S.pod_ctx >= 0) {
            const pod_episode_t *e = &S.pod_eps[S.pod_ctx];
            pod_state_t st;
            pod_state_find(S.pod_st, S.pod_nst, e->key, &st);
            if (S.pod_on_card[S.pod_ctx]) CTX_ADD(CTX_POD_DELETE);
            else if (podsync_download_state(S.pod_shows[S.pod_ci].id, e->key) >= 0) CTX_ADD(CTX_POD_CANCEL);
            else CTX_ADD(CTX_POD_DOWNLOAD);
            CTX_ADD(st.played ? CTX_POD_UNPLAYED : CTX_POD_PLAYED);
        }
        CTX_ADD(CTX_POD_REFRESH);
        push_from_here(L_CONTEXT, S.pod_ctx >= 0 ? S.pod_eps[S.pod_ctx].title : S.pod_shows[S.pod_ci].title, 0, 0);
        return 0;
    }
    if (l->kind == L_THEMES && !on_np) {      /* Settings > Interface > Theme: edit one (a copy, of a built-in one) */
        if (!S.hooks.theme_save || l->sel >= S.n_themes) return -1;
        /* (one with layouts is its designer's look: the editor would change only part of it) */
        if (layout_theme_has_layouts(&S.themes[l->sel])) { ui_toast("This theme's look is set by its designer", 2000); return 0; }
        the_open(l->sel);
        return 0;
    }
    if (l->kind == L_EQ && !on_np) {          /* Settings > Sound > EQ: edit one */
        if (l->sel < 1 || l->sel - 1 >= S.eq_n) return -1;
        eqe_open(S.eq_names[l->sel - 1]);
        return 0;
    }
    /* a Home item: hide it; Songs, Albums: shuffle all of them; any (Settings too), last: Edit home screen */
    if (l->kind == L_HOME && !on_np && l->sel < S.home_n) {
        int h = S.home[l->sel];
        if (h < 0 || h >= H_N) return -1;        /* (the update's and the packs' rows aren't items) */
        g_ctx_home = h;
        if (h == H_SONGS || h == H_ALBUMS) CTX_ADD(h == H_ALBUMS ? CTX_SHUFFLE_ALL_ALBUMS : CTX_SHUFFLE_ALL_SONGS);
        if (h != H_SETTINGS) CTX_ADD(CTX_HOME_HIDE);   /* (Settings stays) */
        CTX_ADD(CTX_HOME_EDIT);
        push_from_here(L_CONTEXT, HOME[h], 0, 1);
        return 0;
    }
    /* the radio: a station of yours, one in the directory, or the one playing */
    const radio_station_t *rs = NULL;
    S.rd_ctx_i = -1;
    if (on_np && S.now.radio) rs = S.player ? player_radio_station(S.player) : NULL;
    else if (!on_np && l->kind == L_RADIO && l->sel >= 1 && l->sel - 1 < S.radio_n) rs = &S.radio[l->sel - 1];
    else if (!on_np && (l->kind == L_RDIR_RESULTS || l->kind == L_RDIR_SEARCH) && l->sel >= 1 && l->sel - 1 < S.rd_n) {
        S.rd_ctx_i = l->sel - 1;
        rs = &S.rd_st[S.rd_ctx_i];
    }
    if (rs) {
        S.rd_ctx = *rs;
        int yours = l->kind == L_RADIO && !on_np;
        if (!yours) {                            /* is it in your list? (as the card has it now) */
            radio_read();
            for (int i = 0; i < S.radio_n && !yours; i++) yours = !strcmp(S.radio[i].url, rs->url);
        }
        if (S.rd_ctx_i >= 0) CTX_ADD(CTX_RADIO_PLAY);
        if (yours && S.hooks.radio_remove) CTX_ADD(CTX_RADIO_REMOVE);
        else if (!yours && S.hooks.radio_add) CTX_ADD(CTX_RADIO_ADD);
        if (!S.ctx_n) return -1;
        S.rd_del_armed = 0;
        push_from_here(L_CONTEXT, S.rd_ctx.name, 0, 0);
        return 0;
    }
    if (on_np && S.now.radio) return -1;
    if (!S.lib) return -1;
    if (on_np) {
        if (!S.now.active) return -1;
        S.ctx_track = S.now.track.id;
    } else if (l->kind == L_QUEUE && l->sel < list_count(l)) {
        S.ctx_qidx = l->sel;
        S.ctx_track = player_order_at(S.player, l->sel);
    } else if (is_track_list(l->kind) && l->sel < l->items.n) {
        S.ctx_track = l->items.ids[l->sel];
        if (l->kind == L_PLAYLIST_TRACKS && library_playlist_writable(S.lib, l->parent)) S.ctx_plpos = l->sel;
    } else if (is_album_list(l->kind) && l->sel < l->items.n) {
        S.ctx_album = l->items.ids[l->sel];
    } else if (l->kind == L_PLAYLISTS && l->sel < l->items.n) {
        S.ctx_playlist = l->items.ids[l->sel];
    } else if ((l->kind == L_ARTISTS || l->kind == L_ALBUM_ARTISTS) && l->sel < l->items.n) {
        S.ctx_artist = l->items.ids[l->sel];
        S.ctx_credited = l->kind == L_ARTISTS;
    } else if (l->kind == L_FOLDER && l->sel < l->items.n && l->items.ids[l->sel] > 0) {
        S.ctx_track = l->items.ids[l->sel];      /* (a song in it) */
    } else if (l->kind == L_FOLDER && l->sel < l->items.n && l->items.ids[l->sel] < 0) {
        S.ctx_group = LIB_FOLDER;                /* a folder in it: its songs, and those of the folders in it */
        S.ctx_group_id = -l->items.ids[l->sel];
        if (library_folder_name(S.lib, S.ctx_group_id, title, sizeof title)) return -1;
    } else if ((l->kind == L_GENRES || l->kind == L_COMPOSERS || l->kind == L_YEARS) && l->sel < l->items.n) {
        S.ctx_group = l->kind == L_GENRES ? LIB_GENRES : l->kind == L_COMPOSERS ? LIB_COMPOSERS : LIB_YEARS;
        S.ctx_group_id = l->items.ids[l->sel];
        if (l->kind == L_YEARS) snprintf(title, sizeof title, "%lld", (long long)S.ctx_group_id);
        else if ((l->kind == L_GENRES ? library_genre_name : library_composer_name)(S.lib, S.ctx_group_id, title, sizeof title))
            return -1;
    } else if (l->kind == L_FAV_MENU && l->sel < S.favm_rows && S.favm_row[l->sel] != FAVM_RADIO) {
        /* a whole kind of favourites: all their songs (the stations have Radio's own menu) */
        static const lib_view_t VIEW[] = {LIB_FAVOURITES, LIB_FAV_ALBUMS, LIB_FAV_ARTISTS, LIB_FAV_PLAYLISTS};
        static const char *const TITLE[] = {"Favourite songs", "Favourite albums", "Favourite artists", "Favourite playlists"};
        S.ctx_group = VIEW[S.favm_row[l->sel]];
        snprintf(title, sizeof title, "%s", tr(TITLE[S.favm_row[l->sel]]));
    } else if (l->kind == L_SEARCH && l->sel >= 1) {
        int64_t rid;                             /* what was found: an artist, an album, a song */
        int kind = search_kind(l->sel - 1, &rid);
        if (rid < 0) return -1;
        if (kind == 0) { S.ctx_artist = rid; S.ctx_credited = 1; }
        else if (kind == 1) S.ctx_album = rid;
        else S.ctx_track = rid;
    } else {
        return -1;
    }

    if (S.ctx_group) {                               /* a genre, a composer, a year, a folder, a kind of favourite: the songs under it */
        ctx_add_play_set(group_several());
    } else if (S.ctx_playlist < 0) {                 /* a smart one: Fathom keeps it */
        snprintf(title, sizeof title, "%s", tr(library_smart_name((int)-S.ctx_playlist)));
        ctx_add_play_set(0);
    } else if (S.ctx_playlist) {
        library_playlist_name(S.lib, S.ctx_playlist, title, sizeof title);
        ctx_add_play_set(0);
        CTX_ADD(library_fav(S.lib, LIB_FAV_PLAYLIST, S.ctx_playlist) ? CTX_FAV_REMOVE : CTX_FAV_ADD);
        if (library_playlist_writable(S.lib, S.ctx_playlist)) { CTX_ADD(CTX_PL_RENAME); CTX_ADD(CTX_PL_DELETE); }
    } else if (S.ctx_track) {
        lib_track_t t;
        if (library_track(S.lib, S.ctx_track, &t)) return -1;
        S.ctx_album = t.album_id;
        S.ctx_artist = t.artist_id;
        snprintf(title, sizeof title, "%.127s", t.title);
        if (S.ctx_qidx >= 0) {
            /* a song to come: played now, moved, taken out; one heard already: played again
             * (its place is past); the one playing: neither */
            int next0 = queue_first_next();
            if (S.ctx_qidx != next0 - 1) CTX_ADD(CTX_Q_PLAY);
            if (S.ctx_qidx >= next0) { CTX_ADD(CTX_Q_MOVE); CTX_ADD(CTX_Q_REMOVE); }
            CTX_ADD(CTX_Q_CLEAR);
        } else if (on_np) {
            CTX_ADD(CTX_SHOW_QUEUE);
            CTX_ADD(CTX_LYRICS);                    /* (near the top here: the song is playing) */
        } else {
            CTX_ADD(CTX_PLAY_NEXT); CTX_ADD(CTX_ADD_QUEUE);
        }
        if (S.ctx_plpos >= 0) { CTX_ADD(CTX_PL_REMOVE); CTX_ADD(CTX_PL_MOVE); }
        else CTX_ADD(CTX_ADD_PLAYLIST);
        if (S.ctx_album && (on_np || !(l->kind == L_TRACKS && l->parent == S.ctx_album)))
            CTX_ADD(CTX_GO_ALBUM);
        if (S.ctx_artist) CTX_ADD(CTX_GO_ARTIST);
        /* (Now Playing: the song, its album or its artist, from a page of their own) */
        CTX_ADD(on_np ? CTX_FAVS : library_favourite(S.lib, S.ctx_track) ? CTX_FAV_REMOVE : CTX_FAV_ADD);
        CTX_ADD(CTX_INFO);
        /* (who the song is by, from a song too, in a list or playing: the owner, 2026-12-15) */
        if (S.ctx_artist && t.artist[0] && !key_is_various(t.artist)) CTX_ADD(CTX_ARTIST_INFO);
        if (S.ctx_album && t.album[0]) CTX_ADD(CTX_ALBUM_INFO);   /* (and about its album, after it) */
        if (!on_np) CTX_ADD(CTX_LYRICS);
        if (S.ctx_album) ctx_add_cover(S.ctx_album);
    } else if (!S.ctx_album) {                      /* an artist: their songs, as an album's */
        if (library_artist_name(S.lib, S.ctx_artist, title, sizeof title)) return -1;
        ctx_add_play_set(albums_several(S.ctx_credited ? LIB_CREDIT_ALBUMS : LIB_ARTIST_ALBUMS, S.ctx_artist));
        CTX_ADD(library_fav(S.lib, LIB_FAV_ARTIST, S.ctx_artist) ? CTX_FAV_REMOVE : CTX_FAV_ADD);
        if (!key_is_various(title)) CTX_ADD(CTX_ARTIST_INFO);   /* (not for "Various Artists": nobody to look up) */
    } else {
        S.ctx_artist = library_album_artist(S.lib, S.ctx_album);
        library_album_name(S.lib, S.ctx_album, title, sizeof title);
        ctx_add_play_set(0);
        CTX_ADD(library_fav(S.lib, LIB_FAV_ALBUM, S.ctx_album) ? CTX_FAV_REMOVE : CTX_FAV_ADD);
        if (S.ctx_artist && !(l->kind == L_ARTIST_ALBUMS && l->parent == S.ctx_artist)) CTX_ADD(CTX_GO_ARTIST);
        {
            char who[128];                          /* (the album's artist, from an album too) */
            if (S.ctx_artist && library_artist_name(S.lib, S.ctx_artist, who, sizeof who) == 0 && who[0] && !key_is_various(who))
                CTX_ADD(CTX_ARTIST_INFO);
        }
        if (title[0]) CTX_ADD(CTX_ALBUM_INFO);      /* (about the album itself) */
        ctx_add_cover(S.ctx_album);
    }
    push_from_here(L_CONTEXT, title, 0, 0);
    return 0;
}

/* The Queue's rows are the player's whole play order: the songs heard already
 * (greyed), the one playing, those to come. The row of the first to come (the
 * one playing is the row before it; nothing cued: 0). */
int queue_first_next(void) { return S.player ? player_order_pos(S.player) + 1 : 0; }

/* The Queue opened: on the song playing, as its first row (what was heard
 * before it is above, a turn of the wheel away) */
void queue_opened(level_t *l)
{
    int at = queue_first_next() - 1;
    S.q_seen = at;
    if (at > 0) l->sel = l->top = at;
}

/* The Queue while the song changes by itself: a selection left on the song
 * playing goes on to the next with it, and the list too if that song was its
 * first row (as it opened) */
void queue_follow(level_t *l)
{
    if (l->kind != L_QUEUE) return;
    int at = queue_first_next() - 1, was = S.q_seen;
    S.q_seen = at;
    if (S.moving || at < 0 || was < 0 || at == was || l->sel != was) return;
    if (l->top == was) l->top = at;
    l->sel = at;
}

/* <Play> on a Queue row: its song played now (one heard already too; the one
 * playing stays as it is), Now Playing shown, and the Queue left on that song
 * as its first row */
void queue_play_row(level_t *l, int row)
{
    if (!S.player) return;
    player_order_jump(S.player, row);
    S.now_playing_view = 1;
    int at = queue_first_next() - 1;
    if (l->kind == L_QUEUE && at >= 0) l->sel = l->top = S.q_seen = at;
}

/* The queue's row a song is on now, looked for from the row it was on: the
 * order changes under a menu opened on a row or a move begun there (a song
 * taken out above it, a shuffle's new order), and they are for the song
 * (-1: no longer in the queue). */
static int queue_row_of(int64_t track, int was)
{
    int n = S.player ? player_order_len(S.player) : 0;
    if (was >= 0 && was < n && player_order_at(S.player, was) == track) return was;
    for (int i = (was < n ? was : n) - 1; i >= 0; i--)        /* (moved up: the nearest above first) */
        if (player_order_at(S.player, i) == track) return i;
    for (int i = was + 1; i < n; i++)
        if (player_order_at(S.player, i) == track) return i;
    return -1;
}

/* A queue's menu acted on: the row of its song now, which the Queue's
 * selection goes to; -1, and said, when the song has left the queue, or, for
 * what only a song to come can have done to it (to_come: moved, taken out),
 * when it is no longer one. */
static int queue_ctx_row(int64_t track, int was, int to_come)
{
    int at = queue_row_of(track, was);
    if (to_come && at < queue_first_next()) at = -1;
    level_t *l = &S.stack[S.depth - 1];
    if (at < 0) ui_toast("No longer in the queue", 1500);
    else if (l->kind == L_QUEUE) l->sel = at;
    return at;
}

/* Moving a queued song with the wheel: the selection stays on it when the
 * order changes (the move ends if it's the one that started playing). */
void queue_move_follow(level_t *l)
{
    if (!S.moving || l->kind != L_QUEUE) return;
    int at = queue_row_of(S.move_track, l->sel);
    if (at < queue_first_next()) S.moving = 0;
    else l->sel = at;
}

/* Rename playlist: its name as the typing screen takes it, 63 bytes of it at
 * most, cut between two letters (a letter of several bytes was cut through,
 * and showed as a broken one). 1 if it was cut. */
int rename_load(int64_t id)
{
    char full[256] = "";
    library_playlist_name(S.lib, id, full, sizeof full);
    snprintf(S.entry, ENTRY_CAP, "%s", full);
    int n = (int)strlen(S.entry), i = entry_before(S.entry, n);   /* its last letter: all of its bytes there? */
    unsigned char c = (unsigned char)S.entry[i];
    int want = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    if (n - i < want) S.entry[i] = '\0';
    return strlen(full) > strlen(S.entry);
}

/* "Go to album", "Go to artist": a list that has it, on its row, a couple of
 * rows from the top (1; 0: the list couldn't open, or hasn't it, and nothing
 * was opened). Its entry, not its inside (the owner, 2026-12-15): there <Menu>
 * is the album's or the artist's own (Play, Shuffle, Add to queue...), which
 * nothing inside it offers, and <Play> opens it. `ui`: the title is the
 * interface's words (a list's name), not a name from the library. */
static int go_to_row(list_kind_t kind, const char *title, int ui, int64_t parent, int64_t id, int from_np)
{
    if (!push_as(kind, title, parent, ui, 0)) return 0;
    level_t *l = &S.stack[S.depth - 1];
    for (int i = 0; i < l->items.n; i++)
        if (l->items.ids[i] == id) {
            l->from_np = from_np;
            l->sel = i;
            l->top = i > 2 ? i - 2 : 0;
            return 1;
        }
    pop_level(0);
    return 0;
}

void run_context(ctx_action_t a)
{
    char msg[160];
    int64_t track = S.ctx_track, album = S.ctx_album, artist = S.ctx_artist;
    int qidx = S.ctx_qidx;
    int from_np = S.stack[S.depth - 1].back_to_np;
    lib_list_t tr;
    switch (a) {
    case CTX_PLAY:
    case CTX_PLAY_NEXT:
    case CTX_ADD_QUEUE: {
        int n = subject_tracks(&tr);
        pop_level(a == CTX_PLAY);
        if (n > 0 && S.player) {
            if (a == CTX_PLAY) { player_play(S.player, tr.ids, tr.n, 0); S.now_playing_view = 1; }
            else {
                if (a == CTX_PLAY_NEXT) player_play_next(S.player, tr.ids, tr.n);
                else player_add_to_queue(S.player, tr.ids, tr.n);
                if (n == 1) snprintf(msg, sizeof msg, a == CTX_PLAY_NEXT ? "Playing next" : "Added to queue");
                else tr_num(msg, sizeof msg, a == CTX_PLAY_NEXT ? "%s songs play next" : "%s songs added to queue", n);
                ui_toast(msg, 1500);
            }
        }
        library_list_free(&tr);
        break;
    }
    case CTX_SHUFFLE_ALL_SONGS:
    case CTX_SHUFFLE_ALL_ALBUMS:                  /* Menu on Home's Songs, Albums: the whole library */
        pop_level(1);
        shuffle_library(a == CTX_SHUFFLE_ALL_ALBUMS);
        break;
    case CTX_SHUFFLE:
    case CTX_SHUFFLE_SONGS:
    case CTX_SHUFFLE_ALBUMS: {                    /* a playlist's songs, an album's, an artist's, a genre's... */
        int pl = S.ctx_playlist != 0;
        int n = pl || S.ctx_group ? subject_tracks(&tr)
              : album ? library_list(S.lib, LIB_ALBUM_TRACKS, album, &tr)
                      : library_artist_tracks(S.lib, artist, S.ctx_credited, &tr);
        pop_level(1);
        /* (Shuffle albums: its albums, each in order; otherwise its songs) */
        if (n > 0 && S.player && player_shuffle_these(S.player, tr.ids, tr.n, a == CTX_SHUFFLE_ALBUMS)) S.now_playing_view = 1;
        else ui_toast("Nothing to shuffle", 1500);
        library_list_free(&tr);
        break;
    }
    case CTX_SHOW_QUEUE:
        pop_level(1);
        if (S.stack[S.depth - 1].kind != L_QUEUE && !push_ui(L_QUEUE, "Queue", 0)) break;   /* (one on top already: that one) */
        S.stack[S.depth - 1].back_to_np = from_np;
        break;
    case CTX_GO_ALBUM: {
        /* Among its artist's albums (the owner, 2026-12-15: not the whole of
         * Albums): the others of theirs are a turn of the wheel away. The
         * album's artist, who has it in their list whoever the song is by
         * (a compilation: "Various Artists"). No artist known: Albums. */
        char who[128];
        int64_t by = library_album_artist(S.lib, album);
        pop_level(1);
        if (!(by && library_artist_name(S.lib, by, who, sizeof who) == 0 &&
              go_to_row(L_ARTIST_ALBUMS, who, 0, by, album, from_np)))
            go_to_row(L_ALBUMS, "Albums", 1, 0, album, from_np);
        break;
    }
    case CTX_GO_ARTIST: {
        /* The list that has them: Album artists for one with albums of their
         * own, Artists for one only credited on songs; one in both goes to
         * Album artists, unless Home shows Artists alone. */
        int own = 0, credited = 0;
        pop_level(1);
        library_artist_counts(S.lib, artist, &own, &credited);
        if (own > 0 && !(credited > 0 && S.home_hidden[H_ALBUM_ARTISTS] && !S.home_hidden[H_ARTISTS]))
            go_to_row(L_ALBUM_ARTISTS, "Album artists", 1, 0, artist, from_np);
        else if (credited > 0) go_to_row(L_ARTISTS, "Artists", 1, 0, artist, from_np);
        break;
    }
    case CTX_INFO:
        pop_level(1);
        if (push_ui(L_INFO, "Info", track)) S.stack[S.depth - 1].back_to_np = from_np;
        break;
    case CTX_LYRICS:
        pop_level(1);
        if (from_np) S.now_playing_view = 1;        /* (under the lyrics, and there when they're put away) */
        lyrics_open(track, from_np);
        break;
    case CTX_ARTIST_INFO: {
        /* From an artist's row: counted as its list counts them (Artists:
         * the albums they're credited on). From a song or an album: by their
         * own albums if they have any, as "Go to artist" finds them.
         * From Now Playing, as "Find cover": back there when it's put away,
         * or at once when it couldn't open; asked to turn Wi-Fi on instead:
         * Now Playing after the answer ("Turn on" opens the page over it). */
        int credited = S.ctx_credited, depth;
        pop_level(1);
        if (track || album) {
            int own = 0, cred = 0;
            library_artist_counts(S.lib, artist, &own, &cred);
            credited = own <= 0;
        }
        depth = S.depth;
        artist_info_open(artist, credited);
        if (from_np && S.depth == depth) S.now_playing_view = 1;
        else if (from_np) S.stack[S.depth - 1].back_to_np = 1;
        break;
    }
    case CTX_AI_AGAIN:
    case CTX_AI_NOT_THIS:                           /* (the page is under the menu) */
        pop_level(1);
        if (S.stack[S.depth - 1].kind == L_ARTIST_INFO) artist_info_again(a == CTX_AI_NOT_THIS);
        break;
    case CTX_ALBUM_INFO: {                          /* (from Now Playing: as Artist info) */
        int depth;
        pop_level(1);
        depth = S.depth;
        album_info_open(album);
        if (from_np && S.depth == depth) S.now_playing_view = 1;
        else if (from_np) S.stack[S.depth - 1].back_to_np = 1;
        break;
    }
    case CTX_FIND_COVER:
    case CTX_FIND_ANOTHER:
        pop_level(1);
        {
            /* From Now Playing, and it couldn't start (no network, no album
             * name to look for): Now Playing again, not the list under it;
             * asked to turn Wi-Fi on instead: Now Playing after the answer. */
            int depth = S.depth;
            cover_find_open(album, from_np);
            if (from_np && S.depth == depth) S.now_playing_view = 1;
            else if (from_np && S.stack[S.depth - 1].kind == L_WIFI_ASK) S.stack[S.depth - 1].back_to_np = 1;
        }
        break;
    case CTX_REMOVE_COVER:
        pop_level(0);
        if (library_remove_found_cover(S.lib, album) == 0) {
            cover_changed(album);
            ui_toast(library_album_cover(S.lib, album) == LIB_COVER_OWN ? "Back to its own cover" : "Cover removed", 1500);
        } else {
            ui_toast("Couldn't remove it", 2000);
        }
        break;
    case CTX_Q_PLAY:
        pop_level(1);
        if (S.player && (qidx = queue_ctx_row(track, qidx, 0)) >= 0) queue_play_row(&S.stack[S.depth - 1], qidx);
        break;
    case CTX_Q_MOVE:
        pop_level(1);
        if (queue_ctx_row(track, qidx, 1) < 0) break;
        S.moving = 1;
        S.move_track = track;
        break;
    case CTX_Q_REMOVE:
        pop_level(1);
        if (S.player && (qidx = queue_ctx_row(track, qidx, 1)) >= 0) player_queue_remove(S.player, qidx - queue_first_next());
        break;
    case CTX_Q_CLEAR:
        if (!press_twice(&S.clear_armed, "Press again to clear the queue")) break;
        pop_level(1);
        if (S.player) player_queue_clear(S.player);
        break;
    case CTX_ADD_PLAYLIST: {
        library_list_free(&S.pick_ids);
        library_list_free(&S.pick_pls);
        subject_tracks(&S.pick_ids);
        pop_level(1);
        /* (the list of playlists still open from the last time, on top: closed;
         * one further down is no longer for these songs: pick_gen) */
        if (S.stack[S.depth - 1].kind == L_PICK_PLAYLIST) pop_level(1);
        lib_list_t all;
        library_list(S.lib, LIB_PLAYLISTS, 0, &all);           /* yours only */
        S.pick_pls.ids = malloc((size_t)(all.n ? all.n : 1) * sizeof *S.pick_pls.ids);
        S.pick_pls.n = 0;
        for (int i = 0; S.pick_pls.ids && i < all.n; i++)
            if (library_playlist_writable(S.lib, all.ids[i])) S.pick_pls.ids[S.pick_pls.n++] = all.ids[i];
        library_list_free(&all);
        if (push_ui(L_PICK_PLAYLIST, "Add to playlist", ++S.pick_gen)) S.stack[S.depth - 1].back_to_np = from_np;
        break;
    }
    case CTX_PL_REMOVE: {
        pop_level(1);
        level_t *l = &S.stack[S.depth - 1];
        int r = l->kind == L_PLAYLIST_TRACKS ? library_playlist_remove_track(S.lib, l->parent, S.ctx_plpos, S.ctx_track) : -1;
        if (r == 1) ui_toast("The playlist changed: nothing removed", 2000);   /* (a scan read it again under the menu) */
        if (r >= 0) playlists_changed();          /* (this list, and the count in Playlists under it) */
        break;
    }
    case CTX_PL_MOVE:
        pop_level(1);
        S.moving = 1;
        break;
    case CTX_HOME_HIDE:                           /* (there's no row left to undo it from: where to, said) */
        pop_level(1);
        home_hide(g_ctx_home);
        ui_toast("Hidden. Settings > Interface > Home screen items shows it again.", 3500);
        break;
    case CTX_HOME_EDIT:
        pop_level(1);
        home_edit_open();
        break;
    case CTX_BT_FORGET:
        if (!press_twice(&S.forget_armed, "Press again to forget this device")) break;
        pop_level(1);
        if (S.hooks.bt_do) S.hooks.bt_do(UI_BT_FORGET, S.ctx_bt);
        break;
    case CTX_SCROB_SIGN_IN:
        pop_level(1);
        scrobble_ok(S.ctx_scrob);
        break;
    case CTX_SCROB_SIGN_OUT:
        if (!press_twice(&S.forget_armed, "Press again to sign out")) break;
        pop_level(1);
        scrobble_sign_out_svc(S.ctx_scrob);
        break;
    case CTX_WIFI_FORGET:
        if (!press_twice(&S.forget_armed, "Press again to forget this network")) break;
        pop_level(1);
        if (S.hooks.wifi_do) S.hooks.wifi_do(UI_WIFI_FORGET, S.ctx_wifi, NULL);
        break;
    case CTX_RADIO_PLAY: {
        int i = S.rd_ctx_i;
        pop_level(1);
        rd_play(S.rd_st, S.rd_meta, S.rd_n, i);
        break;
    }
    case CTX_RADIO_ADD: {
        pop_level(0);
        int r = S.hooks.radio_add ? S.hooks.radio_add(&S.rd_ctx) : -1;
        ui_toast(r == 1 ? "Added to your stations" : r == 0 ? "Already in your stations"
                 : r == -2 ? "Your stations are full: remove one first" : "Couldn't save fathom/radio.txt", 2000);
        radio_read();
        /* (the one playing by itself, its search left: one of theirs from now) */
        if (S.radio_from == -1 && radio_to_yours()) S.radio_from = 0;
        break;
    }
    case CTX_RADIO_REMOVE: {
        if (!press_twice(&S.rd_del_armed, "Press again to remove it")) break;
        pop_level(0);
        int r = S.hooks.radio_remove ? S.hooks.radio_remove(S.rd_ctx.url) : -1;
        ui_toast(r == 0 ? "Removed from your stations" : r == 1 ? "Not in your stations" : "Couldn't save fathom/radio.txt", 2000);
        radio_read();
        level_t *l = &S.stack[S.depth - 1];
        if (l->kind == L_RADIO && !S.now_playing_view) {
            int n = list_count(l);
            if (l->sel >= n) l->sel = n - 1;
        }
        break;
    }
    case CTX_POD_SPEED: pod_speed_next(); break;    /* the next speed; the menu stays (Play again: the next) */
    case CTX_POD_CHAPTERS: {
        int back = S.stack[S.depth - 1].back_to_np;
        pop_level(1);
        if (!push_ui(L_POD_CHAPTERS, "Chapters", 0)) break;
        level_t *c = &S.stack[S.depth - 1];
        c->back_to_np = back;
        int at = pod_chapter_at(S.now.pos_ms);
        c->sel = at >= 0 ? at : 0;
        break;
    }
    case CTX_POD_REFRESH: {
        level_t *under = &S.stack[S.depth - 2];
        const char *url = under->kind == L_POD_SHOW && S.pod_ci >= 0 ? S.pod_shows[S.pod_ci].url
                        : under->kind == L_PODCASTS && S.pod_ctx >= 0 && S.pod_ctx < S.pod_n ? S.pod_shows[S.pod_ctx].url : "";
        char u[512];
        snprintf(u, sizeof u, "%s", url);
        pop_level(1);
        if (!pod_net(WT_NONE)) break;   /* (OK on the row under the menu is something else: nothing kept) */
        podsync_refresh(u);
        ui_toast("Checking for new episodes", 1500);
        break;
    }
    case CTX_POD_UNSUB: {
        if (!press_twice(&S.pod_del_armed, "Press again to unsubscribe (its downloads go too)")) break;
        pop_level(1);
        if (S.pod_ctx < 0 || S.pod_ctx >= S.pod_n) break;
        if (podsync_unsubscribe(S.pod_shows[S.pod_ctx].url) == 0) {
            memmove(&S.pod_shows[S.pod_ctx], &S.pod_shows[S.pod_ctx + 1], (size_t)(S.pod_n - S.pod_ctx - 1) * sizeof S.pod_shows[0]);
            S.pod_n--;
            level_t *l = &S.stack[S.depth - 1];
            if (l->kind == L_PODCASTS && l->sel >= list_count(l)) l->sel = list_count(l) - 1;
            ui_toast("Unsubscribed", 1500);
        }
        break;
    }
    case CTX_POD_DOWNLOAD: case CTX_POD_CANCEL: case CTX_POD_DELETE: case CTX_POD_PLAYED: case CTX_POD_UNPLAYED: {
        pop_level(1);
        if (S.pod_ci < 0 || S.pod_ctx < 0 || S.pod_ctx >= S.pod_ne) break;
        const char *id = S.pod_shows[S.pod_ci].id;
        const pod_episode_t *e = &S.pod_eps[S.pod_ctx];
        if (a == CTX_POD_DOWNLOAD) {
            if (!pod_net(WT_NONE)) break;
            if (podsync_download(id, e) == 0) ui_toast("Downloading", 1500);
        } else if (a == CTX_POD_CANCEL) {
            podsync_cancel_download(id, e->key);
        } else if (a == CTX_POD_DELETE) {
            if (pod_delete_download(pod_dir(), id, e) == 0) {
                ui_toast("Download deleted", 1500);
                S.pod_on_card[S.pod_ctx] = 0;
            } else {
                ui_toast("Couldn't delete the download", 2000);   /* (it is still on the card: its row says so) */
            }
        } else {
            pod_state_t st;
            pod_state_find(S.pod_st, S.pod_nst, e->key, &st);
            st.played = a == CTX_POD_PLAYED;
            st.played_at = st.played ? (int64_t)time(NULL) : 0;
            st.pos_ms = 0;
            /* the one playing: it plays on, and its position saves keep the mark
             * (else the next, within 15 s, undid it); not played: saved again */
            if (!strcmp(S.pod_play.key, e->key) && !strcmp(S.pod_play.id, id)) {
                S.pod_play.marked = st.played;
                if (!st.played) st.pos_ms = S.pod_play.pos;
                S.pod_play.saved = S.pod_play.pos;
            }
            pod_state_put(pod_dir(), id, &st);
            pod_read_episodes();
        }
        break;
    }
    case CTX_PL_RENAME:
        S.rename_id = S.ctx_playlist;
        pop_level(1);                              /* (a level free again: the push below has room) */
        rename_load(S.rename_id);
        rename_open("Rename playlist", NULL, 0, 0);
        break;
    case CTX_PL_DELETE: {
        if (!press_twice(&S.delete_armed, "Press again to delete the playlist")) break;
        int64_t victim = S.ctx_playlist;
        pop_level(1);
        if (library_playlist_delete(S.lib, victim) == 0) {
            playlists_changed();
            ui_toast("Playlist deleted", 1500);
        }
        break;
    }
    case CTX_FAV_ADD:
    case CTX_FAV_REMOVE: {
        int on = a == CTX_FAV_ADD;
        int64_t pl = S.ctx_playlist;
        pop_level(0);
        /* what the menu was on: a song, a playlist, an album, an artist (a song's album and
         * artist are known too: the song first) */
        if (track) {
            library_set_favourite(S.lib, track, on);
            S.fav_gen++;                    /* (Now Playing's heart asks again) */
        } else if (pl > 0) library_set_fav(S.lib, LIB_FAV_PLAYLIST, pl, on);
        else if (album) library_set_fav(S.lib, LIB_FAV_ALBUM, album, on);
        else if (artist) library_set_fav(S.lib, LIB_FAV_ARTIST, artist, on);
        ui_toast(on ? "Added to favourites" : "Removed from favourites", 1500);
        favs_changed();
        break;
    }
    case CTX_FAVS: {                        /* Now Playing: the song, its album, its artist */
        pop_level(0);
        S.npf_n = 0;
        if (track > 0) { S.npf_kind[S.npf_n] = NPF_SONG; S.npf_id[S.npf_n++] = track; }
        if (album > 0) { S.npf_kind[S.npf_n] = NPF_ALBUM; S.npf_id[S.npf_n++] = album; }
        if (artist > 0) { S.npf_kind[S.npf_n] = NPF_ARTIST; S.npf_id[S.npf_n++] = artist; }
        if (S.npf_n) push_from_here(L_NP_FAVS, "Favourites", 0, 1);
        break;
    }
    }
}
