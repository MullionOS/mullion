#!/usr/bin/env python3
"""
mkmineico.py - Minesweeper's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What this
draws is a covered square with a mine on it - the game's own two
shapes, at icon size - which is nothing anybody owns.

**TYPED**, on `mknotepadico.py`'s terms: a mine with spikes is not
formulaic. The bevel is the same two-pixel raised one
`tools/mkminebmp.py` gives a covered tile, which is the one thing here
that IS shared, and it is shared by being drawn the same way rather
than by a common function - thirty-two pixels and sixteen are different
enough drawings that one routine serving both would take a parameter
for every line.

    python3 tools/mkmineico.py src/win16/winmine.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

#
# '.' transparent, a hex digit an index into mkico.PAL: 0 black,
# 7 face grey, 8 shadow, b red, f white.
#
ART = [
    '................................',
    '................................',
    '..ffffffffffffffffffffffffffff..',
    '..ffffffffffffffffffffffffffff..',
    '..ff7777777777777777777777778 ..',
    '..ff7777777777777777777777778 ..',
    '..ff7777777777777777777777778 ..',
    '..ff77777777770077777777777788..',
    '..ff77777777770077777777777788..',
    '..ff7777007777007777007777778 ..',
    '..ff7777007777007777007777778 ..',
    '..ff7777770000000000777777778 ..',
    '..ff7777770000000000777777778 ..',
    '..ff7777000000000000007777778 ..',
    '..ff7777000000000000007777778 ..',
    '..ff7700000f0000000000007778 8..',
    '..ff7700000f0000000000007778 8..',
    '..ff7700000000000000000077788 ..',
    '..ff7700000000000000000077788 ..',
    '..ff7777000000000000007777778 ..',
    '..ff7777000000000000007777778 ..',
    '..ff7777007777007777007777778 ..',
    '..ff7777007777007777007777788 ..',
    '..ff77777777770077777777777788..',
    '..ff77777777770077777777777788..',
    '..ff7777777777777777777777778 ..',
    '..ff7777777777777777777777778 ..',
    '..ff88888888888888888888888888..',
    '..ff88888888888888888888888888..',
    '................................',
    '................................',
    '................................',
]

# A space is not a palette index. The shadow column is written with
# one so that the art reads as a bevel on the page; it is filled in
# here rather than left as a trap, which is the mistake 17.3's icon
# generator was caught making before it ran.
ART = [row.replace(' ', '8') for row in ART]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/winmine.ico'

    for row in ART:
        print('    ' + row)

    mkico.ART = ART
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
