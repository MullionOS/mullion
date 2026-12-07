#!/usr/bin/env python3
"""
mkcalcico.py - the Calculator's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What
this draws is a pocket calculator - a body with a display across the
top and a grid of keys under it - which is a shape nobody owns, at the
size and in the palette the rest of the project uses.

**TYPED RATHER THAN COMPUTED**, on `mknotepadico.py`'s terms rather
than `mkclockico.py`'s: a clock face is formulaic, and a keypad at
thirty-two pixels is not a 6-by-4 grid scaled down but an arrangement
of single pixels chosen by eye. Every pixel below is a decision, so
the art is the honest record of it.

The keys carry the colours 17.3 measured off the real Calculator's own
CreatePen calls: magenta for the memory column, blue for the digits,
red for the operators, purple for the function keys. At this size a
key is two pixels wide and the colour is the only thing that tells one
column from another - which is what makes it worth carrying rather
than drawing them all grey.

The body is eighteen columns wide with seven transparent either side,
and that is checked rather than eyeballed: `mkico.cells` asserts every
row is thirty-two, which is how the first draft of this file was found
to be a column out.

    python3 tools/mkcalcico.py src/win16/calc.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

#
# '.' transparent, a hex digit an index into mkico.PAL: 0 black,
# 5 purple, 7 face grey, 8 shadow, 9 blue, b red, d magenta, f white.
#
BODY = [
    '000000000000000000',       # the case
    '0ffffffffffffffff0',
    '0f77777777777777f0',
    '0f70000000000007f0',       # the display, recessed
    '0f70ffffffffff07f0',
    '0f70ffffffffff07f0',
    '0f70ffffffffff07f0',
    '0f70000000000007f0',
    '0f77777777777777f0',
    '0f77777777777777f0',
    '0f7dd7997997bb77f0',       # memory, digits, digits, operators
    '0f7dd7997997bb77f0',
    '0f77777777777777f0',
    '0f7dd7997997bb77f0',
    '0f7dd7997997bb77f0',
    '0f77777777777777f0',
    '0f7dd7997997bb77f0',
    '0f7dd7997997bb77f0',
    '0f77777777777777f0',
    '0f7dd79979975577f0',       # and the function keys on the last row
    '0f7dd79979975577f0',
    '0f77777777777777f0',
    '0f77777777777777f0',
    '0ffffffffffffffff0',
    '000000000000000000',
    '.88888888888888888',       # the shadow, offset one to the right
]

TOP = 2                         # where the case starts down the cell
LEFT = 7                        # and across it

ART = (['.' * 32] * TOP
       + ['.' * LEFT + row + '.' * (32 - LEFT - len(row)) for row in BODY])
ART += ['.' * 32] * (32 - len(ART))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/calc.ico'

    for row in ART:
        print('    ' + row)

    mkico.ART = ART
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
