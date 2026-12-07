#!/usr/bin/env python3
"""Generate src/kernel/ttftest_gen.c: what a font really contains.

The values here come from fontTools, which is an INDEPENDENT
implementation of the same specification. That distinction is the whole
point. Checking our TrueType parser against a reference parser I also
wrote would prove only that the same mistake was made twice, in the same
way that checking a cipher against my own idea of the cipher proves
nothing - see cryptotest.c, where the same argument bought the same
answer.

    python3 tools/mkfonttest.py fonts/DejaVuSans.ttf [output.c]

Run by hand when the font changes, not by the build.
"""

import sys

from fontTools.ttLib import TTFont


def outline_hash(coords, flags):
    """A hash over every coordinate and flag, so that one wrong point
    anywhere in a glyph changes the answer. A sum would let two errors
    cancel; this will not."""
    h = 2166136261
    for (x, y), f in zip(coords, flags):
        for v in (int(x) & 0xFFFFFFFF, int(y) & 0xFFFFFFFF, f & 1):
            h = ((h ^ (v & 0xFFFFFFFF)) * 16777619) & 0xFFFFFFFF
    return h


def flatten(coords, ends, flags, steps=48):
    """Contours as closed polygons, with TrueType's implied on-curve
    midpoints inserted - the same rule raster.c has to implement."""
    out = []
    first = 0
    for last in ends:
        pts = [(coords[i], bool(flags[i] & 1))
               for i in range(first, last + 1)]
        first = last + 1
        n = len(pts)
        if n < 2:
            continue

        start = next((i for i in range(n) if pts[i][1]), None)
        if start is None:
            p0 = ((pts[0][0][0] + pts[-1][0][0]) / 2.0,
                  (pts[0][0][1] + pts[-1][0][1]) / 2.0)
            start = 0
        else:
            p0 = tuple(float(v) for v in pts[start][0])

        poly = [p0]
        cur = p0
        ctrl = None
        for k in range(1, n + 1):
            p, on = pts[(start + k) % n]
            p = tuple(float(v) for v in p)
            if on:
                if ctrl is None:
                    poly.append(p)
                else:
                    poly += quad(cur, ctrl, p, steps)
                    ctrl = None
                cur = p
            else:
                if ctrl is not None:
                    mid = ((ctrl[0] + p[0]) / 2.0, (ctrl[1] + p[1]) / 2.0)
                    poly += quad(cur, ctrl, mid, steps)
                    cur = mid
                ctrl = p
        if ctrl is not None:
            poly += quad(cur, ctrl, p0, steps)
        out.append(poly)
    return out


def quad(a, c, b, steps):
    pts = []
    for i in range(1, steps + 1):
        t = i / float(steps)
        mt = 1.0 - t
        pts.append((mt * mt * a[0] + 2 * mt * t * c[0] + t * t * b[0],
                    mt * mt * a[1] + 2 * mt * t * c[1] + t * t * b[1]))
    return pts


