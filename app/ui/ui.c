/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Phase-0 UI skeleton: one list model (28 px header + 5 rows at a 42 px pitch),
 * Now Playing, live theme switching, and motion:
 *   - the selection pill slides between rows and retargets mid-flight,
 *   - rows slide when the list scrolls (one extra row rendered above and below),
 *   - open/back: the new level slides over the old one (snapshot) with parallax,
 *   - Now Playing slides up over the list like a sheet, and back down.
 * Themes with `motion = stepped` move in whole 8 px steps. Animations never
 * block input: every new key retargets from wherever things currently are.
 * Lists come from the music library (row ids only; text per visible row) and
 * Now Playing from the player.
 */
#include "ui/ui_internal.h"
#include "core/thread.h"
#include "core/wifitxt.h"

/* FATHOM_CAPTURE_CHECK set (by hand, in a shell): the screen's snapshots and
 * rows made are timed and checked on stderr. Read once. */
int capture_check(void)
{
    static int on = -1;
    if (on < 0) on = getenv("FATHOM_CAPTURE_CHECK") != NULL;
    return on;
}

/* ---------- menus ---------- */

/* Home: every item, in the default order. Settings > Interface > Home screen items shows, hides and
 * reorders them (settings key home.items: ids in order, "-" before a hidden
 * one); Settings always stays. */
const char *const HOME[] = {"Now playing", "Shuffle all songs", "Search", "Albums", "Artists",
                                   "Album artists", "Songs", "Playlists", "Favourites", "Recently added",
                                   "History", "Radio", "Settings", "Genres", "Composers", "Years", "Folders",
                                   "Podcasts", "Shuffle all albums", "Queue"};
const char *const HOME_ID[] = {"nowplaying", "shuffle", "search", "albums", "artists",
                                      "albumartists", "songs", "playlists", "favourites", "recent",
                                      "history", "radio", "settings", "genres", "composers", "years", "folders",
                                      "podcasts", "shufflealbums", "queue"};
_Static_assert(sizeof HOME / sizeof HOME[0] == H_N, "a name for each Home item");
_Static_assert(sizeof HOME_ID / sizeof HOME_ID[0] == H_N, "an id for each Home item");
/* Hidden until shown in Settings > Interface > Home screen items (fewer people tag them; Shuffle all
 * albums and Queue, added later: an update adds no line to anyone's Home); on a fresh
 * install also Genres and Folders, for a shorter Home (ui_set_new_install) */
int g_new_install;
int home_hidden_by_default(int h)
{
    return h == H_COMPOSERS || h == H_YEARS || h == H_SHUFFLE_ALBUMS || h == H_QUEUE ||
           (g_new_install && (h == H_GENRES || h == H_FOLDERS));
}

void ui_set_new_install(int on) { g_new_install = on; }
static int g_music_missing;
void ui_set_music_missing(int missing) { g_music_missing = missing; }
/* Their icons: Tabler Icons code points (player-play, arrows-shuffle, search,
 * disc, microphone-2, users, music, playlist, heart, clock-plus, history,
 * radio, settings; then category, feather, calendar, folder, the podcast's, Shuffle all albums': the
 * shuffle's arrows from two albums, and Queue's: three lines, the last two short beside a play
 * triangle), and Pixel Pastel's own, drawn on its 10 px grid (pixel_icons.h,
 * from tools/icons/pixel_icons.py), in the same order. */
const uint32_t HOME_ICON[H_N] = {0xed46, 0xf000, 0xeb1c, 0xea90, 0xef2c, 0xebf2,
                                        0xeafc, 0xeec0, 0xeabe, 0xf7c5, 0xebea, 0xef2d, 0xeb20,
                                        0xf1f6, 0xee8b, 0xea53, 0xeaad,    /* category, feather, calendar, folder */
                                        PODCAST_ICON, SHUFFLE_ALBUMS_ICON, QUEUE_ICON};
#include "pixel_icons.h"

/* A password's letters (PASS_CHARS, ui_typing.c) in the groups Menu jumps between: a, A, 0, symbols */
static const int PASS_GROUPS[] = {0, 26, 52, 62};
static const char *const HISTORY[] = {"Recently played", "Most played"};
/* Settings' pages, in the order the owner set (2026-11-23): what's most
 * wanted first. (The Home screen's page is a row of Interface's.) */
static const char *const SETTINGS[] = {"Sound", "Playback", "Interface", "Wi-Fi", "Bluetooth", "Podcasts", "Display",
                                       "Library", "USB connection", "Network drive", "Power", "SSH", "About"};

static const char *const CTX_LABEL[] = {
    "Play", "Play next", "Add to queue", "Show queue", "Go to album", "Go to artist", "Info",
    "Play now", "Move", "Remove from queue", "Clear queue", "Add to favourites", "Remove from favourites",
    "Add to playlist", "Remove from playlist", "Move", "Delete playlist", "Rename playlist",
    "Forget this device", "Forget this network",
    "Play", "Add to your stations", "Remove from your stations",
    "Check for new episodes", "Unsubscribe", "Download", "Cancel download", "Delete download", "Mark as played",
    "Mark as not played", "Chapters", "Speed", "Find cover", "Remove cover", "Find another cover",
    "Shuffle", "Lyrics", "Favourites",
    "Shuffle songs", "Shuffle albums", "Shuffle all songs", "Shuffle all albums", "Hide from Home",
    "Edit home screen", "Artist info", "Album info", "Look up again", "Not the right artist",
    "Sign in again", "Sign out",
};
_Static_assert(sizeof CTX_LABEL / sizeof CTX_LABEL[0] == CTX_SCROB_SIGN_OUT + 1, "a label for each menu action");

/* An action's name in the menu: on a whole kind of favourites (Menu on Home >
 * Favourites' rows), "Play all", "Shuffle all"... */
static const char *ctx_label(ctx_action_t a)
{
    if (S.ctx_group == LIB_FAVOURITES || S.ctx_group == LIB_FAV_ALBUMS || S.ctx_group == LIB_FAV_ARTISTS ||
        S.ctx_group == LIB_FAV_PLAYLISTS)
        switch (a) {
        case CTX_PLAY: return "Play all";
        case CTX_SHUFFLE: return "Shuffle all";
        case CTX_SHUFFLE_SONGS: return "Shuffle all songs";
        case CTX_SHUFFLE_ALBUMS: return "Shuffle all albums";
        case CTX_PLAY_NEXT: return "Play all next";
        case CTX_ADD_QUEUE: return "Add all to queue";
        case CTX_ADD_PLAYLIST: return "Add all to playlist";
        default: break;
        }
    if (a == CTX_AI_NOT_THIS) {                    /* (Album info's menu) */
        int album = 0;
        artist_info_menu(&album);
        if (album) return "Not the right album";
    }
    return CTX_LABEL[a];
}

struct ui_state g_ui;   /* (S: ui_internal.h) */

static const char *const RD_MENU[] = {"Search by name", "Random station", "Popular", "Genres", "Countries"};

int library_backed(list_kind_t k)
{
    return k == L_ALBUMS || k == L_ALBUM_ARTISTS || k == L_ARTIST_ALBUMS || k == L_ARTISTS ||
           k == L_CREDIT_ALBUMS || k == L_CREDIT_TRACKS || k == L_TRACKS || k == L_SONGS ||
           k == L_PLAYLISTS || k == L_PLAYLIST_TRACKS || k == L_FAVOURITES || k == L_RECENT_ADDED ||
           k == L_RECENT_PLAYED || k == L_MOST_PLAYED || k == L_GENRES || k == L_GENRE_ALBUMS ||
           k == L_COMPOSERS || k == L_COMPOSER_ALBUMS || k == L_COMPOSER_TRACKS || k == L_YEARS ||
           k == L_YEAR_ALBUMS || k == L_FOLDER || k == L_SMART_TRACKS;
}

/* Lists of songs (play from the chosen one) and lists of albums (open one). */
int is_track_list(list_kind_t k)
{
    return k == L_TRACKS || k == L_SONGS || k == L_PLAYLIST_TRACKS || k == L_FAVOURITES ||
           k == L_RECENT_PLAYED || k == L_MOST_PLAYED || k == L_CREDIT_TRACKS || k == L_COMPOSER_TRACKS ||
           k == L_SMART_TRACKS;
}

int is_album_list(list_kind_t k)
{
    return k == L_ALBUMS || k == L_ARTIST_ALBUMS || k == L_RECENT_ADDED || k == L_CREDIT_ALBUMS ||
           k == L_GENRE_ALBUMS || k == L_COMPOSER_ALBUMS || k == L_YEAR_ALBUMS;
}

static lib_view_t view_of(list_kind_t k)
{
    switch (k) {
    case L_ALBUMS: return LIB_ALBUMS;
    case L_ALBUM_ARTISTS: return LIB_ALBUM_ARTISTS;
    case L_ARTIST_ALBUMS: return LIB_ARTIST_ALBUMS;
    case L_ARTISTS: return LIB_ARTISTS;
    case L_CREDIT_ALBUMS: return LIB_CREDIT_ALBUMS;
    case L_CREDIT_TRACKS: return LIB_CREDIT_TRACKS;
    case L_TRACKS: return LIB_ALBUM_TRACKS;
    case L_PLAYLISTS: return LIB_PLAYLISTS;
    case L_PLAYLIST_TRACKS: return LIB_PLAYLIST_TRACKS;
    case L_FAVOURITES: return LIB_FAVOURITES;
    case L_RECENT_ADDED: return LIB_RECENT_ADDED;
    case L_RECENT_PLAYED: return LIB_RECENT_PLAYED;
    case L_MOST_PLAYED: return LIB_MOST_PLAYED;
    case L_GENRES: return LIB_GENRES;
    case L_GENRE_ALBUMS: return LIB_GENRE_ALBUMS;
    case L_COMPOSERS: return LIB_COMPOSERS;
    case L_COMPOSER_ALBUMS: return LIB_COMPOSER_ALBUMS;
    case L_COMPOSER_TRACKS: return LIB_COMPOSER_TRACKS;
    case L_YEARS: return LIB_YEARS;
    case L_YEAR_ALBUMS: return LIB_YEAR_ALBUMS;
    case L_FOLDER: return LIB_FOLDER;
    case L_SMART_TRACKS: return LIB_SMART;
    default: return LIB_SONGS;
    }
}

/* A level's list, its favourites alone in Favourites (each kind its own list: a favourite
 * album's songs aren't favourite songs) */
lib_view_t lview(const level_t *l)
{
    if (l->fav) switch (l->kind) {
        case L_ALBUMS: return LIB_FAV_ALBUMS;
        case L_ARTISTS: return LIB_FAV_ARTISTS;
        case L_PLAYLISTS: return LIB_FAV_PLAYLISTS;
        default: break;
    }
    return view_of(l->kind);
}

/* Favourites' rows: songs, albums, artists, playlists, your stations */
static const char *const FAVM_NAME[FAVM_N] = {"Songs", "Albums", "Artists", "Playlists", "Radio stations"};
static const char *const NPF_NAME[3] = {"This song", "This album", "This artist"};
static void favm_load(void);
static void level_load(level_t *l);

/* Settings > Bluetooth: what the platform says now. Read where the page is
 * drawn (render_list) and nowhere else: read at every count of its rows, a
 * key acted on a list newer than the one on the screen. The selection is a
 * device, not a row: it stays on its device when the list comes in another
 * order. (The same for Wi-Fi's networks, below: by row, a search that put
 * the strongest first left the highlight on another network, which <Play>
 * then joined.) */
static void bt_look(void)
{
    char was[sizeof S.stack / sizeof S.stack[0]][18];
    for (int d = 0; d < S.depth; d++) {
        int i = S.stack[d].sel - BT_DEV_ROW;
        snprintf(was[d], sizeof was[d], "%s", S.stack[d].kind == L_BLUETOOTH && i >= 0 && i < S.bt_n ? S.bt[i].addr : "");
    }
    S.bt_n = 0;
    S.bt_on = 0;
    S.bt_busy[0] = '\0';
    if (!S.hooks.bt_state) return;
    S.bt_on = S.hooks.bt_state(S.bt_busy, sizeof S.bt_busy);
    if (S.bt_on && S.hooks.bt_devices) S.bt_n = S.hooks.bt_devices(S.bt, (int)(sizeof S.bt / sizeof S.bt[0]));
    for (int d = 0; d < S.depth; d++)
        for (int i = 0; was[d][0] && i < S.bt_n; i++)
            if (!strcmp(S.bt[i].addr, was[d])) { S.stack[d].sel = BT_DEV_ROW + i; break; }
}

/* Settings > Wi-Fi: what the platform says now. */
static void about_look(void)
{
    if (S.about_at && lv_tick_elaps(S.about_at) < 1000) return;
    S.about_at = lv_tick_get() | 1;
    S.about_n = 0;
    while (S.hooks.about && S.about_n < ABOUT_MAX &&
           S.hooks.about(S.about_n, S.about_lbl[S.about_n], sizeof S.about_lbl[0],
                         S.about_val[S.about_n], sizeof S.about_val[0]) == 0) {
        /* (a value that names a key, the clock's "Not set (Play sets it)": translated here, its key marked) */
        const char *v = tr_keys(S.about_val[S.about_n]);
        if (v != S.about_val[S.about_n]) snprintf(S.about_val[S.about_n], sizeof S.about_val[0], "%s", v);
        S.about_n++;
    }
}

static void wifi_look(void)
{
    char was[sizeof S.stack / sizeof S.stack[0]][33];
    for (int d = 0; d < S.depth; d++) {
        int i = S.stack[d].sel - 3;                  /* (its networks' rows: wifi_row) */
        snprintf(was[d], sizeof was[d], "%s", S.stack[d].kind == L_WIFI && i >= 0 && i < S.wifi_n ? S.wifi[i].ssid : "");
    }
    S.wifi_n = 0;
    S.wifi_on = 0;
    S.wifi_busy[0] = '\0';
    memset(&S.wifi_st, 0, sizeof S.wifi_st);
    if (!S.hooks.wifi_state) return;
    S.wifi_on = S.hooks.wifi_state(S.wifi_busy, sizeof S.wifi_busy, &S.wifi_st);
    if (S.wifi_on && S.hooks.wifi_networks)
        S.wifi_n = S.hooks.wifi_networks(S.wifi, (int)(sizeof S.wifi / sizeof S.wifi[0]));
    /* the one joined is in its row at the top: not again in the list */
    int k = 0;
    for (int i = 0; i < S.wifi_n; i++)
        if (!S.wifi[i].connected && !(S.wifi_st.state == UI_WIFI_CONNECTED && !strcmp(S.wifi[i].ssid, S.wifi_st.ssid)))
            S.wifi[k++] = S.wifi[i];
    S.wifi_n = k;
    for (int d = 0; d < S.depth; d++)
        for (int i = 0; was[d][0] && i < S.wifi_n; i++)
            if (!strcmp(S.wifi[i].ssid, was[d])) { S.stack[d].sel = 3 + i; break; }
}

static void share_look(void)
{
    memset(&S.share, 0, sizeof S.share);
    S.share_on = S.hooks.share_state ? S.hooks.share_state(&S.share) : 0;
}

static void ssh_look(void)
{
    memset(&S.ssh, 0, sizeof S.ssh);
    S.ssh_on = S.hooks.ssh_state ? S.hooks.ssh_state(&S.ssh) : 0;
}

void update_look(void)
{
    memset(&S.upd, 0, sizeof S.upd);
    if (S.hooks.update_state) S.hooks.update_state(&S.upd);
}

void uninstall_look(void)
{
    memset(&S.uni, 0, sizeof S.uni);
    if (S.hooks.uninstall_state) S.hooks.uninstall_state(&S.uni);
}

/* About's Update bootloader row: there only while there is one to install */
static int bootloader_row(void)
{
    return S.hooks.bootloader_ready && S.hooks.bootloader_do && S.hooks.bootloader_ready() ? 1 : 0;
}

int about_row(int i)
{
    if (i < S.about_n) return AB_INFO;
    i -= S.about_n;
    if (S.wn_text[0] && i-- == 0) return AB_WHATSNEW;   /* (a release's: not in builds of my own) */
    if (i-- == 0) return AB_TIPS;                       /* (the welcome's) */
    if (S.hooks.update_do) {
        if (i < 2) return i == 0 ? AB_CHECK : AB_AUTO;
        i -= 2;
    }
    if (bootloader_row() && i-- == 0) return AB_BOOTLOADER;
    if (S.hooks.uninstall_do && i-- == 0) return AB_UNINSTALL;
    return AB_RESET;
}

/* Language packs: the packs, as the device has them now. Asked again only when the
 * device says something changed (ui_packs_changed): Home counting its items asked for
 * every pack's file on the card (a stat each) several times a key and every second. */
void packs_look(void)
{
    g_packs_fresh = 1;
    S.npacks = S.hooks.packs_state ? S.hooks.packs_state(S.packs, UI_MAX_PACKS) : 0;
    if (S.npacks < 0) S.npacks = 0;
    if (S.npacks > UI_MAX_PACKS) S.npacks = UI_MAX_PACKS;
}

/* With two or more packs there that share characters (Japanese and a Chinese,
 * the two Chinese): the one whose shapes are used, for the list's last row,
 * "Chinese characters as". -1: fewer than two, no such row. */
int packs_first(void)
{
    int there = 0, first = -1, marked = -1;
    for (int i = 0; i < S.npacks; i++) {
        if (!S.packs[i].han || S.packs[i].state != UI_PACK_THERE) continue;
        there++;
        if (first < 0) first = i;
        if (S.packs[i].first && marked < 0) marked = i;
    }
    return there < 2 ? -1 : marked >= 0 ? marked : first;
}

static int uninstall_rows(void)
{
    switch (S.uni.state) {
    case UI_UNI_FAILED: return 2;               /* why, look again */
    case UI_UNI_READY: return 2;                /* HiBy's release, uninstall */
    default: return 1;                          /* checking, getting ready... */
    }
}
int uninstall_row(int i)
{
    if (S.uni.state == UI_UNI_FAILED) return i == 0 ? UR_STATUS : UR_LOOK;
    if (S.uni.state == UI_UNI_READY) return i == 0 ? UR_VERSION : UR_GO;
    return S.uni.state == UI_UNI_IDLE ? UR_LOOK : UR_STATUS;
}

int wifi_row(int i, int *net)
{
    *net = -1;
    if (i == 0) return WR_TOGGLE;
    if (i <= 2) return i == 1 ? WR_LINK : WR_SEARCH;
    *net = i - 3;
    return WR_NET;
}

int list_count(const level_t *l)
{
    if (library_backed(l->kind)) return l->items.n;
    switch (l->kind) {
    case L_HOME: home_sync(); return S.home_n;
    case L_UPD_ASK: return 2;                      /* install, ignore */
    case L_HOME_EDIT: return H_N;
    case L_USB_ASK: return 3;
    case L_WIFI_ASK: return 2;
    case L_BT_ASK: return 2;
    case L_BL_ASK: return 2;
    case L_SCROBBLE: return scrobble_count();
    case L_SETTINGS: return (int)(sizeof SETTINGS / sizeof SETTINGS[0]);
    case L_BLUETOOTH: return S.bt_on ? BT_DEV_ROW + S.bt_n : 1;     /* (as last drawn: bt_look) */
    case L_WIFI: return S.wifi_on ? (S.wifi_st.usb ? 2 : 3 + S.wifi_n) : 1;   /* see wifi_row (USB: switch and link) */
    case L_WIFI_PASS: return 1;
    case L_SHARE: share_look(); return !S.share_on ? 1 : S.share.state == UI_SHARE_ON ? 7 : 2;   /* on/off, then how to reach it */
    case L_SSH: ssh_look(); return !S.ssh_on ? 1 : S.ssh.state == UI_SSH_ON ? 6 : 2;
    case L_HISTORY: return (int)(sizeof HISTORY / sizeof HISTORY[0]);
    case L_RADIO: return 1 + (S.radio_n > 0 ? S.radio_n : 0);   /* Find stations, yours */
    case L_RDIR: return RD_MENU_N;
    case L_RDIR_GENRES: return RDIR_N_GENRES;
    case L_RDIR_COUNTRIES: return S.rd_cty_n;
    case L_RDIR_RESULTS: return S.rd_n > 0 ? 1 + S.rd_n : 0;   /* Random station, the stations */
    case L_RDIR_SEARCH:   /* typing; the stations, or a line saying how the search goes */
        return 1 + (S.rd_n > 0 ? S.rd_n : S.rd_job == RD_JOB_LIST || S.rd_state == RD_FAILED || S.rd_n == 0 ? 1 : 0);
    case L_THEMES: return S.n_themes + (S.hooks.theme_save != NULL);   /* the themes, New theme */
    case L_PODCASTS: return 1 + (S.pod_n ? S.pod_n : !S.pod_opml[0]) + (S.pod_opml[0] != '\0');   /* Find podcasts, the shows (or how to add some), Import */
    case L_POD_SHOW: return S.pod_ne > 0 ? S.pod_ne : 1;                /* (or a line saying why there are none) */
    case L_POD_SEARCH: return 1 + (S.pod_nf > 0 ? S.pod_nf : S.pod_search != -1 ? 1 : 0);
    case L_POD_CHAPTERS: return S.pod_nch;
    case L_THEME_EDIT: return the_rows();
    case L_THEME_COLOURS: return TC_N;
    case L_EQ: return 1 + S.eq_n + 1;              /* Off, the profiles, New EQ */
    case L_EQ_EDIT: return 2 + S.eqe.n + (S.eqe.n < EQ_MAX_BANDS) + 1;   /* name, preamp, bands, add, delete */
    case L_EQ_BAND: return 5;                      /* type, frequency, gain, Q, remove */
    case L_QUICK: return quick_n();
    case L_USB: case L_DISPLAY: case L_INTERFACE: case L_SOUND: case L_PLAYBACK: case L_POWER:
    case L_POD_SETTINGS: case L_LIBRARY: case L_DARK_KEYS: return setting_rows(l->kind);
    case L_PACKS: return packs_rows(NULL);
    case L_UNREAD: return S.lib_unread > 0 ? S.lib_unread : 1;
    case L_SIGNAL: {
        int n = 0;
        char a[8], b[8];
        while (S.hooks.signal_path && n < 16 && S.hooks.signal_path(n, a, sizeof a, b, sizeof b) == 0) n++;
        return n;
    }
    case L_ABOUT:
        about_look();
        return S.about_n + (S.wn_text[0] != 0) + 1 + 2 * (S.hooks.update_do != NULL) + bootloader_row() +
               (S.hooks.uninstall_do != NULL) + 1;   /* about_row */
    case L_UNINSTALL: uninstall_look(); return uninstall_rows();
    case L_UPDATE:                                 /* (available: the update, what's new in it if that's known, this version) */
        update_look();
        return S.upd.state == UI_UPD_AVAILABLE ? 2 + (S.upd.notes[0] != 0) : S.upd.state == UI_UPD_FAILED ? 2 : 1;
    case L_BATTERY: return 3;                      /* the graph's range, since full charge, history */
    case L_BAT_SPAN: return 2 + BL_ACTS;            /* on battery, at this rate, each activity */
    case L_BAT_HISTORY: return S.bat.nspans ? S.bat.nspans + 1 : 0;   /* + the average */
    case L_CONTEXT: return S.ctx_n;
    case L_INFO: return INFO_N;
    /* (the whole play order: the songs heard already, the one playing, those to come; a big
     * Shuffle all's order still being made: none yet, and the list says so) */
    case L_QUEUE: return S.player && !player_queue_pending(S.player) ? player_order_len(S.player) : 0;
    case L_PICK_PLAYLIST: return 1 + S.pick_pls.n;   /* "New playlist" + yours */
    case L_FAV_MENU: return S.favm_rows;
    case L_NP_FAVS: return S.npf_n;
    case L_SEARCH: return 1 + S.found.n;
    case L_RENAME: return 1;
    default: return 1;
    }
}

/* (each 1 if the level was opened, 0 if every level is in use: stack_full) */
/* A level titled with a name (an album, an artist, a device) */
int push(list_kind_t kind, const char *title, int64_t parent) { return push_as(kind, title, parent, 0, 0); }
/* A level titled with the UI's own words ("Albums", "Settings"): translated */
int push_ui(list_kind_t kind, const char *title, int64_t parent) { return push_as(kind, title, parent, 1, 0); }
/* Albums, Artists or Playlists: the favourite ones alone (Home > Favourites) */
static int push_fav(list_kind_t kind, const char *title) { return push_as(kind, title, 0, 1, 1); }
static void about_look(void);
static void open_selected(void);

static void info_row(int64_t track, int i, char *main, size_t mn, char *meta, size_t tn)
{
    static const char *const LABEL[INFO_N] = {"Title", "Artist", "Album", "Track", "Format", "Length", "File"};
    snprintf(meta, tn, "%s", tr(LABEL[i]));   /* (the song's own words in main: never translated) */
    lib_track_t t;
    if (!S.lib || library_track(S.lib, track, &t)) { snprintf(main, mn, "-"); return; }
    switch (i) {
    case INFO_TITLE: snprintf(main, mn, "%s", t.title); break;
    case INFO_ARTIST: snprintf(main, mn, "%s", t.artist); break;
    case INFO_ALBUM: snprintf(main, mn, "%s", t.album); break;
    case INFO_TRACK:
        if (t.disc > 1) {
            char d[16], n[16];
            snprintf(d, sizeof d, "%d", t.disc);
            snprintf(n, sizeof n, "%d", t.track);
            tr_fill(main, mn, "Disc %s, track %s", d, n);
        }
        else snprintf(main, mn, "%d", t.track);
        break;
    case INFO_FORMAT:
        if (t.bits == 1) snprintf(main, mn, "%s %.4g MHz", t.codec, t.sample_rate / 1e6);   /* DSD */
        else if (t.bits) snprintf(main, mn, "%s %d-bit %.1f kHz", t.codec, t.bits, t.sample_rate / 1000.0);
        else snprintf(main, mn, "%s %.1f kHz", t.codec, t.sample_rate / 1000.0);
        break;
    case INFO_LENGTH: snprintf(main, mn, "%u:%02u", t.duration_ms / 60000, (t.duration_ms / 1000) % 60); break;
    case INFO_FILE: {
        const char *b = strrchr(t.path, '/'), *sfx = cue_part_suffix(t.path);   /* a CUE track: its file */
        b = b ? b + 1 : t.path;
        snprintf(main, mn, "%.*s", sfx ? (int)(sfx - b) : 255, b);
        break;
    }
    }
}

