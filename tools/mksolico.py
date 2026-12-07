#!/usr/bin/env python3
"""
mksolico.py - Solitaire's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What this
draws is three overlapping playing cards - the game's own shape, and
several centuries older than anybody's copyright.

**COMPOSED RATHER THAN TYPED**, which is the third answer this project
has given to that question and is the one `mkcalcico.py` arrived at the
same way: a fan of cards is three copies of one card at an offset, so
the art is a loop and the width is arithmetic. The first version of
this file was typed and had a row thirty-one wide, which
`mkico.cells` refused by name - exactly what that assert is for.

    python3 tools/mksolico.py src/win16/sol.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

W = H = 32
CARD_W, CARD_H = 12, 18
DX, DY = 6, 2
LEFT, TOP = 3, 5

# '.' transparent, else an index into mkico.PAL.
TRANS, BLACK, RED, WHITE, SHADOW = '.', '0', 'b', 'f', '8'

#
# The pip each card shows, five by five, drawn in the card's own
# colour. Three cards, so three pips: a spade, a heart and a club -
# which is as much as fits at this size.
#
PIPS = [
    (BLACK, ['..x..', '.xxx.', 'xxxxx', '.x.x.', '..x..']),
    (RED,   ['xx.xx', 'xxxxx', 'xxxxx', '.xxx.', '..x..']),
    (BLACK, ['..x..', '.xxx.', 'xx.xx', 'xxxxx', '..x..']),
]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/sol.ico'

    px = [[TRANS] * W for _ in range(H)]

    def put(x, y, c):
        if 0 <= x < W and 0 <= y < H:
            px[y][x] = c

    for i, (colour, pip) in enumerate(PIPS):
        ox = LEFT + i * DX
        oy = TOP + i * DY
        # A white card with a black border.
        for y in range(CARD_H):
            for x in range(CARD_W):
                edge = (x == 0 or x == CARD_W - 1
                        or y == 0 or y == CARD_H - 1)
                put(ox + x, oy + y, BLACK if edge else WHITE)
        # Its pip, centred.
        for dy, row in enumerate(pip):
            for dx, ch in enumerate(row):
                if ch != '.':
                    put(ox + (CARD_W - 5) // 2 + dx,
                        oy + (CARD_H - 5) // 2 + dy, colour)
        # And a shadow under and to the right of the last one.
        if i == len(PIPS) - 1:
            for x in range(CARD_W):
                put(ox + x + 1, oy + CARD_H, SHADOW)
            for y in range(CARD_H):
                put(ox + CARD_W, oy + y + 1, SHADOW)

    art = ["".join(row) for row in px]
    for row in art:
        print('    ' + row)

    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
