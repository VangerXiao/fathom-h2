#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""
Add Home's Queue icon to the cut-down icon font (assets/fonts/TablerIcons-Home.ttf), drawn
here in the Tabler Icons' style as add_shuffle_albums_icon.py draws (a 24-unit grid, 2-unit
strokes with round ends): three lines, the list, the last two short to make room for a play
triangle at the lower right: what plays next. (Playlists' icon, Tabler's playlist, has a note
there.)

    python3 tools/fonts/add_queue_icon.py IN.ttf OUT.ttf [CODEPOINT]

CODEPOINT (hex) is where it goes: E003 by default (app/ui/ui_internal.h: QUEUE_ICON). Run on a
font that already has it, it's replaced; the font's other glyphs are kept byte for byte.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import add_podcast_icon            # noqa: E402
import add_shuffle_albums_icon     # noqa: E402

polyline = add_shuffle_albums_icon.polyline


def contours():
    c = []
    c += polyline([(4, 6), (20, 6)])                             # the list: one whole line,
    c += polyline([(4, 12), (11, 12)])                           # two short ones
    c += polyline([(4, 18), (11, 18)])
    c += polyline([(15, 11), (21, 15), (15, 19), (15, 11)])      # the play triangle, as player-play's: an outline
    return c


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit('usage: add_queue_icon.py IN.ttf OUT.ttf [CODEPOINT]')
    add_podcast_icon.main(sys.argv[1], sys.argv[2], int(sys.argv[3], 16) if len(sys.argv) > 3 else 0xE003, contours())