int ui_test_top(void) { return S.stack[S.depth - 1].top; }
int ui_test_pill_row(void) { return S.stack[S.depth - 1].top + S.pill_target / ROW_PITCH; }
int ui_test_ctx_row(const char *label)
{
    for (int i = 0; S.stack[S.depth - 1].kind == L_CONTEXT && i < S.ctx_n; i++)
        if (!strcmp(ctx_label(S.ctx[i]), label)) return i;
    return -1;
}

/* Favourites' counts, and the kinds that have some, in order (as it opens, and back on it) */
static void favm_load(void)
{
    static const lib_view_t v[4] = {LIB_FAVOURITES, LIB_FAV_ALBUMS, LIB_FAV_ARTISTS, LIB_FAV_PLAYLISTS};
    for (int k = 0; k < 4; k++) S.favm_n[k] = S.lib ? library_count(S.lib, v[k], 0) : 0;
    /* your stations: Radio's own list (adding a station to them is its favourite) */
    S.favm_n[FAVM_RADIO] = radio_fetch(0);
    S.radio_n = S.favm_n[FAVM_RADIO];
    radio_keys();
    S.favm_rows = 0;
    for (int k = 0; k < FAVM_N; k++)
        if (S.favm_n[k] > 0) S.favm_row[S.favm_rows++] = k;
}

/* A favourite added or taken away: every favourites list open in the stack shows it (one
 * further down, under Now Playing's Favourites or a menu, kept its items till reopened),
 * and Favourites' own menu its counts */
void favs_changed(void)
{
    for (int d = 0; d < S.depth; d++) {
        level_t *l = &S.stack[d];
        if (l->kind == L_FAV_MENU) { favm_load(); continue; }
        if (l->kind != L_FAVOURITES && !l->fav) continue;
        library_list_free(&l->items);
        level_load(l);
        if (l->sel >= l->items.n) l->sel = l->items.n ? l->items.n - 1 : 0;
        if (l->top > l->sel) l->top = l->sel;
    }
}

/* ---------- updates (Settings > About > Check for updates) ---------- */

void fmt_mb(char *out, size_t cap, uint64_t bytes) { snprintf(out, cap, "%.1f MB", bytes / 1048576.0); }

/* The running version, short: a development build's "v0.7.0-11-g177904b" as
 * "v0.7.0" (its full name would push the row's text off the screen). */
static void short_version(char *out, size_t cap, const char *v)
{
    size_t n = strcspn(v, "-");
    snprintf(out, cap, "%.*s", (int)n, v);
}

/* Why an update or the uninstall failed, translated: for want of space (how
 * much it needs), or its own message. In a row (row = 1), the number first:
 * the row cut the long form before it ("Not enough space on the card:…") */
static void failure_text(char *out, size_t cap, int need_mb, const char *message, int row)
{
    if (need_mb > 0) tr_num(out, cap, row ? "%s MB more space needed" : "Not enough space on the card: %s MB needed", need_mb);
    else snprintf(out, cap, "%s", tr(message));
}

/* ...and said whole in a toast, where a row cuts it */
void failure_toast(int need_mb, const char *message)
{
    char why[200];
    failure_text(why, sizeof why, need_mb, message, 0);
    ui_toast(why, 3000);
}

static void update_row(int i, char *main, size_t mn, char *meta, size_t tn)
{
    const ui_update_t *u = &S.upd;
    switch (u->state) {
    case UI_UPD_IDLE: snprintf(main, mn, "Check for updates"); break;
    case UI_UPD_CHECKING: snprintf(main, mn, "Checking for updates"); break;
    case UI_UPD_LATEST:
        snprintf(main, mn, "Fathom is up to date");
        short_version(meta, tn, u->current);
        break;
    case UI_UPD_AVAILABLE:
        if (i == 0) { tr_fill(main, mn, "Update to %s", u->latest, NULL); fmt_mb(meta, tn, (uint64_t)u->size); }
        else if (i == 1 && u->notes[0]) snprintf(main, mn, "%s", tr("What's new"));   /* (the release's points: update_ok) */
        else { snprintf(main, mn, "This version"); short_version(meta, tn, u->current); }
        break;
    case UI_UPD_FAILED:
        if (i == 0) failure_text(main, mn, u->need_mb, u->message, 1);
        else snprintf(main, mn, "Try again");
        break;
    default: tr_fill(main, mn, "Updating to %s", u->latest, NULL); break;   /* (under the progress screen) */
    }
}

/* Why Uninstall can't go on, translated: the text, or the space it needs */

/* The packs the library has names for that aren't there: their places among
 * S.packs into at[] (UI_MAX_PACKS); how many. (packs_offered: the same, less
 * those put off: what Home offers.) */
int packs_needed(int *at)
{
    int n = 0;
    for (int i = 0; i < S.npacks; i++)
        if (S.packs[i].songs > 0 && S.packs[i].state != UI_PACK_THERE) {
            if (at) at[n] = i;
            n++;
        }
    return n;
}

/* ...and the one of them being fetched now (its place among S.packs; the last, were there two), -1 if none */
int packs_getting(void)
{
    int at[UI_MAX_PACKS], k = packs_needed(at), getting = -1;
    for (int j = 0; j < k; j++)
        if (S.packs[at[j]].state == UI_PACK_GETTING) getting = at[j];
    return getting;
}

int packs_rows(pack_row_t *r)
{
    pack_row_t own[PACK_ROWS];
    if (!g_packs_fresh) packs_look();
    return packs_rows_now(r ? r : own);
}

/* ...from the packs as last looked at (not asking the device again) */
int packs_rows_now(pack_row_t *r)
{
    int n = 0;
    if (packs_needed(NULL)) r[n++] = (pack_row_t){PR_NEEDED, -1};
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < S.npacks; i++)
            if ((S.packs[i].songs > 0) == (pass == 0)) r[n++] = (pack_row_t){PR_PACK, i};
    if (packs_first() >= 0) r[n++] = (pack_row_t){PR_SHARED, -1};
    if (packs_offered_now(NULL)) r[n++] = (pack_row_t){PR_HIDE, -1};
    return n;
}

/* How far a pack being fetched is: its percentage once its first bytes are
 * here, "Connecting..." until then (the name looked up, the server reached, a
 * try that failed tried again: seconds, and "0%" all that time read as a
 * download that had stalled) */
static void pack_progress_text(const ui_pack_t *p, char *meta, size_t tn)
{
    if (p->percent < 0) snprintf(meta, tn, "%s", tr("Connecting\xE2\x80\xA6"));
    else snprintf(meta, tn, "%d%%", p->percent);
}

/* A row of the page. A pack's: its name; beside it the download's size, how
 * far it is, or that it is there. */
static void packs_row_text(int i, char *main, size_t mn, char *meta, size_t tn)
{
    pack_row_t r[PACK_ROWS];
    int n = packs_rows_now(r);                 /* (as list_count has just looked: the device isn't asked again for each row) */
    if (i < 0 || i >= n) return;
    switch (r[i].kind) {
    case PR_NEEDED: {
        /* what the library needs: how far the pack being fetched is, or how much there is to fetch */
        int at[UI_MAX_PACKS], k = packs_needed(at), getting = packs_getting();
        uint64_t bytes = 0;
        for (int j = 0; j < k; j++)
            if (S.packs[at[j]].bytes > 0) bytes += (uint64_t)S.packs[at[j]].bytes;
        snprintf(main, mn, "%s", tr("Needed by your library"));
        if (getting >= 0) pack_progress_text(&S.packs[getting], meta, tn);
        else fmt_mb(meta, tn, bytes);
        break;
    }
    case PR_SHARED: {
        const ui_pack_t *f = &S.packs[packs_first()];
        snprintf(main, mn, "%s", tr("Chinese characters as"));
        snprintf(meta, tn, "%s", tr(f->brief[0] ? f->brief : f->name));
        break;
    }
    case PR_HIDE: snprintf(main, mn, "%s", tr("Hide from Home")); break;
    default: {
        const ui_pack_t *p = &S.packs[r[i].pack];
        snprintf(main, mn, "%s", tr(p->name));
        switch (p->state) {
        case UI_PACK_GETTING: pack_progress_text(p, meta, tn); break;
        case UI_PACK_THERE: snprintf(meta, tn, "%s", tr("Installed")); break;
        case UI_PACK_FAILED: snprintf(meta, tn, "%s", tr_keys("<Play> tries again")); break;
        default: fmt_mb(meta, tn, (uint64_t)(p->bytes > 0 ? p->bytes : 0)); break;
        }
        break;
    }
    }
}

static void uninstall_row_text(int i, char *main, size_t mn, char *meta, size_t tn)
{
    const ui_uninstall_t *u = &S.uni;
    switch (uninstall_row(i)) {
    case UR_LOOK: snprintf(main, mn, "%s", u->state == UI_UNI_IDLE ? "Look for HiBy's update file" : "Look again"); break;
    case UR_VERSION:
        snprintf(main, mn, "HiBy's update");
        int y, m, d;                               /* its date as About's are written: "11 Nov 2025" (was 2025-11-11) */
        if (sscanf(u->ver, "%4d-%2d-%2d", &y, &m, &d) == 3 && m >= 1 && m <= 12) snprintf(meta, tn, "%d %s %d", d, ui_month(m), y);
        else snprintf(meta, tn, "%s", u->ver);
        break;
    case UR_GO: snprintf(main, mn, "Uninstall Fathom"); break;
    default:
        if (u->state == UI_UNI_FAILED) { failure_text(main, mn, u->need_mb, u->message, 1); break; }
        snprintf(main, mn, "%s", u->state == UI_UNI_CHECKING ? "Checking the update file"
                                 : u->state == UI_UNI_APPLYING ? "Getting the update ready"
                                 : "Ready to uninstall");
        if (u->total && u->state != UI_UNI_PENDING)
            snprintf(meta, tn, "%d%%", (int)(u->done * 100 / u->total));
        break;
    }
}

/* A graph over the top of the list, if the page has one: the list moves down below it */
static void graphs_place(list_kind_t k)
{
    int on = battery_place(k);
    on |= eq_place(k);
    on |= the_place(k);
    S.list_y0 = (on ? BAT_GRAPH_H : 0) + S.geo.top;    /* (below the graph, and the room the list's layout leaves at its top) */
    rows_win_place(k);
    rows_box_place();
}

/* How many rows show below a graph, or without one */
static int rows_shown(list_kind_t k)
{
    if (!((k == L_BATTERY && S.hooks.battery_report) || k == L_EQ_EDIT || k == L_EQ_BAND || is_theme_page(k))) return ROWS;
    /* below the graph: those that fit (the last one's gap may be past the screen's foot: three of Fathom's own) */
    int rows = (AREA_H - BAT_GRAPH_H - S.geo.top - S.geo.bottom + ROW_PITCH - ROW_H) / ROW_PITCH;
    return rows < 1 ? 1 : rows;
}

void battery_load(void)
{
    if (!S.bat_days) S.bat_days = 1;
    memset(&S.bat, 0, sizeof S.bat);
    if (S.hooks.battery_report) S.hooks.battery_report(&S.bat, S.bat_days);
    S.bat_at = lv_tick_get();
    battery_labels();
    if (S.bat_graph) lv_obj_invalidate(S.bat_graph);
}

/* Where the last row list_item wrote ends its title, when the artist follows it in main
 * ("Title · Artist"); 0 when none does: a row may draw that artist apart, as Search's */
size_t g_row_title_len;

void list_item(const level_t *l, int i, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    *playing = 0;
    g_row_title_len = 0;
    main[0] = meta[0] = '\0';
    if (library_backed(l->kind)) {
        int64_t id = l->items.ids[i];
        if (l->kind == L_PLAYLISTS && id < 0) {          /* a smart playlist: its name, how many songs */
            snprintf(main, mn, "%s", tr(library_smart_name((int)-id)));
            snprintf(meta, tn, "%d", S.smart_n[-id < LIB_SMART_N ? -id : 0]);
            return;
        }
        if (S.lib) library_row_split(S.lib, lview(l), id, main, mn, meta, tn, &g_row_title_len);
        if (covers_in(l->kind) && is_album_list(l->kind) &&
            !(album_artists_on() && library_row_shows_artist(lview(l))))
            meta[0] = '\0';   /* (an album's cover takes the year's place; a song keeps its length) */
        if (S.moving && l->kind == L_PLAYLIST_TRACKS && i == l->sel) snprintf(meta, tn, "%s", tr("Moving"));
        if (S.now.active) {
            if (is_track_list(l->kind) || l->kind == L_FOLDER) *playing = id == S.now.track.id;
            else if (is_album_list(l->kind)) *playing = id == S.now.track.album_id;
        }
        return;
    }
    switch (l->kind) {
    case L_HOME:
        if (S.home[i] == H_UPDATE) {
            const char *tag = update_offered();
            snprintf(main, mn, "Update available");
            snprintf(meta, tn, "%s", tag ? tag : "");
            break;
        }
        if (S.home[i] == H_PACKS) { snprintf(main, mn, "%s", tr("Get language packs")); break; }
        snprintf(main, mn, "%s", HOME[S.home[i]]);
        if (S.home[i] == H_NOWPLAYING) *playing = S.now.playing;
        /* (Queue: its name alone. It had the place in the queue beside it, "3/12": the owner's
         * word, 2026-12-12, no numbers there) */
        break;
    case L_UPD_ASK:
        if (i == 0) {
            const char *tag = update_offered();
            snprintf(main, mn, "Install new version");
            snprintf(meta, tn, "%s", tag ? tag : "");
        } else {
            snprintf(main, mn, "Skip this version");
        }
        break;
    case L_USB_ASK:
        snprintf(main, mn, "%s", i == 0 ? "Use as a USB drive" : i == 1 ? "Use as a USB DAC" : "Keep playing");
        break;
    case L_WIFI_ASK:
        snprintf(main, mn, "%s", i == 0 ? "Turn on Wi-Fi" : "Not now");
        break;
    case L_BT_ASK:
        snprintf(main, mn, "%s", tr(i == 0 ? "Forget and pair again" : "Not now"));
        break;
    case L_BL_ASK:
        snprintf(main, mn, "%s", tr(i == 0 ? "Update and restart" : "Not now"));
        break;
    case L_HOME_EDIT: {
        int h = S.home_order[i];
        /* (Shuffle all albums by a shorter name here, as in Menu: Side B's rows cut
         * the whole one; Home's tile keeps it. Translated with the list, ui_text_list) */
        snprintf(main, mn, "%s", h == H_SHUFFLE_ALBUMS ? "Shuffle albums" : HOME[h]);
        snprintf(meta, tn, "%s", S.moving && i == l->sel ? "Moving" : h == H_SETTINGS ? "Always"
                                 : S.home_hidden[h] ? "Hidden" : "Shown");
        break;
    }
    case L_SETTINGS: snprintf(main, mn, "%s", SETTINGS[i]); break;
    case L_BLUETOOTH:
        if (!S.hooks.bt_state) { snprintf(main, mn, "%s", tr("Not available")); break; }
        if (i == 0) {
            snprintf(main, mn, "%s", tr("Bluetooth"));
            snprintf(meta, tn, "%s", tr(S.bt_busy[0] && strcmp(S.bt_busy, "Searching") ? S.bt_busy : S.bt_on ? "On" : "Off"));
        } else if (i == 1) {
            snprintf(main, mn, "%s", tr("Find headphones"));
            if (!strcmp(S.bt_busy, "Searching")) snprintf(meta, tn, "%s", tr("Searching"));
        } else if (i == 2) {                       /* sound quality or reach: the codec's bitrate */
            snprintf(main, mn, "%s", tr("Audio"));
            snprintf(meta, tn, "%s", tr(settings_get_int("bluetooth.range", UI_BT_RANGE_DEFAULT) ? "Longer range" : "Best sound"));
        } else if (i == 3) {                       /* AirPods: a bud out of an ear pauses, or not */
            snprintf(main, mn, "%s", tr("Ear detection"));
            snprintf(meta, tn, "%s", tr(settings_get_int("bluetooth.ear_pause", 1) ? "On" : "Off"));
        } else if (i - BT_DEV_ROW < S.bt_n) {
            const ui_bt_dev_t *d = &S.bt[i - BT_DEV_ROW];
            snprintf(main, mn, "%s", d->name[0] ? d->name : d->addr);
            if (d->connected && d->battery[0]) snprintf(meta, tn, "%s", d->battery);   /* (AirPods: "L:90% R:90%") */
            else snprintf(meta, tn, "%s", tr(d->connected ? "Connected" : d->paired ? "Paired" : "Pair"));
            *playing = d->connected;
        }
        break;
    case L_WIFI:
        if (!S.hooks.wifi_state) { snprintf(main, mn, "%s", tr("Not available")); break; }
        int net, row = wifi_row(i, &net);
        if (row == WR_TOGGLE) {
            snprintf(main, mn, "%s", tr("Wi-Fi"));
            snprintf(meta, tn, "%s", tr(S.wifi_busy[0] && strcmp(S.wifi_busy, "Searching") ? S.wifi_busy : S.wifi_on ? "On" : "Off"));
        } else if (row == WR_LINK) {
            const ui_wifi_status_t *st = &S.wifi_st;
            if (st->state == UI_WIFI_CONNECTED) {
                snprintf(main, mn, "%s", st->ssid);
                snprintf(meta, tn, "%s", st->ip);
                *playing = 1;
            } else {
                snprintf(main, mn, "%s", tr(st->state == UI_WIFI_CONNECTING ? "Connecting" : "Not connected"));
                if (st->state == UI_WIFI_CONNECTING) snprintf(meta, tn, "%.*s", (int)tn - 1, st->ssid);
                else if (st->usb) snprintf(meta, tn, "%s", tr("Connect USB"));
            }
        } else if (row == WR_SEARCH) {
            snprintf(main, mn, "%s", tr("Search again"));
            if (!strcmp(S.wifi_busy, "Searching")) snprintf(meta, tn, "%s", tr("Searching"));
        } else if (net < S.wifi_n) {
            const ui_wifi_net_t *w = &S.wifi[net];
            snprintf(main, mn, "%s", w->ssid);
            const char *sig = w->dbm >= -55 ? "Strong" : w->dbm >= -67 ? "Good" : w->dbm >= -78 ? "Fair" : "Weak";
            if (w->connected) snprintf(meta, tn, "%s", tr("Connected"));
            else if (w->saved) snprintf(meta, tn, "%s", tr("Saved"));
            else if (w->secured == UI_WIFI_WPA3_ONLY) snprintf(meta, tn, "%s", tr("WPA3 only"));
            else if (w->secured) snprintf(meta, tn, "%s", tr(sig));
            else tr_fill(meta, tn, "%s, open", tr(sig), NULL);
            *playing = w->connected;
        }
        break;
    case L_WIFI_PASS: { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); break; }
    case L_SHARE: {
        const ui_share_t *st = &S.share;
        if (!S.hooks.share_state) { snprintf(main, mn, "Not available"); break; }
        if (i == 0) {
            snprintf(main, mn, "Network drive");
            snprintf(meta, tn, "%s", S.share_on && st->state == UI_SHARE_STARTING ? "Starting" : S.share_on ? "On" : "Off");
        } else if (st->state != UI_SHARE_ON) {
            snprintf(main, mn, "%s", st->state == UI_SHARE_FAILED ? "Couldn't start it" : st->usb ? "Connect the USB cable" : "Waiting for Wi-Fi");
        } else if (i == 1) {
            snprintf(main, mn, "Address");
            snprintf(meta, tn, "%s", st->host);
        } else if (i == 2) {
            snprintf(main, mn, "IP address");
            snprintf(meta, tn, "%s", st->ip);
        } else if (i == 3) {
            snprintf(main, mn, "User");
            snprintf(meta, tn, "%s", st->user);
        } else if (i == 4) {
            snprintf(main, mn, "Password");
            snprintf(meta, tn, "%s", st->password);
        } else if (i == 5) {
            snprintf(main, mn, "Certificate");
            snprintf(meta, tn, "%s", st->cert);
        } else {
            snprintf(main, mn, "New password");
        }
        break;
    }
    case L_SSH: {
        const ui_ssh_t *st = &S.ssh;
        if (!S.hooks.ssh_state) { snprintf(main, mn, "Not available"); break; }
        if (i == 0) {
            snprintf(main, mn, "SSH");
            snprintf(meta, tn, "%s", S.ssh_on && st->state == UI_SSH_STARTING ? "Starting" : S.ssh_on ? "On" : "Off");
        } else if (st->state != UI_SSH_ON) {
            snprintf(main, mn, "%s", st->state == UI_SSH_FAILED ? "Couldn't start it" : "Starting");
        } else if (i == 1) {
            snprintf(main, mn, "Over USB");
            snprintf(meta, tn, "%s", st->usb_ip[0] ? st->usb_ip : "Not connected");
        } else if (i == 2) {
            snprintf(main, mn, "Over Wi-Fi");
            snprintf(meta, tn, "%s", st->wifi_ip[0] ? st->wifi_ip : "Not connected");
        } else if (i == 3) {
            snprintf(main, mn, "User");
            snprintf(meta, tn, "root");
        } else if (i == 4) {
            snprintf(main, mn, "Password");
            snprintf(meta, tn, "%s", st->password);
        } else {
            snprintf(main, mn, "New password");
        }
        break;
    }
    case L_HISTORY: snprintf(main, mn, "%s", HISTORY[i]); break;
    case L_RADIO:
        if (i == 0) { snprintf(main, mn, "%s", tr("Find stations")); break; }
        snprintf(main, mn, "%s", S.radio[i - 1].name);
        if (rd_on_air(&S.radio[i - 1])) {
            *playing = 1;
            snprintf(meta, tn, "%s", tr(S.now.connecting ? "Connecting" : "Playing"));
        }
        break;
    case L_RDIR:
        if (i == RD_MENU_RANDOM) {
            rd_random_row(main, mn);
            if (S.rd_job == RD_JOB_RANDOM && S.rd_job_depth == S.depth) snprintf(meta, tn, "Searching");
        } else {
            snprintf(main, mn, "%s", RD_MENU[i]);
        }
        break;
    case L_RDIR_GENRES: snprintf(main, mn, "%s", RDIR_GENRES[i]); break;
    case L_RDIR_COUNTRIES:
        if (i < S.rd_cty_n) {
            snprintf(main, mn, "%s", S.rd_cty[i].name);
            snprintf(meta, tn, "%d", S.rd_cty[i].count);
        }
        break;
    case L_RDIR_RESULTS:
    case L_RDIR_SEARCH: {
        int r = i - 1;
        if (l->kind == L_RDIR_SEARCH && i == 0) { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); break; }
        if (l->kind == L_RDIR_RESULTS && i == 0) {
            rd_random_row(main, mn);
            if (S.rd_job == RD_JOB_RANDOM && S.rd_job_depth == S.depth) snprintf(meta, tn, "%s", tr("Searching"));
            break;
        }
        if (r < 0 || r >= S.rd_n) {   /* Search: how it goes */
            snprintf(main, mn, "%s", tr_keys(S.rd_job == RD_JOB_LIST ? "Searching\xE2\x80\xA6"
                                             : S.rd_state == RD_FAILED ? S.rd_msg : "No stations found"));
            break;
        }
        snprintf(main, mn, "%s", S.rd_st[r].name);
        snprintf(meta, tn, "%s", S.rd_meta[r].detail);
        *playing = rd_on_air(&S.rd_st[r]);
        break;
    }
    case SETTING_PAGES:
        setting_row(setting_at(l, i), S.editing && i == l->sel, main, mn, meta, tn);
        break;
    case L_SIGNAL: if (S.hooks.signal_path) S.hooks.signal_path(i, main, mn, meta, tn); break;
    case L_UNREAD: unread_row(i, main, mn); break;
    case L_SCROBBLE: scrobble_row(i, main, mn, meta, tn); break;
    case L_ABOUT:
        switch (about_row(i)) {
        case AB_RESET: snprintf(main, mn, "Reset all settings"); break;
        case AB_WHATSNEW:
            snprintf(main, mn, "%s", tr("What's new"));
            snprintf(meta, tn, "%s", S.wn_ver);
            break;
        case AB_TIPS: snprintf(main, mn, "%s", tr("Tips")); break;
        case AB_UNINSTALL: snprintf(main, mn, "Uninstall Fathom"); break;
        case AB_BOOTLOADER: snprintf(main, mn, "Update bootloader"); break;
        case AB_AUTO:
            snprintf(main, mn, "Check automatically");
            snprintf(meta, tn, "%s", on_off(settings_get_int("update.auto", UI_UPDATE_AUTO_DEFAULT)));
            break;
        case AB_CHECK: {
            const char *found = settings_get("update.found", "");   /* (the device's: newer than this one) */
            snprintf(main, mn, "%s", found[0] ? "Update available" : "Check for updates");
            snprintf(meta, tn, "%s", found);
            break;
        }
        default:
            snprintf(main, mn, "%s", S.about_lbl[i]);
            snprintf(meta, tn, "%s", S.about_val[i]);
            break;
        }
        break;
    case L_UPDATE: update_row(i, main, mn, meta, tn); break;
    case L_UNINSTALL: uninstall_row_text(i, main, mn, meta, tn); break;
    case L_PACKS: packs_row_text(i, main, mn, meta, tn); break;
    case L_BATTERY: case L_BAT_SPAN: case L_BAT_HISTORY: battery_row(l->kind, i, main, mn, meta, tn); break;
    case L_CONTEXT:
        snprintf(main, mn, "%s", ctx_label(S.ctx[i]));
        if (S.ctx[i] == CTX_POD_SPEED && S.player) pod_speed_text(player_speed(S.player), meta, tn);
        break;
    case L_INFO: info_row(l->parent, i, main, mn, meta, tn); break;
    case L_SEARCH:
    case L_RENAME:
        if (i == 0) { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); }
        else search_row(i - 1, main, mn, meta, tn);
        break;
    case L_FAV_MENU: {
        int k = S.favm_row[i];
        snprintf(main, mn, "%s", tr(FAVM_NAME[k]));
        snprintf(meta, tn, "%d", S.favm_n[k]);
        break;
    }
    case L_NP_FAVS: {
        int k = S.npf_kind[i];
        int64_t id = S.npf_id[i];
        int on = !S.lib ? 0 : k == NPF_SONG ? library_favourite(S.lib, id) > 0
               : library_fav(S.lib, k == NPF_ALBUM ? LIB_FAV_ALBUM : LIB_FAV_ARTIST, id);
        snprintf(main, mn, "%s", tr(NPF_NAME[k]));
        if (on) snprintf(meta, tn, "%s", tr("Favourite"));
        break;
    }
    case L_PICK_PLAYLIST:
        if (i == 0) snprintf(main, mn, "%s", tr("New playlist"));
        else if (S.lib) library_row(S.lib, LIB_PLAYLISTS, S.pick_pls.ids[i - 1], main, mn, meta, tn);
        break;
    case L_QUEUE: {
        int64_t id = S.player ? player_order_at(S.player, i) : -1;
        if (S.lib && id >= 0) library_row_split(S.lib, LIB_PLAYLIST_TRACKS, id, main, mn, meta, tn, &g_row_title_len);
        if (S.moving && i == l->sel) snprintf(meta, tn, "%s", tr("Moving"));
        /* (the mark by its place, not its id: a song that is in the queue twice plays once at a
         * time; the radio or an episode over the queue: nothing of it is playing) */
        *playing = S.now.active && !S.now.radio && !S.now.podcast && i == player_order_pos(S.player);
        break;
    }
    case L_EQ:
        if (i == 0) {
            snprintf(main, mn, "%s", tr("Off"));
            snprintf(meta, tn, "%s", tr("Bit-perfect"));
            *playing = !S.eq_name[0];
        } else if (i - 1 < S.eq_n) {
            snprintf(main, mn, "%s", S.eq_names[i - 1]);
            *playing = !strcmp(S.eq_names[i - 1], S.eq_name);
        } else {
            snprintf(main, mn, "%s", tr("New EQ"));
        }
        break;
    case L_EQ_EDIT: eqe_row(i, main, mn, meta, tn); break;
    case L_EQ_BAND: eqe_band_row((int)l->parent, i, main, mn, meta, tn); break;
    case L_PODCASTS: pod_shows_row(i, main, mn, meta, tn, playing); break;
    case L_POD_SHOW: pod_episode_row(i, main, mn, meta, tn, playing); break;
    case L_POD_CHAPTERS:
        if (i < S.pod_nch) {
            if (S.pod_ch[i].title[0]) snprintf(main, mn, "%s", S.pod_ch[i].title);
            else tr_num(main, mn, "Chapter %s", i + 1);
            fmt_time(meta, tn, (int)(S.pod_ch[i].start_ms / 1000), 0);
            *playing = i == pod_chapter_at(S.now.pos_ms);
        }
        break;
    case L_POD_SEARCH:
        if (i == 0) { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); }
        else pod_found_row(i - 1, main, mn, meta, tn, playing);
        break;
    case L_THEME_EDIT: the_row(i, main, mn, meta, tn); break;
    case L_THEME_COLOURS: the_colour_row(i, main, mn, meta, tn); break;
    case L_THEMES:
        if (i >= S.n_themes) { snprintf(main, mn, "%s", tr("New basic theme")); break; }   /* (the editor: colours, shapes, font; layouts are written by hand) */
        snprintf(main, mn, "%s", S.themes[i].name);
        if (S.themes[i].status == THEME_ERROR) snprintf(meta, tn, "%s", tr("can't load"));
        else if (S.themes[i].status == THEME_WARN) snprintf(meta, tn, "%s", tr("Has warnings"));
        else if (i == 0) snprintf(meta, tn, "%s", tr("Default"));
        *playing = i == S.cur_theme;
        break;
    default: snprintf(main, mn, "%s", tr("-")); break;
    }
}

