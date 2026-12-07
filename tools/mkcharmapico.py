#!/usr/bin/env python3
"""
mkcharmapico.py - Character Map's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What this
draws is what the program is - a table of characters - at the size and
in the palette the rest of the project uses: a three by three grid of
cells on a white sheet, one glyph in each, and the middle cell selected
in navy the way the program shows a held character.

**THE GRID IS COMPUTED AND THE GLYPHS ARE TYPED**, which is
mkminebmp.py's split: a grid is a formula and a letter is a shape. So
the nine glyphs below are the art and the rest is arithmetic.

    python3 tools/mkcharmapico.py src/win16/charmap.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

# Five by five, '0' ink and '.' paper, in reading order across the grid.
GLYPHS = [
    ['.000.', '0...0', '00000', '0...0', '0...0'],      # A
    ['.000.', '0...0', '..00.', '.....', '..0..'],      # ?
    ['.0.0.', '00000', '.0.0.', '00000', '.0.0.'],      # #
    ['..0..', '.000.', '00000', '.000.', '..0..'],      # a diamond
    ['.000.', '0...0', '0...0', '.0.0.', '00.00'],      # an omega
    ['0...0', '.0.0.', '..0..', '.0.0.', '0...0'],      # x
    ['00..0', '00.0.', '..0..', '.0.00', '0..00'],      # %
    ['..0..', '0.0.0', '.000.', '0.0.0', '..0..'],      # *
    ['00000', '...0.', '..0..', '.0...', '00000'],      # Z
]

PITCH = 9            # a cell and its rule
LEFT = 2             # where the first rule is
TOP = 3


def art():
    rows = [['.'] * 32 for _ in range(32)]
    lines = [LEFT + PITCH * i for i in range(4)]      # 2, 11, 20, 29
    tops = [TOP + PITCH * i for i in range(4)]        # 3, 12, 21, 30

    # the sheet, white, with a shadow down the right and along the foot
    for y in range(tops[0], tops[3] + 1):
        for x in range(lines[0], lines[3] + 1):
            rows[y][x] = 'f'
    for y in range(tops[0] + 1, min(32, tops[3] + 2)):
        if lines[3] + 1 < 32:
            rows[y][lines[3] + 1] = '8'
    if tops[3] + 1 < 32:
        for x in range(lines[0] + 1, lines[3] + 2):
            rows[tops[3] + 1][x] = '8'

    # the rules
    for x in lines:
        for y in range(tops[0], tops[3] + 1):
            rows[y][x] = '0'
    for y in tops:
        for x in range(lines[0], lines[3] + 1):
            rows[y][x] = '0'

    # the glyphs, centred in their eight by eight cells; the middle one
    # selected, white on navy
    for n, g in enumerate(GLYPHS):
        cx, cy = n % 3, n // 3
        sel = (n == 4)
        x0, y0 = lines[cx] + 1, tops[cy] + 1
        if sel:
            for y in range(y0, y0 + PITCH - 1):
                for x in range(x0, x0 + PITCH - 1):
                    rows[y][x] = '1'
        for gy, line in enumerate(g):
            for gx, ch in enumerate(line):
                if ch == '0':
                    rows[y0 + 1 + gy][x0 + 1 + gx] = 'f' if sel else '0'

    return [''.join(r) for r in rows]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/charmap.ico'
    a = art()
    for row in a:
        print('    ' + row)
    mkico.ART = a
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
