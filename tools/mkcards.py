#!/usr/bin/env python3
"""
mkcards.py - a deck of cards, drawn here.

Decision 9: the real Solitaire's cards are CARDS.DLL's and these are
not them. What this draws is a deck of playing cards - a shape that is
several centuries older than anybody's copyright - at the size 17.5
measured out of that library's own bitmap resources:

    a card is 71 by 96

That one figure is the measurement everything else here is laid out
against, and it is why the generated strip is the same shape the real
one's resources are: 71 wide, one card per 96 rows.

**MOSTLY COMPUTED, WITH FOUR TYPED SHAPES**, which is the split the
icon generators already argue. A playing card is formulaic - a white
rounded rectangle, the rank and the suit in two opposite corners, and
the rank's own number of pips in the standard arrangement - so all of
that is arithmetic. What is not formulaic is a heart, a diamond, a club
and a spade, so those four are typed, and the rank glyphs with them.

**AND THE COURT CARDS ARE OURS AND ARE SIMPLE**, which is a deviation
recorded rather than hidden: the real ones are detailed little
paintings. A Jack, Queen and King here are the letter large in the
middle between two pips, which is what a cheap deck does and is
nothing anybody owns.

    python3 tools/mkcards.py src/win16

Two files come out: the 52 faces as one strip, and the backs as
another. The backs are patterns rather than pictures, for the same
reason - the real one's twelve include a robot.
"""
import os
import sys