/* ---------- styling ---------- */

/* A one-line label in a box of height h, its capitals centred: fonts' line
 * heights differ a lot (Ark Pixel's has room above and below the letters), so
 * the box follows the letters, not the line, and fits between the lines
 * around it whatever the font. */
#define NP_ALBUM_Y 98      /* Find cover: the line under the artist, where Now Playing has the album */
/* Where a font's capitals start below the top of its line, and how tall they are. */
const char *ui_test_empty(void)   /* (the open list's message when it has no rows; NULL: none shows) */
{
    return S.empty && !lv_obj_has_flag(S.empty, LV_OBJ_FLAG_HIDDEN) ? lv_label_get_text(S.empty) : NULL;
}

int ui_test_row(const char *text)
{
    const level_t *l = &S.stack[S.depth - 1];
    for (int i = 0, n = list_count(l); i < n; i++) {
        char main[256] = "", meta[128] = "";
        int playing = 0;
        list_item(l, i, main, sizeof main, meta, sizeof meta, &playing);
        if (!strcmp(main, text)) return i;
    }
    return -1;
}

const char *ui_test_row_meta(int i)
{
    static char meta[128];
    const level_t *l = &S.stack[S.depth - 1];
    char main[256] = "";
    int playing = 0;
    meta[0] = '\0';
    if (i >= 0 && i < list_count(l)) list_item(l, i, main, sizeof main, meta, sizeof meta, &playing);
    return meta;
}

int ui_test_points(void) { return S.wn_ov ? S.wn_n : -1; }

/* A shown label under o that names a key with its brackets ("<Play>"): the text, or NULL */
static const char *raw_key_under(lv_obj_t *o)
{
    static const char *const raw[] = {"<Play>", "<Back>", "<Menu>", "<Prev>", "<Next>", "<Power>"};
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char *t = lv_label_get_text(o);
        for (size_t i = 0; t && i < sizeof raw / sizeof raw[0]; i++)
            if (strstr(t, raw[i])) return t;
    }
    for (uint32_t i = 0, n = lv_obj_get_child_count(o); i < n; i++) {
        const char *t = raw_key_under(lv_obj_get_child(o, (int32_t)i));
        if (t) return t;
    }
    return NULL;
}

const char *ui_test_raw_key(void)
{
    const char *t = raw_key_under(lv_screen_active());
    return t ? t : raw_key_under(lv_layer_top());
}

int ui_test_row_dim(int i)
{
    const level_t *l = &S.stack[S.depth - 1];
    int j = i - l->top + 1;
    return j >= 0 && j < SLOTS && S.slot_shown[j] && lv_obj_get_style_opa(S.row[j], 0) < LV_OPA_COVER;
}

/* (how see-through row i is, 255 = not at all; -1: not on screen) */
int ui_test_row_opa_at(int i)
{
    const level_t *l = &S.stack[S.depth - 1];
    int j = i - l->top + 1;
    return j >= 0 && j < SLOTS && S.slot_shown[j] ? (int)lv_obj_get_style_opa(S.row[j], 0) : -1;
}

int ui_test_row_arrow(int i)
{
    const level_t *l = &S.stack[S.depth - 1];
    return i >= 0 && i < list_count(l) && row_opens(l, i);
}

void cap_metrics(const lv_font_t *f, int *cap_top, int *cap_h)
{
    lv_font_glyph_dsc_t g;
    int lh = lv_font_get_line_height(f);
    *cap_h = lh * 2 / 3;
    *cap_top = (lh - *cap_h) / 2;
    if (lv_font_get_glyph_dsc(f, &g, 'F', 0) && g.box_h > 0) {
        *cap_h = g.box_h;
        *cap_top = lh - f->base_line - (g.ofs_y + g.box_h);
    }
}

/* The lists' layout (ui/layout.h): how many rows a screen has, and what a
 * row's own parts and the selection look like. The theme's own, if its folder
 * has a list.layout that can be used (and a home.layout, for Home's rows
 * alone; albums.layout ... for a kind of list's: g_kind_layout, made only for
 * a theme that has them); else Fathom's. g_look: the one the rows are made for now. */
layout_t g_list_layout, g_home_layout;
static layout_t *g_kind_layout[LAYOUT_N];   /* [LAYOUT_ALBUMS ...]: NULL, list.layout's */
int g_home_own;
const layout_t *g_look = &g_list_layout;
const lv_font_t *g_row_font, *g_row_vfont;   /* a row's name, and what is at its right */
const lv_font_t *g_row_bfont;                  /* ...a selected row's name ([selection] bold, size; NULL: as the others) */

/* A screen's layout in the theme in use: its folder's, if it has one that can
 * be used. The folder is checked once for the theme's screens (each was
 * checked whole, every file and picture, for each screen made: five times a
 * theme applied, the contrasts worked out each time in soft floating point). */
static const layout_report_t *theme_report(void)
{
    static layout_report_t rep;
    static const theme_t *rep_theme;
    static int rep_gen = -1;
    static char rep_dir[300];
    const char *dir = theme_folder(T());
    if (!dir) return NULL;
    if (rep_theme != T() || rep_gen != S.theme_gen || strcmp(rep_dir, dir)) {
        layout_check_theme(dir, T(), &rep, NULL, 0);
        rep_theme = T();
        rep_gen = S.theme_gen;
        snprintf(rep_dir, sizeof rep_dir, "%s", dir);
    }
    return &rep;
}

static int theme_layout(layout_screen_t screen, layout_t *l)
{
    const layout_report_t *rep = theme_report();
    return rep ? layout_load_checked(theme_folder(T()), screen, rep, l) : -1;
}

/* The header's place and size, in the theme in use: its header.layout's ([screen] height, place,
 * show), if it has one that is used; else the standard 28 px at the top. Every screen's area is
 * what it leaves (AREA_Y, AREA_H): Fathom's own layouts are read for it too (layout_use_header),
 * and the parts that are always there placed in it. Before the layouts are read (apply_theme). */
static void geo_set(void)
{
    const layout_report_t *rep = theme_report();
    layout_header_t h = rep ? rep->header : LAYOUT_HEADER_STD;
    layout_use_header(h);
    S.hdr_none = h.off;
    S.hdr_h = h.h;
    S.hdr_y = h.bottom ? UI_H - h.h : 0;
    S.area_y = layout_area_y();
    S.area_h = layout_area_h();
    if (!S.header) return;                     /* (the parts below: made at ui_init, placed here again) */
    lv_obj_set_pos(S.header, 0, HDR_Y);
    lv_obj_set_size(S.header, UI_W, HDR_H);
    lv_obj_set_pos(S.list, 0, AREA_Y);
    lv_obj_set_size(S.list, UI_W, AREA_H);
    lv_obj_set_height(S.rows_win, AREA_H);
    lv_obj_set_height(S.flow, AREA_H);
    lv_obj_set_y(S.flow_track, AREA_H - 8);
    lv_obj_set_pos(S.cf, 0, AREA_Y);
    lv_obj_set_size(S.cf, UI_W, AREA_H);
    lv_obj_set_y(S.cf_hint, AREA_H - 30);
    lv_obj_set_pos(S.ai, 0, AREA_Y);
    lv_obj_set_size(S.ai, UI_W, AREA_H);
    lv_obj_set_y(S.ai_hint, AREA_H - 30);
}

/* The theme's own layout of this screen, else Fathom's: 1 if it is the theme's. (Fathom's own
 * parse: the tests hold them readable, so a mistake there is said, not passed over.) */
int screen_layout(layout_screen_t screen, layout_t *l, const char *whose)
{
    char err[512];
    if (theme_layout(screen, l) == 0) return 1;
    if (layout_parse(layout_builtin(screen), screen, l, err, sizeof err)) fprintf(stderr, "%s own layout: %s", whose, err);
    return 0;
}

static void lists_load(void)
{
    screen_layout(LAYOUT_LIST, &g_list_layout, "the lists'");
    g_home_own = theme_layout(LAYOUT_HOME, &g_home_layout) == 0;
    for (int s = LAYOUT_ALBUMS; s < LAYOUT_N; s++) {
        layout_t *l = g_kind_layout[s] ? g_kind_layout[s] : calloc(1, sizeof *l);   /* (zeroed: layout_parse) */
        if (l && theme_layout((layout_screen_t)s, l) == 0) { g_kind_layout[s] = l; continue; }
        if (g_look == l) g_look = &g_list_layout;       /* (made again for the shown list's at once: look_set) */
        if (l) layout_release(l);
        free(l);
        g_kind_layout[s] = NULL;
    }
}

/* Which of a theme's list layouts a kind of list takes (list.layout's, unless the theme has that one):
 * albums.layout every list of albums; songs.layout every list of songs, the queue, a show's episodes and
 * its chapters; artists.layout the lists of names that open more (artists, genres, composers, years,
 * folders, playlists); stations.layout Radio and Podcasts and what their searches find; settings.layout
 * Settings and its pages, the menus, the questions, a song's Info, Search and the typing rows. The rest
 * (History's choices, Find stations' menus, Find cover) list.layout. */
static layout_screen_t kind_screen(list_kind_t k)
{
    if (is_album_list(k)) return LAYOUT_ALBUMS;
    if (is_track_list(k) || k == L_QUEUE || k == L_POD_SHOW || k == L_POD_CHAPTERS) return LAYOUT_SONGS;
    switch (k) {
    case L_ARTISTS: case L_ALBUM_ARTISTS: case L_GENRES: case L_COMPOSERS: case L_YEARS: case L_FOLDER: case L_PLAYLISTS:
        return LAYOUT_ARTISTS;
    case L_RADIO: case L_PODCASTS: case L_RDIR_RESULTS: case L_POD_SEARCH:
        return LAYOUT_STATIONS;
    case L_HOME_EDIT: case L_SETTINGS: case L_INTERFACE: case L_THEMES: case L_QUICK: case L_DISPLAY: case L_SOUND: case L_EQ:
    case L_EQ_EDIT: case L_EQ_BAND: case L_THEME_EDIT: case L_THEME_COLOURS: case L_BLUETOOTH: case L_WIFI: case L_WIFI_PASS:
    case L_SHARE: case L_SSH: case L_USB: case L_PLAYBACK: case L_POD_SETTINGS: case L_POWER: case L_LIBRARY: case L_ABOUT:
    case L_SIGNAL: case L_CONTEXT: case L_INFO: case L_PICK_PLAYLIST: case L_SEARCH: case L_RENAME: case L_USB_ASK:
    case L_WIFI_ASK: case L_UPDATE: case L_BATTERY: case L_BAT_SPAN: case L_BAT_HISTORY: case L_UNINSTALL: case L_PACKS:
    case L_UPD_ASK: case L_UNREAD: case L_DARK_KEYS: case L_BT_ASK: case L_BL_ASK: case L_SCROBBLE:
        return LAYOUT_SETTINGS;
    default:
        return LAYOUT_LIST;
    }
}

/* (a tiled Home has no rows: the lists' stay made while it shows; the albums' grid neither) */
const layout_t *look_of(list_kind_t k)
{
    if (k == L_HOME) return g_home_own && !g_home_layout.list.tiles ? &g_home_layout : &g_list_layout;
    layout_screen_t s = kind_screen(k);
    return s >= LAYOUT_ALBUMS && g_kind_layout[s] && !g_kind_layout[s]->list.tiles ? g_kind_layout[s] : &g_list_layout;
}

/* The theme's albums.layout, if it lays the albums out as a grid ([list] tiles = 2, 3 or 4; ui_grid.c) */
const layout_t *grid_layout(void)
{
    const layout_t *l = g_kind_layout[LAYOUT_ALBUMS];
    return l && l->list.tiles ? l : NULL;
}

/* The list's measures from its layout: the rows are then made for them (rows_build) */
/* The pictures in a list's rows (albums' covers, shows', stations'): 34 px,
 * the size the library keeps them at, or the layout's own ([list] cover, 20
 * to 72); in lower rows, shrunk to fit them with a pixel above and below,
 * down to 20 px; none in rows lower still (layout_cover_px). */
int cov_px(void)
{
    return g_look->list.no_covers ? 0 : layout_cover_px(g_look->list.cover, ROW_H);   /* ([list] cover = no: none) */
}

/* Their corners: the layout's own ([list] cover_radius: px, 0 square, a disc at half the
 * picture or more), or -1: the theme's (rounded with round corners, square with square) */
int cov_radius(void)
{
    return g_look->list.cover_radius ? g_look->list.cover_radius - 1 : -1;
}

void look_set(const layout_t *l)
{
    int w, h;
    layout_cell(l, &w, &h);
    g_look = l;
    S.geo.rows = l->list.rows;
    S.geo.pitch = h;
    S.geo.row_h = h - l->list.gap;
    S.geo.margin = l->list.margin_l;
    S.geo.margin_r = l->list.margin_r;
    S.list_y0 += l->list.top - S.geo.top;       /* (the rows start below it; a graph's room, if there is one, kept) */
    S.geo.top = l->list.top;
    S.geo.bottom = l->list.bottom;              /* (the footer's room, under the rows) */
    if (S.cov_size != cov_px()) {
        /* the rows' pictures at another size: given back, made again for the new rows (their
         * memory is for the rows as they were: shaped here for as many rows as there are now,
         * a Home of 6 rows after lists of 4 wrote past it) */
        covers_free();
        S.cov_size = cov_px();
    }
    else if (S.cov_radius != cov_radius()) covers_shape();   /* (as large, with other corners: a list after another's) */
}

static void apply_theme(void)
{
    const theme_t *t = T();
    /* (how long each part takes, logged when the whole takes a while: a theme's own fonts and
     * pictures are read here) */
    long tt[8];
    int nt = 0;
    tt[nt++] = (long)clock_us();
    covers_reset(0);                       /* (the no-cover square takes the theme's colour) */
    ui_font_pairs_trim();                  /* (the last theme's fonts' pairs: kept for the session with them, else) */
    covers_shape();                        /* (and the pictures in lists its corners) */
    S.f = &S.fonts[0];
    for (int i = 0; i < S.n_fonts; i++)
        if (!strcmp(S.fonts[i].family, t->font)) S.f = &S.fonts[i];
    if (S.hooks.fonts) {
        const ui_fonts_t *own = S.hooks.fonts(t);
        if (own) S.f = own;
    }
    tt[nt++] = (long)clock_us();           /* (1: the fonts) */

    S.theme_gen++;
    fill(S.scr, t->bg);
    lv_label_set_mark_color(C(theme_key_color(t)));   /* a key's name in a hint (tr_keys): the accent */
    geo_set();                             /* the header's place and size: every screen's area is what it leaves */
    lists_load();                          /* the lists: their layout, in this theme, */
    look_set(look_of(S.stack[S.depth > 0 ? S.depth - 1 : 0].kind));   /* ...the shown list's */
    hdr_build();                           /* the header: its layout, in this theme */
    foot_build();                          /* ...and the footer, if it has one */
    tt[nt++] = (long)clock_us();           /* (2: the lists' layout, the header and footer) */

    rows_build();                          /* the lists' rows, in this theme */
    rows_ahead_arm();                      /* (...and the other layout's, made ahead once nothing is pressed) */
    tiles_build();                         /* ...and Home's tiles, if its layout has them */
    grid_drop();                           /* ...and the albums' grid made again when it shows */
    int radius = t->corner == THEME_CORNER_ROUND && !t->selection_bar ? t->radius : 0;
    tt[nt++] = (long)clock_us();           /* (3: the rows and tiles) */

    np_build();                            /* Now Playing: its layout, in this theme */
    /* (a line of the lyrics, if a layout in use shows one: followed) */
    lyric_line_want(layout_names_lyric(&g_np_layout) || layout_names_lyric(&g_hdr_layout) ||
                    (S.foot_on && layout_names_lyric(&g_foot_layout)));
    tt[nt++] = (long)clock_us();           /* (4: Now Playing) */
    hdr_place();                           /* ...on the whole screen, or under the header */
    style_label(S.empty, S.f->body, t->text_muted);

    /* Albums as cover flow */
    fill(S.flow, t->bg);
    style_label(S.flow_title, S.f->body, t->text);
    style_label(S.flow_by, VALUE_FONT, t->text_muted);
    {
        /* Under the covers: the album's name, who it is by, and the letters
         * (or the line for where in the list). Three lines of a tall font
         * (Pixel Pastel's) are more than the room there is: the first goes up
         * a little, the last may lose the foot of its line (capitals have
         * none), and the lines close up by the rest. */
        int lb = lv_font_get_line_height(S.f->body), lv = lv_font_get_line_height(VALUE_FONT), lm = lv_font_get_line_height(S.f->meta);
        int room = AREA_H - (FLOW_H - 2), over = lb + 1 + lv + lm > room ? lb + 1 + lv + lm - room : 0;
        int up = over > 3 ? 3 : over, spill = over - up > 3 ? 3 : over - up, close = (over - up - spill + 1) / 2;
        int ty = FLOW_H - 2 - up, by = ty + lb + 1 - close, ay = by + lv - close;
        lv_obj_set_y(S.flow_title, ty);
        lv_obj_set_y(S.flow_by, by);
        /* every letter where they fit side by side; every other one in a wide font */
        S.flow_az_every = text_w("#ABCDEFGHIJKLMNOPQRSTUVWXYZ", S.f->meta) + 27 > UI_W - 16 ? 2 : 1;
        for (int i = 0; i < 27; i++) {
            style_label(S.flow_az[i], S.f->meta, t->text_muted);
            lv_obj_set_pos(S.flow_az[i], 8 + i * (UI_W - 16) / 27 - 6, ay);
        }
        S.flow_az_on = -1;
        /* The letter that's on, in a round theme: in a pill of the selection's
         * colours (the signal's colour alone, on a letter 15 pixels tall,
         * was hard to pick out: the owner, on the H2). A pixel theme's
         * letters are big and bright enough lit. */
        fill(S.flow_az_pill, t->select_bg);
        lv_obj_set_size(S.flow_az_pill, (UI_W - 16) / 27 + 4, lm - 1);    /* (no wider: the letters at each side stay whole) */
        lv_obj_set_y(S.flow_az_pill, ay);
        lv_obj_set_style_radius(S.flow_az_pill, (lm - 1) / 2, 0);
    }
    fill(S.flow_track, t->surface);
    fill(S.flow_thumb, t->signal);
    lv_obj_set_style_radius(S.flow_track, t->corner == THEME_CORNER_ROUND ? 2 : 0, 0);
    lv_obj_set_style_radius(S.flow_thumb, t->corner == THEME_CORNER_ROUND ? 2 : 0, 0);

    /* Find cover */
    fill(S.cf, t->bg);
    lv_obj_set_style_radius(S.cf_art, radius, 0);
    fill(S.cf_art, t->surface);
    style_label(S.cf_title, S.f->title, t->text);
    style_label(S.cf_artist, S.f->sub, t->artist);
    style_label(S.cf_meta, S.f->meta, t->album);
    style_label(S.cf_note, S.f->meta, t->info);
    style_label(S.cf_hint, S.f->meta, t->text_muted);
    /* Artist info */
    fill(S.ai, t->bg);
    style_label(S.ai_name, S.f->title, t->text);
    /* (what is read there, and what it says while it looks: the theme's sub
     * size, 18 px in Atkinson. The owner, 2026-12-15, on the panel: meta's 15
     * was too small to read an article in, and so was 16, a row's value) */
    style_label(S.ai_facts, S.f->sub, t->artist);
    for (int i = 0; i < AI_PARAS; i++) style_label(S.ai_para[i], S.f->sub, t->text);
    style_label(S.ai_more, S.f->sub, t->album);
    style_label(S.ai_credit, VALUE_FONT, t->text_muted);   /* (the small print: a size under, each credit on its line) */
    style_label(S.ai_status, S.f->title, t->text);
    style_label(S.ai_note, S.f->sub, t->info);
    style_label(S.ai_hint, S.f->meta, t->text_muted);
    popups_restyle();                      /* (a toast or the volume's bar up meanwhile: in this theme's fonts) */
    if (S.hooks.theme_applied) S.hooks.theme_applied(t);   /* (the theme before's own pictures and fonts can go) */
    text_w_forget();                       /* (...and the widths measured in them: another font may come where one was) */
    anim_arm();                           /* (its layouts' strips of frames, if any) */
    tt[nt++] = (long)clock_us();           /* (5: the rest) */
    long all = (tt[nt - 1] - tt[0]) / 1000;
    if (all >= 300)
        fprintf(stderr, "theme: %s in %ld ms (fonts %ld, lists %ld, rows %ld, now playing %ld, the rest %ld)\n", t->name, all,
                (tt[1] - tt[0]) / 1000, (tt[2] - tt[1]) / 1000, (tt[3] - tt[2]) / 1000, (tt[4] - tt[3]) / 1000,
                (tt[5] - tt[4]) / 1000);
}

/* ---------- animation callbacks ---------- */

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* Slot whose row is under the pill's centre right now (slot 0 is the spare row above). */
int slot_under_pill(void)
{
    return floor_div(S.pill_y - S.rows_off + ROW_PITCH / 2, ROW_PITCH) + 1;
}

void rows_box_place(void) { lv_obj_set_y(S.rows_box, -ROW_PITCH + S.rows_off); }

/* The rows' window: from below the graph, if the page has one, as many whole
 * rows down as the list k shows. Rows that don't fill the screen's height to
 * the pixel (a layout's 16 rows of 13 px leave 4) leave the rest empty: the
 * spare row below, there for scrolling, showed its top there. Where what is
 * left is less than the gap between rows (Fathom's own leave 2 px of 4), the
 * window goes to the foot: nothing of a row at rest is there. */
void rows_win_place(list_kind_t k)
{
    int room = AREA_H - S.geo.bottom - S.list_y0, h = rows_shown(k) * ROW_PITCH;
    lv_obj_set_y(S.rows_win, S.list_y0);
    lv_obj_set_height(S.rows_win, room - h < ROW_PITCH - ROW_H ? room : h);
}

static void anim_pill(void *var, int32_t v)
{
    (void)var;
    S.pill_y = quantize(v, S.pill_target);
    lv_obj_set_y(S.pill, S.list_y0 + S.pill_y);
    color_slots(slot_under_pill());
}

static void anim_rows(void *var, int32_t v)
{
    (void)var;
    S.rows_off = quantize(v, 0);
    rows_box_place();
    color_slots(slot_under_pill());  /* text under the pill is always the highlight colour */
}

void anim_run(lv_obj_t *var, lv_anim_exec_xcb_t cb, int from, int to, int ms)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

void stop_list_anims(void)
{
    lv_anim_delete(S.pill, anim_pill);
    lv_anim_delete(S.rows_box, anim_rows);
    /* (and the album lines' scrolling: put aside without a key, a set's animation went on
     * moving the shown set's labels by its slot) */
    for (int j = 0; j < SLOTS_MAX; j++)
        if (S.row_line[j]) lv_anim_delete(S.row_line[j], line_scroll_cb);
}

/* ---------- rendering ---------- */

/* Pixel Pastel's icon k drawn into px, each cell of its grid `cell` screen pixels a side */
static void pixel_icon_draw(uint8_t *px, int k, int cell)
{
    int n = PIXEL_ICON_GRID * cell;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            px[y * n + x] = (PIXEL_ICONS[k][y / cell] >> (PIXEL_ICON_GRID - 1 - x / cell)) & 1 ? 255 : 0;
}

/* Now Playing's radio sign for pixel themes: the icon drawn at a whole
 * number of pixels per cell, so its edges stay sharp (scaling the small one
 * smears them). */
#define PIXEL_BIG_CELL 8
const lv_image_dsc_t *pixel_icon_big(int k)
{
    enum { PX = PIXEL_ICON_GRID * PIXEL_BIG_CELL };
    static uint8_t px[PX * PX];
    static lv_image_dsc_t dsc;
    static int made = -1;
    if (k < 0 || k >= PIXEL_ICON_N) return NULL;
    if (made != k) {
        pixel_icon_draw(px, k, PIXEL_BIG_CELL);
        image_dsc(&dsc, LV_COLOR_FORMAT_A8, PX, PX, px, PX * PX);
        made = k;
        lv_image_cache_drop(&dsc);
    }
    return &dsc;
}

