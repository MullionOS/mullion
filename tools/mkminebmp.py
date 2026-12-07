#!/usr/bin/env python3
"""
mkminebmp.py - Minesweeper's artwork, drawn here.

Decision 9: the real one's three bitmaps are Microsoft's and these are
not them. What this draws is a grid of covered and uncovered squares, a
set of seven-segment digits and five faces - shapes nobody owns - at
the sizes 17.4 measured out of the real binary's own resources:

    tiles   16 x 256    sixteen cells of 16 x 16
    digits  13 x 276    twelve glyphs of 13 x 23
    faces   24 x 120    five faces of 24 x 24

Those three figures are measurements rather than choices, and they are
what makes the rest of the program's geometry fit: the board's 16-pixel
pitch, the counter panel's 23-pixel height and the face centred in it.

**THE DIGITS ARE COMPUTED AND THE REST IS TYPED**, which is the split
`mkclockico.py` and `mknotepadico.py` already argue: a seven-segment
display is formulaic - seven rectangles and a table of which are lit -
and a mine, a flag and a face are not.

The number colours ARE part of the look and are the documented set: 1
blue, 2 green, 3 red, 4 navy, 5 maroon, 6 teal, 7 black, 8 grey.

    python3 tools/mkminebmp.py src/win16

The strips are written as Windows BMP files so that `wrc` can bind them
as RT_BITMAP, which is how the real one carries its artwork and which
makes this exercise LoadBitmap and the DIB reader rather than a C array.
"""
import os
import sys

# The sixteen-colour VGA palette the rest of the project draws with.
PAL = [
    (0x00, 0x00, 0x00),   # 0  black
    (0x00, 0x00, 0x80),   # 1  navy
    (0x00, 0x80, 0x00),   # 2  green
    (0x80, 0x00, 0x00),   # 3  maroon
    (0x00, 0x80, 0x80),   # 4  teal
    (0x80, 0x00, 0x80),   # 5  purple
    (0x80, 0x80, 0x00),   # 6  olive
    (0xC0, 0xC0, 0xC0),   # 7  face grey
    (0x80, 0x80, 0x80),   # 8  shadow grey
    (0x00, 0x00, 0xFF),   # 9  blue
    (0x00, 0xFF, 0x00),   # a  bright green
    (0xFF, 0x00, 0x00),   # b  red
    (0x00, 0xFF, 0xFF),   # c  cyan
    (0xFF, 0x00, 0xFF),   # d  magenta
    (0xFF, 0xFF, 0x00),   # e  yellow
    (0xFF, 0xFF, 0xFF),   # f  white
]

# The eight number colours, as palette indices.
NUMCOL = {1: 9, 2: 2, 3: 0xb, 4: 1, 5: 3, 6: 4, 7: 0, 8: 8}


# ------------------------------------------------------------------ #
# A canvas                                                            #
# ------------------------------------------------------------------ #

