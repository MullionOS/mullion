#!/usr/bin/env python3
"""
mkcbico.py - ClipBook Viewer's artwork, drawn here.

Decision 9: the real one's six icons and its toolbar strip are
Microsoft's and these are not them. What this draws is a clipboard, an
open book and the two together, and six toolbar pictures - two sheets
for Copy, a board with a sheet for Paste, a cross for Delete, a list,
a grid and a framed picture for the three views - which are shapes
nobody owns, at the sizes 17.9 measured out of the real binary:

    icons     32 x 32, one image each
    toolbar   16 x 15 a picture, laid side by side in one strip

The toolbar's ORDER is the measured one, Copy, Paste, Delete, then the
three views; the real strip carries five more for the network, which
is a non-goal, so this one is six wide rather than eleven.

**THE ICONS ARE COMPUTED AND THE TOOLBAR IS TYPED.** A clipboard and a
book are a handful of rectangles, and typing them gave ragged edges; a
sixteen-pixel glyph is a shape rather than a formula, on Notepad's
terms.

    python3 tools/mkcbico.py src/win16

writes clipbrd.ico, cbclip.ico, cbbook.ico and cbtool.bmp there.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402
import mkminebmp                                    # noqa: E402

#
# Both pictures are COMPUTED from a handful of rectangles, which is what
# keeps their edges straight: the typed first version of each had a
# ragged right side because a row of thirty-two characters is easy to
# miscount and nothing complains. The generator prints what it drew.
#
# Colours are indices into mkico.PAL: 0 black, 6 olive, 7 face grey,
# 8 shadow, 9 blue, b red, f white, and '.' is transparent.
#

def canvas():
    return [['.'] * 32 for _ in range(32)]


def box(g, l, t, r, b, fill, edge='0'):
    """Inclusive corners, a one-pixel edge round a filled inside."""
    for y in range(t, b + 1):
        for x in range(l, r + 1):
            on_edge = x in (l, r) or y in (t, b)
            g[y][x] = edge if on_edge else fill


def lines(g, l, r, rows, lengths):
    """Text as black runs, one a row, shortened to look like prose."""
    for y, n in zip(rows, lengths):
        for x in range(l, min(r + 1, l + n)):
            g[y][x] = '0'


def clipboard():
    g = canvas()
    # The board, olive, and its shadow down the right and along the foot.
    box(g, 2, 4, 27, 28, '6')
    for y in range(5, 30):
        g[y][28] = '8'
    for x in range(3, 29):
        g[29][x] = '8'
    # The sheet on it.
    box(g, 7, 8, 22, 25, 'f')
    lines(g, 9, 20, range(10, 25, 2), (12, 10, 12, 8, 11, 12, 6, 9))
    # The clip, grey, over the head of the board and the sheet.
    box(g, 11, 1, 18, 3, '7')
    box(g, 8, 3, 21, 7, '7')
    for x in range(12, 18):
        g[2][x] = '8'
    return [''.join(r) for r in g]


def book():
    g = canvas()
    # Two leaves, white, and a spine between them.
    box(g, 2, 4, 15, 23, 'f')
    box(g, 16, 4, 29, 23, 'f')
    lines(g, 4, 13, range(6, 22, 2), (10, 8, 10, 7, 9, 10, 5, 8))
    # The right-hand leaf holds a picture: a blue sky over a red hill.
    for y in range(6, 12):
        for x in range(18, 28):
            g[y][x] = '9'
    for i, y in enumerate(range(12, 18)):
        for x in range(23 - i, 24 + i):
            if 18 <= x <= 27:
                g[y][x] = 'b'
    lines(g, 18, 27, (19, 21), (10, 6))
    # The cover, blue, showing under both leaves, and its shadow.
    box(g, 1, 22, 30, 25, '9')
    for x in range(2, 32):
        g[26][x] = '8'
    return [''.join(r) for r in g]


CLIP = clipboard()
BOOK = book()


def app():
    """The program's own icon: the board behind, the book in front."""
    g = [list('.' * 32) for _ in range(32)]
    for y, row in enumerate(CLIP):
        for x, c in enumerate(row):
            sx = x - 2
            if c != '.' and 0 <= sx < 32 and y < 24:
                g[y][sx] = c
    for y, row in enumerate(BOOK):
        for x, c in enumerate(row):
            dy, dx = y + 4, x
            if c != '.' and dy < 32:
                g[dy][dx] = c
    return [''.join(r) for r in g]