/* A podcast episode on the card: an arrow down onto a line, 12 px, tinted
 * like the meta beside it (drawn: the themes' fonts share no such sign) */
const lv_image_dsc_t *on_card_mark(void)
{
    static const char *const MARK_ROWS[MARK_PX] = {
        ".....XX.....", ".....XX.....", ".....XX.....", ".....XX.....",
        ".XX..XX..XX.", "..XX.XX.XX..", "...XXXXXX...", "....XXXX....",
        ".....XX.....", "............", ".XXXXXXXXXX.", ".XXXXXXXXXX.",
    };
    static uint8_t px[MARK_PX * MARK_PX];
    static lv_image_dsc_t dsc;
    if (!dsc.data) {
        for (int y = 0; y < MARK_PX; y++)
            for (int x = 0; x < MARK_PX; x++) px[y * MARK_PX + x] = MARK_ROWS[y][x] == 'X' ? 255 : 0;
        image_dsc(&dsc, LV_COLOR_FORMAT_A8, MARK_PX, MARK_PX, px, sizeof px);
    }
    return &dsc;
}

/* A Home item's icon in Pixel Pastel: its 10 px drawing at 2x, as an alpha
 * image the row tints like text (image recolor). Built on first use. */
const lv_image_dsc_t *pixel_icon(int k)
{
    enum { PX = PIXEL_ICON_GRID * PIXEL_ICON_SCALE };
    static uint8_t px[PIXEL_ICON_N][PX * PX];
    static lv_image_dsc_t dsc[PIXEL_ICON_N];
    if (k < 0 || k >= PIXEL_ICON_N) return NULL;
    if (!dsc[k].data) {
        pixel_icon_draw(px[k], k, PIXEL_ICON_SCALE);
        image_dsc(&dsc[k], LV_COLOR_FORMAT_A8, PX, PX, px[k], PX * PX);
    }
    return &dsc[k];
}

void utf8_of(uint32_t c, char out[5])
{
    out[utf8_encode(c, out)] = 0;
}

/* Lists of the UI's own words (menus, settings), translated; not the music's
 * (albums, artists, songs...), radio stations, devices or networks. */
int ui_text_list(list_kind_t k)
{
    switch (k) {
    case L_HOME: case L_HOME_EDIT: case L_HISTORY: case L_SETTINGS: case L_WIFI_ASK: case L_UPD_ASK:
    case L_EQ_EDIT: case L_EQ_BAND: case L_THEME_EDIT: case L_THEME_COLOURS: case L_PODCASTS: case L_SHARE: case L_SSH: case L_ABOUT: case L_CONTEXT: case L_USB_ASK: case L_UPDATE:
    case L_UNINSTALL: case L_PACKS:
    case L_RDIR: case L_RDIR_GENRES: case L_BATTERY: case L_BAT_SPAN:
        return 1;
    default:
        return 0;
    }
}

/* Settings > Interface > Covers in lists (display.covers: 1 Albums, the default; 2 Songs):
 * in every list of albums (an artist's, a genre's, Recently added...) each
 * album's cover before it, in place of the year; in every list of songs (an
 * album's, playlists, Favourites, History, the play queue...) each song's
 * album's, the length kept */
int covers_in(list_kind_t k)
{
    int v = settings_get_int("display.covers", UI_COVERS_DEFAULT);
    if (!cov_px()) return 0;                       /* (rows too low for one, even shrunk) */
    return (is_album_list(k) && (v & 1)) || ((is_track_list(k) || k == L_QUEUE) && (v & 2));
}

/* A layout's rows' pictures: px, 0 none ([list] cover = no, or rows too low for one); as cov_px for the look in use */
static int look_cov_px(const layout_t *l)
{
    int w, h;
    if (l->list.no_covers) return 0;
    layout_cell(l, &w, &h);
    return layout_cover_px(l->list.cover, h - l->list.gap);
}

/* What Settings > Interface > Covers in lists can change in the theme in use:
 * UI_COVERS_ALBUMS (lists of albums: not when they are a grid, which has its
 * covers always), UI_COVERS_SONGS, UI_COVERS_STATIONS (Radio's and Podcasts'
 * pictures); 0, nothing: the theme's lists have no covers, and the setting
 * says so rather than change what can't be seen */
int covers_theme_parts(void)
{
    return (!grid_layout() && look_cov_px(look_of(L_ALBUMS)) ? UI_COVERS_ALBUMS : 0) |
           (look_cov_px(look_of(L_TRACKS)) ? UI_COVERS_SONGS : 0) | (look_cov_px(look_of(L_RADIO)) ? UI_COVERS_STATIONS : 0);
}

/* Podcasts and Radio: each show's or station's picture before its name, the
 * size of an album's cover in a list (one without: the list's icon in its
 * place). Not with Covers in lists off. */
int thumbs_in(list_kind_t k)
{
    return (k == L_PODCASTS || k == L_RADIO) && cov_px() && settings_get_int("display.covers", UI_COVERS_DEFAULT) != 0;
}

/* A layout's "number = yes": the lists whose rows are numbered, those that are a
 * list of things (the library's, the queue, a show's episodes, chapters); not
 * Home, Settings, menus, Search, nor Radio's and Podcasts' own pages (their
 * first rows are things to do) */
static int numbered_in(const level_t *l)
{
    return library_backed(l->kind) || l->kind == L_QUEUE || l->kind == L_POD_CHAPTERS || (l->kind == L_POD_SHOW && S.pod_ne > 0);
}

/* ...the numbers' column on this page: as wide as n's digits, each the font's widest (0: none) */
int num_col(const level_t *l, int n)
{
    static const lv_font_t *f;
    static int gen = -1, dw;
    if (!S.row_num[0] || n <= 0 || !numbered_in(l)) return 0;
    if (f != ROW_VFONT || gen != S.theme_gen) {
        f = ROW_VFONT;
        gen = S.theme_gen;
        dw = 0;
        for (char d[2] = "0"; d[0] <= '9'; d[0]++)
            if (text_w(d, f) > dw) dw = text_w(d, f);
    }
    int digits = 1;
    for (int v = n; v >= 10; v /= 10) digits++;
    return digits * dw;
}

/* Settings: a row that opens a page or a list of its own (where Play on the
 * others changes them in place): it ends in an arrow. */
int row_opens(const level_t *l, int i)
{
    switch (l->kind) {
    case L_SETTINGS: return 1;
    case SETTING_PAGES:
        switch (setting_at(l, i)) {
        case ST_THEME: case ST_HOME_SCREEN: case ST_EQ: case ST_BT: case ST_WIFI: case ST_N_UNREAD: case ST_PACKS:
        case ST_DARK_KEYS: case ST_SCROBBLE: return 1;
        case ST_BATTERY: return S.hooks.battery_report != NULL;
        case ST_OUTPUT: return S.hooks.signal_path != NULL;
        default: return 0;
        }
    case L_ABOUT: {
        int r = about_row(i);
        return r == AB_WHATSNEW || r == AB_TIPS || r == AB_CHECK || r == AB_UNINSTALL || r == AB_BOOTLOADER ||
               (r == AB_INFO && !strcmp(S.about_lbl[i], "Clock") && S.hooks.clock_set != NULL);
    }
    /* Wi-Fi: a network that's new and has a password opens the screen to
     * type it (a saved or an open one is joined where it is). Nothing on
     * Bluetooth's, the network drive's or SSH's pages opens anything: their
     * rows act in place (Find headphones lists what it finds on its page). */
    case L_WIFI: {
        int net;
        if (!S.hooks.wifi_do || wifi_row(i, &net) != WR_NET || net >= S.wifi_n) return 0;
        return S.wifi[net].secured && S.wifi[net].secured != UI_WIFI_WPA3_ONLY
               && !S.wifi[net].saved && !S.wifi[net].connected;
    }
    /* The pages that aren't lists of settings, by the same rule: the row that
     * opens another page says so (the battery's figures and its history, a band of
     * an EQ, the name that is typed again, the editor a new EQ or theme opens in).
     * The rows that act where they are have none: the graph's range, an EQ or a
     * theme chosen, the preamp turned with the wheel, a press twice to delete. */
    case L_BATTERY: return i == 1 ? S.bat.have_since : i == 2 && S.bat.nspans > 0;
    case L_BAT_HISTORY: return i >= 0 && i < S.bat.nspans;   /* a charge's figures (the average after them: none) */
    case L_EQ: return i == 1 + S.eq_n;                       /* New EQ */
    case L_EQ_EDIT: {
        int r = i - 1, n = S.eqe.n;                          /* (as Play reads them: the name, the preamp, the bands, add, delete) */
        return i == 0 || (r >= 1 && r <= n) || (r == n + 1 && n < EQ_MAX_BANDS);
    }
    case L_THEMES: return i >= S.n_themes;                   /* New basic theme */
    case L_THEME_EDIT: return i == TE_NAME || i == TE_COLOURS;
    case L_UPDATE: return i == 1 && S.upd.state == UI_UPD_AVAILABLE && S.upd.notes[0];   /* What's new */
    default: return 0;
    }
}

int row_opens_more(const level_t *l, int i)
{
    if (i < 0) return 0;
    int64_t id = library_backed(l->kind) && i < l->items.n ? l->items.ids[i] : -1;
    switch (l->kind) {
    case L_HOME:                       /* all but Now playing and the two shuffles */
        if (i >= S.home_n) return 0;
        return S.home[i] != H_NOWPLAYING && S.home[i] != H_SHUFFLE && S.home[i] != H_SHUFFLE_ALBUMS;
    case L_ALBUMS: case L_ARTIST_ALBUMS: case L_RECENT_ADDED: case L_GENRE_ALBUMS: case L_YEAR_ALBUMS:
    case L_GENRES: case L_COMPOSERS: case L_COMPOSER_ALBUMS: case L_YEARS: case L_ALBUM_ARTISTS: case L_ARTISTS:
    case L_CREDIT_ALBUMS: case L_PLAYLISTS:
        return i < l->items.n;
    case L_FOLDER: return id < 0 && i < l->items.n;   /* a folder (a song plays) */
    case L_HISTORY: case L_FAV_MENU: case L_RDIR_GENRES: return 1;
    case L_RADIO: return i == 0;       /* Find stations (a station plays) */
    case L_RDIR: return i != RD_MENU_RANDOM;   /* (a random station plays) */
    case L_RDIR_COUNTRIES: return i < S.rd_cty_n;
    case L_PODCASTS: return i <= S.pod_n;   /* Find podcasts, and each show its episodes */
    case L_SEARCH: {                   /* an artist found, an album found (a song plays) */
        if (i < 1) return 0;
        int64_t rid;
        return search_kind(i - 1, &rid) < 2 && rid >= 0;
    }
    default: return row_opens(l, i);   /* Settings' pages: what ends in an arrow */
    }
}

/* A page with such rows: the arrow has a column of its own there, kept free
 * on the other rows, so their values end where the arrowed rows' do ("Off"
 * over "Off >", not under its arrow). */
int arrow_page(const level_t *l, int n)
{
    switch (l->kind) {
    case L_SETTINGS: case SETTING_PAGES: case L_ABOUT: case L_WIFI:
    case L_BATTERY: case L_BAT_HISTORY: case L_EQ: case L_EQ_EDIT: case L_THEMES: case L_THEME_EDIT: case L_UPDATE:
        for (int i = 0; i < n; i++)
            if (row_opens(l, i)) return 1;
        return 0;
    default: return 0;
    }
}

/* [icon_images]: the name of each of Fathom's icons (a Home item's number, then the update's, the smart
 * playlist's and the moving item's, as pixel_icons.h numbers them) */
_Static_assert(PIXEL_MOVE + 1 == PIXEL_ICON_N, "an [icon_images] name for each icon");
static const uint8_t ICON_IMAGE_OF[PIXEL_ICON_N] = {
    [H_NOWPLAYING] = LII_now_playing, [H_SHUFFLE] = LII_shuffle, [H_SEARCH] = LII_search, [H_ALBUMS] = LII_albums,
    [H_ARTISTS] = LII_artists, [H_ALBUM_ARTISTS] = LII_album_artists, [H_SONGS] = LII_songs, [H_PLAYLISTS] = LII_playlists,
    [H_FAVOURITES] = LII_favourites, [H_RECENT_ADDED] = LII_recent, [H_HISTORY] = LII_history, [H_RADIO] = LII_radio,
    [H_SETTINGS] = LII_settings, [H_GENRES] = LII_genres, [H_COMPOSERS] = LII_composers, [H_YEARS] = LII_years,
    [H_FOLDERS] = LII_folders, [H_PODCASTS] = LII_podcasts, [H_SHUFFLE_ALBUMS] = LII_shuffle_albums,
    [H_QUEUE] = LII_queue,
    [H_UPDATE] = LII_update, [PIXEL_SMART] = LII_smart_playlist, [PIXEL_MOVE] = LII_moving};

const lv_image_dsc_t *icon_picture(const layout_t *l, int pic)
{
    return pic >= 0 && pic < PIXEL_ICON_N ? lay_picture(l, l->icon_image[ICON_IMAGE_OF[pic]]) : NULL;
}

/* Two fills of a list the same, field by field (a memcmp would see the padding
 * too); ignore_place: but for which rows show and which is selected (top, sel) */
int sig_equal(const struct fill_sig *a, const struct fill_sig *b, int ignore_place)
{
    return a->l == b->l && a->kind == b->kind && a->parent == b->parent && a->parent2 == b->parent2 &&
           a->track == b->track && a->album == b->album && a->ids == b->ids && a->n == b->n &&
           (ignore_place || (a->top == b->top && a->sel == b->sel)) &&
           a->active == b->active && a->moving == b->moving && a->theme_gen == b->theme_gen &&
           a->lib_gen == b->lib_gen;
}

static void render_list(render_mode_t mode)
{
    level_t *l = &S.stack[S.depth - 1];
    int grid = grid_on(l);
    if (!grid) grid_leave();
    if (l->kind != L_THEMES) themes_preview_render(l);   /* (a theme's preview: on the theme list alone) */
    if (l->kind == L_HOME && g_tiles.f.box) { render_tiles(mode); return; }   /* (a theme's Home as tiles) */
    tiles_leave();
    if (grid) { render_grid(mode); return; }   /* (a theme's albums as a grid) */
    if (look_of(l->kind) != g_look) {      /* a list with rows of its own (a theme's Home): the rows made for it */
        int say = capture_check();
        long tb = ui_timing() || say ? (long)clock_us() : 0;
        look_set(look_of(l->kind));
        rows_build();
        if (tb && ui_timing()) ui_took("the rows made again", (long)clock_us() - tb);
        if (say) fprintf(stderr, "rows: for another layout in %ld us (%d shown again so far)\n", (long)clock_us() - tb, g_rows_reused);
    }
    if (l->kind == L_BLUETOOTH || l->kind == L_QUICK) bt_look();   /* (what these pages show: as it is now) */
    if (l->kind == L_WIFI || l->kind == L_QUICK) wifi_look();
    int n = list_count(l);
    /* Settings > Bluetooth, Audio changed: Bluetooth started again and its
     * rows are back, so the selection goes back to Audio (it was on the one
     * row left meanwhile). Here, where the page is drawn every second: the
     * H2 doesn't always say "changed" at the moment the rows return. */
    if (l->kind != L_BLUETOOTH) S.bt_back_to = S.bt_back_gone = 0;
    else if (S.bt_back_to && n <= S.bt_back_to) S.bt_back_gone = 1;     /* (its rows have gone: only then are they "back") */
    else if (S.bt_back_to && S.bt_back_gone) {
        l->sel = S.bt_back_to;
        S.bt_back_to = S.bt_back_gone = 0;
    }
    queue_follow(l);
    queue_move_follow(l);
    /* A list that got shorter by itself (the queue when the song ends, your
     * stations after one is removed from Now Playing, Library without its
     * "Files not read"): the selection comes back onto its last row. Left
     * past the end, <Play> and <Menu> did nothing. */
    if (l->sel >= n) l->sel = n ? n - 1 : 0;
    if (l->sel < l->top) l->top = l->sel;
    int rows = rows_shown(l->kind);
    if (l->sel >= l->top + rows) l->top = l->sel - rows + 1;
    /* never rows left empty below the last (the owner's report: Home at Settings in Tagged's
     * tiles, two a row, then Side B's five rows: three items and two empty rows) */
    if (l->top > n - rows) l->top = n > rows ? n - rows : 0;
    if (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND) eqg_render();   /* the curve and the selected band */
    if (is_theme_page(l->kind)) the_preview();     /* the theme as it is now */

    char head[136];   /* "‹ " and a title of up to 127 bytes */
    level_head(l, head, sizeof head);
    hdr_title(head);

    int new_level = S.depth != S.last_depth || l->kind != S.last_kind || l->parent != S.last_parent;
    int top_delta = l->top - S.last_top;
    int target = (l->sel - l->top) * ROW_PITCH;

    /* Once a second a library list that shows the same rows needs none read
     * again: that's SQLite's code and the card, every second. (What a key or a
     * change asks for is always read.) */
    struct fill_sig sig = {
        .l = l, .kind = l->kind, .parent = l->parent, .parent2 = l->parent2,
        .track = S.now.track.id, .album = S.now.track.album_id, .ids = l->items.ids, .n = n,
        .top = l->top, .sel = l->sel, .active = S.now.active, .moving = S.moving,
        .theme_gen = S.theme_gen, .lib_gen = S.lib_gen,
    };
    int same = S.ticking && library_backed(l->kind) && sig_equal(&sig, &S.fill_sig, 0);
    /* scrolled, and nothing else: the rows still shown moved with what they show, the new ones filled */
    int d = sig.top - S.fill_sig.top;
    /* (a step of the wheel changes nothing a row says: only which rows show, and which is selected) */
    int wheel_only = g_wheel_step && !g_rows_full && library_backed(l->kind) && !S.moving && S.fill_sig.l &&
                     (g_cov || (!covers_in(l->kind) && !thumbs_in(l->kind))) &&   /* (covers' memory not taken: a fill takes it) */
                     sig_equal(&sig, &S.fill_sig, 1);
    g_words_sig = &sig;                        /* (the words its rows are filled with kept under it) */
    if (!same && wheel_only && d == 0) {
        same = 1;                                  /* the selection moved on the page: the rows as they are */
    } else if (!same && wheel_only && rows_move(d)) {
        long tf = g_scroll.on ? (long)clock_us() : 0;
        struct page_ctx c;
        page_ctx_of(l, n, &c);
        int ad = d < 0 ? -d : d;
        for (int k = 0; k < ad; k++) fill_slot(l, n, d > 0 ? SLOTS - ad + k : k, &c);
        S.colored_slot = -1;                       /* (the rows under the pill are others now) */
        g_rows_moved++;
        if (tf) { g_scroll.fill_us += (long)clock_us() - tf; g_scroll.shifts++; }
        if (covers_in(l->kind)) covers_ahead(l, n);
    } else if (!same) {
        long tf = g_scroll.on ? (long)clock_us() : 0;
        fill_slots(l, n);
        if (tf) { g_scroll.fill_us += (long)clock_us() - tf; g_scroll.refills++; }
        if (covers_in(l->kind)) covers_ahead(l, n);
    }
    g_words_sig = NULL;
    S.fill_sig = sig;
    pane_render(l);                            /* (Home's [pane]: what it shows; hidden on the other lists) */
    if (l->kind == L_THEMES) themes_preview_render(l);   /* (the selected theme's own preview, if it has one) */
    show(S.pill, n > 0);
    /* A list longer than the screen: a thin bar in the right margin (every
     * turn of the wheel moves it). Not on the pages with a graph over their rows. */
    int long_list = rows == ROWS && n > rows && !g_look->list.sb_hide;
    show(S.posbar, long_list);
    if (long_list) posbar_place(S.posbar, g_look, rows, n, l->sel, S.geo.bottom);
    /* A typing screen with nothing under its row (nothing typed yet, nothing
     * found, a name or a password being typed): how the wheel types, where
     * the results would be */
    int typing_alone = n == 1 && is_typing_row(l, 0);
    show(S.empty, n == 0 || typing_alone);
    static int empty_dy = -10;                 /* (moved only when it changes: an idle list isn't redrawn) */
    int dy = typing_alone ? ROW_H / 2 : -10;
    if (dy != empty_dy) {
        lv_obj_align(S.empty, LV_ALIGN_CENTER, 0, dy);
        empty_dy = dy;
    }
    if (typing_alone) {
        char help[320];
        /* typed, and nothing has it: how to mend what's typed (the whole of
         * the help under "Nothing found" is taller than the screen in a pixel font) */
        if (l->kind == L_SEARCH && S.entry[0] && S.found.failed)   /* (the library busy or short of memory) */
            snprintf(help, sizeof help, "%s", tr("Couldn't search the library: type or delete a letter to try again"));
        else if (l->kind == L_SEARCH && S.entry[0])
            snprintf(help, sizeof help, "%s\n\n%s", tr("Nothing found"), tr_keys("<Back> deletes, <Prev> and <Next> move the cursor."));
        else
            snprintf(help, sizeof help, "%s",
                     tr_keys(l->kind == L_WIFI_PASS
                            ? "Scroll the wheel, <Play> types, <Menu> skips to a A 0 !, Join is just before a, <Back> deletes."
                        : l->kind == L_SEARCH
                            ? "Scroll the wheel, <Play> types, <Menu> goes to the results, <Back> deletes, <Prev> and <Next> move the cursor."
                        : l->kind == L_RENAME
                            ? "Scroll the wheel, <Play> types, <Menu> when done, <Back> deletes, <Prev> and <Next> move the cursor."
                            : "Scroll the wheel, <Play> types, <Menu> searches, <Back> deletes, <Prev> and <Next> move the cursor."));
        set_text(S.empty, help);
    }
    if (n == 0) {
        /* (a big Shuffle all's order still being made: a few seconds, then its songs) */
        const char *msg = l->kind == L_QUEUE ? (S.player && player_queue_pending(S.player) ? "Shuffling\xE2\x80\xA6" : "Nothing queued after this track")
                        : l->kind == L_PLAYLISTS ? "No playlists in the music folder"
                        /* (a playlist with nothing in it: empty, not missing its songs) */
                        : l->kind == L_PLAYLIST_TRACKS && S.lib && library_playlist_missing(S.lib, l->parent) <= 0
                            ? (library_playlist_writable(S.lib, l->parent) ? "No songs yet: <Menu> on a song, then Add to playlist" : "This playlist is empty")
                        : l->kind == L_PLAYLIST_TRACKS ? "None of these songs are on the card"
                        : l->kind == L_SMART_TRACKS ? "Nothing here now"
                        : l->kind == L_FAVOURITES ? "No favourite songs yet: <Menu> on a song"
                        : l->kind == L_FAV_MENU ? "No favourites yet: <Menu> on a song, an album, an artist or a playlist"
                        : l->kind == L_ALBUMS && l->fav ? "No favourite albums yet: <Menu> on an album"
                        : l->kind == L_ARTISTS && l->fav ? "No favourite artists yet: <Menu> on an artist"
                        : l->kind == L_PLAYLISTS && l->fav ? "No favourite playlists yet: <Menu> on a playlist"
                        : l->kind == L_RECENT_PLAYED || l->kind == L_MOST_PLAYED ? "Nothing played yet"
                        : l->kind == L_BAT_HISTORY ? "No time on battery yet"
                        : l->kind == L_RDIR_RESULTS || l->kind == L_RDIR_COUNTRIES
                            ? (S.rd_job == RD_JOB_LIST ? "Searching\xE2\x80\xA6" : S.rd_state == RD_FAILED ? S.rd_msg
                               : l->kind == L_RDIR_COUNTRIES ? "No countries found" : "No stations found")
                        : !library_backed(l->kind) ? "Nothing here"
                        /* the whole library empty: what to do about it */
                        : g_music_missing ? "No Music folder on the card: make one at the top of the card and copy music into it"
                        : S.lib && library_empty(S.lib) ? "No music yet. Plug the player into a computer, choose Use as a USB drive and copy music into the Music folder"
                        : "No music found";
        set_text(S.empty, tr_keys(msg));
    }

    /* A page that only wanted its contents drawn again, with the selection
     * somewhere else since it was last drawn (its list got shorter under the
     * selection, say): the highlight goes where the selection is. Left where
     * it was, <Play> acted on a row other than the one shown (Bluetooth
     * turned off from its Audio row, 0.17.0). */
    int moved = mode == R_CONTENT && !new_level && (target != S.pill_target || top_delta != 0);
    if (mode == R_CONTENT && !new_level && !moved) {
        color_slots(slot_under_pill());
    } else if (mode == R_SNAP || new_level || moved) {
        stop_list_anims();
        S.pill_y = S.pill_target = target;
        S.rows_off = 0;
        graphs_place(l->kind);
        if (!covers_in(l->kind) && !thumbs_in(l->kind)) covers_free();   /* (a list without covers: their memory back) */
        lv_obj_set_y(S.pill, S.list_y0 + target);
        rows_box_place();
        color_slots(l->sel - l->top + 1);
        if (mode == R_ANIMATE && new_level)
            start_transition(S.depth >= S.last_depth ? TR_FORWARD : TR_BACK);
    } else if (top_delta != 0) {
        /* The list scrolled: the pill stays put and the rows slide under it. */
        lv_anim_delete(S.pill, anim_pill);
        S.pill_y = S.pill_target = target;
        lv_obj_set_y(S.pill, S.list_y0 + target);
        /* At most one row away: there's one spare row above and below (SLOTS),
         * and from further the edge row had nothing behind it, empty for a
         * moment while scrolling fast */
        int from = S.rows_off + top_delta * ROW_PITCH;
        if (from > ROW_PITCH) from = ROW_PITCH;
        if (from < -ROW_PITCH) from = -ROW_PITCH;
        if (S.wrapped) from = S.wrapped * ROW_PITCH;   /* (gone round: on in the way it was turned, not back up the list) */
        lv_anim_delete(S.rows_box, anim_rows);
        S.rows_off = from;
        rows_box_place();
        color_slots(slot_under_pill());
        anim_run(S.rows_box, anim_rows, from, 0, DUR_SCROLL);
    } else if (target != S.pill_target) {
        /* Same page: slide the pill from wherever it is now. */
        lv_anim_delete(S.pill, anim_pill);
        S.pill_target = target;
        anim_run(S.pill, anim_pill, S.pill_y, target, DUR_SELECT);
    } else {
        color_slots(slot_under_pill());
    }

    S.last_depth = S.depth;
    S.last_top = l->top;
    S.last_kind = l->kind;
    S.last_parent = l->parent;
    S.wrapped = 0;
}

