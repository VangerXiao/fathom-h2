/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The player on the H2: its screen. The backlight's brightness, the timeout
 * and the dimming before it, and a picture of the screen as it is (kill
 * -USR1; main_int.h). Out of main.c, where it stood. */
#include "main_int.h"

/* ---- screen: brightness levels, timeout and dimming ----
 *
 * Brightness is one of UI_BRIGHTNESS_LEVELS steps onto the PWM (level_pwm),
 * never fully dark while the screen is on. With a timeout set, the screen
 * dims to 30 % five seconds before it turns off; any key undims it. While the
 * screen is off, play/pause, Prev/Next and volume still work unless Settings >
 * Display > Keys with screen off turned them off (the H2 has no hold switch:
 * that is one, for presses in a pocket or a bag), and only Power turns it back on.
 */

static int g_dimmed;
static int g_level = UI_BRIGHTNESS_DEFAULT, g_timeout = UI_TIMEOUT_DEFAULT;
uint32_t g_last_input;

/* The H2's backlight goes dark below about 49/255 rather than dimming, so
 * level 1 is 50 and the rest follow a gentle curve (exponent 1.6) up to 255.
 * Dimming before the screen turns off never goes below that floor either. */
#define BRIGHTNESS_FLOOR 50

static int level_pwm(int level)
{
    int max = DISP(backlight_max)();
    double f = (double)(level - 1) / (UI_BRIGHTNESS_LEVELS - 1);
    int v = BRIGHTNESS_FLOOR + (int)lround((max - BRIGHTNESS_FLOOR) * pow(f, 1.6));
    return v < BRIGHTNESS_FLOOR ? BRIGHTNESS_FLOOR : v > max ? max : v;
}

static void screen_apply(void)
{
    int pwm = level_pwm(g_level);
    if (!g_screen_on) pwm = 0;
    else if (g_dimmed) pwm = pwm * 3 / 10 > BRIGHTNESS_FLOOR ? pwm * 3 / 10 : BRIGHTNESS_FLOOR;
    DISP(set_backlight_raw)(pwm);
}

void screen_set(int on)
{
    if (on != g_screen_on) ui_set_awake(on);
    if (on && !g_screen_on) wifi_wake();                     /* (out and back: a saved network may be in range) */
    wifi_screen(on);                                         /* (dark: the signal's strength isn't asked for) */
    if (!on && g_screen_on) library_release_memory(g_lib);   /* the database's cache: nothing browses meanwhile */
    g_screen_on = on;
    input_set_screen(on);              /* (Power wakes on its press, and turns off on its release) */
    if (on) fast_tick_now();           /* the player and the polls at their usual pace again... */
    else polls_pace();                 /* ...or the polls once a second (the player's tick finds out by itself) */
    g_dimmed = 0;
    g_last_input = clock_ms32();
    screen_apply();
}

void screen_activity(void)
{
    g_last_input = clock_ms32();
    if (g_dimmed) { g_dimmed = 0; screen_apply(); }
}

/* The backlight alone, at the brightness chosen, or off: the screens that
 * come before the player is up (nothing else of screen_set is set up yet). */
void screen_backlight(int on)
{
    int level = settings_get_int("display.brightness", UI_BRIGHTNESS_DEFAULT);
    if (level < 1 || level > UI_BRIGHTNESS_LEVELS) level = UI_BRIGHTNESS_DEFAULT;
    DISP(set_backlight_raw)(on ? level_pwm(level) : 0);
}

/* The brightness and the timeout chosen, from the settings (main, at a start) */
void screen_init(void)
{
    g_level = settings_get_int("display.brightness", UI_BRIGHTNESS_DEFAULT);
    if (g_level < 1 || g_level > UI_BRIGHTNESS_LEVELS) g_level = UI_BRIGHTNESS_DEFAULT;
    g_timeout = settings_get_int("display.timeout", UI_TIMEOUT_DEFAULT);
}

void hook_brightness(int level) { g_level = level; g_dimmed = 0; screen_apply(); }
void hook_timeout(int seconds) { g_timeout = seconds; g_last_input = clock_ms32(); }

int usb_powered(void)
{
    char s[8];
    return sysfile_line(USB_ONLINE, s, sizeof s) == 0 && s[0] == '1';
}

