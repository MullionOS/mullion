#!/usr/bin/env python3
"""
mkcardico.py - Cardfile's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What
this draws is three index cards in a stack, each a step up and to the
right of the one in front, which is the arrangement Cardfile's own
window draws them in and a shape nobody owns.

**COMPUTED RATHER THAN TYPED**, on mkcpico.py's terms: a card is a
rectangle with a band and a double rule across it, and three of them
are the same rectangle moved. The generator PRINTS what it drew, so
the art is still there to read.

    python3 tools/mkcardico.py src/win16/cardfile.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

W, H = 21, 16           # one card, outline included

# Where each card's top left corner is, back to front: four right and
# seven up each time, which leaves each band and its rule in view.
CARDS = [(9, 1), (5, 8), (1, 15)]


def draw():
    g = [['.'] * 32 for _ in range(32)]

    def put(x, y, c):
        if 0 <= x < 32 and 0 <= y < 32:
            g[y][x] = c

    for n, (x0, y0) in enumerate(CARDS):
        front = (n == len(CARDS) - 1)

        # The sheet and its outline.
        for y in range(y0, y0 + H):
            for x in range(x0, x0 + W):
                edge = x in (x0, x0 + W - 1) or y in (y0, y0 + H - 1)
                put(x, y, '0' if edge else 'f')

        # The index line's text, then the double rule under its band:
        # black, white, black, which is what the real card draws.
        for x in range(x0 + 2, x0 + 10):
            put(x, y0 + 2, '1')
        for x in range(x0 + 1, x0 + W - 1):
            put(x, y0 + 4, '0')
            put(x, y0 + 6, '0')

        # Only the front card's body is in view, so only it has text.
        if front:
            for row, length in ((8, 15), (10, 12), (12, 14), (14, 8)):
                for x in range(x0 + 2, x0 + 2 + length):
                    put(x, y0 + row, '8')
            # And a shadow, which is what lifts it off the stack.
            for y in range(y0 + 1, y0 + H + 1):
                put(x0 + W, y, '8')
            for x in range(x0 + 1, x0 + W + 1):
                put(x, y0 + H, '8')

    return [''.join(r) for r in g]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/cardfile.ico'
    art = draw()

    for row in art:
        print('    ' + row)

    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
