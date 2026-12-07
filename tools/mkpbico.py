#!/usr/bin/env python3
"""
mkpbico.py - Paintbrush's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What
this draws is a painter's palette with three dabs of colour on it and
a brush laid across, which is a shape nobody owns, at the size and in
the palette the rest of the project uses.

**TYPED RATHER THAN COMPUTED**, on Notepad's terms rather than the
Clock's: `mkclockico.py` computes a clock face because a clock face is
formulaic, and a palette with a thumb hole in it is not. Every pixel
below is a decision, so the art is the honest record of it.

Note that this is the one application in milestone 17 whose TOOL
glyphs are not here. Nine of the eighteen are the shape the tool
itself draws - the box tool's picture is a `Rectangle` - so they are
drawn in `pbrush.c` with the same call, where they cannot drift from
what the tool does. See the header of that file.

    python3 tools/mkpbico.py src/win16/pbrush.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

#
# '.' transparent, a hex digit an index into mkico.PAL: 0 black,
# 7 face grey, 8 shadow, b red, a green, 9 blue, e yellow, f white.
#
# The palette is an oval with a bite out of its lower right and a
# thumb hole; the brush runs from the top left down across it, its
# bristles dipped in red.
#
ART = [
    '................................',
    '................................',
    '...........0000000..............',
    '........000fffffff000...........',
    '......00fffffffffffff00.........',
    '.....0fffffffffffffffff0........',
    '....0ffbbbffffffffffffff0.......',
    '...0fffbbbfffaaafffffffff0......',
    '...0ffbbbbbffaaaaaffffffff0.....',
    '..0fffbbbffffaaaaafff999fff0....',
    '..0ffffffffffffaaaffff99999f0...',
    '..0fffffffffffffffffff99999f0...',
    '..0ffffffffffffffffffff999ff0...',
    '..0ffffffffffffffffffffffff80...',
    '..0fffffff00000ffffffffffff80...',
    '...0fffff0088880fffffffff880....',
    '...0fffff0888880ffffffff8880....',
    '....0ffff0888880fffffff8800.....',
    '.....0fff00000ffffffff800.......',
    '......00fffffffffff8800.........',
    '........000000000000............',
    '................................',
    '..........666...................',
    '.........66766..................',
    '........667766..................',
    '........677660..................',
    '.......0666600..................',
    '.......06bb00...................',
    '........0bb0....................',
    '.........00.....................',
    '................................',
    '................................',
]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/pbrush.ico'

    for row in ART:
        print('    ' + row)

    mkico.ART = ART
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