/* (the checks) a layout's view has a text saying this: any of its texts, or (shown 1) one that shows */
static int view_has_text(const lay_view_t *v, const char *text, int shown)
{
    for (int i = 0; i < LAYOUT_MAX_ELEMS; i++) {
        lv_obj_t *o = v->part[i].obj;
        if (o && lv_obj_check_type(o, &lv_label_class) && !(shown && lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) &&
            !strcmp(lv_label_get_text(o), text)) return 1;
    }
    return 0;
}

int ui_test_np_text(const char *text) { return view_has_text(&S.np_view, text, 0); }

/* Now Playing's part i (in its layout's order): -1 none, 0 hidden, 1 shown; where it is and how wide */
int ui_test_np_part(int i, int *x, int *w)
{
    if (i < 0 || i >= LAYOUT_MAX_ELEMS || !S.np_view.part[i].obj) return -1;
    lv_obj_t *o = S.np_view.part[i].obj;
    if (x) *x = lv_obj_get_style_x(o, 0);
    if (w) *w = lv_obj_get_style_width(o, 0);
    return !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
}

int ui_test_np_y(int i)
{
    return i >= 0 && i < LAYOUT_MAX_ELEMS && S.np_view.part[i].obj ? lv_obj_get_style_y(S.np_view.part[i].obj, 0) : -1;
}

int ui_test_foot_text(const char *text)
{
    if (!S.foot || lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN)) return 0;
    return view_has_text(&S.foot_view, text, 0);
}

int ui_test_hdr_text(const char *text) { return !S.hdr_off && view_has_text(&S.hdr_view, text, 1); }

int ui_test_anim(void) { return S.anim_timer && !lv_timer_get_paused(S.anim_timer); }

/* The playing mark, on the playing row or tile shown: bits 1 the dot, 2 the layout's picture,
 * 4 its paused one, 8 the line at its edge; -1 none plays there */
int ui_test_mark(void)
{
    const layout_t *l = g_tiles.f.on ? &g_home_layout : g_look;
    const void *play = lay_picture(l, l->list.mark_image), *paused = lay_picture(l, l->list.mark_paused);
    lv_obj_t *dot = NULL, *img = NULL, *edge = NULL;
    if (g_tiles.f.on) {
        int k = 0;
        while (k < g_tiles.f.n && !(g_tiles.shown[k] && g_tiles.playing[k])) k++;
        if (k == g_tiles.f.n) return -1;
        dot = g_tiles.f.dot, img = g_tiles.f.mimg, edge = g_tiles.f.medge;
    } else {
        int j = 0;
        while (j < SLOTS && !(S.slot_shown[j] && S.slot_playing[j])) j++;
        if (j == SLOTS) return -1;
        dot = S.row_dot[j], img = S.row_mimg[j], edge = l->list.mark_edge ? S.row_medge[j] : NULL;
    }
#define UT_ON(o) ((o) && !lv_obj_has_flag((o), LV_OBJ_FLAG_HIDDEN))
    const void *src = UT_ON(img) ? lv_image_get_src(img) : NULL;
    int m = (UT_ON(dot) ? 1 : 0) | (src && src == play ? 2 : 0) | (src && src == paused ? 4 : 0) | (UT_ON(edge) ? 8 : 0);
#undef UT_ON
    return m;
}

/* The graph over the top of the Battery screen or the EQ editor: -1 none shows, 0 nothing
 * behind it (the list's picture shows through), 1 its ground, in *rgb */
int ui_test_graph_ground(uint32_t *rgb)
{
    lv_obj_t *g = S.bat_graph && !lv_obj_has_flag(S.bat_graph, LV_OBJ_FLAG_HIDDEN) ? S.bat_graph
                : S.eq_graph && !lv_obj_has_flag(S.eq_graph, LV_OBJ_FLAG_HIDDEN) ? S.eq_graph : NULL;
    if (!g) return -1;
    if (lv_obj_get_style_bg_opa(g, 0) == LV_OPA_TRANSP) return 0;
    if (rgb) *rgb = lv_color_to_u32(lv_obj_get_style_bg_color(g, 0)) & 0xFFFFFF;
    return 1;
}

/* A song the player couldn't play and passed over: said (once the screen is
 * on, if it was off), with why when it's the output, or when none could play */
static unsigned g_fail_seen;
static void say_failed(void)
{
    if (S.now.fail_seq == g_fail_seen || S.asleep) return;
    g_fail_seen = S.now.fail_seq;
    int bt = S.bt_link == UI_BT_LINK_CONNECTED;   /* (the music goes to the headphones) */
    char msg[192], title[96] = "";
    lib_track_t t;
    if (S.lib && library_track(S.lib, S.now.fail_track, &t) == 0) snprintf(title, sizeof title, "%s", t.title);
    if (S.now.fail_all && S.now.fail_output)
        snprintf(msg, sizeof msg, "%s", tr(bt ? "Bluetooth can't play these songs' format" : "This output can't play these songs' format"));
    else if (S.now.fail_all)
        snprintf(msg, sizeof msg, "%s", tr("None of these songs could be played"));
    else if (S.now.fail_cover)                      /* an Ogg Vorbis file with a cover of megabytes in its tags */
        tr_fill(msg, sizeof msg, S.now.fail_end ? "Not enough memory to open \u201C%s\u201D (its cover picture is very large)"
                                                : "Not enough memory to open \u201C%s\u201D (its cover picture is very large): skipped",
                title, NULL);
    else if (S.now.fail_memory)                     /* hours of AAC in one file: its table of frames won't fit */
        tr_fill(msg, sizeof msg, S.now.fail_end ? "\u201C%s\u201D is too long for the player's memory"
                                                : "\u201C%s\u201D is too long for the player's memory: skipped", title, NULL);
    else if (S.now.fail_output && S.now.fail_end)   /* (the last: nothing after it to skip to) */
        tr_fill(msg, sizeof msg, bt ? "Bluetooth can't play \u201C%s\u201D" : "This output can't play \u201C%s\u201D", title, NULL);
    else if (S.now.fail_output)
        tr_fill(msg, sizeof msg, bt ? "Bluetooth can't play \u201C%s\u201D: skipped" : "This output can't play \u201C%s\u201D: skipped", title, NULL);
    else if (S.now.fail_end)
        tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D", title, NULL);
    else
        tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: skipped", title, NULL);
    ui_toast(msg, 3000);
}

/* A streamed episode that couldn't be started: said once, with why (it
 * showed as stopped, nothing more: the layouts show Now Playing's state,
 * where the radio says it can't reach the station, for the radio only) */
static unsigned g_pod_fail_seen;
static void say_pod_failed(void)
{
    if (!S.now.podcast_failed || S.now.podcast_fail_seq == g_pod_fail_seen || S.asleep) return;
    g_pod_fail_seen = S.now.podcast_fail_seq;
    char msg[192];
    const char *t = S.now.track.title;
    switch (S.now.podcast_failed) {
    case PLAYER_STREAM_NO_NET: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: no Wi-Fi", t, NULL); break;
    case PLAYER_STREAM_UNREACHABLE: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: can't reach the server", t, NULL); break;
    case PLAYER_STREAM_REFUSED: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: the server refused it", t, NULL); break;
    default: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D", t, NULL); break;
    }
    ui_toast(msg, 3000);
}

long g_render_head_us;      /* (timed: what a render does before the screen's own part) */

/* While slides are timed: something on the UI's thread took this long (the
 * platform says its own: the queue's place saved, its polls). A slide's frame
 * that comes late names the longest since the frame before. */
int ui_timing(void) { return (g_flow && g_flow->timed) || g_slide.on || g_scroll.on; }

void ui_took(const char *what, long us)
{
    if (g_scroll.on && us > g_scroll.took_us) {
        g_scroll.took_what = what;
        g_scroll.took_us = us;
    }
    if (g_slide.on && us > g_slide.took_us) {
        g_slide.took_what = what;
        g_slide.took_us = us;
    }
    if (!g_flow || !g_flow->timed || us <= g_flow->took_us) return;
    g_flow->took_what = what;
    g_flow->took_us = us;
}

void render(render_mode_t mode)
{
    int np_changed = S.now_playing_view != S.last_np;
    long th0 = ui_timing() ? (long)clock_us() : 0;
    if (S.player) player_now(S.player, &S.now);
    if (S.player) say_failed();
    if (S.player) say_pod_failed();
    if (S.asleep) {                 /* drawn when the screen comes on (no animations meanwhile) */
        if (mode != R_CONTENT) S.wake_mode = R_SNAP;
        pending_free();
        return;
    }
    int cfv = !S.now_playing_view && S.stack[S.depth - 1].kind == L_COVER_FIND;
    int aiv = !S.now_playing_view && S.stack[S.depth - 1].kind == L_ARTIST_INFO;
    show(S.list, !S.now_playing_view && !cfv && !aiv);
    show(S.np, S.now_playing_view);
    hdr_art_refresh();
    /* Now Playing put away without a key (the cable's question over it): its lines
     * stop scrolling, as a key has them (hidden, they scrolled on unseen: woken 50
     * times a second, nothing drawn, till their passes ended) */
    if (np_changed && !S.now_playing_view) lay_marquee(&S.np_view, 0);
    show(S.cf, cfv);
    show(S.ai, aiv);
    hdr_place();
    render_header_status();
    if (th0) g_render_head_us = (long)clock_us() - th0;
    if (cfv) {
        render_cf();
    } else if (aiv) {
        render_ai();
    } else if (S.now_playing_view) {
        if (g_flow) flow_free();    /* (a cover flow under it: its pictures given back meanwhile, read again when it shows) */
        render_np();
        if (np_changed && mode == R_ANIMATE) start_transition(TR_NP_IN);
    } else if (np_changed && mode == R_ANIMATE) {
        if (!render_flow(R_SNAP)) render_list(R_SNAP);
        start_transition(TR_NP_OUT);
    } else {
        if (!render_flow(mode)) render_list(mode);
    }
    /* the footer, under a list (as Now Playing slides in over one, too; not updated under it) */
    int foot = S.foot_on && !cfv && !g_flow;
    show(S.foot, foot && (!S.now_playing_view || S.tr == TR_NP_IN));
    if (foot && !S.now_playing_view) foot_update();
    S.last_np = S.now_playing_view;
    S.wrapped = 0;                         /* (Home's tiles and the cover flow: theirs said, or not wanted) */
    if (np_changed || S.anim_timer || S.hdr_view.n_anim || S.np_view.n_anim || S.np_view.n_meter || S.np_view.n_level ||
        lay_cover(&S.np_view)->spin)
        anim_arm();   /* (Now Playing's strips move only while it shows) */
    pending_free();   /* the key did not change screens: drop the unused snapshot */
}

/* ---------- navigation ---------- */

/* Playlists: the smart ones that have songs (as -LIB_SMART_*), then yours */
static void playlists_load(level_t *l)
{
    library_list_free(&l->items);
    if (!S.lib) return;
    lib_list_t yours;
    if (library_list(S.lib, LIB_PLAYLISTS, 0, &yours) < 0) memset(&yours, 0, sizeof yours);
    int64_t *ids = malloc((size_t)(yours.n + LIB_SMART_N) * sizeof *ids);
    if (!ids) { l->items = yours; return; }
    int n = 0;
    /* (counted, not listed: Never played listed 49,341 songs on the 50,000-song
     * test library only to count them; Playlists took 1.1 s to open, 2026-12-06) */
    for (int k = 1; k < LIB_SMART_N; k++) {
        S.smart_n[k] = library_smart_count(S.lib, k);
        if (S.smart_n[k] > 0) ids[n++] = -k;
    }
    if (yours.n) memcpy(ids + n, yours.ids, (size_t)yours.n * sizeof *ids);
    n += yours.n;
    library_list_free(&yours);
    l->items.view = LIB_PLAYLISTS;
    l->items.ids = ids;
    l->items.n = n;
}

/* A playlist made, added to, taken from, renamed or deleted: every open list of
 * playlists (Playlists, Favourites' playlists) and every open playlist's songs read
 * again, each keeping its place (a list of playlists by the one selected). Those under
 * the menu kept what they had read: a playlist made from Add to playlist, inside
 * another playlist, wasn't in Playlists back there, nor a count changed. */
void playlists_changed(void)
{
    if (!S.lib) return;
    for (int d = 0; d < S.depth; d++) {
        level_t *l = &S.stack[d];
        if (l->kind != L_PLAYLISTS && l->kind != L_PLAYLIST_TRACKS) continue;
        int64_t was = l->kind == L_PLAYLISTS && l->sel < l->items.n ? l->items.ids[l->sel] : 0;
        library_list_free(&l->items);
        level_load(l);
        int sel = l->sel < l->items.n ? l->sel : (l->items.n ? l->items.n - 1 : 0);
        for (int i = 0; was && i < l->items.n; i++)
            if (l->items.ids[i] == was) { sel = i; break; }
        l->sel = sel;
        if (l->top > sel) l->top = sel;
    }
}

/* A library level's rows read into it (its items empty before: a new level,
 * or freed by the caller); what it lists is its kind and its parents */
static void level_load(level_t *l)
{
    if (!library_backed(l->kind) || !S.lib) return;
    if (l->kind == L_CREDIT_TRACKS) library_list_credit_tracks(S.lib, l->parent, l->parent2, &l->items);
    else if (l->kind == L_COMPOSER_TRACKS) library_list_composer_tracks(S.lib, l->parent, l->parent2, &l->items);
    else if (l->kind == L_PLAYLISTS && !l->fav) playlists_load(l);
    else library_list(S.lib, lview(l), l->parent, &l->items);
}

/* Every level is in use (pages opened one from another, ten deep): said,
 * and nothing more opens until <Back> closes one. (Nothing was said, and
 * what followed a push wrote to the level on top as if it were the new one:
 * from Now Playing, <Menu> showed the list under it.) */
int stack_full(void)
{
    if (S.depth < (int)(sizeof S.stack / sizeof S.stack[0])) return 0;
    ui_toast("Too many screens open: <Back> closes one", 2500);
    return 1;
}

/* A level opened: its title the UI's own words (ui) or a name; a list of favourites alone (fav) */
int push_as(list_kind_t kind, const char *title, int64_t parent, int ui, int fav)
{
    if (stack_full()) return 0;
    /* A screen over a value being changed (quick settings, the USB question):
     * the change ends as OK would end it, an EQ's saved. Left on, the wheel
     * went on changing it from the new screen, and backing out of that
     * dropped an EQ change. */
    if (S.editing && S.depth > 0) {
        list_kind_t under = S.stack[S.depth - 1].kind;
        if (under == L_EQ_EDIT || under == L_EQ_BAND) eqe_changed(1);
        S.editing = 0;
    }
    level_t *l = &S.stack[S.depth++];
    memset(l, 0, sizeof *l);
    l->kind = kind;
    snprintf(l->title, sizeof l->title, "%s", title);
    l->title_ui = ui;
    l->parent = parent;
    l->fav = fav;
    if (kind == L_CREDIT_TRACKS || kind == L_COMPOSER_TRACKS) return 1;   /* push_*_tracks() fills it: the album isn't known here */
    if (kind == L_FAV_MENU) favm_load();
    if (kind == L_THEMES) themes_rescan();        /* (a theme copied to the card meanwhile: there without a restart) */
    level_load(l);
    if (kind == L_THEMES) l->sel = S.cur_theme >= 0 ? S.cur_theme : 0;
    if (kind == L_EQ) {                    /* the profiles on the card, now; the current one selected */
        eq_names_load();
        for (int i = 0; i < S.eq_n; i++)
            if (!strcmp(S.eq_names[i], S.eq_name)) l->sel = i + 1;
        ui_toast(S.eq_n ? "<Menu> on an EQ: edit it" : "AutoEQ files go in fathom/eq. Or: New EQ", 2500);
    }
    if (kind == L_LIBRARY) lib_counts_load();
    if (kind == L_QUEUE) queue_opened(l);
    return 1;
}

/* An artist's songs on one album (Artists > artist > album: kind L_CREDIT_TRACKS), or a composer's
 * (L_COMPOSER_TRACKS). */
static void push_tracks_on(list_kind_t kind, const char *title, int64_t who, int64_t album)
{
    if (!push(kind, title, who)) return;
    level_t *l = &S.stack[S.depth - 1];
    l->parent2 = album;
    level_load(l);
}

/* Open an artist found in Search: their Artists page if they're credited on
 * songs, else (an album artist only, like "Various Artists") their albums. */
static void push_artist(int64_t id, const char *name)
{
    int nalbums = 0, ncredited = 0;
    if (S.lib) library_artist_counts(S.lib, id, &nalbums, &ncredited);
    push(ncredited > 0 ? L_CREDIT_ALBUMS : L_ARTIST_ALBUMS, name, id);
}

/* The network can be used now (1). Else (0) Wi-Fi is asked for, or waited
 * for (then: what to do once it has connected, WT_*); or, with neither, why
 * not is said: the device's reason, or `need` where it gives none. */
int net_or_ask(int then, const char *need)
{
    char why[96] = "";
    if (!S.hooks.radio_ready || S.hooks.radio_ready(why, sizeof why) == 0) return 1;
    if (!wifi_ask_if_off(then)) ui_toast(why[0] ? why : need, 2500);
    return 0;
}

/* The network for a screen that waits for it itself (then: WT_AI, WT_CF):
 * 1 it's there; 2 Wi-Fi is on its way (joining, or just turned on:
 * on_its_way): the screen opens and waits; 0 Wi-Fi is off and asked for (the
 * screen opens at "Turn on"), or there's none to have, which is said. */
int net_or_wait(int then, const char *need, int on_its_way)
{
    char why[96] = "";
    if (!S.hooks.radio_ready || S.hooks.radio_ready(why, sizeof why) == 0) return 1;
    if (on_its_way) return 2;
    int r = wifi_ask_if_off(then);
    if (!r) ui_toast(why[0] ? why : need, 2500);
    return r == 2 ? 2 : 0;
}

/* The same for the Lyrics screen (ui_lyrics.c), which has just put itself
 * away: the question, if one is asked, is drawn where it was opened from. */
int ui_net_or_ask(const char *need)
{
    int r = net_or_ask(WT_NONE, need);
    render(R_SNAP);
    return r;
}

/* Close the top level. If it was opened from Now Playing, go back there
 * (unless `stay` asks to remain in the lists, e.g. after "Go to album"). */
void pop_level(int stay)
{
    if (S.depth <= 1) return;
    level_t *l = &S.stack[S.depth - 1];
    int to_np = l->back_to_np && !stay;
    if (S.editing && (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND)) eqe_changed(1);   /* mid-edit: keep it */
    if (l->kind == L_EQ_BAND) qsort(S.eqe.band, (size_t)S.eqe.n, sizeof S.eqe.band[0], band_by_freq);
    if (l->kind == L_EQ_EDIT && S.hooks.eq_preview) S.hooks.eq_preview(NULL);         /* the output's own choice */
    if (l->kind == L_UNINSTALL) uninstall_overlay_close();
    if (l->kind == L_POD_SHOW) { S.pod_ci = -1; S.pod_cur[0] = '\0'; S.pod_ne = 0; }
    if (l->kind == L_PODCASTS) pod_free();
    if (l->kind == L_COVER_FIND) { cf_find_close(); cf_px_free(); }   /* (however it is closed: its search ends) */
    if (l->kind == L_ARTIST_INFO) artist_info_free();                 /* (its lookup too, and its picture given back) */
    if (S.moving && l->kind == L_PLAYLIST_TRACKS) library_playlist_save(S.lib);   /* (a song moved: its file) */
    library_list_free(&l->items);
    S.depth--;
    if (l->kind == L_WIFI_PASS) entry_unkeep();
    S.editing = 0;
    S.moving = 0;
    /* the directory: a request for a level that's gone is dropped, and a list's stations go with it */
    if (S.rd_job && S.rd_job_depth > S.depth) rd_stop();
    if (l->kind == L_RDIR_RESULTS || l->kind == L_RDIR_SEARCH) rd_free_list();
    if (l->kind == L_RDIR_COUNTRIES) rd_free_countries();
    if (to_np) S.now_playing_view = 1;
    if (S.stack[S.depth - 1].kind == L_FAV_MENU) favm_load();   /* (one removed in a list under it: its count) */
    if (S.stack[S.depth - 1].kind == L_UNINSTALL) uninstall_overlay_again();   /* (the USB question closed over it) */
}

void pop(void) { pop_level(0); }

/* Open an overlay-like level (quick settings, context menu) from wherever we
 * are; 0 if it couldn't be (every level in use: Now Playing stays). */
int push_from_here(list_kind_t kind, const char *title, int64_t parent, int ui)
{
    if (!push_as(kind, title, parent, ui, 0)) return 0;
    S.stack[S.depth - 1].back_to_np = S.now_playing_view;
    S.now_playing_view = 0;
    return 1;
}

/* A menu opened from Now Playing (its own, or quick settings): what was
 * opened from it before goes first, with anything opened from that: the
 * queue, a song's info, the artist's page, quick settings and Bluetooth's
 * page from them, left under Now Playing by a long <Back>. Kept, each visit
 * left a level or two more, until all of them were in use. */
void np_levels_close(void)
{
    int d = 1;
    while (d < S.depth && !S.stack[d].back_to_np && !S.stack[d].from_np) d++;
    while (S.depth > d) pop_level(1);
}

/* What to do once Wi-Fi has connected (WT_*; WT_NONE: nothing, not armed), kept with where it was asked: the
 * level on top now, its row, and when */
static void wifi_then_arm(int what)
{
    level_t *l = &S.stack[S.depth - 1];
    S.wifi_then.what = what;
    S.wifi_then.armed = what != WT_NONE;
    S.wifi_then.depth = S.depth;
    S.wifi_then.kind = l->kind;
    S.wifi_then.sel = l->sel;
    S.wifi_then.at = lv_tick_get();
}

/* Something that needs Wi-Fi, with Wi-Fi off: ask to turn it on (1), and
 * once it has connected do `then` (WT_*) where it was asked. On or starting
 * but not connected yet (the 10-20 s after a start, mostly): `then` is kept
 * for when it connects, as after "Turn on", and Wi-Fi is told to look for a
 * network now (2): what was pressed isn't thrown away. With nothing to do
 * then, from Now Playing (wifi_then_run does nothing there), or with no Wi-Fi
 * at all, the caller says why as before (0). WT_AI and WT_CF (Artist info,
 * Album info, Find cover) aren't kept here: their screens open at once and
 * wait for Wi-Fi themselves (net_or_wait), so not connected yet is only
 * told (2), and "Turn on" opens them. */
int wifi_ask_if_off(int then)
{
    if (!S.hooks.wifi_state || !S.hooks.wifi_do) return 0;
    char busy[32] = "";
    ui_wifi_status_t st = {0};
    if (S.hooks.wifi_state(busy, sizeof busy, &st) || busy[0]) {
        char why[96];
        if (then == WT_NONE || S.now_playing_view || st.state == UI_WIFI_CONNECTED || !strcmp(busy, "Stopping")) return 0;
        if (S.hooks.radio_ready && S.hooks.radio_ready(why, sizeof why) == 0) return 0;   /* (usable as it is: a proxy) */
        int waits = then == WT_AI || then == WT_CF;   /* (its screen waits for Wi-Fi itself) */
        if (!waits) wifi_then_arm(then);           /* (then is not WT_NONE here: armed) */
        if (S.hooks.wifi_wake) S.hooks.wifi_wake();
        if (waits) return 2;
        if (then != WT_RDIR) ui_toast(st.usb ? "Waiting for the USB link" : "Waiting for Wi-Fi", 2500);   /* (the directory's lists say it on a line) */
        return 2;
    }
    if (S.stack[S.depth - 1].kind == L_WIFI_ASK) return 1;
    S.wifi_then.what = then;
    S.wifi_then.armed = 0;
    return push_from_here(L_WIFI_ASK, "Turn on Wi-Fi?", 0, 1);
}

/* Wi-Fi connected (or gave up): what "Turn on Wi-Fi" was for. */
static void wifi_then_run(int connected)
{
    if (!S.wifi_then.armed) return;
    S.wifi_then.armed = 0;
    level_t *l = &S.stack[S.depth - 1];
    /* A list of the directory that says "Waiting for Wi-Fi", still open with
     * another screen over it by now (Now Playing, or quick settings and
     * Wi-Fi's page: where one goes to join a network): it is asked for, or
     * says it couldn't connect, all the same. Passed over as moved on from,
     * it said Waiting until <Play> was pressed on it. */
    int d = S.wifi_then.depth;
    if (S.wifi_then.what == WT_RDIR && d >= 1 && d <= S.depth && S.stack[d - 1].kind == S.wifi_then.kind &&
        (d < S.depth || (connected && S.now_playing_view)) && S.rd_state == RD_FAILED && !S.rd_job) {
        char why[96];
        if (!connected) snprintf(S.rd_msg, sizeof S.rd_msg, "%s", "Couldn't connect: Settings > Wi-Fi");
        else if (rd_ready(why, sizeof why)) {
            rd_ask(S.wifi_then.q_null ? NULL : &S.wifi_then.q);
            if (S.rd_job == RD_JOB_LIST) S.rd_job_depth = d;     /* (the answer is for its level, not the one on top) */
        }
        return;
    }
    if (!connected) {
        if (S.depth == S.wifi_then.depth && l->kind == S.wifi_then.kind) {
            if (S.wifi_then.what == WT_RDIR && S.rd_state == RD_FAILED && !S.rd_job) {   /* (its line said Waiting) */
                snprintf(S.rd_msg, sizeof S.rd_msg, "%s", "Couldn't connect: Settings > Wi-Fi");
                render(R_CONTENT);
            }
            ui_toast("Couldn't connect: Settings > Wi-Fi", 2500);
        }
        return;
    }
    if (S.depth != S.wifi_then.depth || l->kind != S.wifi_then.kind) return;   /* moved on */
    if (S.now_playing_view) return;
    if (S.wifi_then.what == WT_RDIR) rd_ask(S.wifi_then.q_null ? NULL : &S.wifi_then.q);
    else if (S.wifi_then.what == WT_POD_SEARCH) pod_search_run();
    else if (S.wifi_then.what == WT_OK && l->sel == S.wifi_then.sel) open_selected();
    render(R_ANIMATE);
}

