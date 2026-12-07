#!/usr/bin/env python3
"""
mkwifiico.py - the Wireless Networks icon, drawn here.

What it draws is what the program is about, in the vocabulary a 1993
icon had: a grey radio unit with a green lamp and a grille, an aerial
rising out of it, and three arcs of signal either side of the tip. No
part of it is a shape anybody owns; it is boxes, a line and circles.

**COMPUTED RATHER THAN TYPED**, on mkcpico.py's terms: a box, a line and
three arcs are formulae. The generator PRINTS what it drew, so the art
is still there to read.

    python3 tools/mkwifiico.py src/win16/wifi.ico
"""
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

TIP = (16, 12)                      # where the arcs are centred
RADII = (4, 7.5, 11)


def draw():
    g = [['.'] * 32 for _ in range(32)]

    def put(x, y, c):
        if 0 <= x < 32 and 0 <= y < 32:
            g[y][x] = c

    def box(x0, y0, x1, y1, edge, fill):
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                on_edge = x in (x0, x1) or y in (y0, y1)
                put(x, y, edge if on_edge else fill)

    # Three arcs either side of the tip, navy, on a band from 30 to 75
    # degrees off the vertical - a signal leaving sideways and upwards.
    cx, cy = TIP
    for y in range(32):
        for x in range(32):
            dx, dy = x - cx, y - cy
            d = math.hypot(dx, dy)
            if d == 0 or dy > 1:
                continue
            ang = math.degrees(math.atan2(abs(dx), -dy))
            if not 30 <= ang <= 78:
                continue
            for r in RADII:
                if abs(d - r) < 0.6:
                    put(x, y, '1')

    # The aerial: a black mast with a knob on top.
    for y in range(cy + 1, 21):
        put(cx, y, '0')
    box(cx - 1, cy - 1, cx + 1, cy + 1, '0', '0')

    # The radio unit, raised: a black outline, grey face, a white edge
    # along the top and left inside it and a dark grey one along the
    # bottom and right, as 3.x drew anything that stood out.
    box(4, 20, 27, 28, '0', '7')
    for x in range(5, 27):
        put(x, 21, 'f')
        put(x, 27, '8')
    for y in range(21, 28):
        put(5, y, 'f')
        put(26, y, '8')

    # A green lamp, and a grille of two dark lines.
    box(8, 23, 9, 24, 'a', 'a')
    for y in (23, 25):
        for x in range(13, 24):
            put(x, y, '8')

    return [''.join(r) for r in g]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/wifi.ico'
    art = draw()

    for row in art:
        print('    ' + row)

    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
