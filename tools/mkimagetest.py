#!/usr/bin/env python3
"""Generate src/kernel/imagetest_gen.c: compressed streams and images.

Two independent references are used here and the distinction matters.

For DEFLATE, Python's zlib does the COMPRESSING and the reference is the
data that went in - so the check is a round trip through somebody else's
encoder, which cannot pass unless the decoder is right.

For the images, Pillow writes the file from pixels chosen here and the
reference is those same pixels. Same argument: the encoder is not mine,
the expected answer is not the decoder's own opinion, and an image that
comes back wrong comes back visibly wrong.

    python3 tools/mkimagetest.py [output.c]

Needs python3-pil. Run by hand, not by the build.
"""

import io
import sys
import zlib

from PIL import Image


def premul(r, g, b, a):
    """The convention every surface in this system uses - and the C has
    to agree byte for byte, rounding included."""
    if a == 255:
        return 0xFF000000 | (r << 16) | (g << 8) | b
    if a == 0:
        return 0
    return ((a << 24)
            | (((r * a + 127) // 255) << 16)
            | (((g * a + 127) // 255) << 8)
            | ((b * a + 127) // 255))


def fnv(words):
    h = 2166136261
    for w in words:
        h = ((h ^ (w & 0xFFFFFFFF)) * 16777619) & 0xFFFFFFFF
    return h


def emit_bytes(out, name, data):
    out.append('static const uint8_t %s[] = {' % name)
    for i in range(0, len(data), 12):
        out.append('    %s,' % ', '.join('0x%02X' % b for b in data[i:i + 12]))
    out.append('};')
    out.append('')


def emit_words(out, name, words):
    out.append('static const uint32_t %s[] = {' % name)
    for i in range(0, len(words), 6):
        out.append('    %s,' % ', '.join('0x%08XU' % w
                                         for w in words[i:i + 6]))
    out.append('};')
    out.append('')


# ---------------------------------------------------------------- deflate

def deflate_cases():
    cases = []

    # Level 0 forces stored blocks: no Huffman at all, and the one place
    # the length-and-its-complement check is exercised.
    cases.append(('stored blocks', b'The quick brown fox.' * 4, 0))

    # Short and low effort, which is where zlib reaches for the fixed
    # code both ends already know.
    cases.append(('a fixed Huffman code', b'abracadabra', 1))

    # Structured text at maximum effort gets its own code tables.
    cases.append(('a dynamic Huffman code',
                  (b'the rain in spain falls mainly on the plain; ' * 40), 9))

    # A long run is written as a back-reference at distance one, which
    # only decodes correctly if the copy is byte at a time forwards.
    cases.append(('overlapping back-references',
                  b'x' * 700 + b'ab' * 350 + b'y' * 300, 9))

    # Incompressible data, so the encoder gives up and stores it.
    noise = bytes((i * 167 + (i * i) // 3) & 0xFF for i in range(1000))
    cases.append(('data that will not compress', noise, 9))

    return [(name, raw, zlib.compress(raw, level)) for name, raw, level
            in cases]


# ----------------------------------------------------------------- images

def png_cases():
    cases = []

    def save(img, **kw):
        buf = io.BytesIO()
        img.save(buf, format='PNG', **kw)
        return buf.getvalue()

    # RGBA with alpha that is neither 0 nor 255, so the premultiply has
    # to round the same way the C does.
    w = h = 16
    px = []
    for y in range(h):
        for x in range(w):
            px.append((x * 17, y * 17, (x + y) * 8, (x * 16 + 7) & 0xFF))
    img = Image.new('RGBA', (w, h))
    img.putdata(px)
    cases.append(('rgba with partial alpha', save(img),
                  [premul(*p) for p in px]))

    # Plain RGB.
    px = [((x * 16) & 0xFF, (y * 16) & 0xFF, (x * y) & 0xFF)
          for y in range(h) for x in range(w)]
    img = Image.new('RGB', (w, h))
    img.putdata(px)
    cases.append(('rgb', save(img), [premul(r, g, b, 255) for r, g, b in px]))

    # Eight-bit greyscale.
    px = [(x * 16 + y) & 0xFF for y in range(h) for x in range(w)]
    img = Image.new('L', (w, h))
    img.putdata(px)
    cases.append(('greyscale', save(img),
                  [premul(v, v, v, 255) for v in px]))

    # One bit per pixel, which is where the sample unpacking earns its
    # keep: eight pixels to a byte.
    px = [255 if (x ^ y) & 1 else 0 for y in range(h) for x in range(w)]
    img = Image.new('1', (w, h))
    img.putdata(px)
    cases.append(('one bit per pixel', save(img),
                  [premul(v, v, v, 255) for v in px]))

    # A palette, with per-entry transparency.
    pal = []
    for i in range(16):
        pal += [i * 17, 255 - i * 17, (i * 37) & 0xFF]
    pal += [0] * (768 - len(pal))
    idx = [(x + y) % 16 for y in range(h) for x in range(w)]
    img = Image.new('P', (w, h))
    img.putpalette(pal)
    img.putdata(idx)
    trns = bytes([(i * 16) & 0xFF for i in range(16)])
    data = save(img, transparency=trns)
    expect = [premul(pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2],
                     trns[i] if i < len(trns) else 255) for i in idx]
    cases.append(('a palette with transparency', data, expect))

    # Sixteen bits a sample, of which the decoder keeps the top eight.
    px16 = [((x * 4096 + y * 251) & 0xFFFF) for y in range(h)
            for x in range(w)]
    img = Image.new('I;16', (w, h))
    img.putdata(px16)
    cases.append(('sixteen bits a sample', save(img),
                  [premul(v >> 8, v >> 8, v >> 8, 255) for v in px16]))

    return cases


def big_case():
    """Something large enough that the encoder uses every filter it has,
    which is what exercises Paeth and the line-to-line dependency."""
    w = h = 96
    px = []
    for y in range(h):
        for x in range(w):
            px.append((((x * x + y) // 3) & 0xFF,
                       ((x + y * y) // 5) & 0xFF,
                       ((x * y) // 7) & 0xFF))
    img = Image.new('RGB', (w, h))
    img.putdata(px)
    buf = io.BytesIO()
    img.save(buf, format='PNG')
    return w, h, buf.getvalue(), fnv([premul(r, g, b, 255) for r, g, b in px])


def jpeg_cases():
    """JPEG is lossy, so the reference cannot be the pixels that went in -
    it has to be what an independent decoder gets out. Pillow uses
    libjpeg, so these are libjpeg's answers, and the comparison is a
    tolerance rather than an equality: a different inverse transform and
    a different chroma upsampler disagree slightly and both are right.

    The tolerance is tightest where there is least to disagree about.
    Greyscale has no colour conversion and no upsampling at all."""
    cases = []

    def encode(img, **kw):
        buf = io.BytesIO()
        img.save(buf, format='JPEG', **kw)
        return buf.getvalue()

    w = h = 64

    px = [((x * 3 + y * 5) % 256) for y in range(h) for x in range(w)]
    img = Image.new('L', (w, h))
    img.putdata(px)
    data = encode(img, quality=90)
    ref = list(Image.open(io.BytesIO(data)).convert('L').getdata())
    cases.append(('greyscale', data, w, h,
                  [premul(v, v, v, 255) for v in ref], 6))

    px = [(((x * 4) % 256), ((y * 4) % 256), ((x + y) * 2) % 256)
          for y in range(h) for x in range(w)]
    img = Image.new('RGB', (w, h))
    img.putdata(px)
    data = encode(img, quality=92, subsampling=0)
    ref = list(Image.open(io.BytesIO(data)).convert('RGB').getdata())
    cases.append(('colour at 4:4:4', data, w, h,
                  [premul(r, g, b, 255) for r, g, b in ref], 10))

    # The common case: chroma at a quarter the resolution. A smooth
    # image, because that is where nearest-neighbour upsampling and
    # libjpeg's smarter one agree.
    px = [((x * 255) // w, (y * 255) // h, ((x + y) * 255) // (w + h))
          for y in range(h) for x in range(w)]
    img = Image.new('RGB', (w, h))
    img.putdata(px)
    data = encode(img, quality=90, subsampling=2)
    ref = list(Image.open(io.BytesIO(data)).convert('RGB').getdata())
    cases.append(('colour at 4:2:0', data, w, h,
                  [premul(r, g, b, 255) for r, g, b in ref], 14))

    # Restart markers, which reset the DC predictor periodically so that
    # a damaged stream can recover.
    data = encode(img, quality=90, subsampling=2, restart_marker_blocks=4)
    ref = list(Image.open(io.BytesIO(data)).convert('RGB').getdata())
    cases.append(('restart markers', data, w, h,
                  [premul(r, g, b, 255) for r, g, b in ref], 14))

    return cases


def main():
    target = sys.argv[1] if len(sys.argv) > 1 else 'src/kernel/imagetest_gen.c'

    out = [
        '/*',
        ' * imagetest_gen.c - GENERATED by tools/mkimagetest.py.',
        ' * Do not hand-edit.',
        ' *',
        " * Compressed streams made by Python's zlib, and images written by",
        ' * Pillow. In both cases the expected answer is what went IN, not',
        " * anything this kernel's own decoder produced - so a decoder that",
        ' * is wrong cannot agree with it.',
        ' */',
        '',
        '#include "types.h"',
        '',
    ]

    # ---- deflate
    cases = deflate_cases()
    for i, (name, raw, comp) in enumerate(cases):
        emit_bytes(out, 'defl_in_%d' % i, comp)
        emit_bytes(out, 'defl_out_%d' % i, raw)

    out += [
        'struct deflate_case {',
        '    const char *what;',
        '    const uint8_t *in;  uint32_t inlen;',
        '    const uint8_t *out; uint32_t outlen;',
        '};',
        '',
        'const struct deflate_case deflate_cases[] = {',
    ]
    for i, (name, raw, comp) in enumerate(cases):
        out.append('    { "%s", defl_in_%d, %d, defl_out_%d, %d },'
                   % (name, i, len(comp), i, len(raw)))
    out += ['};', '',
            'const int deflate_ncases = %d;' % len(cases), '']

    # ---- images
    pngs = png_cases()
    for i, (name, data, expect) in enumerate(pngs):
        emit_bytes(out, 'png_%d' % i, data)
        emit_words(out, 'pngpx_%d' % i, expect)

    out += [
        'struct png_case {',
        '    const char *what;',
        '    const uint8_t *data; uint32_t len;',
        '    const uint32_t *pixels;',
        '    int w, h;',
        '};',
        '',
        'const struct png_case png_cases[] = {',
    ]
    for i, (name, data, expect) in enumerate(pngs):
        side = int(len(expect) ** 0.5)
        out.append('    { "%s", png_%d, %d, pngpx_%d, %d, %d },'
                   % (name, i, len(data), i, side, side))
    out += ['};', '',
            'const int png_ncases = %d;' % len(pngs), '']

    w, h, data, digest = big_case()
    emit_bytes(out, 'png_big', data)
    out += [
        'const uint8_t *const png_big_data = png_big;',
        'const uint32_t png_big_len = %d;' % len(data),
        'const int png_big_w = %d;' % w,
        'const int png_big_h = %d;' % h,
        'const uint32_t png_big_hash = 0x%08XU;' % digest,
        '',
    ]

    jpegs = jpeg_cases()
    for i, (name, data, jw, jh, expect, tol) in enumerate(jpegs):
        emit_bytes(out, 'jpg_%d' % i, data)
        emit_words(out, 'jpgpx_%d' % i, expect)

    out += [
        'struct jpeg_case {',
        '    const char *what;',
        '    const uint8_t *data; uint32_t len;',
        '    const uint32_t *pixels;',
        '    int w, h, tolerance;',
        '};',
        '',
        'const struct jpeg_case jpeg_cases[] = {',
    ]
    for i, (name, data, jw, jh, expect, tol) in enumerate(jpegs):
        out.append('    { "%s", jpg_%d, %d, jpgpx_%d, %d, %d, %d },'
                   % (name, i, len(data), i, jw, jh, tol))
    out += ['};', '',
            'const int jpeg_ncases = %d;' % len(jpegs), '']

    with open(target, 'w', newline='\n') as f:
        f.write('\n'.join(out))

    print('%s: %d deflate cases, %d images, one %dx%d'
          % (target, len(cases), len(pngs), w, h))
    for name, raw, comp in cases:
        print('   %-32s %6d -> %6d bytes' % (name, len(raw), len(comp)))
    for name, data, expect in pngs:
        print('   %-32s %6d bytes' % (name, len(data)))
    for name, data, jw, jh, expect, tol in jpegs:
        print('   %-32s %6d bytes, tolerance %d'
              % (name, len(data), tol))


if __name__ == '__main__':
    main()
