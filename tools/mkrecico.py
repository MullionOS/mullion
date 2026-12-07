#!/usr/bin/env python3
"""
mkrecico.py - Recorder's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What
this draws is a cine camera, two film reels on a body with a lens at
the front and a red light that says it is recording, which is a shape
nobody owns and the oldest picture there is of "this records what
happens".

**COMPUTED RATHER THAN TYPED**, on mkcpico.py's terms: two circles, a
rectangle and a cone. The generator PRINTS what it drew, so the art is
still there to read.

    python3 tools/mkrecico.py src/win16/recorder.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

BODY = (2, 15, 22, 28)          # left, top, right, bottom, inclusive
REELS = [(8, 8, 5), (20, 8, 5)]  # centre x, centre y, radius


def draw():
    g = [['.'] * 32 for _ in range(32)]

    def put(x, y, c):
        if 0 <= x < 32 and 0 <= y < 32:
            g[y][x] = c

    # The reels, standing on the body.
    for cx, cy, r in REELS:
        for y in range(cy - r, cy + r + 1):
            for x in range(cx - r, cx + r + 1):
                d = (x - cx) ** 2 + (y - cy) ** 2
                if d <= (r + 0.5) ** 2:
                    put(x, y, '0' if d > (r - 0.5) ** 2 else 'f')
        # The hub, and the three holes a reel has.
        for x, y in ((cx - 1, cy - 1), (cx - 4, cy - 1), (cx + 1, cy - 4),
                     (cx + 1, cy + 2)):
            put(x, y, '8')
            put(x + 1, y, '8')
            put(x, y + 1, '8')
            put(x + 1, y + 1, '8')

    # The body: a grey box, outlined, lit along its top edge.
    l, t, r, b = BODY
    for y in range(t, b + 1):
        for x in range(l, r + 1):
            edge = x in (l, r) or y in (t, b)
            put(x, y, '0' if edge else '7')
    for x in range(l + 1, r):
        put(x, t + 1, 'f')
    for y in range(t + 1, b):
        put(l + 1, y, 'f')

    # The lens: a cone widening to the front.
    for i, x in enumerate(range(r + 1, 31)):
        half = 2 + i // 2
        mid = (t + b) // 2
        for y in range(mid - half, mid + half + 1):
            edge = y in (mid - half, mid + half) or x == 30
            put(x, y, '0' if edge else '8')

    # The light that says it is recording.
    for y in range(t + 3, t + 6):
        for x in range(l + 3, l + 6):
            put(x, y, 'b')

    return [''.join(row) for row in g]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/recorder.ico'
    art = draw()

    for row in art:
        print('    ' + row)

    mkico.ART = art
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