def area_of(polys):
    """Shoelace, absolute, in square font units."""
    total = 0.0
    for poly in polys:
        s = 0.0
        for i in range(len(poly)):
            x0, y0 = poly[i]
            x1, y1 = poly[(i + 1) % len(poly)]
            s += x0 * y1 - x1 * y0
        total += s
    return abs(total) / 2.0


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else 'fonts/DejaVuSans.ttf'
    target = sys.argv[2] if len(sys.argv) > 2 else 'src/kernel/ttftest_gen.c'

    f = TTFont(path)
    glyf = f['glyf']
    hmtx = f['hmtx']
    cmap = f.getBestCmap()
    order = f.getGlyphOrder()
    upem = f['head'].unitsPerEm

    # A spread: Latin, one with a counter, a composite, a two-contour
    # letter, Greek, Cyrillic, and one above the basic plane so the
    # format 12 cmap subtable is exercised rather than format 4.
    chars = ['A', 'W', 'g', 'o', 'e', 'i', chr(0xE9), chr(0x3A9),
             chr(0x416), ' ', chr(0x2603),
             chr(0x10300),      # above the BMP, so format 4 cannot
                                # express it and format 12 must be used
             chr(0x1D400)]      # above the BMP and NOT in this font

    rows = []
    for ch in chars:
        cp = ord(ch)
        name = cmap.get(cp)
        if name is None:
            # Not in the font. That maps to glyph 0, which is the
            # missing-character box - a real glyph with a real advance
            # rather than a blank, and recording zero here would make a
            # correct parser look wrong.
            notdef = order[0]
            rows.append((cp, 0, hmtx[notdef][0], 0, 0, 0, 0, 0))
            continue

        gid = order.index(name)
        adv = hmtx[name][0]
        g = glyf[name]

        if g.numberOfContours == 0:
            rows.append((cp, gid, adv, 0, 0, 0, 0, 0))
            continue

        coords, ends, flags = g.getCoordinates(glyf)
        polys = flatten(coords, ends, flags)
        area = area_of(polys)
        rows.append((cp, gid, adv, len(ends), len(coords),
                     outline_hash(coords, flags),
                     int(area), g.numberOfContours < 0))

    # Real kerning pairs, straight out of the table.
    kerns = []
    if 'kern' in f:
        kt = f['kern'].kernTables[0].kernTable
        wanted = [('A', 'V'), ('A', 'W'), ('T', 'o'), ('V', 'a'),
                  ('F', 'comma'), ('L', 'T')]
        for a, b in wanted:
            if (a, b) in kt and a in order and b in order:
                kerns.append((order.index(a), order.index(b), kt[(a, b)]))

    # Pairs that are NOT in the table, so that "no kerning means zero"
    # is checked against something verified rather than guessed. The
    # first pair guessed at for this - (A, A) - turned out to kern.
    nokerns = []
    if 'kern' in f:
        kt = f['kern'].kernTables[0].kernTable
        for a, b in [('A', 'A'), ('i', 'i'), ('m', 'm'), ('x', 'x'),
                     ('o', 'o'), ('n', 'n'), ('u', 'u'), ('z', 'z')]:
            if (a, b) not in kt and a in order and b in order:
                nokerns.append((order.index(a), order.index(b)))
            if len(nokerns) >= 3:
                break

    out = [
        '/*',
        ' * ttftest_gen.c - GENERATED by tools/mkfonttest.py. Do not hand-edit.',
        ' *',
        ' * What %s really contains, according to fontTools -' % path,
        ' * which is an INDEPENDENT implementation of the same',
        ' * specification. Checking our parser against a reference parser',
        ' * also written here would prove only that the same mistake was',
        ' * made twice.',
        ' *',
        ' * The outline hash covers every coordinate and every on-curve',
        ' * flag of a glyph, composites expanded, so one wrong point',
        ' * anywhere changes it. The area is the shoelace area of the',
        ' * flattened contours, in square font units, and is what the',
        ' * rasteriser\'s total coverage has to come out near.',
        ' */',
        '',
        '#include "types.h"',
        '',
        'const uint16_t ttftest_upem = %d;' % upem,
        'const uint16_t ttftest_num_glyphs = %d;' % f['maxp'].numGlyphs,
        'const int16_t  ttftest_ascender = %d;' % f['hhea'].ascent,
        'const int16_t  ttftest_descender = %d;' % f['hhea'].descent,
        '',
        'struct ttftest_glyph {',
        '    uint32_t codepoint;',
        '    uint16_t glyph;',
        '    int32_t  advance;',
        '    int32_t  ncontours;',
        '    int32_t  npoints;',
        '    uint32_t hash;',
        '    int32_t  area;          /* square font units */',
        '    int32_t  composite;',
        '};',
        '',
        'const struct ttftest_glyph ttftest_glyphs[] = {',
    ]

    for cp, gid, adv, nc, npt, h, area, comp in rows:
        out.append('    { 0x%04X, %d, %d, %d, %d, 0x%08XU, %d, %d },'
                   % (cp, gid, adv, nc, npt, h, area, 1 if comp else 0))

    out += [
        '};',
        '',
        'const int ttftest_nglyphs = %d;' % len(rows),
        '',
        'struct ttftest_kern { uint16_t left, right; int32_t value; };',
        '',
        'const struct ttftest_kern ttftest_kerns[] = {',
    ]
    for a, b, v in kerns:
        out.append('    { %d, %d, %d },' % (a, b, v))
    out += [
        '};',
        '',
        'const int ttftest_nkerns = %d;' % len(kerns),
        '',
        '/* Pairs the font has no kerning for, checked rather than assumed. */',
        'const struct ttftest_kern ttftest_nokerns[] = {',
    ] + ['    { %d, %d, 0 },' % (a, b) for a, b in nokerns] + [
        '};',
        '',
        'const int ttftest_nnokerns = %d;' % len(nokerns),
        '',
    ]

    with open(target, 'w', newline='\n') as fh:
        fh.write('\n'.join(out))

    print('%s: %d glyphs, %d kerning pairs' % (target, len(rows), len(kerns)))
    for cp, gid, adv, nc, npt, h, area, comp in rows:
        print('   U+%04X glyph %-5d advance %-5d %d contours, %d points%s'
              % (cp, gid, adv, nc, npt, ', composite' if comp else ''))


if __name__ == '__main__':
    main()