class Pic(object):
    def __init__(self, w, h, fill=7):
        self.w, self.h = w, h
        self.px = [[fill] * w for _ in range(h)]

    def set(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = c

    def rect(self, x0, y0, x1, y1, c):
        for y in range(y0, y1):
            for x in range(x0, x1):
                self.set(x, y, c)

    def blit(self, art, ox, oy, key=None):
        """Paste typed art. '.' leaves what is underneath alone."""
        for dy, row in enumerate(art):
            for dx, ch in enumerate(row):
                if ch == '.':
                    continue
                self.set(ox + dx, oy + dy, int(ch, 16))


# ------------------------------------------------------------------ #
# The BMP container                                                   #
# ------------------------------------------------------------------ #

def bmp(pic, path):
    """A 4-bit Windows BMP: file header, info header, table, rows UP."""
    stride = ((pic.w + 1) // 2 + 3) & ~3
    bits = bytearray()
    for y in range(pic.h - 1, -1, -1):          # bottom-up, as a DIB is
        row = bytearray()
        for x in range(0, pic.w, 2):
            hi = pic.px[y][x]
            lo = pic.px[y][x + 1] if x + 1 < pic.w else 0
            row.append((hi << 4) | lo)
        while len(row) < stride:
            row.append(0)
        bits += row

    info = bytearray()
    info += (40).to_bytes(4, 'little')
    info += pic.w.to_bytes(4, 'little', signed=True)
    info += pic.h.to_bytes(4, 'little', signed=True)
    info += (1).to_bytes(2, 'little')           # planes
    info += (4).to_bytes(2, 'little')           # bits per pixel
    info += (0).to_bytes(4, 'little')           # BI_RGB
    info += len(bits).to_bytes(4, 'little')
    info += (0).to_bytes(4, 'little') * 2       # resolution: unstated
    info += (16).to_bytes(4, 'little')          # colours used
    info += (0).to_bytes(4, 'little')           # all of them important
    for r, g, b in PAL:
        info += bytes((b, g, r, 0))

    off = 14 + len(info)
    head = bytearray(b'BM')
    head += (off + len(bits)).to_bytes(4, 'little')
    head += (0).to_bytes(4, 'little')
    head += off.to_bytes(4, 'little')

    open(path, 'wb').write(bytes(head + info + bits))
    print("  %-28s %dx%d, %d bytes" % (path, pic.w, pic.h,
                                       off + len(bits)))


# ------------------------------------------------------------------ #
# The tiles                                                           #
# ------------------------------------------------------------------ #

CELL = 16

#
# The digit glyphs, five by seven on a sixteen-pixel cell. Typed,
# because a numeral is a glyph: 'x' is the number's own colour and '.'
# is the cell behind it.
#
DIGITS = {
    1: ['..x..', '.xx..', '..x..', '..x..', '..x..', '..x..', '.xxx.'],
    2: ['.xxx.', 'x...x', '....x', '...x.', '..x..', '.x...', 'xxxxx'],
    3: ['.xxx.', 'x...x', '....x', '..xx.', '....x', 'x...x', '.xxx.'],
    4: ['...x.', '..xx.', '.x.x.', 'x..x.', 'xxxxx', '...x.', '...x.'],
    5: ['xxxxx', 'x....', 'xxxx.', '....x', '....x', 'x...x', '.xxx.'],
    6: ['..xx.', '.x...', 'x....', 'xxxx.', 'x...x', 'x...x', '.xxx.'],
    7: ['xxxxx', '....x', '...x.', '..x..', '.x...', '.x...', '.x...'],
    8: ['.xxx.', 'x...x', 'x...x', '.xxx.', 'x...x', 'x...x', '.xxx.'],
}

#
# A mine: a black ball with a highlight, four spikes and a shadow. Ten
# by ten on the cell, which leaves three pixels of margin all round.
#
MINE = [
    '....0.....',
    '0...0...0.',
    '.0..0..0..',
    '..000000..',
    '.0000000..',
    '000f0000.0',
    '0000000000',
    '..000000..',
    '.0..0..0.0',
    '0...0...0.',
]

#
# A flag: a red pennant on a black pole with a base.
#
FLAG = [
    '..bb..',
    '.bbbb.',
    'bbbbb.',
    '..0...',
    '..0...',
    '.000..',
    '00000.',
]

#
# A question mark, which is what MARKS (?) puts on a cell.
#
QUERY = [
    '.000.',
    '0...0',
    '....0',
    '...0.',
    '..0..',
    '.....',
    '..0..',
]


def bevel(p, ox, oy, raised):
    """A covered cell is raised two pixels; an uncovered one is flat
    with a single grey rule along its top and left, which is what makes
    a swept region read as sunken without a second colour."""
    if raised:
        p.rect(ox, oy, ox + CELL, oy + CELL, 7)
        for i in range(2):
            for x in range(ox + i, ox + CELL - i):
                p.set(x, oy + i, 0xf)
            for y in range(oy + i, oy + CELL - i):
                p.set(ox + i, y, 0xf)
            for x in range(ox + i + 1, ox + CELL):
                p.set(x, oy + CELL - 1 - i, 8)
            for y in range(oy + i + 1, oy + CELL):
                p.set(ox + CELL - 1 - i, y, 8)
    else:
        p.rect(ox, oy, ox + CELL, oy + CELL, 7)
        for x in range(ox, ox + CELL):
            p.set(x, oy, 8)
        for y in range(oy, oy + CELL):
            p.set(ox, y, 8)


def glyph(p, ox, oy, art, colour):
    """Typed art in one colour, centred on the cell."""
    gw, gh = len(art[0]), len(art)
    bx = ox + (CELL - gw) // 2
    by = oy + (CELL - gh) // 2
    for dy, row in enumerate(art):
        for dx, ch in enumerate(row):
            if ch == 'x':
                p.set(bx + dx, by + dy, colour)
            elif ch != '.':
                p.set(bx + dx, by + dy, int(ch, 16))


#
# The strip's order is OURS - the real one's is its own and reading it
# would be reading artwork rather than a size - so it is written down
# here and `calc`-style constants in the program refer to it by name.
#
T_BLANK, T_1, T_2, T_3, T_4, T_5, T_6, T_7, T_8 = range(9)
T_COVER, T_FLAG, T_QUERY, T_MINE, T_BLAST, T_WRONG, T_QPRESS = range(9, 16)


def tiles():
    p = Pic(CELL, CELL * 16)

    bevel(p, 0, T_BLANK * CELL, False)
    for n in range(1, 9):
        y = n * CELL
        bevel(p, 0, y, False)
        glyph(p, 0, y, DIGITS[n], NUMCOL[n])

    bevel(p, 0, T_COVER * CELL, True)

    y = T_FLAG * CELL
    bevel(p, 0, y, True)
    glyph(p, 0, y, FLAG, 0)

    y = T_QUERY * CELL
    bevel(p, 0, y, True)
    glyph(p, 0, y, QUERY, 0)

    y = T_MINE * CELL
    bevel(p, 0, y, False)
    glyph(p, 0, y, MINE, 0)

    # The one that was stepped on: the same mine on red.
    y = T_BLAST * CELL
    bevel(p, 0, y, False)
    p.rect(1, y + 1, CELL, y + CELL, 0xb)
    glyph(p, 0, y, MINE, 0)

    # A flag that was wrong: the mine with a cross through it.
    y = T_WRONG * CELL
    bevel(p, 0, y, False)
    glyph(p, 0, y, MINE, 0)
    for i in range(12):
        p.set(2 + i, y + 2 + i, 0xb)
        p.set(13 - i, y + 2 + i, 0xb)

    # A question mark on a cell being held down.
    y = T_QPRESS * CELL
    bevel(p, 0, y, False)
    glyph(p, 0, y, QUERY, 0)

    return p


# ------------------------------------------------------------------ #
# The counter digits, which ARE formulaic                             #
# ------------------------------------------------------------------ #

LED_W, LED_H = 13, 23

#
# Seven segments, as rectangles in a 13 by 23 cell, and which are lit
# for each glyph. Computed rather than typed for the reason the Clock's
# icon is: this one is arithmetic and typing it would be twelve chances
# to make a mistake nothing would catch.
#
SEG = {
    'a': (3, 1, 10, 3),      # top
    'b': (10, 2, 12, 11),    # upper right
    'c': (10, 12, 12, 21),   # lower right
    'd': (3, 20, 10, 22),    # bottom
    'e': (1, 12, 3, 21),     # lower left
    'f': (1, 2, 3, 11),      # upper left
    'g': (3, 10, 10, 12),    # middle
}

LIT = ['abcdef', 'bc', 'abdeg', 'abcdg', 'bcfg', 'acdfg', 'acdefg',
       'abc', 'abcdefg', 'abcdfg', '', 'g']     # 0-9, blank, minus


def leds():
    p = Pic(LED_W, LED_H * len(LIT), 0)
    for i, on in enumerate(LIT):
        oy = i * LED_H
        p.rect(0, oy, LED_W, oy + LED_H, 0)
        for name, (x0, y0, x1, y1) in SEG.items():
            if name in on:
                p.rect(x0, oy + y0, x1, oy + y1, 0xb)
    return p


# ------------------------------------------------------------------ #
# The faces                                                           #
# ------------------------------------------------------------------ #

FACE_W = 24

#
# Each face is a yellow disc on a raised button. The eyes and mouth are
# typed over it, which is five small drawings rather than a formula -
# the mouth is the only thing that differs between the first three.
#
EYES_OPEN = [(7, 8), (14, 8)]
SMILE = ['.0000000.', '0.......0', '.0.....0.', '..00000..']
OOH = ['..000..', '.0...0.', '.0...0.', '..000..']
FROWN = ['..00000..', '.0.....0.', '0.......0', '.0000000.']
DEAD = ['0...0', '.0.0.', '..0..', '.0.0.', '0...0']
SHADE = ['0000000', '0000000', '.00.00.']


def disc(p, oy):
    """The face button: a raised square with a yellow circle on it."""
    for i in range(2):
        for x in range(i, FACE_W - i):
            p.set(x, oy + i, 0xf)
        for y in range(oy + i, oy + FACE_W - i):
            p.set(i, y, 0xf)
        for x in range(i + 1, FACE_W):
            p.set(x, oy + FACE_W - 1 - i, 8)
        for y in range(oy + i + 1, oy + FACE_W):
            p.set(FACE_W - 1 - i, y, 8)
    cx = cy = FACE_W // 2
    for y in range(FACE_W):
        for x in range(FACE_W):
            dx, dy = x - cx + 0.5, y - cy + 0.5
            d = dx * dx + dy * dy
            if d <= 8.5 * 8.5:
                p.set(x, oy + y, 0xe)
            elif d <= 9.5 * 9.5:
                p.set(x, oy + y, 0)


def put(p, art, ox, oy, colour=0):
    for dy, row in enumerate(art):
        for dx, ch in enumerate(row):
            if ch != '.':
                p.set(ox + dx, oy + dy, colour)


F_SMILE, F_PRESS, F_OOH, F_DEAD, F_WON = range(5)


def faces():
    p = Pic(FACE_W, FACE_W * 5, 7)

    for i in range(5):
        oy = i * FACE_W
        disc(p, oy)

    # Smiling, and the same face on a button being held down: the
    # pressed one is drawn one pixel down and right, which is what a
    # button does and costs no second drawing.
    for i, shift in ((F_SMILE, 0), (F_PRESS, 1)):
        oy = i * FACE_W
        for ex, ey in EYES_OPEN:
            p.rect(ex + shift, oy + ey + shift,
                   ex + 2 + shift, oy + ey + 3 + shift, 0)
        put(p, SMILE, 7 + shift, oy + 13 + shift)

    oy = F_OOH * FACE_W
    for ex, ey in EYES_OPEN:
        p.rect(ex, oy + ey, ex + 2, oy + ey + 3, 0)
    put(p, OOH, 8, oy + 13)

    oy = F_DEAD * FACE_W
    put(p, DEAD, 5, oy + 7)
    put(p, DEAD, 14, oy + 7)
    put(p, FROWN, 7, oy + 15)

    oy = F_WON * FACE_W
    put(p, SHADE, 4, oy + 8)
    put(p, SHADE, 13, oy + 8)
    for x in range(11, 13):
        p.set(x, oy + 9, 0)
    put(p, SMILE, 7, oy + 14)

    return p


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16'
    bmp(tiles(), os.path.join(out, 'minetile.bmp'))
    bmp(leds(), os.path.join(out, 'mineled.bmp'))
    bmp(faces(), os.path.join(out, 'mineface.bmp'))
    print("  16 tiles of %dx%d, %d digits of %dx%d, 5 faces of %dx%d"
          % (CELL, CELL, len(LIT), LED_W, LED_H, FACE_W, FACE_W))


if __name__ == '__main__':
    main()