# The palette the rest of the project draws with.
PAL = [
    (0x00, 0x00, 0x00),   # 0  black
    (0x00, 0x00, 0x80),   # 1  navy
    (0x00, 0x80, 0x00),   # 2  green - Solitaire's own table colour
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

CW, CH = 71, 96                 # measured out of CARDS.DLL

BLACK, WHITE, RED, NAVY = 0, 0xf, 0xb, 1

# ------------------------------------------------------------------ #
# The canvas                                                          #
# ------------------------------------------------------------------ #


class Pic(object):
    def __init__(self, w, h, fill=WHITE):
        self.w, self.h = w, h
        self.px = [[fill] * w for _ in range(h)]

    def set(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = c

    def rect(self, x0, y0, x1, y1, c):
        for y in range(y0, y1):
            for x in range(x0, x1):
                self.set(x, y, c)

    def art(self, a, ox, oy, c, flip=False):
        """Typed art in one colour; '.' leaves what is underneath."""
        rows = list(reversed(a)) if flip else a
        for dy, row in enumerate(rows):
            cols = row[::-1] if flip else row
            for dx, ch in enumerate(cols):
                if ch != '.':
                    self.set(ox + dx, oy + dy, c)


# ------------------------------------------------------------------ #
# The four suits, typed                                               #
# ------------------------------------------------------------------ #

HEART = [
    '.xx...xx.',
    'xxxx.xxxx',
    'xxxxxxxxx',
    'xxxxxxxxx',
    '.xxxxxxx.',
    '..xxxxx..',
    '...xxx...',
    '....x....',
]

DIAMOND = [
    '....x....',
    '...xxx...',
    '..xxxxx..',
    '.xxxxxxx.',
    'xxxxxxxxx',
    '.xxxxxxx.',
    '..xxxxx..',
    '...xxx...',
    '....x....',
]

CLUB = [
    '...xxx...',
    '..xxxxx..',
    '...xxx...',
    'xx.xxx.xx',
    'xxxxxxxxx',
    'xxxxxxxxx',
    '...xxx...',
    '..xxxxx..',
]

SPADE = [
    '....x....',
    '...xxx...',
    '..xxxxx..',
    '.xxxxxxx.',
    'xxxxxxxxx',
    'xxxxxxxxx',
    '.x.xxx.x.',
    '...xxx...',
    '..xxxxx..',
]

SUITS = [
    # name,      art,     colour, the letter a program sorts by
    ('clubs',    CLUB,    BLACK),
    ('diamonds', DIAMOND, RED),
    ('hearts',   HEART,   RED),
    ('spades',   SPADE,   BLACK),
]

# ------------------------------------------------------------------ #
# The rank glyphs, typed - five by seven                              #
# ------------------------------------------------------------------ #

GLYPH = {
    'A': ['.xxx.', 'x...x', 'x...x', 'xxxxx', 'x...x', 'x...x', 'x...x'],
    '2': ['.xxx.', 'x...x', '....x', '..xx.', '.x...', 'x....', 'xxxxx'],
    '3': ['xxxxx', '...x.', '..x..', '...x.', '....x', 'x...x', '.xxx.'],
    '4': ['...x.', '..xx.', '.x.x.', 'x..x.', 'xxxxx', '...x.', '...x.'],
    '5': ['xxxxx', 'x....', 'xxxx.', '....x', '....x', 'x...x', '.xxx.'],
    '6': ['..xx.', '.x...', 'x....', 'xxxx.', 'x...x', 'x...x', '.xxx.'],
    '7': ['xxxxx', '....x', '...x.', '..x..', '.x...', '.x...', '.x...'],
    '8': ['.xxx.', 'x...x', 'x...x', '.xxx.', 'x...x', 'x...x', '.xxx.'],
    '9': ['.xxx.', 'x...x', 'x...x', '.xxxx', '....x', '...x.', '.xx..'],
    '1': ['..x..', '.xx..', '..x..', '..x..', '..x..', '..x..', '.xxx.'],
    '0': ['.xxx.', 'x...x', 'x...x', 'x...x', 'x...x', 'x...x', '.xxx.'],
    'J': ['..xxx', '...x.', '...x.', '...x.', 'x..x.', 'x..x.', '.xx..'],
    'Q': ['.xxx.', 'x...x', 'x...x', 'x...x', 'x.x.x', 'x..x.', '.xx.x'],
    'K': ['x...x', 'x..x.', 'x.x..', 'xx...', 'x.x..', 'x..x.', 'x...x'],
}

# A..K, as the two characters a corner shows.
RANKS = ['A', '2', '3', '4', '5', '6', '7', '8', '9', '10',
         'J', 'Q', 'K']

#
# WHERE THE PIPS GO, which is the one part of a playing card that looks
# arbitrary and is not: every deck in the world uses this arrangement.
# Each entry is a list of (column, row) in a 3 by 7 grid over the
# card's middle, and a row past 3 is drawn upside down - which is what
# a real deck does and what makes a ten read as a ten rather than as
# two fives.
#
PIPS = {
    1:  [(1, 3)],
    2:  [(1, 0), (1, 6)],
    3:  [(1, 0), (1, 3), (1, 6)],
    4:  [(0, 0), (2, 0), (0, 6), (2, 6)],
    5:  [(0, 0), (2, 0), (1, 3), (0, 6), (2, 6)],
    6:  [(0, 0), (2, 0), (0, 3), (2, 3), (0, 6), (2, 6)],
    7:  [(0, 0), (2, 0), (1, 1), (0, 3), (2, 3), (0, 6), (2, 6)],
    8:  [(0, 0), (2, 0), (1, 1), (0, 3), (2, 3), (1, 5), (0, 6), (2, 6)],
    9:  [(0, 0), (2, 0), (0, 2), (2, 2), (1, 3), (0, 4), (2, 4),
         (0, 6), (2, 6)],
    10: [(0, 0), (2, 0), (1, 1), (0, 2), (2, 2), (0, 4), (2, 4),
         (1, 5), (0, 6), (2, 6)],
}


def frame(p, oy):
    """A white card with a black rounded border, in its slot."""
    p.rect(0, oy, CW, oy + CH, WHITE)
    for x in range(2, CW - 2):
        p.set(x, oy, BLACK)
        p.set(x, oy + CH - 1, BLACK)
    for y in range(2, CH - 2):
        p.set(0, oy + y, BLACK)
        p.set(CW - 1, oy + y, BLACK)
    for dx, dy in ((1, 1), (1, CH - 2), (CW - 2, 1), (CW - 2, CH - 2)):
        p.set(dx, oy + dy, BLACK)


def corner(p, oy, rank, suit_art, colour, flip):
    """The rank over its pip, in one corner - and upside down in the
    opposite one, which is what lets a card be read from a fanned pile
    held either way up."""
    gw = 5
    #
    # THE WHOLE STRING TURNS, NOT EACH LETTER. A ten upside down reads
    # as a ten, so the glyphs come out in reverse order as well as
    # rotated - which is only visible on the three ranks that are two
    # characters wide, and which the first version of this got wrong in
    # a way that printed "01".
    #
    txt = rank[::-1] if flip else rank
    x = 3 if not flip else CW - 3 - (gw * len(txt) + len(txt) - 1)
    y = 4 if not flip else CH - 4 - 7
    for i, ch in enumerate(txt):
        p.art(GLYPH[ch], x + i * (gw + 1), oy + y, colour, flip)

    sw = len(suit_art[0])
    sx = 3 + (gw * len(txt) + len(txt) - 1 - sw) // 2
    if flip:
        sx = CW - 3 - (gw * len(txt) + len(txt) - 1) \
            + (gw * len(txt) + len(txt) - 1 - sw) // 2
    sy = 13 if not flip else CH - 13 - len(suit_art)
    p.art(suit_art, sx, oy + sy, colour, flip)


def face(p, oy, rank_i, suit_art, colour):
    """One card face in its slot."""
    frame(p, oy)
    rank = RANKS[rank_i]
    corner(p, oy, rank, suit_art, colour, False)
    corner(p, oy, rank, suit_art, colour, True)

    sw, sh = len(suit_art[0]), len(suit_art)
    # The middle panel the pips are arranged in, inside the corners.
    px0, px1 = 18, CW - 18
    py0, py1 = 10, CH - 10

    if rank_i >= 10:                    # J, Q, K
        g = GLYPH[rank]
        bx = (CW - 5 * 3) // 2
        by = oy + (CH - 7 * 3) // 2
        for dy, row in enumerate(g):    # the letter, three times over
            for dx, ch in enumerate(row):
                if ch != '.':
                    p.rect(bx + dx * 3, by + dy * 3,
                           bx + dx * 3 + 3, by + dy * 3 + 3, colour)
        p.art(suit_art, (CW - sw) // 2, oy + 14, colour)
        p.art(suit_art, (CW - sw) // 2, oy + CH - 14 - sh, colour, True)
        return

    for cx, cy in PIPS[rank_i + 1]:
        x = px0 + (px1 - px0 - sw) * cx // 2
        y = py0 + (py1 - py0 - sh) * cy // 6
        p.art(suit_art, x, oy + y, colour, cy > 3)


# ------------------------------------------------------------------ #
# The backs                                                           #
# ------------------------------------------------------------------ #

def back_hatch(p, oy, c, step):
    frame(p, oy)
    p.rect(2, oy + 2, CW - 2, oy + CH - 2, c)
    for y in range(4, CH - 4):
        for x in range(4, CW - 4):
            if (x + y) % step == 0 or (x - y) % step == 0:
                p.set(x, oy + y, WHITE)


def back_grid(p, oy, c, step):
    frame(p, oy)
    p.rect(2, oy + 2, CW - 2, oy + CH - 2, c)
    for y in range(4, CH - 4):
        for x in range(4, CW - 4):
            if x % step == 0 or y % step == 0:
                p.set(x, oy + y, WHITE)


def back_plain(p, oy, c):
    frame(p, oy)
    p.rect(2, oy + 2, CW - 2, oy + CH - 2, c)
    p.rect(5, oy + 5, CW - 5, oy + CH - 5, WHITE)
    p.rect(7, oy + 7, CW - 7, oy + CH - 7, c)


BACKS = [
    lambda p, oy: back_hatch(p, oy, NAVY, 4),
    lambda p, oy: back_hatch(p, oy, RED, 4),
    lambda p, oy: back_grid(p, oy, NAVY, 6),
    lambda p, oy: back_grid(p, oy, 2, 6),           # green
    lambda p, oy: back_plain(p, oy, NAVY),
    lambda p, oy: back_plain(p, oy, RED),
]

# ------------------------------------------------------------------ #
# The BMP container                                                   #
# ------------------------------------------------------------------ #


def bmp(pic, path):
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
    info += (1).to_bytes(2, 'little')
    info += (4).to_bytes(2, 'little')
    info += (0).to_bytes(4, 'little')
    info += len(bits).to_bytes(4, 'little')
    info += (0).to_bytes(4, 'little') * 2
    info += (16).to_bytes(4, 'little')
    info += (0).to_bytes(4, 'little')
    for r, g, b in PAL:
        info += bytes((b, g, r, 0))

    off = 14 + len(info)
    head = bytearray(b'BM')
    head += (off + len(bits)).to_bytes(4, 'little')
    head += (0).to_bytes(4, 'little')
    head += off.to_bytes(4, 'little')

    open(path, 'wb').write(bytes(head + info + bits))
    print("  %-30s %dx%d, %d bytes" % (path, pic.w, pic.h,
                                       off + len(bits)))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16'

    #
    # The order is SUIT-MAJOR: thirteen clubs, then diamonds, hearts and
    # spades, so a card's index is `suit * 13 + rank`. That is ours -
    # the real library's order is its own business - and it is written
    # down here because sol.c computes with it.
    #
    faces = Pic(CW, CH * 52)
    for s, (name, art, colour) in enumerate(SUITS):
        for r in range(13):
            face(faces, (s * 13 + r) * CH, r, art, colour)
    bmp(faces, os.path.join(out, 'cardface.bmp'))

    backs = Pic(CW, CH * len(BACKS))
    for i, fn in enumerate(BACKS):
        fn(backs, i * CH)
    bmp(backs, os.path.join(out, 'cardback.bmp'))

    print("  52 faces and %d backs, %dx%d each" % (len(BACKS), CW, CH))


if __name__ == '__main__':
    main()
