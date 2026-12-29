#!/usr/bin/env python3
"""
mkcpico.py - Control Panel's icon and its three applets'. Milestone 17.6.

Decision 9: the real ones are Microsoft's and these are not them. What
is drawn is four shapes nobody owns - a panel of sliders, a globe, a
calendar and a mouse - at the size and in the palette the rest of the
project uses.

**COMPUTED RATHER THAN TYPED, WHICH MAKES FOUR OF THESE AND NOT ONE.**
`mkclockico.py` was the only computed piece of artwork here, and
CLAUDE.md argued the distinction: a clock face is formulaic where a
glyph is not. These four are a rectangle, a circle, a grid and a
rounded blob - every one of them formulaic - and the argument that
settles it is 16.47's rather than taste: the arrow cursor's picture was
a COMMENT beside a constant and nothing compared the two, so it inked
eleven columns under a declared width of twelve. A hundred and
twenty-eight rows counted by hand is that trap four times over.

So the primitives below draw, and **the generator prints what it
drew**, which is what keeps the art readable and is the whole of the
clean-room argument `mkfont.py` makes: anybody can see every pixel came
from here.

    python3 tools/mkcpico.py src/win16
    python3 tools/mkcpico.py src/win16 --show

Writes control.ico, cpintl.ico, cptime.ico, cpmouse.ico, cpupdate.ico
and, since milestone 27, cppasswd.ico; since 40 cppower.ico, pwrac.ico and
pwrbat.ico; and cpnet.ico, the Network applet's.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

W = H = 32

# '.' transparent; a hex digit indexes mkico.PAL - 0 black, 1 navy,
# 2 green, 7 face grey, 8 shadow, f white.
TR = '.'


def blank():
    return [[TR] * W for _ in range(H)]


def put(g, x, y, c):
    if 0 <= x < W and 0 <= y < H:
        g[y][x] = c


def hline(g, x0, x1, y, c):
    for x in range(x0, x1 + 1):
        put(g, x, y, c)


def vline(g, x, y0, y1, c):
    for y in range(y0, y1 + 1):
        put(g, x, y, c)


def fill(g, x0, y0, x1, y1, c):
    for y in range(y0, y1 + 1):
        hline(g, x0, x1, y, c)


def box(g, x0, y0, x1, y1, edge, inner=None):
    """A rectangle, outlined and optionally filled."""
    if inner is not None:
        fill(g, x0 + 1, y0 + 1, x1 - 1, y1 - 1, inner)
    hline(g, x0, x1, y0, edge)
    hline(g, x0, x1, y1, edge)
    vline(g, x0, y0, y1, edge)
    vline(g, x1, y0, y1, edge)


def raised(g, x0, y0, x1, y1, face='7'):
    """3.x's bevel: white along the top and left, shadow along the
    bottom and right, shadow winning at the corners. The measured
    relief, which is what makes these read as the era's own controls
    rather than as flat pictures."""
    fill(g, x0, y0, x1, y1, face)
    hline(g, x0, x1, y0, 'f')
    vline(g, x0, y0, y1, 'f')
    hline(g, x0, x1, y1, '8')
    vline(g, x1, y0, y1, '8')
    put(g, x1, y0, '8')


def disc(g, cx, cy, r, edge, inner=None):
    """A circle by the midpoint test, which for r this small is what
    every rasteriser agrees about."""
    for y in range(cy - r, cy + r + 1):
        for x in range(cx - r, cx + r + 1):
            d = (x - cx) ** 2 + (y - cy) ** 2
            if d <= r * r:
                if inner is not None:
                    put(g, x, y, inner)
                if d > (r - 1) * (r - 1):
                    put(g, x, y, edge)


def rows(g):
    return [''.join(r) for r in g]


# ---------------------------------------------------------------------
# The four pictures
# ---------------------------------------------------------------------

def control():
    """The shell, so the picture is of the thing the applets sit in: a
    raised panel with three slider tracks and a thumb on each, which is
    what a control panel has been a picture of since before 1993."""
    g = blank()

    box(g, 2, 3, 29, 28, '0')
    raised(g, 3, 4, 28, 27)

    for i, y in enumerate((9, 16, 23)):
        # The track is sunken - shadow above, white below - which is
        # the bevel the other way up and is how 3.x drew a groove.
        hline(g, 6, 25, y - 1, '8')
        hline(g, 6, 25, y, '0')
        hline(g, 6, 25, y + 1, 'f')
        # And the thumb, further along each time, so the picture reads
        # as settings rather than as a grille. Six tall rather than
        # eight: at eight the three touch, and three thumbs in a column
        # is a grille again.
        x = 8 + i * 6
        box(g, x, y - 3, x + 3, y + 2, '0')
        raised(g, x + 1, y - 2, x + 2, y + 1)

    return rows(g)


def intl():
    """International: a globe. A circle with two parallels and three
    meridians, which is the one picture every system in the world uses
    for this and which nobody can own."""
    g = blank()

    disc(g, 15, 15, 13, '0', 'f')

    # The parallels are straight, because a 26-pixel globe with curved
    # ones is a smudge.
    for y in (10, 15, 20):
        for x in range(2, 29):
            if g[y][x] == 'f':
                put(g, x, y, '0')

    # The meridians bow: the central one straight, the outer two drawn
    # as arcs of the same circle scaled in x, which is what makes it a
    # sphere rather than a wheel.
    for y in range(3, 28):
        dy = y - 15
        half = int((169 - dy * dy) ** 0.5)
        for m in (0.0, 0.5, -0.5):
            x = 15 + int(m * half)
            if 0 <= x < W and g[y][x] in 'f0':
                put(g, x, y, '0')

    return rows(g)


def time_():
    """Date/Time: a calendar page with its two rings, ruled into a
    grid. The clock the real one pairs with this is CLOCK.EXE's own
    picture, which mkclockico.py already draws here - so this is the
    calendar alone rather than a second copy of a face."""
    g = blank()

    # The rings, above the sheet.
    for x in (10, 21):
        vline(g, x, 2, 5, '8')

    box(g, 3, 5, 28, 28, '0', 'f')
    # The title band is the caption navy, which is the colour this
    # project measured rather than a new one.
    fill(g, 4, 6, 27, 10, '1')
    hline(g, 4, 27, 11, '0')

    # Six columns and four rows of days, as blocks rather than digits:
    # a numeral at this size is three pixels wide and unreadable.
    for r in range(4):
        for c in range(6):
            x = 5 + c * 4
            y = 13 + r * 4
            fill(g, x, y, x + 2, y + 1, '8')

    return rows(g)


def mouse():
    """Mouse: a two-button mouse seen from above with its cable going
    off the top left. The buttons are two wells rather than outlines,
    because at this size an outline between them disappears."""
    g = blank()

    # The cable: a diagonal that bends, drawn before the body so the
    # body covers where it joins.
    for i in range(7):
        put(g, 5 + i, 2 + i, '0')
    for i in range(4):
        put(g, 11 + i, 9 - i, '0')

    # The body. A rounded rectangle by two discs and a fill, which is
    # the shape a mouse is and needs no outline table.
    disc(g, 15, 12, 7, '0', 'f')
    disc(g, 15, 22, 7, '0', 'f')
    fill(g, 9, 12, 21, 22, 'f')
    vline(g, 8, 12, 22, '0')
    vline(g, 22, 12, 22, '0')

    # The two buttons, inside the top half.
    box(g, 10, 8, 15, 17, '0')
    box(g, 15, 8, 20, 17, '0')
    fill(g, 11, 9, 14, 16, '8')
    fill(g, 16, 9, 19, 16, '8')

    return rows(g)


def update():
    """Updates, 24.5: a diskette with an arrow coming down onto it - the
    era's picture for "new software arrives here", in its own palette.
    The disk is navy with its grey shutter at the top edge and a white
    label, and the arrow green, outlined in black so it reads on the
    disk and on the desktop alike."""
    g = blank()

    # The diskette.
    box(g, 2, 6, 24, 30, '0', '1')
    # the shutter, from the top edge down, with its window
    box(g, 8, 6, 18, 14, '0', '7')
    fill(g, 14, 8, 16, 12, '1')
    # the label
    box(g, 5, 18, 21, 30, '0', 'f')
    for y in (22, 26):
        hline(g, 7, 19, y, '8')

    # The arrow, over the disk's top right corner: a shaft, then a head
    # that narrows a pixel each side per row to a two-pixel point.
    box(g, 23, 0, 28, 9, '0', '2')
    for i in range(7):
        x0, x1 = 19 + i, 32 - i
        hline(g, x0, x1, 9 + i, '2')
        put(g, x0, 9 + i, '0')
        put(g, x1, 9 + i, '0')
    hline(g, 19, 23, 9, '0')
    hline(g, 28, 31, 9, '0')
    hline(g, 25, 26, 15, '0')

    return rows(g)


def passwd():
    """Passwords, 27: a padlock - a grey shackle, an arch made by
    distance from a centre and outlined in black, over a yellow body
    with a highlight along its top and a black keyhole: a round hole
    and a slot under it."""
    g = blank()
    cx, cy = 15.5, 10.5

    # the shackle: a half ring above cy, and its two legs down into the
    # body, every pixel chosen by its distance from the centre
    for y in range(0, 17):
        for x in range(W):
            dx = x - cx
            dy = (y - cy) if y < cy else 0.0
            d = (dx * dx + dy * dy) ** 0.5
            if 5.0 <= d <= 9.5:
                edge = d < 6.0 or d > 8.5
                put(g, x, y, '0' if edge else '7')

    # the body
    box(g, 3, 15, 28, 30, '0', 'e')
    hline(g, 4, 27, 16, 'f')
    vline(g, 4, 16, 29, 'f')
    hline(g, 4, 27, 29, '6')
    vline(g, 27, 17, 29, '6')

    # the keyhole
    for y in range(18, 25):
        for x in range(12, 20):
            if (x - 15.5) ** 2 + (y - 21.0) ** 2 <= 5.0:
                put(g, x, y, '0')
    fill(g, 15, 23, 16, 27, '0')

    return rows(g)


def netcfg():
    """Network, December 2026: the Network program's own two computers
    joined by a cable, out of tools/mkicon.py rather than drawn twice,
    its colours read across - mkicon's cyan is this palette's 12."""
    import mkicon
    to = {'K': '0', 'W': 'f', 'L': '7', 'D': '8', 'C': 'c', '.': TR}
    return [''.join(to[c] for c in row) for row in mkicon.NETWORK]


def battery_at(g, x0, y0, x1, y1, level):
    """A battery lying on its side: a black outline, white inside, the
    terminal nub at the right, and green filled from the left to
    `level` of its length."""
    box(g, x0, y0, x1, y1, '0', 'f')
    my = (y0 + y1) // 2
    box(g, x1, my - 3, x1 + 3, my + 3, '0', '7')
    if level > 0:
        fill(g, x0 + 2, y0 + 2, x0 + 2 + int((x1 - x0 - 4) * level),
             y1 - 2, '2')


def power():
    """Power, milestone 40: the applet - a battery two thirds full with a
    yellow lightning bolt across it, outlined in black, for power that
    comes and goes."""
    g = blank()
    battery_at(g, 1, 9, 26, 24, 0.66)
    bolt = [(14, 2), (19, 2), (16, 13), (21, 13), (11, 30), (13, 18),
            (9, 18)]
    for y in range(32):
        xs = []
        for i in range(len(bolt)):
            (ax, ay), (bx, by) = bolt[i], bolt[(i + 1) % len(bolt)]
            if (ay <= y < by) or (by <= y < ay):
                xs.append(ax + (y - ay) * (bx - ax) / (by - ay))
        xs.sort()
        for j in range(0, len(xs) - 1, 2):
            a, b = int(round(xs[j])), int(round(xs[j + 1]))
            for x in range(a, b + 1):
                put(g, x, y, '0' if x in (a, b) else 'e')
    return rows(g)


def plug():
    """An AC plug, for the Power applet's "on AC power": a grey body with
    two black prongs above it and its black cord running down."""
    g = blank()
    fill(g, 11, 2, 12, 10, '0')
    fill(g, 19, 2, 20, 10, '0')
    box(g, 7, 10, 24, 21, '0', '7')
    hline(g, 8, 23, 11, 'f')
    vline(g, 8, 11, 20, 'f')
    hline(g, 8, 23, 20, '8')
    box(g, 13, 21, 18, 24, '0', '8')
    fill(g, 15, 24, 16, 31, '0')
    return rows(g)


def battery():
    """A battery, for the Power applet's "on battery"."""
    g = blank()
    battery_at(g, 2, 10, 26, 22, 0.5)
    return rows(g)


