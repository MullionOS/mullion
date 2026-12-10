"""t1check.py - t1.c's outlines against fontTools' Type 1 interpreter.

    python3 tools/t1check.py DUMP FONT.PFB

DUMP is what build/t1check printed for FONT.PFB. For every glyph the two
are compared segment by segment: the width exactly, each point within one
unit, because t1.c rounds to whole font units where fontTools keeps the
fractions `div` makes. A line back to a contour's start before it closes
is dropped on both sides, since a closed contour draws it either way.

A multiple master font is not compared: fontTools does not blend.
"""
import sys

from fontTools.t1Lib import T1Font
from fontTools.pens.basePen import BasePen


class Rec(BasePen):
    def __init__(self, gs):
        super().__init__(gs)
        self.out = []
        self.start = None
        self.cur = None

    def _moveTo(self, p):
        self.out.append(['M', p])
        self.start = p
        self.cur = p

    def _lineTo(self, p):
        self.out.append(['L', p])
        self.cur = p

    def _curveToOne(self, a, b, c):
        self.out.append(['C', a, b, c])
        self.cur = c

    def _closePath(self):
        self.out.append(['Z'])

    _endPath = _closePath


def ours(path):
    glyphs, name, meta = {}, None, {}
    for line in open(path):
        w = line.split()
        if not w:
            continue
        if w[0] == 'FONT':
            meta['upem'] = int(w[3])
        elif w[0] == 'GLYPH':
            name = w[1]
            if w[2] == 'FAILED':
                glyphs[name] = None
                continue
            glyphs[name] = (int(w[2]), [])
        elif w[0] in ('M', 'L', 'C'):
            v = list(map(int, w[1:]))
            pts = [(v[i], v[i + 1]) for i in range(0, len(v), 2)]
            glyphs[name][1].append([w[0]] + pts)
        elif w[0] == 'Z':
            glyphs[name][1].append(['Z'])
    return glyphs, meta


def norm(segs):
    """Contours as lists of segments, with a closing line to the start
    and any zero-length line taken out."""
    out, cur, start, last = [], [], None, None
    for s in segs:
        if s[0] == 'M':
            if cur:
                out.append(cur)
            cur, start, last = [s], s[1], s[1]
        elif s[0] == 'Z':
            if len(cur) > 1 and cur[-1][0] == 'L' and close(cur[-1][1], start):
                cur.pop()
            if cur:
                out.append(cur)
            cur = []
        else:
            if s[0] == 'L' and close(s[1], last):
                continue
            cur.append(s)
            last = s[-1]
    if cur:
        out.append(cur)
    return [c for c in out if len(c) > 1]


def close(a, b, tol=1.01):
    return abs(a[0] - b[0]) <= tol and abs(a[1] - b[1]) <= tol


def main():
    dump, font = sys.argv[1], sys.argv[2]
    glyphs, meta = ours(dump)
    f = T1Font(font)
    gs = f.getGlyphSet()
    bad = checked = 0
    for name in sorted(gs.keys()):
        if name not in glyphs:
            print('MISSING', name)
            bad += 1
            continue
        if glyphs[name] is None:
            print('FAILED', name)
            bad += 1
            continue
        g = gs[name]
        pen = Rec(gs)
        g.draw(pen)
        width, segs = glyphs[name]
        want = norm(pen.out)
        got = norm(segs)
        checked += 1
        why = None
        if int(round(g.width)) != width:
            why = 'width %d, fontTools %s' % (width, g.width)
        elif len(want) != len(got):
            why = '%d contours, fontTools %d' % (len(got), len(want))
        else:
            for ci, (a, b) in enumerate(zip(got, want)):
                if len(a) != len(b):
                    why = 'contour %d has %d segments, fontTools %d' % (ci, len(a), len(b))
                    break
                for sa, sb in zip(a, b):
                    if sa[0] != sb[0] or not all(close(p, q) for p, q in zip(sa[1:], sb[1:])):
                        why = 'contour %d: %s against %s' % (ci, sa, sb)
                        break
                if why:
                    break
        if why:
            bad += 1
            if bad <= 20:
                print('DIFFERS', name, why)
    print('%s: %d glyphs compared, %d differ' % (font, checked, bad))
    return 1 if bad else 0


sys.exit(main())
