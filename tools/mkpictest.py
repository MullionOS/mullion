#!/usr/bin/env python3
"""
mkpictest.py - a help file with pictures, to check Help's drawing of them.

    python3 tools/mkpictest.py OUTDIR

Writes OUTDIR/PICTEST.HLP from a source and three pictures it computes:
a one-bit arrow, a sixteen-colour target and a 24-bit shade - one of
each depth a DIB in a help file has on hand. The source puts them in a
line, at the left margin and at the right, with text long enough to wrap
beside them, so that both viewers on this kernel - Help, written here,
and a builder's own WINHELP.EXE - can be shown the same page.

Nothing in it is anybody else's: the pictures are arithmetic, the text
is this project's.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkhlp  # noqa: E402

PAL16 = [(0, 0, 0), (128, 0, 0), (0, 128, 0), (128, 128, 0), (0, 0, 128),
         (128, 0, 128), (0, 128, 128), (192, 192, 192), (128, 128, 128),
         (255, 0, 0), (0, 255, 0), (255, 255, 0), (0, 0, 255),
         (255, 0, 255), (0, 255, 255), (255, 255, 255)]


def dib(w, h, bits, pixel, palette=()):
    """A bottom-up DIB file; pixel(x, y) is an index, or an (r, g, b)."""
    row = (w * bits + 31) // 32 * 4
    px = bytearray(row * h)
    for y in range(h):
        line = (h - 1 - y) * row
        for x in range(w):
            v = pixel(x, y)
            if bits == 24:
                px[line + 3 * x:line + 3 * x + 3] = bytes((v[2], v[1], v[0]))
            elif bits == 4:
                px[line + x // 2] |= v << (0 if x & 1 else 4)
            else:
                if v:
                    px[line + x // 8] |= 0x80 >> (x & 7)
    pal = b''.join(bytes((b, g, r, 0)) for r, g, b in palette)
    off = 14 + 40 + len(pal)
    info = struct.pack('<IiiHHIIiiII', 40, w, h, 1, bits, 0, len(px),
                       3780, 3780, len(palette), 0)
    return (b'BM' + struct.pack('<IHHI', off + len(px), 0, 0, off)
            + info + pal + bytes(px))


def arrow(x, y):
    """A right-pointing arrow, eleven rows: white ground, black ink."""
    c = abs(y - 5)
    ink = (x < 7 and c <= 1) or (6 <= x <= 11 - c)
    return 0 if ink else 1


def target(x, y):
    d = (x - 15.5) ** 2 + (y - 15.5) ** 2
    if d > 16 * 16:
        return 15
    return (9, 15, 12, 15, 11)[int(d ** 0.5) // 4 % 5]


def shade(x, y):
    return (x * 255 // 47, y * 255 // 23, 160)


SOURCE = """title: Picture Test
= contents | Pictures in Help

A one-bit arrow {bmc ARROW.BMP} stands in this line as a character
does, on the baseline, and the line is no taller than its text.

{bml TARGET.BMP}A sixteen-colour target is at the left margin, and this
paragraph runs beside it until its bottom and then under it, the way the
help compiler's own bml put a picture at the margin with the text
flowing round it. These words are here only to be long enough to wrap
more than once beside the picture and then once more underneath it.

{bmr SHADE.BMP}A 24-bit shade is at the right margin, the same rule from
the other side: the text is narrower until the picture's bottom, and
then as wide as the window again. Enough words follow to show both the
narrow lines and the wide ones afterwards.

The end of the topic.
"""


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 1
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    pics = {'ARROW.BMP': dib(12, 11, 1, arrow, [(0, 0, 0), (255, 255, 255)]),
            'TARGET.BMP': dib(32, 32, 4, target, PAL16),
            'SHADE.BMP': dib(48, 24, 24, shade)}
    for name, data in pics.items():
        open(os.path.join(out, name), 'wb').write(data)
    src = os.path.join(out, 'pictest.txt')
    open(src, 'w', encoding='latin-1').write(SOURCE)
    data = mkhlp.build(src)
    open(os.path.join(out, 'PICTEST.HLP'), 'wb').write(data)
    print('%s: %d bytes' % (os.path.join(out, 'PICTEST.HLP'), len(data)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
