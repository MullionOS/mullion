#!/usr/bin/env python3
"""
mkwriteico.py - Write's icon, drawn here.

Decision 9: the real one's is Microsoft's and this is not it. What
this draws is a sheet with a capital letter and lines of text on it
and a pen lying across its corner, which is a shape nobody owns, at
the size and in the palette the rest of the project uses.

**TYPED RATHER THAN COMPUTED**, on Notepad's terms rather than the
Clock's: a letter and a pen nib are shapes, not formulae, so every
pixel below is a decision and the art is the honest record of it.

    python3 tools/mkwriteico.py src/win16/write.ico
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mkico                                        # noqa: E402

#
# '.' transparent, a hex digit an index into mkico.PAL: 0 black,
# 1 navy, 7 face grey, 8 shadow, f white.
#
# The page carries a shadow down its right side and along its foot,
# which is what lets it read as a sheet rather than a box. The pen
# body is navy with a black outline and the nib is grey, and it lies
# OVER the page's edge, which is why the outline is broken there.
#
ART = [
    '................................',
    '................................',
    '..00000000000000000000......00..',
    '..0ffffffffffffffffff08....0110.',
    '..0ffffffffffffffffff08...0110..',
    '..0ffffff00ffffffffff08..0110...',
    '..0fffff0000fffffffff08.0110....',
    '..0ffff00ff00ffffffff080110.....',
    '..0ffff00ff00ffffffff00110......',
    '..0fff00ffff00fffffff0110.......',
    '..0fff00000000ffffff0110........',
    '..0fff00ffff00fffff0110.........',
    '..0ff00ffffff00fff01108.........',
    '..0ff00ffffff00ff011008.........',
    '..0ff000ffff000f0770f08.........',
    '..0ffffffffffff070fff08.........',
    '..0fffffffffff00fffff08.........',
    '..0f8888888888088888f08.........',
    '..0ffffffffffffffffff08.........',
    '..0f8888888888888888f08.........',
    '..0ffffffffffffffffff08.........',
    '..0f88888888888888fff08.........',
    '..0ffffffffffffffffff08.........',
    '..0f8888888888888888f08.........',
    '..0ffffffffffffffffff08.........',
    '..0f8888888888888888f08.........',
    '..0ffffffffffffffffff08.........',
    '..0f8888888888fffffff08.........',
    '..0ffffffffffffffffff08.........',
    '..000000000000000000008.........',
    '...88888888888888888888.........',
    '................................',
]


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'src/win16/write.ico'

    for row in ART:
        print('    ' + row)

    mkico.ART = ART
    mkico.write_ico(out, [mkico.image(4), mkico.image(1)])


if __name__ == '__main__':
    main()
