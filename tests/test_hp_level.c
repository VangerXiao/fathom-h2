/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The headphones' level as the player starts (device/hp_level.h), on the
 * ES9018K2M's scale: 0 = -127.5 dB (muted) .. 255 = 0 dB, 0.5 dB a step,
 * -40 dB = 175 (the level its driver starts at). */
#include "hp_level.h"
#include "test_util.h"

/* Bluetooth headphones at a volume key: from their level, or from 30 % when
 * the link hasn't said it (it was half: 64) */
static void test_bt_step(void)
{
    CHECK(BT_START_LEVEL == 38 && (BT_START_LEVEL * 100 + 63) / 127 == 30);   /* (as the volume bar shows it) */
    CHECK(bt_step_level(-1, 1, 4, 127) == 42 && bt_step_level(-1, -1, 4, 127) == 34);
    CHECK(bt_step_level(64, 1, 4, 127) == 68 && bt_step_level(100, -1, 4, 127) == 96);   /* (known: as before) */
    CHECK(bt_step_level(-1, 1, 4, 20) == 20);       /* (under the volume limit) */
    CHECK(bt_step_level(126, 1, 4, 127) == 127 && bt_step_level(2, -1, 4, 127) == 0);
}

/* Who has the sound when the headphone jack changes: jack_output_change(hp_was, hp, on_bt, bt_connected, other) */
static void test_jack_output(void)
{
    /* wired headphones plugged in while Bluetooth ones play: they take over */
    CHECK(jack_output_change(0, 1, 1, 1, 0) == JACK_TAKES_OVER);
    /* ...and give the sound back when unplugged, the Bluetooth ones still connected */
    CHECK(jack_output_change(1, 0, 0, 1, 0) == JACK_GIVES_BACK);
    /* ...but not when those have gone meanwhile (the H2's own output stays, as ever) */
    CHECK(jack_output_change(1, 0, 0, 0, 0) == JACK_STAYS);
    /* no Bluetooth: plugging in and out is the wired route's own business */
    CHECK(jack_output_change(0, 1, 0, 0, 0) == JACK_STAYS);
    /* plugged in while Bluetooth is connected but doesn't play (it already gave way): nothing to take */
    CHECK(jack_output_change(0, 1, 0, 1, 0) == JACK_STAYS);
    /* unplugged while Bluetooth plays (the wired ones were in from before it connected): it keeps playing */
    CHECK(jack_output_change(1, 0, 1, 1, 0) == JACK_STAYS);
    /* a USB DAC or USB DAC mode keeps the sound whatever the jack does */
    CHECK(jack_output_change(0, 1, 1, 1, 1) == JACK_STAYS);
    CHECK(jack_output_change(1, 0, 0, 1, 1) == JACK_STAYS);
    /* the line-out jack changing (the headphone jack as it was) moves nothing */
    CHECK(jack_output_change(0, 0, 1, 1, 0) == JACK_STAYS);
    CHECK(jack_output_change(1, 1, 0, 1, 0) == JACK_STAYS);
}

int main(void)
{
    test_bt_step();
    test_jack_output();
    const int MIN = 0, MAX = 255, SAFE = 175;
    /* a level saved by the volume keys is the one, loud or not */
    CHECK(hp_start_level(1, 200, 255, MIN, MAX, SAFE) == 200);
    CHECK(hp_start_level(1, 255, 0, MIN, MAX, SAFE) == 255);
    CHECK(hp_start_level(1, 0, 175, MIN, MAX, SAFE) == 0);
    /* ...unless it isn't one of the mixer's (a damaged file): as with none */
    CHECK(hp_start_level(1, 999, 120, MIN, MAX, SAFE) == 120);
    CHECK(hp_start_level(1, -3, 255, MIN, MAX, SAFE) == SAFE);
    /* none saved: the driver's start as it is */
    CHECK(hp_start_level(0, 0, 175, MIN, MAX, SAFE) == 175);
    CHECK(hp_start_level(0, 0, 150, MIN, MAX, SAFE) == 150);   /* (quieter: kept) */
    /* a player that ran on Line out left the DAC at 0 dB: not the headphones' level */
    CHECK(hp_start_level(0, 0, 255, MIN, MAX, SAFE) == SAFE);
    CHECK(hp_start_level(0, 0, 200, MIN, MAX, SAFE) == SAFE);  /* (nothing above -40 dB without a key) */
    /* ...or muted, after a USB DAC or Bluetooth: not silence on the headphones */
    CHECK(hp_start_level(0, 0, 0, MIN, MAX, SAFE) == SAFE);
    CHECK(hp_start_level(0, 0, -1, MIN, MAX, SAFE) == SAFE);   /* (the mixer not read) */
    /* no dB scale to find -40 dB by: muted rather than full */
    CHECK(hp_start_level(0, 0, 255, MIN, MAX, -1) == MIN);
    CHECK(hp_start_level(0, 0, 100, MIN, MAX, -1) == MIN);
    return t_result();
}
