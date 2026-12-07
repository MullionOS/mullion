#!/usr/bin/env python3
"""
mkdib.py - the test picture, and the three DIBs it is written into.

Artwork, not data, on exactly the terms mkfont.py and mkicon.py set: the
picture below is the source of truth and src/win16/dibart_gen.h is
generated from it. `make dibart` regenerates.

**WHY THIS ONE IS NOT COMPILED BY THE VENDOR'S RESOURCE COMPILER**, which
is a deliberate departure from how apitest's menu, strings, accelerators
and dialog template are checked. Everywhere else the point is that the
VENDOR laid out the bytes, because a format we generate ourselves is a
format we can be consistently wrong about. Here the thing being checked
is a DIB HEADER FORM, and a resource compiler is free to normalise one
header into another on the way in - which would silently remove the one
case that matters. So the bytes are emitted here, byte for byte, and
what the vendor contributes is the far pointer they arrive through.

**THREE DIBS OF THE SAME PICTURE**, and the first two are the milestone:

  dib4_core   6x4, 4 bits, a twelve-byte BITMAPCOREHEADER
  dib4_info   6x4, 4 bits, a forty-byte BITMAPINFOHEADER
  dib1_info   6x4, 1 bit,  a forty-byte BITMAPINFOHEADER

The two four-bit ones hold the same image in the two header forms the
distribution actually uses - 345 core headers against 339 info ones - so
the check is that they decode to the same pixels. Nothing else can catch
a reader that handles only the modern form, and that reader would give
SOL.EXE a table and no cards.

**SIX PIXELS WIDE ON PURPOSE.** Three bytes of nibbles per row, padded
out to four, so every row of the stored image is one byte longer than
its data. A reader that packs the rows against each other slips two
pixels further left on every line, and by the fourth row it is showing
the third - which is why the bottom row of the picture is the one with
the two unmistakable corners in it.
"""

import os
import sys

# Sixteen colours, of which we use nine. Written 0xRRGGBB because that is
# how a colour reads to a human; the DIB wants them blue first, which is
# done once below rather than in the artwork.
PALETTE = [
    0x000000,   # 0  black
    0xFF0000,   # 1  red        - exchanges with blue if the bytes are swapped
    0x0000FF,   # 2  blue
    0x00FF00,   # 3  green
    0xFFFFFF,   # 4  white
    0xFF00FF,   # 5  magenta
    0x00FFFF,   # 6  cyan
    0xFFFF00,   # 7  yellow
    0x804020,   # 8  a dull brown, different in all three channels
    0x000000, 0x000000, 0x000000,
    0x000000, 0x000000, 0x000000, 0x000000,
]

# The picture, top row first, one character per pixel. Every check the
# 16-bit side makes reads one of the marked pixels:
#
#   the top left corner    says the rows were not flipped
#   the pair at the right  says the high nibble is the LEFT pixel
#   the pair in the middle says it again, away from an edge
#   the bottom corners     say the row padding was honoured
#
ART = [
    "1...23",
    ".4..4.",
    "..56..",
    "7....8",
]

WIDTH = 6
HEIGHT = 4


def indices():
    rows = []
    for line in ART:
        assert len(line) == WIDTH, line
        rows.append([0 if c == '.' else int(c, 16) for c in line])
    assert len(rows) == HEIGHT
    return rows


def pack(row, bits):
    """One row of pixels into bytes, padded out to four."""
    out = bytearray()
    if bits == 4:
        for x in range(0, len(row), 2):
            hi = row[x]
            lo = row[x + 1] if x + 1 < len(row) else 0
            out.append((hi << 4) | lo)
    elif bits == 1:
        byte = 0
        for x, v in enumerate(row):
            if v:
                byte |= 0x80 >> (x % 8)
            if x % 8 == 7:
                out.append(byte)
                byte = 0
        if len(row) % 8:
            out.append(byte)
    while len(out) % 4:
        out.append(0)
    return bytes(out)


