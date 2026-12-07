#!/usr/bin/env python3
"""
mkpifico.py - PIF Editor's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What this
draws is the thing PIF Editor IS - a form for a program: a sheet with a
navy title bar, three labelled fields, a row of check boxes, and a
black screen in the corner with a prompt on it, because every program a
PIF describes is a DOS one. None of that is a shape anybody owns.

**COMPUTED RATHER THAN TYPED**, on mkcpico.py's terms: a form is
rectangles and rules, every one of them a formula. The generator PRINTS
what it drew, so the art is still there to read.

    python3 tools/mkpifico.py src/win16/pifedit.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

X0, Y0, X1, Y1 = 2, 2, 27, 29        # the sheet, outline included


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

    # The sheet, its shadow, and the navy bar across its top.
    box(X0, Y0, X1, Y1, '0', 'f')
    for y in range(Y0 + 1, Y1 + 2):
        put(X1 + 1, y, '8')
    for x in range(X0 + 1, X1 + 2):
        put(x, Y1 + 1, '8')
    for y in range(Y0 + 1, Y0 + 4):
        for x in range(X0 + 1, X1):
            put(x, y, '1')

    # Three fields: a grey label and a white box with a black outline.
    for n in range(3):
        y = Y0 + 6 + 5 * n
        for x in range(X0 + 2, X0 + 8):
            put(x, y + 1, '8')
        box(X0 + 10, y, X1 - 2, y + 3, '0', 'f')

    # A row of three check boxes, the middle one ticked.
    y = Y0 + 21
    for n in range(3):
        x = X0 + 2 + 7 * n
        box(x, y, x + 3, y + 3, '0', 'f')
        if n == 1:
            put(x + 1, y + 1, '0')
            put(x + 2, y + 2, '0')

    # The DOS screen, overlapping the sheet's corner: black, a grey
    # bezel, and a white prompt with a cursor after it.
    box(17, 19, 30, 29, '8', '0')
    for x in (19, 20):
        put(x, 22, 'f')
    put(21, 23, 'f')
    put(20, 24, 'f')
    put(19, 25, 'f')
    for x in range(23, 26):
        put(x, 25, 'f')

    return [''.join(r) for r in g]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/pifedit.ico'
    art = draw()

    for row in art:
        print('    ' + row)

    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
