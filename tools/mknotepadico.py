#!/usr/bin/env python3
"""
mknotepadico.py - Notepad's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What
this draws is a sheet of paper with lines of writing on it, which is
a shape nobody owns, at the size and in the palette the rest of the
project uses.

**TYPED RATHER THAN COMPUTED**, which is the opposite of
`mkclockico.py` and for the reason that file gives: a clock face is
formulaic and a page with a folded corner is not. Every pixel below
is a decision, so the art is the honest record of it - the terms
`mkfont.py` and `mkicon.py` set.

    python3 tools/mknotepadico.py src/win16/notepad.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

#
# '.' transparent, a hex digit an index into mkico.PAL: 0 black,
# 7 face grey, 8 shadow, f white.
#
# A sheet with its top right corner turned down, ruled with grey
# lines. The fold is drawn as a shadow triangle rather than an
# outline, because at this size an outlined fold reads as a blob.
#
ART = [
    '................................',
    '................................',
    '....00000000000000000000........',
    '....0ffffffffffffffff0780.......',
    '....0ffffffffffffffff07780......',
    '....0ffffffffffffffff077780.....',
    '....0ffffffffffffffff0777780....',
    '....0ffffffffffffffff000000000..',
    '....0ffffffffffffffffffffffff0..',
    '....0ff888888888888888888fff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff8888888888888888888ff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff888888888888888888fff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff8888888888888888888ff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff888888888888888888fff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff8888888888888888888ff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff888888888888888888fff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff8888888888888888888ff0...',
    '....0fffffffffffffffffffffff0...',
    '....0ff888888888888888888fff0...',
    '....0fffffffffffffffffffffff0...',
    '....0fffffffffffffffffffffff0...',
    '....0fffffffffffffffffffffff0...',
    '....00000000000000000000000000..',
    '................................',
    '................................',
]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/notepad.ico'

    for row in ART:
        print('    ' + row)

    mkico.ART = ART
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