def head_bytes(bits, core):
    """Header plus colour table, which is where the rows begin.

    Emitted rather than left to the caller because the API takes the bits
    and the BITMAPINFO as SEPARATE pointers, so a test that computed this
    wrongly would be testing its own arithmetic instead of the reader's.
    """
    n = 1 << bits
    return (12 + n * 3) if core else (40 + n * 4)


def dib(bits, core):
    """A packed DIB: header, colour table, then the rows BOTTOM UP."""
    rows = indices()
    n = 1 << bits
    out = bytearray()

    if core:
        # BITMAPCOREHEADER: size, width and height as SIXTEEN-bit values,
        # planes, and the depth. Four fields and a size, and no room for
        # a compression, a resolution or a colour count - which is why a
        # core header's table is always full.
        out += (12).to_bytes(4, 'little')
        out += WIDTH.to_bytes(2, 'little')
        out += HEIGHT.to_bytes(2, 'little')
        out += (1).to_bytes(2, 'little')
        out += bits.to_bytes(2, 'little')
        for i in range(n):
            c = PALETTE[i] if i < len(PALETTE) else 0
            out += bytes([c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF])
    else:
        out += (40).to_bytes(4, 'little')
        out += WIDTH.to_bytes(4, 'little', signed=True)
        out += HEIGHT.to_bytes(4, 'little', signed=True)
        out += (1).to_bytes(2, 'little')
        out += bits.to_bytes(2, 'little')
        out += (0).to_bytes(4, 'little')        # BI_RGB
        out += (0).to_bytes(4, 'little')        # biSizeImage, may be zero
        out += (0).to_bytes(4, 'little', signed=True)
        out += (0).to_bytes(4, 'little', signed=True)
        out += n.to_bytes(4, 'little')          # biClrUsed
        out += (0).to_bytes(4, 'little')
        for i in range(n):
            c = PALETTE[i] if i < len(PALETTE) else 0
            out += bytes([c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, 0])

    # **BOTTOM UP.** The last line of the artwork is the first one stored,
    # which is the single most important thing about the format and the
    # one that produces a picture that is wrong and still looks like a
    # picture.
    for row in reversed(rows):
        out += pack(row, bits)
    return bytes(out)


def carray(name, blob):
    lines = ['static const unsigned char %s[] = {' % name]
    for i in range(0, len(blob), 12):
        chunk = blob[i:i + 12]
        lines.append('    ' + ' '.join('0x%02x,' % b for b in chunk))
    lines.append('};')
    return '\n'.join(lines)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(here)
    path = os.path.join(root, 'src', 'win16', 'dibart_gen.h')

    parts = [
        '/*',
        ' * GENERATED by tools/mkdib.py. Do not edit: the picture is the',
        ' * ASCII art in that file and this is only what it compiles to.',
        ' * `make dibart` regenerates.',
        ' */',
        '',
        '#define DIBART_W %d' % WIDTH,
        '#define DIBART_H %d' % HEIGHT,
        '',
    ]

    for name, bits, core in (('dib4_core', 4, True),
                             ('dib4_info', 4, False),
                             ('dib1_info', 1, False)):
        blob = dib(bits, core)
        parts.append('/* %s: %d bits, a %s header, %d bytes */'
                     % (name, bits,
                        'twelve-byte core' if core else 'forty-byte info',
                        len(blob)))
        parts.append(carray(name, blob))
        parts.append('#define %s_BITS %d' % (name.upper(), head_bytes(bits, core)))
        parts.append('')

    # The colours the checks compare against, so that the artwork and the
    # expectation cannot drift apart: a palette edited here changes both.
    parts.append('/* The palette, as a Win16 COLORREF - blue in the HIGH')
    parts.append('   byte, which is the opposite of how it reads above. */')
    for i, c in enumerate(PALETTE[:9]):
        parts.append('#define DIBART_C%d 0x%06lXL'
                     % (i, ((c & 0xFF) << 16) | (c & 0xFF00)
                        | ((c >> 16) & 0xFF)))
    parts.append('')

    text = '\n'.join(parts)
    with open(path, 'w', newline='\n') as f:
        f.write(text)
    sys.stderr.write('mkdib: %s, %d bytes\n' % (path, len(text)))


if __name__ == '__main__':
    main()
