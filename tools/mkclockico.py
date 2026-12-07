#!/usr/bin/env python3
"""
mkclockico.py - the Clock's own icon, drawn here.

Decision 9: no Microsoft asset. The real Clock's icon is Microsoft's
and this is not it; what this draws is a clock, which is a shape
nobody owns, at the size and in the palette the rest of the project
uses.

**WHY THIS ONE IS COMPUTED WHERE mkfont.py AND mkicon.py ARE TYPED.**
Those hold their artwork as ASCII art because a glyph and a document
icon are not formulaic - every pixel is a decision, and the art is the
only honest record of it. A clock face IS formulaic: a circle, sixty
tick positions at six degrees, two hands at an angle. Typing out
thirty-two rows of dots would be a transcription of arithmetic, and
16.47 is the reason not to keep a picture beside the data that
produces it - `cursor.c` held both and they drifted, the comment
saying twelve where the art inked eleven.

So the arithmetic is the record, and **the generator PRINTS what it
drew**, so the build log carries the picture and a reader can see
every pixel came from here. There is one copy of it and it is the one
that runs.

The sixty-at-six-degrees is the same measurement `clock.c` is built
on, read off the real binary's own sine table.

    python3 tools/mkclockico.py src/win16/clock.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

W = H = 32

# Indices into mkico.PAL, which is the VGA sixteen "Fidelity: measured"
# records - so every colour here is one this project already draws with.
BLACK = '0'
FACE = '7'
SHADOW = '8'
WHITE = 'f'          # PAL[15]; the art uses one character per cell


def blank():
    return [[('.') for _ in range(W)] for _ in range(H)]


def disc(art, cx, cy, r, ch):
    """Every cell whose centre is inside the circle."""
    for y in range(H):
        for x in range(W):
            dx = x + 0.5 - cx
            dy = y + 0.5 - cy
            if dx * dx + dy * dy <= r * r:
                art[y][x] = ch


def ring(art, cx, cy, r, ch):
    """The outline: inside r and not inside r-1."""
    for y in range(H):
        for x in range(W):
            dx = x + 0.5 - cx
            dy = y + 0.5 - cy
            d2 = dx * dx + dy * dy
            if (r - 1) * (r - 1) < d2 <= r * r:
                art[y][x] = ch


def spoke(art, cx, cy, k, length, ch):
    """A hand: k positions of sixty round the dial, six degrees each.

    The same table clock.c uses, for the same reason - this is what
    the real binary's sixty MulDiv calls build - computed here in
    floating point because a generator may and a kernel may not.
    """
    import math

    a = k * 6.0 * math.pi / 180.0
    for i in range(length * 4):
        t = i / 4.0
        x = int(cx + t * math.sin(a))
        y = int(cy - t * math.cos(a))
        if 0 <= x < W and 0 <= y < H:
            art[y][x] = ch


def ticks(art, cx, cy, r, ch):
    """The twelve hour positions, one cell each."""
    import math

    #
    # Three cells in from the bezel rather than two: at r-2 most of
    # the twelve land ON the outline and vanish, which the printed
    # picture is what showed - a tick that is the same colour as the
    # ring beside it is not a tick.
    #
    for k in range(0, 60, 5):
        a = k * 6.0 * math.pi / 180.0
        x = int(round(cx + (r - 3) * math.sin(a)))
        y = int(round(cy - (r - 3) * math.cos(a)))
        if 0 <= x < W and 0 <= y < H:
            art[y][x] = ch


def draw():
    art = blank()
    cx = cy = 16.0
    r = 15

    ring(art, cx, cy, r, BLACK)             # the bezel
    disc_r = r - 1
    for y in range(H):                      # the face, inside the bezel
        for x in range(W):
            dx = x + 0.5 - cx
            dy = y + 0.5 - cy
            if dx * dx + dy * dy <= (disc_r - 0.5) ** 2:
                art[y][x] = WHITE
    ring(art, cx, cy, r, BLACK)

    ticks(art, cx, cy, r, BLACK)

    # Ten past ten, which is where a clock in a picture always is -
    # it is symmetric and it leaves the face readable.
    spoke(art, cx, cy, 10, 7, BLACK)        # the hour hand, at 2
    spoke(art, cx, cy, 50, 11, BLACK)       # the minute hand, at 10

    art[int(cy)][int(cx)] = BLACK
    return [''.join(row) for row in art]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/clock.ico'
    art = draw()

    # The one copy of the picture is the one that was drawn, printed so
    # that the build log carries it.
    for row in art:
        print('    ' + row)

    #
    # One character per cell, read with `int(c, 16)` - so 'f' is
    # PAL[15], white, and no translation is needed. The colour image
    # goes FIRST here where mkico.py puts the monochrome one first:
    # that file's order is a deliberate trap for a chooser that takes
    # the first entry, and this one is an application's icon rather
    # than a check, so it carries the ordinary order. 16.27 measured
    # that neither is a rule.
    #
    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