# ---------------------------------------------------------------------

ICONS = (
    ('control.ico', control),
    ('cpintl.ico', intl),
    ('cptime.ico', time_),
    ('cpmouse.ico', mouse),
    ('cpupdate.ico', update),
    ('cppasswd.ico', passwd),
    ('cppower.ico', power),
    ('pwrac.ico', plug),
    ('pwrbat.ico', battery),
    ('cpnet.ico', netcfg),
)


def write(out_dir, name, art, show):
    """Write one icon, in four bits and in one, with the colour first.

    16.27 measured that the ORDER of a directory's entries is not a
    rule - the shipped distribution lists monochrome first 202 times
    and colour first 64 - so a chooser has to compare the DEPTHS.
    These are colour first, which is why tools/mkico.py's own test file
    is deliberately the other way round.
    """
    path = os.path.join(out_dir, name)

    # `mkico.cells` asserts both dimensions, which is the check 16.47
    # says this needs: a row shorter than its declared width is refused
    # by name rather than padded.
    mkico.ART = art
    mkico.write_ico(path, [mkico.image(4), mkico.image(1)])

    ink = sum(1 for row in art for c in row if c != TR)
    print('%-14s %d rows, %d inked' % (name, len(art), ink))
    if show:
        for row in art:
            print('    ' + row)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16'
    show = '--show' in sys.argv

    for name, fn in ICONS:
        write(out, name, fn(), show)


if __name__ == '__main__':
    main()
