#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""The pictures of the theme Undertow: the pause mark, the record's outline for
a song without a cover, and the heart. (The dark over the cover is the
layout's, one box; the song's bar is the engine's: its waveform, or dots.)
Drawn here, so they are nobody else's work and can be drawn again.

    python3 tools/themes/undertow_art.py [FOLDER]   (the theme's folder; assets/themes/Undertow)

Python alone (png.py).
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import png  # noqa: E402

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "..", "assets", "themes", "Undertow")
BLUE = (91, 155, 214)        # theme.ini's signal

# Paused: two bars, over the cover. A very light grey, not white, with a thin outline in a
# medium grey (the theme's dark at first; the owner asked for medium grey): white bars with
# nothing round them were lost on a light cover (the owner's word, who chose an outline over
# a shadow). The grey is opaque, to be the same grey on any cover. 2 px of room round the bars for it: the layout
# places the picture 2 px up and left of where the bars' own corner is.
PAUSE_FILL, PAUSE_LINE, LINE_W, LINE_A = (232, 235, 239), (128, 134, 142), 1.5, 1.0
BARS = [(4, 3, 13, 35), (21, 3, 30, 35)]
w, h = 34, 38
px = []
for y in range(h):
    for x in range(w):
        fill = max(png.rounded(x, y, x0, y0, x1, y1, 3) for x0, y0, x1, y1 in BARS)
        line = max(png.rounded(x, y, x0 - LINE_W, y0 - LINE_W, x1 + LINE_W, y1 + LINE_W, 3 + LINE_W)
                   for x0, y0, x1, y1 in BARS) * LINE_A
        a = fill + line * (1 - fill)                       # (the bar over its outline)
        c = tuple(png.clamp((f * fill + l * line * (1 - fill)) / a) if a else 0 for f, l in zip(PAUSE_FILL, PAUSE_LINE))
        px.append(c + (png.clamp(a * 255),))
png.write(os.path.join(OUT, "pause.png"), w, h, px)

# No cover (a station without a logo, a file without one): a record's outline, in the grey
# of the lines: its edge, a groove and the hole's label as a dot.
GREY = (155, 164, 176)       # text_muted
w = h = 56
def ring(x, y, r0, r1): return png.disc(x, y, 28, 28, r1) - png.disc(x, y, 28, 28, r0)
px = []
for y in range(h):
    for x in range(w):
        a = max(ring(x, y, 24.5, 27), ring(x, y, 13.5, 15), png.disc(x, y, 28, 28, 4.5))
        px.append(GREY + (png.clamp(a * 255),))
png.write(os.path.join(OUT, "disc.png"), w, h, px)

# A favourite: a small heart in the bar's blue.
w, h = 16, 15
px = []
for y in range(h):
    for x in range(w):
        cov = 0
        for sy in range(4):
            for sx in range(4):
                u = ((x + (sx + 0.5) / 4) - 8) / 7.2
                v = (6.2 - (y + (sy + 0.5) / 4)) / 7.2
                if (u * u + v * v - 0.42) ** 3 - u * u * v * v * v * 0.9 < 0: cov += 1
        px.append(BLUE + (png.clamp(cov / 16 * 255),))
png.write(os.path.join(OUT, "heart.png"), w, h, px)
print("pictures written to", OUT)