#
# The toolbar, sixteen by fifteen a picture: '0' black, 'f' white and
# '.' the button face. A disabled button is drawn by the program as the
# ink embossed - white one pixel down and right, then the ink in shadow
# grey - which is what the real one's COMMCTRL does, so white INSIDE a
# picture is background rather than ink and survives as such.
#
TOOL = [
    # Copy: two sheets, the second over the first's corner.
    [
        '................',
        '.0000000........',
        '.0fffff00.......',
        '.0f000f0f0......',
        '.0fffff0000.....',
        '.0f000f000000000',
        '.0fffff0ffffff00',
        '.0f00000f0000f0f',
        '.0ffffff0ffffff0',
        '.0000000f00000f0',
        '........0ffffff0',
        '........0f0000f0',
        '........0ffffff0',
        '........00000000',
        '................',
    ],
    # Paste: a board with a clip and a sheet lying across its foot.
    [
        '................',
        '.....000000.....',
        '..0000ffff0000..',
        '..0..00ff00..0..',
        '..0..........0..',
        '..0.0000000..0..',
        '..0.0fffff0..0..',
        '..0.0f000f00000.',
        '..0.0fff0fffff00',
        '..0.0f000f000f0f',
        '..0.0fff0fffffff',
        '..0000000f0000f0',
        '.........ffffff0',
        '.........0000000',
        '................',
    ],
    # Delete: a cross, two strokes three pixels thick.
    [
        '................',
        '................',
        '..000......000..',
        '...000....000...',
        '....000..000....',
        '.....000000.....',
        '......0000......',
        '......0000......',
        '.....000000.....',
        '....000..000....',
        '...000....000...',
        '..000......000..',
        '................',
        '................',
        '................',
    ],
    # Table of Contents: a ruled list with a mark at each line.
    [
        '................',
        '.00000000000000.',
        '.0ffffffffffff0.',
        '.0f00f0000000f0.',
        '.0ffffffffffff0.',
        '.0f00f000000ff0.',
        '.0ffffffffffff0.',
        '.0f00f0000000f0.',
        '.0ffffffffffff0.',
        '.0f00f00000fff0.',
        '.0ffffffffffff0.',
        '.0f00f000000ff0.',
        '.0ffffffffffff0.',
        '.00000000000000.',
        '................',
    ],
    # Thumbnails: six small frames in a frame.
    [
        '................',
        '000000000000000.',
        '0fffffffffffff0.',
        '0f000f000f000f0.',
        '0f0f0f0f0f0f0f0.',
        '0f000f000f000f0.',
        '0fffffffffffff0.',
        '0fffffffffffff0.',
        '0f000f000f000f0.',
        '0f0f0f0f0f0f0f0.',
        '0f000f000f000f0.',
        '0fffffffffffff0.',
        '000000000000000.',
        '................',
        '................',
    ],
    # Full Page: one framed picture, a hill under a sun.
    [
        '................',
        '.00000000000000.',
        '.0ffffffffffff0.',
        '.0ffffffff00ff0.',
        '.0fffffff0000f0.',
        '.0ffffffff00ff0.',
        '.0ffffffffffff0.',
        '.0ffff0fffffff0.',
        '.0fff000ffffff0.',
        '.0ff00000ff0ff0.',
        '.0f0000000000f0.',
        '.00000000000000.',
        '.0ffffffffffff0.',
        '.00000000000000.',
        '................',
    ],
]


def toolbar():
    pic = mkminebmp.Pic(16 * len(TOOL), 15, fill=7)
    for i, art in enumerate(TOOL):
        for y, row in enumerate(art):
            row = (row + '.' * 16)[:16]
            for x, c in enumerate(row):
                if c != '.':
                    pic.set(i * 16 + x, y, int(c, 16))
    return pic


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16'
    for name, art in (('clipbrd.ico', app()), ('cbclip.ico', CLIP),
                      ('cbbook.ico', BOOK)):
        art = [(r + '.' * 32)[:32] for r in art]
        print(name)
        for row in art:
            print('    ' + row)
        mkico.ART = art
        mkico.write_ico(os.path.join(out, name),
                        [mkico.image(4), mkico.image(1)])
    mkminebmp.bmp(toolbar(), os.path.join(out, 'cbtool.bmp'))


if __name__ == '__main__':
    main()