void ui_usb_prompt(void)
{
    for (int d = 1; d < S.depth; d++)             /* (asked already: under quick settings too, not a second one) */
        if (S.stack[d].kind == L_USB_ASK) return;
    if (S.stack[S.depth - 1].kind == L_CONTEXT) pop_level(1);
    if (S.depth >= (int)(sizeof S.stack / sizeof S.stack[0])) pop_level(1);   /* (every level in use: the top one makes way for the question) */
    uninstall_overlay_close();   /* (Uninstall's screen is over everything: the question would be under it, and its Back took the question) */
    push_from_here(L_USB_ASK, "Connected to a computer", 0, 1);
    render(R_ANIMATE);
}

void ui_bt_forgotten(const char *addr, const char *name)
{
    if (!addr || !addr[0] || !S.hooks.bt_do) return;
    for (int d = 1; d < S.depth; d++)             /* (asked already: not a second one) */
        if (S.stack[d].kind == L_BT_ASK) return;
    snprintf(S.bt_ask, sizeof S.bt_ask, "%s", addr);
    snprintf(S.bt_ask_name, sizeof S.bt_ask_name, "%s", name ? name : "");
    if (S.stack[S.depth - 1].kind == L_CONTEXT) pop_level(1);
    if (S.depth >= (int)(sizeof S.stack / sizeof S.stack[0])) pop_level(1);   /* (every level in use: the top one makes way) */
    uninstall_overlay_close();                    /* (over everything: the question would be under it) */
    if (!push_from_here(L_BT_ASK, "Pair headphones again?", 0, 1)) return;
    render(R_ANIMATE);
    /* why it's asked, and which headphones, where a row's help goes: until a key is pressed, or 7 s
     * ("forgot": a name may be one thing or two, "Buds") */
    char why[200];
    if (S.bt_ask_name[0] && strlen(S.bt_ask_name) <= 28)
        tr_fill(why, sizeof why, "%s forgot this player. To pair again, set the headphones to pairing mode.", S.bt_ask_name, NULL);
    else
        snprintf(why, sizeof why, "%s", tr("The headphones forgot this player. To pair again, set them to pairing mode."));
    toast_show(why, 7000, S.f->sub);
    S.help_shown = 1;
}

void ui_usb_prompt_close(void)
{
    int d = S.depth - 1;
    while (d > 0 && S.stack[d].kind != L_USB_ASK) d--;
    if (d <= 0) return;
    if (d == S.depth - 1) {
        pop();
        render(R_ANIMATE);
        return;
    }
    /* Under something opened over it (quick settings, a page of theirs): taken
     * out from between the levels, which stay as they are; the one that was
     * on it closes to where the question would have. (Left there, it showed
     * again with no cable, and the next cable put a second one on top.) */
    int to_np = S.stack[d].back_to_np;
    memmove(&S.stack[d], &S.stack[d + 1], (size_t)(S.depth - 1 - d) * sizeof S.stack[0]);
    S.depth--;
    if (to_np) S.stack[d].back_to_np = 1;
    /* (what is kept by a level's depth, for the levels that came down one) */
    if (S.rd_job && S.rd_job_depth > d + 1) S.rd_job_depth--;
    if (S.radio_from > d + 1) S.radio_from--;
    if (S.wifi_then.depth > d + 1) S.wifi_then.depth--;
    render(R_CONTENT);
}

static void reset_restart(lv_timer_t *t)
{
    (void)t;
    if (S.hooks.restart) S.hooks.restart();
}

static void open_quick(void)
{
    /* Open already (left under Now Playing, or under a page opened from it:
     * Bluetooth, Wi-Fi): shown, that page closed. A second one over it, each
     * time, used the levels up. */
    for (int d = S.depth - 1; d > 0; d--)
        if (S.stack[d].kind == L_QUICK) {
            while (S.depth > d + 1) pop_level(1);
            S.now_playing_view = 0;
            return;
        }
    if (S.now_playing_view) np_levels_close();
    if (S.stack[S.depth - 1].kind == L_CONTEXT) pop_level(1);
    push_from_here(L_QUICK, "Quick settings", 0, 1);
}

/* Shuffle all songs, or all albums (each played in order): Home's two items, and Menu on Home's
 * Songs and Albums. (Nothing to shuffle: said so, not an empty Now Playing.) */
void shuffle_library(int albums)
{
    if (S.lib && library_empty(S.lib)) toast_show(tr("No music found"), 2000, S.f->body);
    else if (S.player) { player_shuffle_all(S.player, albums); S.now_playing_view = 1; }
}

/* One of Settings' pages (Settings' row `set`), opened from anywhere as if walked to from Home: Back walks
 * out through each. The page's level, for the caller to select a row of and open it (open_selected). */
static level_t *settings_page_open(int set, list_kind_t kind, const char *title)
{
    while (S.depth > 1) pop();
    S.stack[0].sel = home_index(H_SETTINGS);
    push_ui(L_SETTINGS, "Settings", 0);
    S.stack[S.depth - 1].sel = set;
    push_ui(kind, title, 0);
    return &S.stack[S.depth - 1];
}

void home_edit_open(void)
{
    level_t *l = settings_page_open(SET_INTERFACE, L_INTERFACE, "Interface");   /* (as Check for updates goes to About) */
    for (int r = 0, n = list_count(l); r < n; r++)
        if (setting_at(l, r) == ST_HOME_SCREEN) { l->sel = r; break; }
    open_selected();
}

static void open_selected(void)
{
    level_t *l = &S.stack[S.depth - 1];
    int64_t id = (library_backed(l->kind) && l->sel < l->items.n) ? l->items.ids[l->sel] : -1;
    char name[128];
    switch (l->kind) {
    case L_HOME:
        switch (l->sel < S.home_n ? S.home[l->sel] : -1) {
        case H_UPDATE: push_ui(L_UPD_ASK, "Update available", 0); break;
        case H_PACKS: push_ui(L_PACKS, "Language packs", 0); break;   /* (its first row: what the library needs) */
        case H_NOWPLAYING: S.now_playing_view = 1; break;
        case H_QUEUE: push_ui(L_QUEUE, "Queue", 0); break;   /* (Now Playing's Menu > Show queue; Back comes back here) */
        case H_SHUFFLE:
        case H_SHUFFLE_ALBUMS:
            shuffle_library(S.home[l->sel] == H_SHUFFLE_ALBUMS);
            break;
        case H_ALBUMS: push_ui(L_ALBUMS, "Albums", 0); break;
        case H_ARTISTS: push_ui(L_ARTISTS, "Artists", 0); break;
        case H_ALBUM_ARTISTS: push_ui(L_ALBUM_ARTISTS, "Album artists", 0); break;
        case H_SONGS: push_ui(L_SONGS, "Songs", 0); break;
        case H_PLAYLISTS: push_ui(L_PLAYLISTS, "Playlists", 0); break;
        case H_GENRES: push_ui(L_GENRES, "Genres", 0); break;
        case H_COMPOSERS: push_ui(L_COMPOSERS, "Composers", 0); break;
        case H_YEARS: push_ui(L_YEARS, "Years", 0); break;
        case H_FOLDERS: push_ui(L_FOLDER, "Folders", 0); break;
        case H_SEARCH:
            entry_empty();
            search_run();
            push_ui(L_SEARCH, "Search", 0);
            break;
        case H_FAVOURITES: push_ui(L_FAV_MENU, "Favourites", 0); break;
        case H_RECENT_ADDED: push_ui(L_RECENT_ADDED, "Recently added", 0); break;
        case H_HISTORY: push_ui(L_HISTORY, "History", 0); break;
        case H_RADIO: radio_open(0); break;   /* the station playing selected, else your first */
        case H_SETTINGS: push_ui(L_SETTINGS, "Settings", 0); break;
        case H_PODCASTS: pod_open(); break;
        }
        break;
    case L_ALBUMS:
    case L_ARTIST_ALBUMS:
    case L_RECENT_ADDED:
    case L_GENRE_ALBUMS:
    case L_YEAR_ALBUMS:
        if (id >= 0 && library_album_name(S.lib, id, name, sizeof name) == 0) push(L_TRACKS, name, id);
        break;
    case L_GENRES:
        if (id >= 0 && library_genre_name(S.lib, id, name, sizeof name) == 0) push(L_GENRE_ALBUMS, name, id);
        break;
    case L_COMPOSERS:
        if (id >= 0 && library_composer_name(S.lib, id, name, sizeof name) == 0) push(L_COMPOSER_ALBUMS, name, id);
        break;
    case L_COMPOSER_ALBUMS:   /* their works on this album */
        if (id >= 0 && library_album_name(S.lib, id, name, sizeof name) == 0) push_tracks_on(L_COMPOSER_TRACKS, name, l->parent, id);
        break;
    case L_YEARS:
        if (id > 0) { snprintf(name, sizeof name, "%lld", (long long)id); push(L_YEAR_ALBUMS, name, id); }
        break;
    case L_FOLDER:
        if (l->sel >= l->items.n) break;
        if (id < 0) {                        /* a folder: open it */
            if (library_folder_name(S.lib, -id, name, sizeof name) == 0) push(L_FOLDER, name, -id);
        } else if (S.player) {               /* a song: the folder's songs, from this one */
            int64_t *songs = malloc((size_t)l->items.n * sizeof *songs);
            int ns = 0, at = 0;
            for (int i = 0; songs && i < l->items.n; i++)
                if (l->items.ids[i] > 0) { if (i == l->sel) at = ns; songs[ns++] = l->items.ids[i]; }
            if (ns) { player_play(S.player, songs, ns, at); S.now_playing_view = 1; }
            free(songs);
        }
        break;
    case L_HISTORY: push_ui(l->sel == 0 ? L_RECENT_PLAYED : L_MOST_PLAYED, HISTORY[l->sel], 0); break;
    case L_RADIO: {
        if (l->sel == 0) {                       /* Find stations */
            push_ui(L_RDIR, "Find stations", 0);
            break;
        }
        int i = l->sel - 1;
        if (!S.player || i >= S.radio_n) break;
        if (!net_or_ask(WT_OK, "")) break;   /* (one of your stations: only the device's own reason is said) */
        if (rd_on_air(&S.radio[i])) { S.now_playing_view = 1; break; }
        player_radio_play(S.player, S.radio, S.radio_n, i);
        S.radio_from = 0;
        S.now_playing_view = 1;
        break;
    }
    case L_RDIR:
        switch (l->sel) {
        case RD_MENU_SEARCH:
            if (stack_full()) break;
            entry_empty();
            S.find_jump = 0;
            push_ui(L_RDIR_SEARCH, "Search by name", 0);
            rd_free_list();
            break;
        case RD_MENU_RANDOM: {
            rdir_query_t q;
            rd_random_filter(&q, name, sizeof name);
            rd_random(&q);
            break;
        }
        case RD_MENU_POPULAR: {
            rdir_query_t q = {.by = RDIR_POPULAR};
            rd_open_results("Popular", 1, &q, NULL);
            break;
        }
        case RD_MENU_GENRES: push_ui(L_RDIR_GENRES, "Genres", 0); break;
        case RD_MENU_COUNTRIES:
            if (push_ui(L_RDIR_COUNTRIES, "Countries", 0)) rd_ask(NULL);
            break;
        }
        break;
    case L_RDIR_GENRES:
        if (l->sel < RDIR_N_GENRES) {
            rdir_query_t q = {.by = RDIR_TAG};
            rdir_genre_tag(l->sel, q.arg, sizeof q.arg);
            rd_open_results(RDIR_GENRES[l->sel], 1, &q, "tag");
        }
        break;
    case L_RDIR_COUNTRIES:
        if (l->sel < S.rd_cty_n) {
            rdir_query_t q = {.by = RDIR_COUNTRY};
            snprintf(q.arg, sizeof q.arg, "%s", S.rd_cty[l->sel].code);
            snprintf(name, sizeof name, "%s", S.rd_cty[l->sel].name);
            rd_open_results(name, 0, &q, "country");
        } else if (!S.rd_job && S.rd_state == RD_FAILED) {
            rd_ask(NULL);                        /* try again */
        }
        break;
    case L_RDIR_RESULTS:
        if (S.rd_n <= 0) { if (!S.rd_job && S.rd_state == RD_FAILED) rd_ask(&S.rd_q); }
        else if (l->sel == 0) rd_random(&S.rd_q);
        else rd_play(S.rd_st, S.rd_meta, S.rd_n, l->sel - 1);
        break;
    case L_RDIR_SEARCH:   /* (the letters: ui_key) */
        if (S.rd_n > 0) rd_play(S.rd_st, S.rd_meta, S.rd_n, l->sel - 1);
        else if (!S.rd_job && S.rd_state == RD_FAILED) rd_ask(&S.rd_q);
        break;
    case L_ALBUM_ARTISTS:
        if (id >= 0 && library_artist_name(S.lib, id, name, sizeof name) == 0) push(L_ARTIST_ALBUMS, name, id);
        break;
    case L_ARTISTS:
        if (id >= 0 && library_artist_name(S.lib, id, name, sizeof name) == 0) push(L_CREDIT_ALBUMS, name, id);
        break;
    case L_CREDIT_ALBUMS:   /* their songs on this album */
        if (id >= 0 && library_album_name(S.lib, id, name, sizeof name) == 0) push_tracks_on(L_CREDIT_TRACKS, name, l->parent, id);
        break;
    case L_BT_ASK: {
        int yes = l->sel == 0;
        pop();
        if (!yes || !S.hooks.bt_do) break;
        S.hooks.bt_do(UI_BT_REPAIR, S.bt_ask);
        /* Bluetooth's page: what it's doing shows there, and the headphones when they're found */
        if (S.now_playing_view || S.stack[S.depth - 1].kind != L_BLUETOOTH) push_from_here(L_BLUETOOTH, "Bluetooth", 0, 1);
        break;
    }
    case L_BL_ASK: {
        int yes = l->sel == 0;
        pop();
        if (yes && S.hooks.bootloader_do) S.hooks.bootloader_do();
        break;
    }
    case L_WIFI_ASK:
        pop();
        if (l->sel == 0 && S.hooks.wifi_do) {
            S.hooks.wifi_do(UI_WIFI_TOGGLE, NULL, NULL);
            settings_set_int("wifi.on", 1);
            if (S.wifi_then.what == WT_AI) {       /* Artist info, Album info: the page now, which waits for Wi-Fi itself */
                ai_then_run();
                break;
            }
            if (S.wifi_then.what == WT_CF) {       /* Find cover: the same */
                cover_then_run();
                break;
            }
            wifi_then_arm(S.wifi_then.what);       /* (where it was asked: the level under the question, on top again) */
            ui_toast("Turning on Wi-Fi", 1500);
        }
        break;
    case L_UPD_ASK:
        if (l->sel == 0) {
            /* Settings > About > Check for updates, as if chosen there (it
             * offers to turn on Wi-Fi first if it's off) */
            level_t *a = settings_page_open(SET_ABOUT, L_ABOUT, "About");
            int rows = list_count(a);               /* (the device's rows: about_n) */
            for (int r = 0; r < rows; r++)          /* Check for updates (What's new may come first) */
                if (about_row(r) == AB_CHECK) { a->sel = r; break; }
            open_selected();
        } else {
            const char *tag = update_offered();
            if (tag) {
                settings_set("update.ignored", tag);
                settings_save();
            }
            pop();
            home_sync();
            ui_toast("Hidden until a newer version", 2000);
        }
        break;
    case L_USB_ASK:
        pop();
        if (l->sel == 0 && S.hooks.usb_drive) S.hooks.usb_drive();
        if (l->sel == 1 && S.hooks.usb_dac) S.hooks.usb_dac();
        break;
    case L_HOME_EDIT: {
        int h = S.home_order[l->sel];
        if (h == H_SETTINGS) { ui_toast("Settings always stays on Home", 1500); break; }
        S.home_hidden[h] = !S.home_hidden[h];
        home_changed();
        break;
    }
    case L_PLAYLISTS:
        if (l->sel >= l->items.n) break;       /* (no row: -1 is that, and a smart playlist's number) */
        if (id < 0 && -id < LIB_SMART_N) push(L_SMART_TRACKS, tr(library_smart_name((int)-id)), -id);
        else if (id >= 0 && library_playlist_name(S.lib, id, name, sizeof name) == 0) push(L_PLAYLIST_TRACKS, name, id);
        break;
    case L_TRACKS:
    case L_CREDIT_TRACKS:
    case L_COMPOSER_TRACKS:
    case L_SONGS:
    case L_PLAYLIST_TRACKS:
    case L_SMART_TRACKS:
    case L_FAVOURITES:
    case L_RECENT_PLAYED:
    case L_MOST_PLAYED:
        if (id >= 0 && S.player) {
            player_play(S.player, l->items.ids, l->items.n, l->sel);
            S.now_playing_view = 1;
        }
        break;
    case L_WIFI:
        if (!S.hooks.wifi_do) break;
        int net, row = wifi_row(l->sel, &net);
        if (row == WR_TOGGLE) {
            /* (what it is now, as the toggle will find it: the list's copy is from its last
             * refresh, and a start that ended since saved the opposite of what was pressed) */
            char busy[sizeof S.wifi_busy] = "";
            int on = S.hooks.wifi_state ? S.hooks.wifi_state(busy, sizeof busy, NULL) : S.wifi_on;
            S.hooks.wifi_do(UI_WIFI_TOGGLE, NULL, NULL);   /* (while it says Starting: off) */
            /* ("Stopping" with Wi-Fi not on: turned off while it started, which it says from that press
             * on; pressed again it still turns off, as while it said Starting) */
            settings_set_int("wifi.on", !on && strcmp(busy, "Starting") && strcmp(busy, "Stopping"));
        } else if (row == WR_LINK) {
            if (S.wifi_st.state == UI_WIFI_CONNECTED) {
                char t[80];
                if (S.wifi_st.usb) snprintf(t, sizeof t, "USB network: %s", S.wifi_st.ip);
                else {
                    char dbm[16];
                    snprintf(dbm, sizeof dbm, "%d", S.wifi_st.dbm);
                    tr_fill(t, sizeof t, "%s, signal %s dBm", S.wifi_st.ip, dbm);
                }
                ui_toast(t, 2500);
            }
        } else if (row == WR_SEARCH) {
            S.hooks.wifi_do(UI_WIFI_SCAN, NULL, NULL);
        } else if (net < S.wifi_n) {
            const ui_wifi_net_t *w = &S.wifi[net];
            if (w->connected) ui_toast("Connected", 1000);
            else if (w->secured == UI_WIFI_WPA3_ONLY && !w->saved) ui_toast("WPA3 only: the H2 can't join it", 2500);
            else if (w->saved || !w->secured) S.hooks.wifi_do(UI_WIFI_CONNECT, w->ssid, "");
            else if (!stack_full()) {                      /* a new network: its password */
                snprintf(S.wifi_pass_ssid, sizeof S.wifi_pass_ssid, "%s", w->ssid);
                entry_keep();
                char t[80];
                tr_fill(t, sizeof t, "Password for %s", w->ssid, NULL);
                push(L_WIFI_PASS, t, 0);
                ui_toast("<Play> adds a letter, <Menu>: a A 0 !", 2500);
            }
        }
        break;
    case L_SHARE:
        if (!S.hooks.share_do) break;
        if (l->sel == 0) {
            S.hooks.share_do(UI_SHARE_TOGGLE);
            if (!S.share_on && !wifi_ask_if_off(WT_NONE)) ui_toast("On while Wi-Fi is connected", 2000);
        } else if (S.share.state != UI_SHARE_ON) {
            if (S.share.state == UI_SHARE_WAITING) ui_toast("Settings > Wi-Fi: join a network", 2000);
        } else if (l->sel == 1) {
            ui_toast("Finder: https://fathom-h2.local", 3500);
        } else if (l->sel == 2) {
            ui_toast("Windows: Map network drive", 3000);
        } else if (l->sel == 5) {
            ui_toast("Compare it when the computer asks", 3000);
        } else if (l->sel == 6) {
            S.hooks.share_do(UI_SHARE_NEW_PASSWORD);
            ui_toast("New password: computers ask for it again", 2500);
        }
        share_look();
        render(R_CONTENT);
        break;
    case L_SCROBBLE: scrobble_ok(l->sel); render(R_CONTENT); break;
    case L_SSH:
        if (!S.hooks.ssh_do) break;
        if (l->sel == 0) {
            S.hooks.ssh_do(UI_SSH_TOGGLE);
            if (!S.ssh_on) ui_toast("On, over USB and Wi-Fi", 2500);
        } else if (S.ssh.state != UI_SSH_ON) {
        } else if (l->sel == 1 || l->sel == 2) {
            ui_toast("SFTP too: the music is in /mnt/sd/Music", 3000);
        } else if (l->sel == 5) {
            S.hooks.ssh_do(UI_SSH_NEW_PASSWORD);
            ui_toast("New password: the old one stops working", 2500);
        }
        ssh_look();
        render(R_CONTENT);
        break;
    case L_BLUETOOTH:
        if (!S.hooks.bt_do) break;
        S.bt_back_to = S.bt_back_gone = 0;
        if (l->sel == 0) S.hooks.bt_do(UI_BT_TOGGLE, NULL);
        else if (l->sel == 1) S.hooks.bt_do(UI_BT_SCAN, NULL);
        else if (l->sel == 2) {
            S.hooks.bt_do(UI_BT_RANGE, NULL);
            S.bt_back_to = l->sel;                 /* Bluetooth starts again: its rows go, and come back */
            ui_toast(settings_get_int("bluetooth.range", UI_BT_RANGE_DEFAULT) ? "Longer range: lower bitrate, no aptX. Reconnecting"
                                                            : "Best sound. Reconnecting", 2500);
        }
        else if (l->sel == 3) {
            settings_set_int("bluetooth.ear_pause", !settings_get_int("bluetooth.ear_pause", 1));
            render(R_CONTENT);
        }
        else if (l->sel - BT_DEV_ROW < S.bt_n) S.hooks.bt_do(UI_BT_PRESS, S.bt[l->sel - BT_DEV_ROW].addr);
        break;
    case L_SETTINGS: {
        static const list_kind_t sub[] = {L_SOUND, L_PLAYBACK, L_INTERFACE, L_WIFI, L_BLUETOOTH, L_POD_SETTINGS, L_DISPLAY,
                                          L_LIBRARY, L_USB, L_SHARE, L_POWER, L_SSH, L_ABOUT};   /* (as SETTINGS) */
        push_ui(sub[l->sel], SETTINGS[l->sel], 0);
        if (sub[l->sel] == L_WIFI && S.hooks.wifi_do) S.hooks.wifi_do(UI_WIFI_SCAN, NULL, NULL);   /* fresh networks */
        break;
    }
    case L_ABOUT:
        if (about_row(l->sel) == AB_INFO && !strcmp(S.about_lbl[l->sel], "Clock") && S.hooks.clock_set) {
            clock_open();
        } else if (about_row(l->sel) == AB_WHATSNEW) {
            whats_new_open();
        } else if (about_row(l->sel) == AB_TIPS) {
            points_open(POINTS_WELCOME);
        } else if (about_row(l->sel) == AB_CHECK) {    /* Check for updates: from here, or */
            if (stack_full() || wifi_ask_if_off(WT_OK)) break;
            S.hooks.update_do(UI_UPD_CHECK);
            push_ui(L_UPDATE, "Updates", 0);
        } else if (about_row(l->sel) == AB_AUTO) {     /* by itself (on by default) */
            int on = !settings_get_int("update.auto", UI_UPDATE_AUTO_DEFAULT);
            settings_set_int("update.auto", on);
            settings_save();
            if (on) ui_toast("Three times a day, while the player rests on Wi-Fi", 3000);
        } else if (about_row(l->sel) == AB_BOOTLOADER) {
            /* asked first, with what it is going to do where a row's help goes: until a key is pressed, or 8 s */
            if (stack_full() || !push_ui(L_BL_ASK, "Update the bootloader?", 0)) break;
            toast_show(tr("The player restarts, updates its bootloader and starts again. Keep it on until it has."), 8000, S.f->sub);
            S.help_shown = 1;
        } else if (about_row(l->sel) == AB_UNINSTALL) {
            if (stack_full()) break;
            uninstall_look();
            if (S.uni.state != UI_UNI_PENDING) S.hooks.uninstall_do(UI_UNI_CHECK);
            S.uni_armed = 0;
            push_ui(L_UNINSTALL, "Uninstall Fathom", 0);
            ui_uninstall_changed();
        } else if (about_row(l->sel) == AB_RESET) {   /* Reset all settings: press twice */
            uint32_t now = lv_tick_get();
            if (pressed_again(&S.reset_armed, now)) {
                int used = settings_get_int("battery.used", 0);   /* (the battery's wear: not a setting) */
                /* (nor which bootloader was tried or told of: one that failed isn't tried again by itself) */
                char bl_auto[64], bl_told[64];
                snprintf(bl_auto, sizeof bl_auto, "%s", settings_get("update.bootloader_auto", ""));
                snprintf(bl_told, sizeof bl_told, "%s", settings_get("update.bootloader_told", ""));
                settings_reset();
                if (used) settings_set_int("battery.used", used);
                if (bl_auto[0]) settings_set("update.bootloader_auto", bl_auto);
                if (bl_told[0]) settings_set("update.bootloader_told", bl_told);
                library_set_album_artists(S.lib, album_artists_on());
                home_load();
                S.stack[0].sel = home_index(H_SETTINGS);
                if (S.hooks.brightness) S.hooks.brightness(brightness());
                if (S.hooks.screen_timeout) S.hooks.screen_timeout(screen_timeout());
                ui_set_theme(0);
                if (S.hooks.restart) {
                    /* the rest (language, sound, levelling, shuffle, Wi-Fi...) is
                     * set at start: start again, once the message has been seen */
                    ui_toast("Settings reset. Starting again", 2000);
                    lv_timer_t *rt = lv_timer_create(reset_restart, 1500, NULL);
                    if (rt) lv_timer_set_repeat_count(rt, 1);
                } else {
                    ui_toast("Settings reset", 1500);
                }
            } else {
                press_arm(&S.reset_armed, now, "Press again to reset all settings");
            }
        }
        break;
    case L_UPDATE: update_ok(l->sel); break;
    case L_UNINSTALL: uninstall_ok(l->sel); break;
    case L_PACKS: packs_ok(l->sel); break;
    case L_BATTERY:
        if (l->sel == 0) {                         /* the range: 24 hours or 7 days */
            S.bat_days = S.bat_days == 7 ? 1 : 7;
            battery_load();
        } else if (l->sel == 1) {
            if (!S.bat.have_since) { ui_toast("Not since a full charge yet", 2000); break; }
            S.bat_span = -1;
            push_ui(L_BAT_SPAN, "Since full charge", 0);
        } else if (S.bat.nspans) {
            push_ui(L_BAT_HISTORY, "History", 0);
        }
        break;
    case L_UNREAD: {                               /* where the file is, in full */
        char path[1024];
        if (S.lib && S.lib_unread > 0 && library_unread(S.lib, l->sel, path, sizeof path) == 0)
            toast_show(!strncmp(path, "/mnt/sd/", 8) ? path + 8 : path, 6000, S.f->body);
        break;
    }
    case L_BAT_HISTORY:
        if (l->sel < S.bat.nspans) {
            char day[32];
            S.bat_span = l->sel;
            bat_day(day, sizeof day, S.bat.span[l->sel].start);
            push(L_BAT_SPAN, day, 0);
        }
        break;
    case L_EQ:
        if (!S.hooks.eq_set) break;
        if (l->sel == 0) S.hooks.eq_set("");
        else if (l->sel - 1 < S.eq_n) S.hooks.eq_set(S.eq_names[l->sel - 1]);
        else eqe_new();
        break;
    case L_EQ_EDIT: {
        int n = S.eqe.n, r = l->sel - 1;                         /* (r: the row after the name's) */
        if (l->sel == 0) {                                       /* its name: typed again */
            if (stack_full()) break;
            snprintf(S.rename_eq_from, sizeof S.rename_eq_from, "%s", S.eqe_name);
            rename_open("EQ name", S.eqe_name, 0, 2);
        } else if (r == 0) S.editing = 1;                        /* the preamp, with the wheel */
        else if (r <= n) {
            char t[80], hz[24];
            fmt_hz(hz, sizeof hz, S.eqe.band[r - 1].fc);
            snprintf(t, sizeof t, "%s %s", tr(EQ_TYPE_NAME[S.eqe.band[r - 1].type]), hz);
            push(L_EQ_BAND, t, r - 1);
        } else if (r == n + 1 && n < EQ_MAX_BANDS) {             /* a flat peak at 1 kHz, to shape */
            if (stack_full()) break;
            S.eqe.band[n] = (eq_band_t){EQ_PEAK, 1000, 0, 1};
            S.eqe.n++;
            eqe_changed(1);
            char t[80], hz[24];
            fmt_hz(hz, sizeof hz, 1000);
            snprintf(t, sizeof t, "%s %s", tr(EQ_TYPE_NAME[EQ_PEAK]), hz);
            push(L_EQ_BAND, t, n);
        } else {                                                 /* delete: press twice */
            uint32_t now = lv_tick_get();
            if (pressed_again(&S.eqe_del_armed, now)) {
                if (S.hooks.eq_remove && S.hooks.eq_remove(S.eqe_name) == 0) {
                    pop();                                       /* back to the list, without it */
                    eq_names_load();
                    level_t *up = &S.stack[S.depth - 1];
                    if (up->sel > S.eq_n + 1) up->sel = S.eq_n + 1;
                    ui_toast("EQ deleted", 1500);
                } else {
                    ui_toast("Couldn't delete it", 2000);
                }
            } else {
                press_arm(&S.eqe_del_armed, now, "Press again to delete this EQ");
            }
        }
        break;
    }
    case L_EQ_BAND: {
        int b = (int)l->parent;
        if (b < 0 || b >= S.eqe.n) break;
        if (l->sel == 0) {                                       /* the type: the next one */
            S.eqe.band[b].type = (eq_type_t)((S.eqe.band[b].type + 1) % 3);
            eqe_changed(1);
        } else if (l->sel <= 3) {
            S.editing = 1;
        } else {                                                 /* remove */
            memmove(&S.eqe.band[b], &S.eqe.band[b + 1], (size_t)(S.eqe.n - b - 1) * sizeof S.eqe.band[0]);
            S.eqe.n--;
            eqe_changed(1);
            pop();
        }
        break;
    }
    case L_THEME_EDIT: case L_THEME_COLOURS: the_ok(l); break;
    case L_PODCASTS:
        if (l->sel == 0) {                        /* Find podcasts */
            if (stack_full()) break;
            entry_empty();
            S.find_jump = 0;                      /* (one still under way: its answer doesn't move the selection) */
            if (S.pod_search != 0) { S.pod_search = -1; S.pod_nf = 0; }
            push_ui(L_POD_SEARCH, "Find podcasts", 0);
        } else if (l->sel - 1 < S.pod_n) {
            pod_open_show(l->sel - 1);
        } else if (S.pod_opml[0] && podsync_import_opml(S.pod_opml) == 0) {
            ui_toast("Adding its shows\xE2\x80\xA6", 2000);
        }
        break;
    case L_POD_SHOW: pod_play_episode(l->sel); break;
    case L_POD_CHAPTERS:
        if (S.player && l->sel < S.pod_nch && S.now.podcast) {
            player_seek_by(S.player, (int)S.pod_ch[l->sel].start_ms - (int)S.now.pos_ms);
            if (!S.now.playing) player_pause(S.player, 0);
            pop();
            S.now_playing_view = 1;
        }
        break;
    case L_POD_SEARCH:                            /* a show found: add it */
        if (l->sel >= 1 && l->sel - 1 < S.pod_nf) {
            const pod_show_t *f = &S.pod_found[l->sel - 1];
            if (pod_subscribed(f->url)) ui_toast("Already in your podcasts", 1500);
            else if (podsync_subscribe(f) == 0) {
                if (S.pod_n < POD_MAX_SHOWS) S.pod_shows[S.pod_n++] = *f;   /* (marked Added now; read again later) */
                ui_toast("Added: reading its episodes", 2000);
            }
        }
        break;
    case L_THEMES: {
        if (l->sel >= S.n_themes) { the_open(-1); break; }   /* New basic theme */
        const theme_t *th = &S.themes[l->sel];
        if (th->status == THEME_ERROR) { ui_toast(th->note, 4000); break; }
        /* (a theme with pictures and fonts of its own takes a moment to set up: said while it does,
         * the toast drawn now, before the work holds up the screen) */
        int other = l->sel != S.cur_theme;
        long t0 = (long)clock_us(), t1 = t0;
        if (other) { ui_toast("Setting theme\xE2\x80\xA6", 60000); lv_refr_now(NULL); t1 = (long)clock_us(); }
        ui_set_theme(l->sel);
        if (other) {
            /* the new theme's first picture drawn now, with the toast still over it: its fonts'
             * letters and its pictures are made the first time they're drawn, and that, not
             * setting it up, is most of the wait */
            long t2 = (long)clock_us();
            lv_refr_now(NULL);
            long t3 = (long)clock_us();
            toast_hide(NULL);
            fprintf(stderr, "theme: %s chosen: %ld ms (the toast %ld, setting up %ld, the first picture %ld)\n", th->name,
                    (t3 - t0) / 1000, (t1 - t0) / 1000, (t2 - t1) / 1000, (t3 - t2) / 1000);
        }
        if (th->status == THEME_WARN) ui_toast(th->note, 4000);
        break;
    }
    case SETTING_PAGES:
        setting_ok(setting_at(l, l->sel));
        break;
    case L_CONTEXT: if (l->sel < S.ctx_n) run_context(S.ctx[l->sel]); break;
    case L_SEARCH:
        if (l->sel >= 1) {
            int64_t rid;
            int kind = search_kind(l->sel - 1, &rid);
            if (rid < 0) break;
            if (kind == 0 && library_artist_name(S.lib, rid, name, sizeof name) == 0) push_artist(rid, name);
            else if (kind == 1 && library_album_name(S.lib, rid, name, sizeof name) == 0) push(L_TRACKS, name, rid);
            else if (kind == 2 && S.player) {    /* the songs found, from this one */
                int at = 0;
                for (int i = 0; i < S.found.n_songs; i++)
                    if (S.found.songs[i] == rid) { at = i; break; }
                player_play(S.player, S.found.songs, S.found.n_songs, at);
                S.now_playing_view = 1;
            }
        }
        break;
    case L_FAV_MENU:
        if (l->sel >= S.favm_rows) break;
        switch (S.favm_row[l->sel]) {
        case FAVM_SONGS: push_ui(L_FAVOURITES, "Favourite songs", 0); break;
        case FAVM_ALBUMS: push_fav(L_ALBUMS, "Favourite albums"); break;
        case FAVM_ARTISTS: push_fav(L_ARTISTS, "Favourite artists"); break;
        case FAVM_PLAYLISTS: push_fav(L_PLAYLISTS, "Favourite playlists"); break;
        case FAVM_RADIO: radio_open(1); break;   /* your stations: Radio, as Home opens it */
        }
        break;
    case L_NP_FAVS: {                          /* this song, album or artist: a favourite or not */
        if (l->sel >= S.npf_n || !S.lib) break;
        int k = S.npf_kind[l->sel], on;
        int64_t fid = S.npf_id[l->sel];
        if (k == NPF_SONG) {
            on = library_favourite(S.lib, fid) <= 0;
            library_set_favourite(S.lib, fid, on);
            S.fav_gen++;                       /* (Now Playing's mark asks again) */
        } else {
            lib_fav_t f = k == NPF_ALBUM ? LIB_FAV_ALBUM : LIB_FAV_ARTIST;
            on = !library_fav(S.lib, f, fid);
            library_set_fav(S.lib, f, fid, on);
        }
        ui_toast(on ? "Added to favourites" : "Removed from favourites", 1500);
        favs_changed();
        render(R_CONTENT);
        break;
    }
    case L_PICK_PLAYLIST: {
        int64_t pl;
        if (l->parent != S.pick_gen) {         /* left open while another was used: its songs are gone */
            pop();
            ui_toast("Choose Add to playlist again", 2000);
            break;
        }
        if (l->sel == 0) {                     /* a new one: "Playlist N" (renamed from its menu) */
            char nm[48];
            library_playlist_new_name(S.lib, nm, sizeof nm);
            pl = library_playlist_create(S.lib, nm);
        } else {
            pl = S.pick_pls.ids[l->sel - 1];
        }
        char msg[192] = "Can't write the playlist";
        if (pl > 0 && library_playlist_add(S.lib, pl, S.pick_ids.ids, S.pick_ids.n) == 0) {
            char nm[128] = "";
            library_playlist_name(S.lib, pl, nm, sizeof nm);
            tr_fill(msg, sizeof msg, "Added to %s", nm, NULL);
        }
        pop();
        playlists_changed();                   /* (the new one, the count, in the lists under the menu) */
        ui_toast(msg, 1500);
        break;
    }
    case L_QUEUE:
        if (S.player && l->sel < list_count(l)) queue_play_row(l, l->sel);
        break;
    default: break;
    }
}

