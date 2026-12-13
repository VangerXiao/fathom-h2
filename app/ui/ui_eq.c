/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The EQ editor: a profile's rows and its bands', changed with the wheel, opened, made and named. */
#include "ui/ui_internal.h"

/* ---------- the EQ editor ---------- */

const char *const EQ_TYPE_NAME[] = {"Peak", "Low shelf", "High shelf"};

void fmt_hz(char *out, size_t cap, double f)
{
    if (f < 1000) snprintf(out, cap, "%.0f Hz", f);
    else if (f < 10000) snprintf(out, cap, "%.1f kHz", f / 1000);
    else snprintf(out, cap, "%.0f kHz", f / 1000);
}

void eqe_row(int i, char *main, size_t mn, char *meta, size_t tn)
{
    int n = S.eqe.n;
    if (i == 0) {                                          /* its name: <Play> types another */
        snprintf(main, mn, "%s", tr("Name"));
        snprintf(meta, tn, "%s", S.eqe_name);
        return;
    }
    i--;                                                   /* (then as before the name's row) */
    if (i == 0) {
        snprintf(main, mn, "Preamp");
        snprintf(meta, tn, S.editing && S.stack[S.depth - 1].sel == 1 ? "< %+.1f dB >" : "%+.1f dB", S.eqe.preamp_db);
    } else if (i <= n) {
        const eq_band_t *b = &S.eqe.band[i - 1];
        char hz[24];
        fmt_hz(hz, sizeof hz, b->fc);
        snprintf(main, mn, "%s %s", tr(EQ_TYPE_NAME[b->type]), hz);
        snprintf(meta, tn, "%+.1f dB", b->gain_db);
    } else if (i == n + 1 && n < EQ_MAX_BANDS) {
        snprintf(main, mn, "Add a band");
    } else {
        snprintf(main, mn, "Delete this EQ");
    }
}

void eqe_band_row(int b, int i, char *main, size_t mn, char *meta, size_t tn)
{
    if (b < 0 || b >= S.eqe.n) return;
    const eq_band_t *bd = &S.eqe.band[b];
    int ed = S.editing && S.stack[S.depth - 1].sel == i;
    char v[32] = "";
    switch (i) {
    case 0: snprintf(main, mn, "Type"); snprintf(v, sizeof v, "%s", tr(EQ_TYPE_NAME[bd->type])); break;
    case 1: snprintf(main, mn, "Frequency"); fmt_hz(v, sizeof v, bd->fc); break;
    case 2: snprintf(main, mn, "Gain"); snprintf(v, sizeof v, "%+.1f dB", bd->gain_db); break;
    case 3: snprintf(main, mn, "Q"); snprintf(v, sizeof v, "%.2f", bd->q); break;
    default: snprintf(main, mn, "Remove this band"); return;
    }
    snprintf(meta, tn, ed ? "< %s >" : "%s", v);
}

int band_by_freq(const void *a, const void *b)
{
    double x = ((const eq_band_t *)a)->fc, y = ((const eq_band_t *)b)->fc;
    return x < y ? -1 : x > y;
}

/* Hear the profile being edited (and save it: on the card at once). */
void eqe_changed(int save)
{
    if (S.hooks.eq_preview) S.hooks.eq_preview(&S.eqe);
    if (save && S.hooks.eq_put && S.hooks.eq_put(S.eqe_name, &S.eqe)) ui_toast("Couldn't save the EQ", 2500);
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* The next frequency on a 1/12-octave grid through 1 kHz (so twelve steps
 * from 1 kHz are 2 kHz exactly), to three figures: 1.06 kHz, 530 Hz. */
static double freq_step(double f, int d)
{
    double idx = round(12 * log2(f / 1000)) + d, v = 1000 * pow(2, idx / 12);
    double unit = v >= 10000 ? 100 : v >= 1000 ? 10 : 1;
    return clampd(round(v / unit) * unit, 20, 20000);
}

/* The wheel on a value being edited: d = +1 (clockwise) or -1. */
void eqe_adjust(const level_t *l, int d)
{
    if (l->kind == L_EQ_EDIT) {
        if (l->sel == 1) S.eqe.preamp_db = clampd(round(S.eqe.preamp_db * 2 + d) / 2, -24, 6);
    } else if (l->parent >= 0 && l->parent < S.eqe.n) {
        eq_band_t *b = &S.eqe.band[l->parent];
        if (l->sel == 1) b->fc = freq_step(b->fc, d);                                        /* 1/12 octave */
        else if (l->sel == 2) b->gain_db = clampd(round(b->gain_db * 2 + d) / 2, -18, 18);  /* 0.5 dB */
        else if (l->sel == 3) b->q = clampd(round(b->q * pow(2, d / 8.0) * 100) / 100, 0.1, 10);
    }
    eqe_changed(0);
}

/* Opens the editor on a profile; it plays while it's being edited. */
void eqe_open(const char *name)
{
    if (stack_full()) return;
    if (!S.hooks.eq_get || S.hooks.eq_get(name, &S.eqe)) { ui_toast("Couldn't read this EQ", 2500); return; }
    snprintf(S.eqe_name, sizeof S.eqe_name, "%s", name);
    qsort(S.eqe.band, (size_t)S.eqe.n, sizeof S.eqe.band[0], band_by_freq);
    S.eqe_del_armed = 0;
    push(L_EQ_EDIT, name, 0);
    S.stack[S.depth - 1].sel = 1;                   /* (on the preamp, as before the name's row: the name is above it) */
    if (S.hooks.eq_preview) S.hooks.eq_preview(&S.eqe);
}

void eq_names_load(void) { S.eq_n = S.hooks.eq_list ? S.hooks.eq_list(S.eq_names, 64) : 0; }

/* Another EQ has this name (as the card's file names: whatever the case); `self`: the one being renamed */
int eq_taken(const char *name, const char *self)
{
    for (int i = 0; i < S.eq_n; i++)
        if (!strcasecmp(S.eq_names[i], name) && !(self && !strcasecmp(self, name))) return 1;
    return 0;
}

/* New EQ: its name first, "My EQ" (2, 3...) to keep as it is or type over; then eqe_make */
void eqe_new(void)
{
    if (stack_full()) return;
    char name[64] = "My EQ";
    for (int k = 2; k < 100 && eq_taken(name, NULL); k++) snprintf(name, sizeof name, "My EQ %d", k);
    rename_open("New EQ", name, 0, 1);
}

/* ...named: five flat bands to shape, chosen for this output, the editor on it */
void eqe_make(const char *name)
{
    eq_profile_t p = {.preamp_db = 0, .n = 5, .band = {
        {EQ_LOW_SHELF, 105, 0, 0.7}, {EQ_PEAK, 250, 0, 1}, {EQ_PEAK, 1000, 0, 1},
        {EQ_PEAK, 4000, 0, 1}, {EQ_HIGH_SHELF, 10000, 0, 0.7}}};
    if (!S.hooks.eq_put || S.hooks.eq_put(name, &p)) { ui_toast("Couldn't save the EQ", 2500); return; }
    if (S.hooks.eq_set) S.hooks.eq_set(name);
    eq_names_load();
    level_t *l = &S.stack[S.depth - 1];             /* the EQ list under the editor: on the new one */
    for (int i = 0; l->kind == L_EQ && i < S.eq_n; i++)
        if (!strcmp(S.eq_names[i], name)) l->sel = i + 1;
    eqe_open(name);
}

/* A setting's row, translated here (its list isn't translated whole: a
 * network's, a device's or an EQ's name stays as it is) */
