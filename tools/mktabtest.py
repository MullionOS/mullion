#!/usr/bin/env python3
"""
mktabtest.py - a help page of tables whose numbers are chosen, which
both viewers on this kernel are shown: ours and the real WINHELP.EXE.

    python3 tools/mktabtest.py build/tabtest

writes OUTDIR/tabtest.txt and OUTDIR/TABTEST.HLP. Nothing on the media
says how a table's widths and gaps become pixels; the real viewer
drawing rows whose numbers differ one at a time is what says it, which
is how the margin pictures' ten-pixel gap was measured.

The rows: kind 1 with no gaps, with gaps of 20, with a first gap of its
own, and with RASPHONE.HLP's own numbers; kind 0, whose widths are
shares of 32767, with and without gaps, at a minimum width the window
is wider than and one it is not; indents inside a cell; a cell that has
to wrap; and two paragraphs in one column.

The last rows settle the rest: a column of 32000 shares beside one of
767, whose border lands on the available width to the pixel; a cell
that wraps beside a gap; and a cell with space above and below it,
followed by a plain row.
"""
import os
import subprocess
import sys

SOURCE = r'''title: Table Test
= contents | Tables

Text above the first table.

|| 1 - 100,0 100,0 100,0
|0 AAAA
|1 BBBB
|2 CCCC

|| 1 - 100,20 100,20 100,20
|0 AAAA
|1 BBBB
|2 CCCC

|| 1 - 100,40 100,20 100,20
|0 AAAA
|1 BBBB
|2 CCCC

|| 1 - 237,1 133,11
|0 Create a new entry
|1 Add

|| 0 200 8000,0 8000,0 16767,0
|0 DDDD
|1 EEEE
|2 FFFF

|| 0 200 8000,600 8000,600 16767,600
|0 DDDD
|1 EEEE
|2 FFFF

|| 0 900 8000,0 8000,0 16767,0
|0 GGGG
|1 HHHH
|2 IIII

|| 1 - 150,0 150,0
|0:20,10 Indented twenty half points on the left and ten on the right, to see where a cell's indents are measured from.
|1 short

|| 1 - 120,10 240,10
|0 One
|0 Two, a second paragraph in the same column.
|1 Beside them.

|| 0 200 32000,0 767,0
|0 J
|1 K

|| 1 - 100,20 100,20
|0 Wrapping in a cell of a hundred with a gap of twenty.
|1 Z

|| 1 - 150,0 150,0
|0:0,0,12,18 Above twelve, below eighteen.
|1 Plain

|| 1 - 150,0 150,0
|0 Next row.
|1 Next row.

Text below the last table.
'''


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'build/tabtest'
    os.makedirs(out, exist_ok=True)
    src = os.path.join(out, 'tabtest.txt')
    with open(src, 'w', newline='\n') as f:
        f.write(SOURCE)
    here = os.path.dirname(os.path.abspath(__file__))
    subprocess.check_call([sys.executable, os.path.join(here, 'mkhlp.py'),
                           src, os.path.join(out, 'TABTEST.HLP')])
    return 0


if __name__ == '__main__':
    sys.exit(main())
