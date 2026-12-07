#!/usr/bin/env python3
"""Turn QEMU's screendump into a PNG.

`screendump` writes a binary PPM, which nothing displays and which is
three bytes a pixel. A screenshot per milestone is what "The paper" asks
for, and the one thing standing between a run and a committed picture was
a converter - so this is it rather than a dependency on ImageMagick,
which this tree does not otherwise need.

    python3 tools/ppm2png.py build/shot.ppm docs/screenshots/16-write.png

No filtering and no palette: a 1993 desktop is flat colour, so zlib on
raw scanlines is already small, and a filter would be a second thing to
get wrong.
"""
import struct, sys, zlib


def read_ppm(path):
    d = open(path, 'rb').read()
    if d[:2] != b'P6':
        raise SystemExit("%s is not a binary PPM" % path)

    # The header is whitespace-separated and may carry # comments.
    fields, i = [], 2
    while len(fields) < 3:
        while i < len(d) and d[i:i + 1].isspace():
            i += 1
        if d[i:i + 1] == b'#':
            while i < len(d) and d[i] != 0x0a:
                i += 1
            continue
        j = i
        while j < len(d) and not d[j:j + 1].isspace():
            j += 1
        fields.append(int(d[i:j]))
        i = j
    i += 1                                  # the single byte after maxval

    w, h, mx = fields
    if mx != 255:
        raise SystemExit("maxval %d is not 255" % mx)
    return w, h, d[i:i + w * h * 3]


def chunk(tag, body):
    return (struct.pack('>I', len(body)) + tag + body
            + struct.pack('>I', zlib.crc32(tag + body) & 0xFFFFFFFF))


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: ppm2png.py in.ppm out.png")

    w, h, pix = read_ppm(sys.argv[1])
    if len(pix) < w * h * 3:
        raise SystemExit("short PPM: %d bytes for %dx%d" % (len(pix), w, h))

    raw = bytearray()
    for y in range(h):
        raw.append(0)                       # filter type 0, none
        raw += pix[y * w * 3:(y + 1) * w * 3]

    png = (b'\x89PNG\r\n\x1a\n'
           + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
           + chunk(b'IDAT', zlib.compress(bytes(raw), 9))
           + chunk(b'IEND', b''))

    open(sys.argv[2], 'wb').write(png)
    print("%s: %dx%d, %d bytes" % (sys.argv[2], w, h, len(png)))


main()
