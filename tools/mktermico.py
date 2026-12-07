#!/usr/bin/env python3
"""
mktermico.py - Terminal's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What this
draws is the thing Terminal IS - a screen on the end of a telephone
line: a grey monitor with lines of text on a black screen, and a
handset lying in front of it. None of that is a shape anybody owns.

**COMPUTED RATHER THAN TYPED**, on mkcpico.py's terms: a monitor is
rectangles and a handset is two blocks and a bar. The generator PRINTS
what it drew, so the art is still there to read.

    python3 tools/mktermico.py src/win16/terminal.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402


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

    # The monitor: a grey case outlined in black, its shadow, a black
    # screen inside a darker bezel, and a foot under it.
    box(2, 1, 27, 20, '0', '7')
    for y in range(2, 22):
        put(28, y, '8')
    for x in range(3, 29):
        put(x, 21, '8')
    box(5, 3, 24, 17, '8', '0')
    box(11, 21, 18, 23, '0', '7')
    box(7, 24, 22, 25, '0', '7')

    # Text on the screen: lines of bright green, ragged at the right,
    # and a block cursor on the last.
    for n, length in enumerate((14, 11, 15, 8)):
        y = 5 + 3 * n
        for x in range(7, 7 + length):
            if (x - 7) % 5 != 4:
                put(x, y, 'a')
    for x in (16, 17):
        for y in (14, 15):
            put(x, y, 'f')

    # The handset, lying in front at the bottom right: an earpiece and
    # a mouthpiece joined by a bar, black with a grey highlight.
    box(14, 26, 30, 28, '0', '0')
    box(13, 27, 17, 30, '0', '0')
    box(27, 27, 31, 30, '0', '0')
    for x in range(16, 29):
        put(x, 27, '8')

    return [''.join(r) for r in g]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/terminal.ico'
    art = draw()

    for row in art:
        print('    ' + row)

    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