void ui_covers_changed(void)
{
    /* covers made since they were asked for (a scan finding them in the
     * background): the lists' thumbnails forgotten and drawn again, and Now
     * Playing's cover, if it had none */
    covers_reset(1);
    if (S.now_playing_view && S.player && !S.now.radio && !S.now.podcast) load_art();
    render(R_CONTENT);
}

void ui_library_changed(void)
{
    /* Refreshed in place (a background scan may finish while you listen or
     * browse): every open list is read again, keeping its place where it can. */
    S.lib_gen++;
    covers_reset(1);
    finish_transition();
    pending_free();
    for (int d = 0; d < S.depth; d++) {
        level_t *l = &S.stack[d];
        if (!library_backed(l->kind) || !S.lib) continue;
        int64_t was = l->sel < l->items.n ? l->items.ids[l->sel] : -1;
        library_list_free(&l->items);
        level_load(l);
        int sel = l->sel < l->items.n ? l->sel : (l->items.n ? l->items.n - 1 : 0);
        for (int i = 0; i < l->items.n; i++)
            if (l->items.ids[i] == was) { sel = i; break; }
        l->sel = sel;
        if (l->top > sel) l->top = sel;
    }
    if (level_find(L_SEARCH) >= 0) {   /* (Search wherever it is: under a menu or an album it found, too) */
        search_run();
        search_settle();   /* (the answer waited for: the results before the change name songs that may be gone) */
    }
    if (level_find(L_LIBRARY) >= 0) lib_counts_load();
    render(R_SNAP);
}

void ui_wifi_changed(void)
{
    ui_wifi_status_t st = {0};
    char busy[32];
    int on = S.hooks.wifi_state ? S.hooks.wifi_state(busy, sizeof busy, &st) : 0;
    /* the header's icon: hidden with Wi-Fi off, dimmed while it's on with no
     * network (it showed only while one was being joined: Wi-Fi on and out of
     * range looked off), full once connected */
    int link = !on ? 0 : st.state == UI_WIFI_CONNECTED ? 2 : 1;
    if (link != S.wifi_link) {
        S.wifi_link = link;
        if (S.header) render_header_status();
    }
    if (link == 2) wifi_then_run(1);
    page_changed(L_WIFI, PC_QUICK);
}

void ui_share_changed(void) { page_changed(L_SHARE, 0); }

void ui_ssh_changed(void) { page_changed(L_SSH, 0); }

void ui_bt_changed(void) { page_changed(L_BLUETOOTH, PC_QUICK); }

void ui_set_eq(const char *profile, const char *output)
{
    snprintf(S.eq_name, sizeof S.eq_name, "%s", profile ? profile : "");
    snprintf(S.eq_out, sizeof S.eq_out, "%s", output ? output : "");
    if (S.depth > 0) render(R_CONTENT);
}

/* With the screen off nothing is drawn or sent to the panel (LVGL takes no
 * invalidations, renders are put off, scrolling text stops): keys and the
 * player carry on as usual. Woken, the screen is drawn whole, as it is now. */
void ui_set_awake(int on)
{
    if (S.asleep == !on) return;
    S.asleep = !on;
    if (!S.header) return;
    if (!on) {
        /* Nothing more is drawn from here: what the panel holds is the screen
         * as it was. (The covers given back first, their pictures hidden, were
         * drawn so once more: a cover flow's panel gone, the rows under it,
         * which are another list's, were what the panel held, and what showed
         * for a moment when the screen came back on. Seen in a screenshot of
         * the owner's H2, its screen off in Albums: Home's rows under
         * "Albums", 2026-11-25.) */
        lv_display_enable_invalidation(NULL, false);
        covers_free();                        /* (read again when the screen's back) */
        flow_free();
        render_header_status();               /* (the charging pulse stops) */
        marquee_set(0);
        if (S.marquee_timer) lv_timer_pause(S.marquee_timer);
        anim_arm();                           /* (a strip of frames stops) */
        lyrics_awake(0);
        return;
    }
    lv_display_enable_invalidation(NULL, true);
    render_mode_t m = S.wake_mode;
    S.wake_mode = R_CONTENT;
    render(m);
    lyrics_awake(1);
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
    marquee_arm();
    anim_arm();
    rows_ahead_awake();
}

void ui_set_pure(int pure, int bitperfect)
{
    if (S.pure == !!pure && S.bitperfect == !!bitperfect) return;
    S.pure = !!pure;
    S.bitperfect = !!bitperfect;
    if (S.depth > 0) render(R_CONTENT);
}

void ui_set_output(const char *name)
{
    snprintf(S.output, sizeof S.output, "%s", name ? name : "");
    if (S.now_playing_view) render(R_CONTENT);
}

static void key_do(ui_key_t k);

void ui_key(ui_key_t k)
{
    int wheel = (k == UI_KEY_UP || k == UI_KEY_DOWN) && !S.now_playing_view && !S.asleep;
    long t0 = ui_timing() || wheel ? (long)clock_us() : 0;
    g_last_key_ms = lv_tick_get();
    if (wheel) {
        g_spinning = lv_tick_elaps(g_last_step_ms) < SPIN_MS;
        g_last_step_ms = lv_tick_get();
    }
    g_wheel_step = wheel;
    key_do(k);
    g_spinning = g_wheel_step = 0;
    if (t0) {
        long us = (long)clock_us() - t0;
        if (wheel) scroll_timing_key(us);
        if (!ui_timing()) return;
        ui_took("a key", us);
        if (us > 15000) fprintf(stderr, "flow: a key took %ld ms\n", us / 1000);
    }
}

void ui_media_key(ui_key_t k)
{
    S.media_key = 1;
    ui_key(k);
    S.media_key = 0;
}

/* Prev's (0) or Next's (1) light, a layout's prev_key and next_key states: on
 * for ms (a skip: half a second; winding: a little longer than its repeat, so it
 * stays on while the key is held), then off by itself */
static lv_timer_t *g_key_lit_timer;

static void key_lit_tick(lv_timer_t *t)
{
    uint32_t now = lv_tick_get();
    int changed = 0;
    for (int i = 0; i < 2; i++)
        if (S.key_lit[i] && (int32_t)(now - S.key_lit[i]) >= 0) { S.key_lit[i] = 0; changed = 1; }
    if (!S.key_lit[0] && !S.key_lit[1]) lv_timer_pause(t);
    if (changed) render(R_CONTENT);
}

static void key_light(int which, uint32_t ms)
{
    S.key_lit[which] = lv_tick_get() + ms;
    if (!S.key_lit[which]) S.key_lit[which] = 1;      /* (0 means off) */
    if (!g_key_lit_timer) g_key_lit_timer = lv_timer_create(key_lit_tick, 50, NULL);
    if (g_key_lit_timer) lv_timer_resume(g_key_lit_timer);
}

static void key_do(ui_key_t k)
{
    /* a toast held until <Back>: <Back> puts it away, and does nothing else */
    if (S.toast_held && k == UI_KEY_BACK) {
        toast_hide(NULL);
        return;
    }
    /* the screen as it is, before this key changes any of it: the texts put back from
     * scrolling (marquee_arm) marked the title and the rows to be drawn again, and a
     * copy of the screen (capture_copy) then drew them first, every OK and Back */
    if (k == UI_KEY_OK || k == UI_KEY_BACK || k == UI_KEY_BACK_LONG) capture();
    int had_help = S.help_shown;
    help_hide();
    /* (a media key with the screen off: no text set scrolling, which went on
     * 60 times a second until the screen came on; waking arms it) */
    if (!S.asleep) marquee_arm();
    level_t *l = &S.stack[S.depth - 1];
    player_t *pl = S.player;
    if (S.upd_ov && update_overlay_key(k)) return;
    if (S.scan_ov && scan_overlay_key(k)) return;
    if (S.wn_ov && whats_new_key(k)) return;
    if (S.lyr_ov && (k == UI_KEY_BACK_LONG || k == UI_KEY_MENU_LONG)) {
        /* a long Back: Now playing, as anywhere; a long Menu: quick settings (over
         * the lyrics they'd open unseen: these go first) */
        lyrics_close();
        if (k == UI_KEY_BACK_LONG) {
            S.now_playing_view = 1;
            render(R_ANIMATE);
            return;
        }
    }
    if (S.lyr_ov && lyrics_key(k)) return;
    if (S.uni_ov && uninstall_overlay_key(k)) return;
    if (scrobble_overlay_key(k)) { render(R_ANIMATE); return; }
    if (S.clk_ov && clock_key(k)) return;
    /* Typing: <Prev> and <Next> move the cursor through what's typed (not the
     * track: a letter wrong at the start no longer means deleting the rest).
     * With the screen off, and from the headphones' buttons, they are the
     * track's as everywhere: nobody is typing with those. */
    if (!S.asleep && !S.media_key && !S.now_playing_view && typing_on(l) && (k == UI_KEY_PREV || k == UI_KEY_NEXT)) {
        int cur = entry_cur();
        int len = (int)strlen(S.entry);
        if (k == UI_KEY_PREV && cur > 0) S.entry_back = len - entry_before(S.entry, cur);
        if (k == UI_KEY_NEXT && S.entry_back > 0) S.entry_back = len - entry_after(S.entry, cur);
        render(R_CONTENT);
        return;
    }
    /* keys that do the same thing everywhere */
    switch (k) {
    case UI_KEY_PLAY: if (pl) player_toggle_pause(pl); render(R_CONTENT); return;
    case UI_KEY_PREV: if (pl) player_prev(pl); key_light(0, 500); render(R_CONTENT); return;
    case UI_KEY_NEXT:
        if (pl && !player_next(pl)) ui_toast("End of queue", 1500);   /* (the song plays on) */
        key_light(1, 500);
        render(R_CONTENT);
        return;
    case UI_KEY_MENU:   /* context menu; pressing again closes it (or quick settings) */
        if (!S.now_playing_view && l->kind == L_WIFI_PASS) {   /* a password: the next group (a, A, 0, !) */
            int g = 0, ng = (int)(sizeof PASS_GROUPS / sizeof PASS_GROUPS[0]);
            while (g < ng && PASS_GROUPS[g] <= S.entry_ch) g++;
            S.entry_ch = PASS_GROUPS[g % ng];
            render(R_CONTENT);
            return;
        }
        if (!S.now_playing_view && typing_on(l)) {      /* typing: finished (Results, Search, Done) */
            entry_finish(l);
            render(R_ANIMATE);
            return;
        }
        if (!S.now_playing_view && l->kind == L_HOME_EDIT && !had_help) {   /* Home screen items: the item moves with the wheel, */
            S.moving = !S.moving;                  /* or is put down (as Play and Back put it down) */
            render(R_ANIMATE);
            return;
        }
        if (!S.now_playing_view && (l->kind == L_CONTEXT || l->kind == L_QUICK)) pop();
        else if (had_help) ;                       /* (Menu again: just put it away) */
        else if (show_help(l)) ;
        else if (open_context()) ui_toast("No actions here", 1000);
        render(R_ANIMATE);
        return;
    case UI_KEY_MENU_LONG: open_quick(); render(R_ANIMATE); return;
    case UI_KEY_SEEK_BACK:
    case UI_KEY_SEEK_FWD: {
        /* held: 2 s steps, then 5 s after ~2 s, then 15 s after ~5 s (repeats every ~200 ms) */
        uint32_t now = lv_tick_get();
        S.seek_streak = now - S.seek_last < 400 ? S.seek_streak + 1 : 0;
        S.seek_last = now;
        int step = S.seek_streak < 10 ? 2000 : S.seek_streak < 25 ? 5000 : 15000;
        if (pl) player_seek_by(pl, k == UI_KEY_SEEK_FWD ? step : -step);
        key_light(k == UI_KEY_SEEK_FWD, 450);         /* (repeated every ~200 ms while held: lit throughout) */
        if (pl && !S.now_playing_view) {
            player_now_t n;
            player_now(pl, &n);
            char a[16], b[16], t[48];
            fmt_time(a, sizeof a, (int)(n.pos_ms / 1000), 0);
            fmt_time(b, sizeof b, (int)(n.len_ms / 1000), 0);
            snprintf(t, sizeof t, "%s / %s", a, b);
            ui_toast(t, 800);
        }
        render(R_CONTENT);
        return;
    }
    case UI_KEY_BRIGHTER: set_brightness(brightness() + 1); render(R_CONTENT); return;
    case UI_KEY_DIMMER: set_brightness(brightness() - 1); render(R_CONTENT); return;
    default: break;
    }
    if (!S.now_playing_view && l->kind == L_ARTIST_INFO && artist_info_key(k)) {   /* Artist info: the wheel scrolls it */
        render(R_CONTENT);
        return;
    }
    if (!S.now_playing_view && l->kind == L_COVER_FIND) {   /* Find cover: turn through the matches */
        if (k == UI_KEY_UP || k == UI_KEY_DOWN || k == UI_KEY_OK) {
            cover_find_key(k);
            render(R_ANIMATE);
            return;
        }
        if (k == UI_KEY_BACK || k == UI_KEY_BACK_LONG) {
            cf_find_close();
            pop_level(k == UI_KEY_BACK_LONG);
            if (k == UI_KEY_BACK_LONG) S.now_playing_view = 1;
            render(R_ANIMATE);
            return;
        }
    }
    /* A long Back: Now playing, whatever is under way. A queue item or a song
     * being moved stays where it is; a value being changed keeps its change
     * (an EQ's saved, as <Back> saves it). Typing goes there by itself. */
    if (k == UI_KEY_BACK_LONG && !S.now_playing_view && !typing_on(l)) {
        if (S.editing && (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND)) eqe_changed(1);
        if (S.moving && l->kind == L_PLAYLIST_TRACKS) library_playlist_save(S.lib);   /* (a song moved: its file) */
        S.moving = 0;
        S.editing = 0;
        S.now_playing_view = 1;
        render(R_ANIMATE);
        return;
    }
    if (S.now_playing_view) {
        int len = (int)(S.now.len_ms / 1000);
        switch (k) {
        case UI_KEY_UP: case UI_KEY_DOWN:      /* scrub: move the marker; faster the faster you turn */
            if (!pl || !S.now.active || len <= 0) break;
            if (!S.scrubbing) {
                S.scrubbing = 1;
                S.scrub_s = (int)(S.now.pos_ms / 1000);
                S.scrub_seq = player_seq(pl);
            }
            S.scrub_s += (k == UI_KEY_UP ? -5 : 5) * wheel_step(1000);
            if (S.scrub_s < 0) S.scrub_s = 0;
            if (S.scrub_s > len - 1) S.scrub_s = len - 1;
            S.scrub_last = lv_tick_get();
            break;
        case UI_KEY_OK:
            if (S.scrubbing && pl) {
                S.scrubbing = 0;
                player_now_t at;        /* (where the song is now: S.now is as last drawn, up to a second ago) */
                player_now(pl, &at);
                player_seek_by(pl, S.scrub_s * 1000 - (int)at.pos_ms);
            } else if (pl) {
                player_toggle_pause(pl);
            }
            break;
        case UI_KEY_BACK: case UI_KEY_BACK_LONG:
            if (S.scrubbing && k == UI_KEY_BACK) S.scrubbing = 0;   /* cancel */
            else { S.scrubbing = 0; S.now_playing_view = 0; }
            break;
        default: break;
        }
        render(R_ANIMATE);
        return;
    }
    int n = list_count(l);
    if (typing_on(l)) {                               /* typing with the wheel */
        const char *letters = entry_letters(l->kind);
        int nl = (int)strlen(letters);
        if (S.entry_ch < 0 || S.entry_ch > nl) S.entry_ch = nl;   /* (never a letter this screen hasn't) */
        size_t len = strlen(S.entry);
        size_t cur = (size_t)entry_cur();          /* letters go in, and Back takes one out, here */
        switch (k) {
        case UI_KEY_UP: S.entry_ch = (S.entry_ch + nl) % (nl + 1); break;
        case UI_KEY_DOWN: S.entry_ch = (S.entry_ch + 1) % (nl + 1); break;
        case UI_KEY_OK:
            if (S.entry_ch == nl) {                       /* the wheel's end: Results / Search / Join / Done */
                entry_finish(l);
            } else if (len + 1 < (l->kind == L_WIFI_PASS ? sizeof S.entry : ENTRY_CAP)) {
                char c = letters[S.entry_ch];
                /* names: a capital at the start of each word */
                if (l->kind == L_RENAME && c >= 'a' && c <= 'z' && (cur == 0 || S.entry[cur - 1] == ' ')) c -= 32;
                if (l->kind == L_WIFI_PASS && len + 1 > 63) {   /* (64: only a router's key, all hexadecimal digits) */
                    char key[64];
                    memcpy(key, S.entry, 63);
                    key[63] = c;
                    if (wifitxt_pass_ok(key, sizeof key) != 2) { ui_toast("63 characters at most", 1500); break; }
                }
                memmove(S.entry + cur + 1, S.entry + cur, len - cur + 1);
                S.entry[cur] = c;
                if (l->kind == L_SEARCH) search_run();
                find_soon(l);
            }
            break;
        case UI_KEY_BACK:                                  /* delete the letter before the cursor; nothing typed: leave */
            if (cur > 0) {
                memmove(S.entry + entry_before(S.entry, (int)cur), S.entry + cur, len - cur + 1);
                if (l->kind == L_SEARCH) search_run();
                find_soon(l);
            } else if (!len) {
                pop();
            }                                              /* (at the start of something typed: nothing to delete) */
            break;
        case UI_KEY_BACK_LONG: S.now_playing_view = 1; break;
        default: break;
        }
        render(R_ANIMATE);
        return;
    }
    /* The typing left for the results. <Back> in them: up to the typing row
     * (a row still: what's typed is kept, and nothing is deleted); <Back>
     * there: out of the screen (two presses however much is typed, where it
     * took one a letter); <Play> there: the letters again. */
    if (is_typing_row(l, 0) && (k == UI_KEY_BACK || (k == UI_KEY_OK && l->sel == 0))) {
        if (k == UI_KEY_OK) {
            l->typed = 0;
        } else if (l->sel > 0) {
            l->sel = 0;
        } else {
            pop();
        }
        render(R_ANIMATE);
        return;
    }
    if (S.moving && l->kind == L_PLAYLIST_TRACKS) {   /* moving a song in your playlist */
        int d = k == UI_KEY_UP ? -1 : k == UI_KEY_DOWN ? 1 : 0;
        if (d && library_playlist_move_rows(S.lib, l->parent, l->sel, d) == 0) {   /* (the rows: the file when the move ends) */
            int64_t t = l->items.ids[l->sel];
            l->items.ids[l->sel] = l->items.ids[l->sel + d];
            l->items.ids[l->sel + d] = t;
            l->sel += d;
        } else if (k == UI_KEY_OK || k == UI_KEY_BACK) {
            S.moving = 0;
            library_playlist_save(S.lib);
        }
        render(R_ANIMATE);                 /* (the pill goes with the item) */
        return;
    }
    if (S.moving && l->kind == L_HOME_EDIT) {   /* moving a Home item with the wheel */
        int d = k == UI_KEY_UP ? -1 : k == UI_KEY_DOWN ? 1 : 0;
        if (d && l->sel + d >= 0 && l->sel + d < H_N) {
            int t = S.home_order[l->sel];
            S.home_order[l->sel] = S.home_order[l->sel + d];
            S.home_order[l->sel + d] = t;
            l->sel += d;
            home_changed();
        } else if (k == UI_KEY_OK || k == UI_KEY_BACK) {
            S.moving = 0;
        }
        render(R_ANIMATE);                 /* (the pill goes with the item) */
        return;
    }
    queue_move_follow(l);
    if (S.moving && l->kind == L_QUEUE) {   /* moving a queued track with the wheel */
        switch (k) {
        /* (among the songs to come: not above the first of them, under the one playing) */
        case UI_KEY_UP: if (l->sel > queue_first_next()) { player_queue_move(pl, l->sel - queue_first_next(), -1); l->sel--; } break;
        case UI_KEY_DOWN: if (l->sel < n - 1) { player_queue_move(pl, l->sel - queue_first_next(), +1); l->sel++; } break;
        case UI_KEY_OK: case UI_KEY_BACK: S.moving = 0; break;
        default: break;
        }
        render(R_ANIMATE);                 /* (the pill goes with the item) */
        return;
    }
    if (S.editing && (l->kind == L_THEME_EDIT || l->kind == L_THEME_COLOURS)) {   /* a theme's value, with the wheel */
        switch (k) {
        case UI_KEY_UP: the_adjust(l, -1); break;
        case UI_KEY_DOWN: the_adjust(l, +1); break;
        case UI_KEY_OK: case UI_KEY_BACK: S.editing = 0; break;
        default: break;
        }
        render(R_CONTENT);
        return;
    }
    if (l->kind == L_THEME_EDIT && k == UI_KEY_BACK && the_changed()) {   /* leaving it unsaved: press twice */
        if (!press_twice(&S.the_back_armed, "Not saved: press <Back> again to leave it")) {
            render(R_CONTENT);
            return;
        }
    }
    if (S.editing && (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND)) {   /* an EQ value, with the wheel */
        switch (k) {
        case UI_KEY_UP: eqe_adjust(l, -1); break;
        case UI_KEY_DOWN: eqe_adjust(l, +1); break;
        case UI_KEY_OK: case UI_KEY_BACK: S.editing = 0; eqe_changed(1); break;   /* done: saved */
        default: break;
        }
        render(R_CONTENT);
        return;
    }
    if (S.editing && is_setting_level(l->kind)) {   /* changing a value */
        setting_t st = setting_at(l, l->sel);
        int dir = k == UI_KEY_UP ? -1 : k == UI_KEY_DOWN ? 1 : 0;
        switch (k) {
        case UI_KEY_UP:
        case UI_KEY_DOWN:
            if (st == ST_BRIGHTNESS) set_brightness(brightness() + dir);
            else if (st == ST_SLEEP) sleep_adjust(dir);
            else if (S.hooks.sound_adjust)
                S.hooks.sound_adjust(sound_of(st), dir);
            break;
        case UI_KEY_OK: case UI_KEY_BACK: S.editing = 0; break;
        default: break;
        }
        render(R_CONTENT);
        return;
    }
    switch (k) {
    case UI_KEY_UP:
    case UI_KEY_DOWN: {
        int step = wheel_step(n);
        if (flow_on(l)) {
            /* A cover flow: a quick turn goes a letter at a time (the next
             * one's first album; back, this letter's first, then the one
             * before's), where the list's leaps of 8 and 20 albums passed
             * whole letters by; the letters are along the foot, so none is
             * shown over the covers. Not by name: three albums at most. */
            if (step > 1 && flow_lettered(l) && n > 0) {
                if (k == UI_KEY_DOWN) l->sel = letter_next(l, l->sel);
                else {
                    int first = letter_first(l, l->sel);
                    l->sel = first < l->sel || first == 0 ? first : letter_first(l, first - 1);
                }
                break;
            }
            if (step > 3) step = 3;
        }
        int sel = l->sel + (k == UI_KEY_DOWN ? step : -step);
        /* Lists go round (display.wrap): a turn past the last row to the first, and back.
         * Which lists: wraps (ui_scroll.c): the library's as Home opens them, or, set to All,
         * those and what they open, Home, Settings, the menus and the Queue. Only a step from
         * the end itself, and only turning slowly: a fast turn (the clicks close together, or
         * the letter showing) stops at the end, and a slow click after it goes on round. */
        if (n > 1 && wraps(l) && S.wheel_streak == 0 && !(S.letter && !lv_obj_has_flag(S.letter, LV_OBJ_FLAG_HIDDEN)) &&
            ((k == UI_KEY_DOWN && l->sel == n - 1) || (k == UI_KEY_UP && l->sel == 0))) {
            l->sel = k == UI_KEY_DOWN ? 0 : n - 1;
            S.wrapped = k == UI_KEY_DOWN ? 1 : -1;
            break;
        }
        l->sel = sel < 0 ? 0 : sel > n - 1 ? (n ? n - 1 : 0) : sel;
        if (step > 1 && !flow_on(l)) show_initial(l);
        break;
    }
    case UI_KEY_OK: open_selected(); break;
    case UI_KEY_BACK: pop(); break;
    case UI_KEY_BACK_LONG: S.now_playing_view = 1; break;
    default: break;
    }
    render(R_ANIMATE);
}

