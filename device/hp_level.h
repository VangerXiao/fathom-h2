/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The headphones' level as the player starts (output.c's volume_init),
 * Bluetooth headphones' at a volume key (bt.c's bt_volume_step), and who has
 * the sound when the headphone jack changes (jack_output_change). A header
 * only, with nothing of the H2's: tests/test_hp_level.c reads it on the Mac. */
#ifndef FATHOM_HP_LEVEL_H
#define FATHOM_HP_LEVEL_H

/* The level saved by the volume keys (have_saved: the file was read) if it is
 * one of the mixer's (min..max). With none saved (no key pressed yet on the
 * headphones), what the DAC is at now (cur), but no higher than `safe` (the
 * driver's own start, -40 dB) and not muted: the DAC keeps its level across a
 * restart of the player, and one that ran on Line out left it at the top
 * (0 dB, its fixed level), one that played to a USB DAC or Bluetooth left it
 * muted. Taken as it was, headphones plugged in later got full scale, or
 * nothing until the volume had been turned up from the very bottom. */
static inline int hp_start_level(int have_saved, int saved, int cur, int min, int max, int safe)
{
    if (have_saved && saved >= min && saved <= max) return saved;
    if (safe < min || safe > max) safe = min;   /* (no dB scale to find it by: muted, to be turned up) */
    return cur > min && cur <= safe ? cur : safe;
}

/* Bluetooth headphones' volume (AVRCP's 0..127) after a volume key: vol
 * stepped by step (dir: +1 up, -1 down), no higher than max. vol -1: not
 * known (the link hasn't said its level): stepped from 30 % (38), not half
 * (64): headphones that never say start quieter. */
#define BT_START_LEVEL 38
static inline int bt_step_level(int vol, int dir, int step, int max)
{
    if (vol < 0) vol = BT_START_LEVEL;
    int v = vol + dir * step;
    if (v > max) v = max;
    return v < 0 ? 0 : v > 127 ? 127 : v;
}

/* What a change at the headphone jack does to where playback goes while
 * Bluetooth headphones are connected (output.c's jacks_changed). The last
 * thing connected has the sound: wired headphones plugged in take it from
 * the Bluetooth ones (which may keep their link long after they went back
 * into their case: the music then played on to nobody), and give it back
 * when they are unplugged, if the Bluetooth ones are still connected.
 * hp_was, hp: headphones in the jack before and now; on_bt: playback goes to
 * Bluetooth; bt_connected: Bluetooth headphones are connected; other: a USB
 * DAC plays or USB DAC mode is on (they keep the sound whatever the jack does). */
enum { JACK_STAYS, JACK_TAKES_OVER, JACK_GIVES_BACK };
static inline int jack_output_change(int hp_was, int hp, int on_bt, int bt_connected, int other)
{
    if (other || !hp == !hp_was) return JACK_STAYS;
    if (hp) return on_bt ? JACK_TAKES_OVER : JACK_STAYS;
    return !on_bt && bt_connected ? JACK_GIVES_BACK : JACK_STAYS;
}

#endif
