#!/usr/bin/env python3
"""
mkcur.py - the cursor `apitest.exe` checks itself against.

Artwork held as readable art and generated into a file, on exactly the
terms `mkico.py` holds the icon and `mkfont.py` holds the font: anyone
can see every pixel was drawn here.

**THE FILE IS BOUND INTO THE MODULE BY THE VENDOR'S OWN RESOURCE
COMPILER**, which is the whole point of generating a .CUR rather than
the resources directly - and for a cursor it buys more than it did for
an icon, because `wrc` does a CONVERSION on the way in that the kernel
has to undo:

  - in the FILE the hotspot lives in the directory entry, in the two
    fields an icon uses for its plane count and its bit depth;
  - in the RESOURCE it is two words in FRONT of the DIB, and the
    directory entry gets the real plane count and depth back.

So a reader that does not step over those four bytes parses the hotspot
as the first half of a BITMAPINFOHEADER, gets a header size of 5 or 9,
and refuses - which is the right failure for the wrong reason and is
exactly what this file is here to provoke. Bytes this project laid out
itself could not have caught it.

**ONE IMAGE, MONOCHROME, 32 BY 32**, which is not a simplification but
what a cursor IS: measured across the 3.11 distribution, all 119 of them
are 32x32 with one plane and one bit, and every one of the 119
directories offers exactly ONE entry. Where an icon needed a chooser
and a colour table, a cursor needs neither.

**AND ALL FOUR PIXEL STATES ARE PRESENT ON PURPOSE.** A cursor pixel is
opaque black, opaque white, transparent, or INVERT - the screen
complemented - and the last is the one that matters here: six of
Paintbrush's seven cursors invert and FOUR OF THEM ARE NOTHING ELSE,
because a paint program's crosshair has to stay visible over whatever
the user has already painted. A reader that folded invert into
transparent would draw those four as nothing at all.
"""
import struct
import sys

W = H = 32

#
# 'B' opaque black, 'W' opaque white, '.' transparent, '#' INVERT.
#
# **THE THREE OPAQUE MARKS ARE SINGLE PIXELS IN THREE DIFFERENT
# CORNERS**, and the two on the left differ in colour: a reader that
# undid the bottom-up storage of the image but not of the mask keeps
# all three and puts them in the wrong places, and one that reads the
# whole thing upside down swaps the black corner for the white one.
# A solid block in the middle would hide both.
#
ART = [
    'B..............................W',
    '................................',
    '................................',
    '................................',
    '................................',
    '.....#..........................',   # the hotspot's own row
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '..............##................',
    '..............##................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    '................................',
    'W...............................',
]

#
# **THE HOTSPOT IS REAL DATA AND IS NOT (0,0).** Measured across the
# distribution it is (15,16), (0,0), (20,11), (15,12) and thirty more -
# always inside the image, never predictable - so a painter that drew at
# the pointer's own position would put a crosshair's centre a dozen
# pixels from where the user is aiming. (5,9) is one of the real ones
# and is deliberately neither corner nor centre.
#
HOT_X, HOT_Y = 5, 9


def cells():
    assert len(ART) == H, 'the art is %d rows' % len(ART)
    for row in ART:
        assert len(row) == W, 'a row is %d wide' % len(row)
        for c in row:
            assert c in 'BW.#', 'unknown cell %r' % c
    return ART


def image():
    """The DIB: header, two-entry table, the XOR image and the AND mask.

    Both halves are stored BOTTOM-UP, which is what a DIB does and what
    the reader has to undo twice - once for the image and once for the
    mask. A generator writing them top-down would produce a file that
    only agreed with a reader making the same mistake.
    """
    art = cells()
    stride = ((W + 31) // 32) * 4

    # Black then white, which is what every real one-bit cursor carries:
    # the XOR bit is an index into these two and nothing else.
    pal = b''.join(struct.pack('<BBBB', b, g, r, 0)
                   for (r, g, b) in ((0, 0, 0), (0xFF, 0xFF, 0xFF)))

    xor = b''
    andm = b''
    for y in range(H - 1, -1, -1):
        xrow = bytearray(stride)
        arow = bytearray(stride)
        for x in range(W):
            c = art[y][x]
            #
            # AND set means the screen survives; XOR set means white.
            # Together: 00 black, 01 white, 10 transparent, 11 INVERT.
            # Both halves have to agree - a mask bit on its own with a
            # set image bit is the invert case, which is a different
            # picture entirely.
            #
            if c == '.':
                arow[x >> 3] |= 0x80 >> (x & 7)
            elif c == '#':
                arow[x >> 3] |= 0x80 >> (x & 7)
                xrow[x >> 3] |= 0x80 >> (x & 7)
            elif c == 'W':
                xrow[x >> 3] |= 0x80 >> (x & 7)
            # 'B' is both bits clear.
        xor += bytes(xrow)
        andm += bytes(arow)

    # The height is DOUBLE, because the mask is stacked under the image
    # and the header describes both.
    hdr = struct.pack('<IiiHHIIiiII', 40, W, H * 2, 1, 1, 0,
                      len(xor) + len(andm), 0, 0, 2, 0)
    return hdr + pal + xor + andm


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/apitest.cur'
    img = image()

    #
    # **TYPE 2 IS WHAT MAKES IT A CURSOR**, and in a cursor's directory
    # entry the plane and bit-depth fields hold the HOTSPOT instead -
    # which is the file format's own way of saying that a hotspot is the
    # one thing a cursor has and an icon does not. `wrc` reads it from
    # here and writes it in front of the DIB in the resource.
    #
    head = struct.pack('<HHH', 0, 2, 1)
    ent = struct.pack('<BBBBHHII', W, H, 0, 0, HOT_X, HOT_Y,
                      len(img), 6 + 16)

    with open(out, 'wb') as f:
        f.write(head + ent + img)


if __name__ == '__main__':
    main()