void screen_timer(lv_timer_t *t)
{
    (void)t;
    int timeout = g_transport && (g_timeout <= 0 || g_timeout > TRANSPORT_TIMEOUT_S) ? TRANSPORT_TIMEOUT_S : g_timeout;
    if (!g_screen_on || timeout <= 0) return;
    if (!g_transport && settings_get_int("display.on_charging", UI_ON_CHARGING_DEFAULT) && usb_powered()) { g_last_input = clock_ms32(); return; }
    uint32_t idle = clock_ms32() - g_last_input, limit = (uint32_t)timeout * 1000;
    if (idle >= limit) screen_set(0);
    else if (!g_dimmed && limit > 5000 && idle >= limit - 5000 && settings_get_int("display.dim", UI_DIM_DEFAULT)) {
        g_dimmed = 1;
        screen_apply();
    }
}

/* The screen as it is now, to /tmp/fathom-screen.bmp (with what shows over
 * it: messages, help, the level bar): asked for with kill -USR1 (main.c). */
void screen_shot(void)
{
    /* a full-screen panel on the top layer (charging, USB drive) covers the screen */
    lv_obj_t *what = lv_screen_active(), *top = lv_layer_top();
    for (int i = (int)lv_obj_get_child_count(top) - 1; i >= 0; i--) {
        lv_obj_t *c = lv_obj_get_child(top, i);
        if (lv_obj_get_width(c) >= LV_HOR_RES && lv_obj_get_height(c) >= LV_VER_RES) { what = c; break; }
    }
    lv_draw_buf_t *img = lv_snapshot_take(what, LV_COLOR_FORMAT_RGB888);
    /* the top layer's other things shown, drawn over it (blended: round corners) */
    for (uint32_t i = 0; img && what == lv_screen_active() && i < lv_obj_get_child_count(top); i++) {
        lv_obj_t *c = lv_obj_get_child(top, (int32_t)i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_draw_buf_t *o = lv_snapshot_take(c, LV_COLOR_FORMAT_ARGB8888);
        if (!o) continue;
        lv_area_t a;
        lv_obj_get_coords(c, &a);
        /* (the snapshot is the object with its shadow's margin all round) */
        int32_t ext = ((int32_t)o->header.w - lv_area_get_width(&a)) / 2, x0 = a.x1 - ext, y0 = a.y1 - ext;
        for (int32_t y = 0; y < (int32_t)o->header.h; y++) {
            if (y0 + y < 0 || y0 + y >= (int32_t)img->header.h) continue;
            const uint8_t *s = o->data + (size_t)y * o->header.stride;
            uint8_t *d = img->data + (size_t)(y0 + y) * img->header.stride;
            for (int32_t x = 0; x < (int32_t)o->header.w; x++) {
                if (x0 + x < 0 || x0 + x >= (int32_t)img->header.w) continue;
                const uint8_t *p = s + 4 * x;            /* B, G, R, A */
                uint8_t *q = d + 3 * (x0 + x);
                for (int k = 0; k < 3; k++) q[k] = (uint8_t)((p[k] * p[3] + q[k] * (255 - p[3])) / 255);
            }
        }
        lv_draw_buf_destroy(o);
    }
    FILE *f = img ? fopen("/tmp/fathom-screen.bmp", "wbe") : NULL;
    if (f) {
        int w = img->header.w, h = img->header.h, row = (w * 3 + 3) & ~3;
        uint32_t v[] = {54u + (uint32_t)row * h, 0, 54, 40, (uint32_t)w, (uint32_t)h};
        uint8_t hdr[54] = {'B', 'M'};
        for (int i = 0; i < 6; i++)
            for (int b = 0; b < 4; b++) hdr[2 + 4 * i + b] = (uint8_t)(v[i] >> (8 * b));
        hdr[26] = 1; hdr[28] = 24;
        fwrite(hdr, 1, sizeof hdr, f);
        static const uint8_t pad[3];
        for (int y = h - 1; y >= 0; y--) {   /* LVGL's RGB888 is B,G,R, as BMP wants */
            fwrite(img->data + (size_t)y * img->header.stride, 1, (size_t)w * 3, f);
            fwrite(pad, 1, (size_t)(row - w * 3), f);
        }
        fclose(f);
    }
    if (img) lv_draw_buf_destroy(img);
}
