#!/usr/bin/env python3
"""
mkico.py - the icon `apitest.exe` checks itself against.

Artwork held as readable art and generated into a file, on exactly the
terms `mkfont.py` holds the font and `mkicon.py` holds the shell's two
icons: anyone can see every pixel was drawn here.

**THE FILE IS BOUND INTO THE MODULE BY THE VENDOR'S OWN RESOURCE
COMPILER**, which is the point of generating a .ICO rather than the
resources directly. What 16.27 reads is the GROUP DIRECTORY - a list of
sizes and depths, each naming an RT_ICON - and a directory this project
wrote is one this project can be consistently wrong about. `wrc` builds
it from the file below, so the bytes the kernel walks were arranged by
somebody else. That is 16.4's argument, and it is the opposite of the
one 16.14 made for `mkdib.py`, where the thing being checked WAS a header
form a resource compiler is free to normalise away.

**TWO IMAGES OF THE SAME PICTURE, one 4-bit and one 1-bit**, because
the choice between them is the whole of what `grp_best` does - and the
measurement says that choice is real: of 470 directories in the 3.11
distribution, 177 hold exactly this pair and 126 are monochrome only,
so neither "the first" nor "the colour one" is a rule. The colours
below are what says the deeper one was taken.

The three pixel states are all present on purpose, because an icon
pixel has three: opaque, transparent, and INVERT - mask set with a
non-zero colour, which flips what is underneath. Twelve icons in the
whole distribution use the third and a reader that treated it as
transparent would draw one of them as mostly a hole.
"""
import struct
import sys

W = H = 32

#
# '.' transparent, '#' invert, and a digit is an index into PAL below.
# The corners are single pixels on purpose: a reader that is one row or
# one column out loses one of them and keeps the rest, which is the
# failure a solid block would hide.
#
ART = [
    '1111...........................2',
    '1111............................',
    '1111............................',
    '1111............................',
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
    '3...............................',
]

# Sixteen entries, and only three are used. The values are the VGA
# colours "Fidelity: measured" records, so what a check reads back is a
# number this project already draws with.
PAL = [
    (0x00, 0x00, 0x00),   # 0 black
    (0x00, 0x00, 0x80),   # 1 navy      - the caption colour
    (0x00, 0x80, 0x00),   # 2 green
    (0x80, 0x00, 0x00),   # 3 dark red
    (0x00, 0x80, 0x80),   # 4
    (0x80, 0x00, 0x80),   # 5
    (0x80, 0x80, 0x00),   # 6
    (0xC0, 0xC0, 0xC0),   # 7 face
    (0x80, 0x80, 0x80),   # 8 shadow
    (0x00, 0x00, 0xFF),   # 9
    (0x00, 0xFF, 0x00),   # 10
    (0xFF, 0x00, 0x00),   # 11
    (0x00, 0xFF, 0xFF),   # 12
    (0xFF, 0x00, 0xFF),   # 13
    (0xFF, 0xFF, 0x00),   # 14
    (0xFF, 0xFF, 0xFF),   # 15 white
]


def cells():
    assert len(ART) == H, 'the art is %d rows' % len(ART)
    for row in ART:
        assert len(row) == W, 'a row is %d wide' % len(row)
    return ART


def write_ico(out, imgs):
    """The directory, and the images behind it.

    Shared rather than copied, because milestone 17 names five
    applications and every one of them wants an icon of its own - and
    a directory each generator built separately is five chances to be
    consistently wrong in the same way, which is the thing 16.27 says
    `wrc` is used to avoid.

    The caller chooses the images and therefore their ORDER, which is
    the one thing about a directory that is not a rule: of the 470 in
    the distribution, 202 list monochrome first and 64 list colour
    first.
    """
    n = len(imgs)
    head = struct.pack('<HHH', 0, 1, n)
    off = 6 + 16 * n
    dirs = b''
    for img in imgs:
        bits = struct.unpack_from('<H', img, 14)[0]
        dirs += struct.pack('<BBBBHHII', W, H, 1 << bits if bits < 8 else 0,
                            0, 1, bits, len(img), off)
        off += len(img)

    with open(out, 'wb') as f:
        f.write(head + dirs + b''.join(imgs))

    print('%s: %d images, %dx%d, depths %s' %
          (out, n, W, H,
           ' '.join(str(struct.unpack_from('<H', i, 14)[0]) for i in imgs)))


def image(bits):
    """One image: the header, the table, the colour rows and the mask.

    Both halves are stored BOTTOM-UP, which is what a DIB does and what
    the reader has to undo twice - once for the colours and once for the
    mask. A generator that wrote them top-down would produce a file that
    only agreed with a reader making the same mistake.
    """
    art = cells()
    ncol = 1 << bits
    stride = ((W * bits + 31) // 32) * 4
    mstride = ((W + 31) // 32) * 4

    #
    # **THE MONOCHROME IMAGE IS BLACK AND WHITE**, which is what every
    # real one-bit DIB is and is also what makes the trap sharp: taking
    # PAL[:2] would have given it a NAVY foreground, so a chooser that
    # picked the wrong image would still have drawn a navy corner and
    # the check on that pixel would have passed. A trap that half works
    # is one nobody can rely on.
    #
    mono = [(0x00, 0x00, 0x00), (0xFF, 0xFF, 0xFF)]
    pal = b''.join(struct.pack('<BBBB', b, g, r, 0)
                   for (r, g, b) in (mono if bits == 1 else PAL[:ncol]))

    colour = b''
    mask = b''
    for y in range(H - 1, -1, -1):
        row = bytearray(stride)
        mrow = bytearray(mstride)
        for x in range(W):
            c = art[y][x]
            if c == '.':
                #
                # Transparent: mask set, colour zero. Both halves have
                # to say so - a mask bit on its own with a non-zero
                # colour is the INVERT case, which is a different
                # picture entirely.
                #
                mrow[x >> 3] |= 0x80 >> (x & 7)
                v = 0
            elif c == '#':
                mrow[x >> 3] |= 0x80 >> (x & 7)
                v = 15 if bits == 4 else 1
            else:
                v = int(c, 16)
                if bits == 1:
                    v = 1               # monochrome: anything drawn is set

            if bits == 4:
                if x & 1:
                    row[x >> 1] |= v & 0x0F
                else:
                    row[x >> 1] |= (v & 0x0F) << 4
            else:
                if v:
                    row[x >> 3] |= 0x80 >> (x & 7)

        colour += bytes(row)
        mask += bytes(mrow)

    # The height is DOUBLE, because the mask is stacked under the image
    # and the header describes both.
    hdr = struct.pack('<IiiHHIIiiII', 40, W, H * 2, 1, bits, 0,
                      len(colour) + len(mask), 0, 0, ncol, 0)
    return hdr + pal + colour + mask


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/apitest.ico'

    #
    # The MONOCHROME one is written FIRST, so that a chooser taking the
    # first entry rather than comparing depths picks the wrong picture
    # and the colour check fails: every one of those pixels would come
    # out white. The distribution has both orders - 177 directories hold
    # exactly this pair and neither order is a rule - so this one is
    # chosen to be the trap.
    #
    write_ico(out, [image(1), image(4)])


if __name__ == '__main__':
    main()