#define SCRUB_IDLE_MS 3000

static int tick_do(void);

int ui_tick(void)
{
    long t0 = ui_timing() ? (long)clock_us() : 0;
    int r = tick_do();
    if (t0) ui_took("following the player", (long)clock_us() - t0);
    return r;
}

static int tick_do(void)
{
    int asking = rd_poll();      /* the station directory's answer */
    asking |= pod_poll();        /* ...and the podcast directory's */
    asking |= cf_poll();         /* ...and covers' */
    asking |= ai_poll();         /* ...and an artist's info */
    if (!S.player) return asking;
    uint32_t seq = player_seq(S.player);
    long t0 = ui_timing() ? (long)clock_us() : 0;
    player_tick(S.player);
    if (t0) ui_took("the player's tick", (long)clock_us() - t0);
    /* scrubbing: cancelled after a pause in turning, or when the track changes */
    if (S.scrubbing && (lv_tick_elaps(S.scrub_last) > SCRUB_IDLE_MS || player_seq(S.player) != S.scrub_seq)) {
        S.scrubbing = 0;
        render(R_CONTENT);
    }
    int drawn = 0;
    if (player_seq(S.player) != seq) {                    /* gapless track change */
        t0 = ui_timing() ? (long)clock_us() : 0;
        render(R_CONTENT);
        drawn = 1;
        if (t0) ui_took("drawing the next track", (long)clock_us() - t0);
    }
    /* the song's waveform found (in the store, or measured), or gone with the song: its bar drawn */
    waver_t *wv = player_waver(S.player);
    if (wv && S.wave_use_stale) {                         /* (a theme with no waveform in it: none is looked for) */
        S.wave_use_stale = 0;
        waver_use(wv, layout_shows_wave(&g_np_layout) || layout_shows_wave(&g_foot_layout) || layout_shows_wave(&g_hdr_layout));
    }
    if (wv && waver_seq(wv) != S.wave_seq) {
        S.has_wave = waver_get(wv, S.wave, &S.wave_seq);
        if (!drawn) render(R_CONTENT);
    }
    return asking || S.scrubbing || !player_idle(S.player);
}

/* (Not in S: the device says this as it starts, before ui_init, which clears
 * S. Kept there, it was lost, and the toast didn't wait: seen on the H2.) */
static int g_packs_uncounted;       /* the library's names aren't counted yet... */
static uint32_t g_packs_uncounted_at;   /* ...said when */

void ui_packs_counted(int counted)
{
    g_packs_uncounted = !counted;
    g_packs_uncounted_at = lv_tick_get();
}

/* Names drawn as boxes for want of a character pack: said once for a card
 * (packs.told), with where the packs are, when the screen is on to read it */
static void packs_tell(void)
{
    if (!S.hooks.packs_state || S.asleep || !ui_packs_wanted(0)) return;
    /* The library's names not counted yet (the scan of a first start after the
     * update is still at it): Home may be about to offer the packs. It waits,
     * and what it had to say is kept; a minute at most. */
    if (g_packs_uncounted && lv_tick_elaps(g_packs_uncounted_at) < 60000) return;
    ui_packs_wanted(1);
    if (settings_get_int("packs.told", 0)) return;
    if (packs_offered(NULL)) return;              /* (Home says it already, and better) */
    packs_look();
    int absent = 0;
    for (int i = 0; i < S.npacks; i++) absent += S.packs[i].state == UI_PACK_ABSENT;
    if (!absent) return;
    settings_set_int("packs.told", 1);
    /* (any screen's: a search's results, a station, lyrics, not only the
     * library's names. Held until <Back>: it's long, and was gone before it
     * was read: the owner's report) */
    ui_toast("Some names on this screen need a language pack: Settings > Interface > Language packs. <Back> closes this.", 0);
}

void ui_tick_1s(void)
{
    packs_tell();
    tz_ask_now();
    if (S.wifi_then.armed && lv_tick_elaps(S.wifi_then.at) >= 45000) wifi_then_run(0);   /* (no network joined, say) */
    if (level_find(L_SEARCH) < 0) search_idle();   /* (Search gone: its reader's memory back) */
    list_kind_t k = S.stack[S.depth - 1].kind;
    if ((k == L_BATTERY || k == L_BAT_SPAN || k == L_BAT_HISTORY) && lv_tick_elaps(S.bat_at) >= 60000) battery_load();
    pod_second();
    ui_scrobble_tick();
    unsigned icons = ricon_seq();          /* a station's icon arrived: Radio's list reads its pictures again */
    if (icons != S.ricon_seq) {
        S.ricon_seq = icons;
        radio_keys();
        thumbs_reset(COV_RADIO);
    }
    S.ticking = 1;
    render(R_CONTENT);
    S.ticking = 0;
    settings_autosave(lv_tick_get(), 1500);
}

void ui_save_state(void)
{
    if (!pod_dir()[0]) return;
    if (!pod_track() && S.pod_play.key[0]) pod_save_play(0);   /* (one that just ended stays played) */
}

void ui_set_hooks(const ui_hooks_t *h)
{
    if (h) S.hooks = *h;
    else memset(&S.hooks, 0, sizeof S.hooks);
}

void ui_set_theme(int index)
{
    if (index < 0 || index >= S.n_themes || S.themes[index].status == THEME_ERROR) return;
    finish_transition();
    S.cur_theme = index;
    S.live_at = !S.live_at;                        /* (the other copy: the one before's sizes given back) */
    S.live[S.live_at] = S.themes[index];
    settings_set("ui.theme", S.themes[index].name);
    apply_theme();
    render(R_SNAP);
}

int ui_theme_count(void) { return S.n_themes; }

const char *ui_test_theme(int *index)
{
    if (index) *index = S.cur_theme;
    return T()->name;
}

int ui_list_state(int *sel, int *n, int *home_edit)
{
    const level_t *l = &S.stack[S.depth - 1];
    if (sel) *sel = l->sel;
    if (n) *n = list_count(l);
    if (home_edit) *home_edit = l->kind == L_HOME_EDIT;
    return S.now_playing_view ? 0 : S.depth;
}

int ui_test_tiles(int *x, int *y, const char **name)
{
    if (!g_tiles.f.on || S.now_playing_view) return 0;
    int sx = lv_obj_get_style_x(g_tiles.f.sel, 0), sy = lv_obj_get_style_y(g_tiles.f.sel, 0);
    int k = (sy - g_tiles.f.y0) / g_tiles.f.pitch_y * g_tiles.f.cols + (sx - g_tiles.f.x0) / g_tiles.f.pitch_x;
    if (x) *x = sx;
    if (y) *y = sy;
    if (name) *name = k >= 0 && k < g_tiles.f.n && g_tiles.shown[k] ? lv_obj_get_user_data(g_tiles.name[k]) : NULL;   /* (set_text's copy) */
    return g_tiles.f.cols;
}

/* The footer: -1 not shown, 0 shown behind the list (or its sliding snapshot, while that shows), 1 in
 * front of them, 2 in front of them but under Now Playing (showing) */
int ui_test_footer(void)
{
    if (!S.foot || lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN)) return -1;
    int32_t f = lv_obj_get_index(S.foot);
    if (f < lv_obj_get_index(S.list) || (!lv_obj_has_flag(S.ghost, LV_OBJ_FLAG_HIDDEN) && f < lv_obj_get_index(S.ghost))) return 0;
    return !lv_obj_has_flag(S.np, LV_OBJ_FLAG_HIDDEN) && f < lv_obj_get_index(S.np) ? 2 : 1;
}

int ui_test_rows(int *pitch, int *cover)
{
    if (pitch) *pitch = S.geo.pitch;
    if (cover) *cover = S.cov_size;
    return S.geo.rows;
}

const char *ui_test_title(void) { return S.hdr_title; }

/* A screen by its name, from Home with nothing open. The player asks for one,
 * "nowplaying", when it starts where it was (device/main.c); the simulator
 * for every screen it takes a picture of or checks (ui_show.inc, built into
 * it alone). */
#ifdef FATHOM_UI_SHOW
#include "ui/ui_show.inc"
#endif

void ui_show(const char *what)
{
    clock_close();
    lyrics_close();
    S.scrubbing = 0;
    finish_transition();
    pending_free();
    while (S.depth > 1) pop();
    S.stack[0].sel = home_index(H_ALBUMS);
    S.now_playing_view = 0;
    if (!strcmp(what, "nowplaying")) S.now_playing_view = 1;
#ifdef FATHOM_UI_SHOW
    else show_named(what);
#endif
    render(R_SNAP);
}

/* ---------- construction ---------- */

void ui_init(lv_obj_t *screen, const theme_t *themes, int n_themes,
             const ui_fonts_t *fonts, int n_fonts, library_t *lib, player_t *player)
{
    free(S.radio);                                 /* (made again: the simulator starts the UI more than once) */
    free(S.cf_px);
    free(S.ai_px);
    memset(&S, 0, sizeof S);
    S.lib = lib;
    library_set_album_artists(lib, album_artists_on());
    S.player = player;
    shuffle_prefs_apply();
    S.np_seq = (uint32_t)-1;
    image_dsc(&S.art_dsc, LV_COLOR_FORMAT_RGB565, LIB_ART_LARGE, LIB_ART_LARGE, S.art_px, sizeof S.art_px);
    S.cf_dsc = S.art_dsc;
    S.cf_dsc.data = NULL;                          /* (S.cf_px: made when a picture shows) */
    S.cf_dsc.data_size = (uint32_t)LIB_ART_LARGE * LIB_ART_LARGE * sizeof *S.cf_px;
    image_dsc(&S.ai_dsc, LV_COLOR_FORMAT_RGB565, UI_W, AI_PIC_H, NULL, (size_t)UI_W * AI_PIC_H * sizeof *S.ai_px);
    S.ai_drawn = -9;
    S.themes = themes; S.n_themes = n_themes;
    if (n_themes > 0) S.live[0] = themes[0];      /* (in use until ui_set_theme) */
    S.fonts = fonts; S.n_fonts = n_fonts;
    S.battery_pct = -1;
    S.vol_value = -1;
    S.vol_cdb = UI_VOLUME_NO_DB;
    S.pod_ci = -1;
    S.pod_search = -1;
    if (player) player_set_speed(player, settings_get_int("podcasts.speed", 100));
    S.scr = screen;
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    geo_set();                                  /* (the standard header until a theme says other: placed again then) */
    S.header = box(screen, 0, HDR_Y, UI_W, HDR_H);
    /* (its parts: made from its layout when the theme is applied, hdr_build) */

    /* The list clips its children, so the spare rows and sliding content stay inside. */
    S.list = box(screen, 0, AREA_Y, UI_W, AREA_H);

    /* the selection, the place bar and the rows' box: the rows themselves and
     * the selection's parts are made when the theme is applied (rows_build) */
    S.geo.rows = 5;
    S.geo.pitch = 42;
    S.geo.row_h = 38;
    S.geo.margin = S.geo.margin_r = 6;
    S.list_bg = picture(S.list);        /* a theme's picture behind the list (made first: behind everything) */
    lv_obj_set_pos(S.list_bg, 0, 0);
    show(S.list_bg, 0);
    S.pill = box(S.list, ROW_MARGIN, 0, ROW_W, ROW_H);   /* created first: drawn behind the rows */
    S.posbar = box(S.list, UI_W - POSBAR_W - 1, POSBAR_PAD, POSBAR_W, POSBAR_MIN);
    show(S.posbar, 0);
    S.rows_win = box(S.list, 0, 0, UI_W, AREA_H);
    S.rows_box = box(S.rows_win, 0, -ROW_PITCH, UI_W, SLOTS * ROW_PITCH);

    S.ghost = lv_image_create(screen);
    lv_obj_remove_flag(S.ghost, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    show(S.ghost, 0);
    /* a theme's footer: over the list and its sliding snapshot (it stays still as lists slide), under Now Playing */
    S.foot = box(screen, 0, UI_H - LAYOUT_FOOTER_H, UI_W, LAYOUT_FOOTER_H);
    show(S.foot, 0);

    /* Find cover: a match's picture, as Now Playing's, and what it is */
    /* Albums as cover flow: over the list's rows, in the list's own box (it
     * slides with it when a level opens or closes) */
    S.flow = box(S.list, 0, 0, UI_W, AREA_H);
    S.flow_img = lv_image_create(S.flow);
    lv_obj_set_pos(S.flow_img, 0, 0);
    S.flow_title = label(S.flow);
    lv_obj_set_pos(S.flow_title, 12, FLOW_H - 2);
    lv_obj_set_width(S.flow_title, UI_W - 24);
    lv_obj_set_style_text_align(S.flow_title, LV_TEXT_ALIGN_CENTER, 0);
    S.flow_by = label(S.flow);
    lv_obj_set_pos(S.flow_by, 12, FLOW_H + 24);
    lv_obj_set_width(S.flow_by, UI_W - 24);
    lv_obj_set_style_text_align(S.flow_by, LV_TEXT_ALIGN_CENTER, 0);
    S.flow_az_pill = box(S.flow, 0, 0, 19, 18);     /* (made first: behind the letters) */
    show(S.flow_az_pill, 0);
    for (int i = 0; i < 27; i++) {
        char one[2] = {i ? (char)('A' + i - 1) : '#', 0};
        S.flow_az[i] = label(S.flow);
        lv_obj_set_width(S.flow_az[i], (UI_W - 16) / 27 + 12);     /* (its place and 6 px each side: a W is wider than a place) */
        lv_obj_set_style_text_align(S.flow_az[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(S.flow_az[i], LV_LABEL_LONG_CLIP);
        lv_label_set_text(S.flow_az[i], one);
        show(S.flow_az[i], 0);
    }
    S.flow_az_on = -1;
    S.flow_track = box(S.flow, 12, AREA_H - 8, UI_W - 24, 3);
    S.flow_thumb = box(S.flow_track, 0, 0, 16, 3);
    S.flow_sel = -1;
    show(S.flow, 0);

    S.cf = box(screen, 0, AREA_Y, UI_W, AREA_H);
    S.cf_art = box(S.cf, 12, 6, LIB_ART_LARGE, LIB_ART_LARGE);
    lv_obj_set_style_clip_corner(S.cf_art, true, 0);
    S.cf_img = lv_image_create(S.cf_art);
    lv_obj_set_pos(S.cf_img, 0, 0);
    show(S.cf_img, 0);
    S.cf_title = label(S.cf);
    lv_obj_set_pos(S.cf_title, 160, 8);
    lv_obj_set_size(S.cf_title, 150, 64);
    lv_label_set_long_mode(S.cf_title, LV_LABEL_LONG_DOT);
    S.cf_artist = label(S.cf);
    lv_obj_set_pos(S.cf_artist, 160, 74);
    lv_obj_set_width(S.cf_artist, 150);
    lv_label_set_long_mode(S.cf_artist, LV_LABEL_LONG_DOT);
    S.cf_meta = label(S.cf);
    lv_obj_set_pos(S.cf_meta, 160, NP_ALBUM_Y);
    lv_obj_set_width(S.cf_meta, 150);
    lv_label_set_long_mode(S.cf_meta, LV_LABEL_LONG_DOT);
    S.cf_note = label(S.cf);                /* "Source: MusicBrainz": two lines where the font is wide */
    lv_obj_set_pos(S.cf_note, 160, 122);
    lv_obj_set_width(S.cf_note, 150);
    lv_label_set_long_mode(S.cf_note, LV_LABEL_LONG_WRAP);
    S.cf_hint = label(S.cf);
    lv_obj_set_pos(S.cf_hint, 12, AREA_H - 30);
    lv_obj_set_width(S.cf_hint, UI_W - 24);
    lv_label_set_long_mode(S.cf_hint, LV_LABEL_LONG_DOT);
    show(S.cf, 0);

    /* Artist info: a window on its body, which is as tall as what it says */
    S.ai = box(screen, 0, AREA_Y, UI_W, AREA_H);
    S.ai_body = box(S.ai, 0, 0, UI_W, AREA_H);
    S.ai_img = picture(S.ai_body);
    lv_obj_set_pos(S.ai_img, 0, 0);
    show(S.ai_img, 0);
    S.ai_name = label(S.ai_body);
    lv_obj_set_width(S.ai_name, UI_W - 24);
    S.ai_facts = label(S.ai_body);
    lv_obj_set_width(S.ai_facts, UI_W - 24);
    lv_label_set_long_mode(S.ai_facts, LV_LABEL_LONG_WRAP);   /* (two lines in a wide font: Pixel Pastel's) */
    for (int i = 0; i < AI_PARAS; i++) {
        S.ai_para[i] = label(S.ai_body);
        lv_obj_set_width(S.ai_para[i], UI_W - 24);
        lv_label_set_long_mode(S.ai_para[i], LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_line_space(S.ai_para[i], 3, 0);
        lv_label_set_text(S.ai_para[i], "");
    }
    S.ai_more = label(S.ai_body);
    lv_obj_set_width(S.ai_more, UI_W - 24);
    lv_label_set_long_mode(S.ai_more, LV_LABEL_LONG_WRAP);
    lv_label_set_text(S.ai_more, "");
    S.ai_credit = label(S.ai_body);
    lv_obj_set_width(S.ai_credit, UI_W - 24);
    lv_label_set_long_mode(S.ai_credit, LV_LABEL_LONG_WRAP);
    lv_label_set_text(S.ai_credit, "");
    S.ai_status = label(S.ai);
    lv_obj_set_pos(S.ai_status, 12, 8);
    lv_obj_set_width(S.ai_status, UI_W - 24);
    lv_label_set_long_mode(S.ai_status, LV_LABEL_LONG_WRAP);
    S.ai_note = label(S.ai);
    lv_obj_set_pos(S.ai_note, 12, 74);
    lv_obj_set_width(S.ai_note, UI_W - 24);
    lv_label_set_long_mode(S.ai_note, LV_LABEL_LONG_WRAP);
    S.ai_hint = label(S.ai);
    lv_obj_set_pos(S.ai_hint, 12, AREA_H - 30);
    lv_obj_set_width(S.ai_hint, UI_W - 24);
    show(S.ai, 0);

    S.np = box(screen, 0, AREA_Y, UI_W, AREA_H);
    /* (its parts: made from its layout when the theme is applied, np_build) */
    /* empty lists: one centred line */
    S.empty = label(S.list);
    lv_label_set_long_mode(S.empty, LV_LABEL_LONG_WRAP);   /* a message on two lines rather than cut */
    lv_obj_set_width(S.empty, UI_W - 40);
    lv_obj_set_style_text_align(S.empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(S.empty, LV_ALIGN_CENTER, 0, -10);
    show(S.empty, 0);

    S.stack[0].kind = L_HOME;
    home_load();
    snprintf(S.stack[0].title, sizeof S.stack[0].title, "Fathom");
    S.stack[0].title_ui = 1;
    S.depth = 1;
    S.last_depth = -1;          /* first render is a "new level" (snapped) */

    apply_theme();
    render(R_SNAP);
    marquee_arm();
}
