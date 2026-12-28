#!/usr/bin/env python3
"""
mkicon.py - generate the icon bitmaps from the artwork below.

The same arrangement as the font: the icons are drawn here, as ASCII art,
and this turns them into the C array in src/kernel/icon_data.c. Nothing is
extracted from Windows. CLAUDE.md permits icons to differ from the
originals only as much as copyright forces, so these are drawn to the same
idea - a group is a little window with programs in it - without being
copies of the artwork Microsoft shipped.

Icons are 32 by 32 and use the sixteen VGA colours, plus transparent. One
byte per pixel: 0-15 is a colour, 16 is transparent, which is wasteful and
completely irrelevant at 1KB an icon.

Usage: python3 tools/mkicon.py src/kernel/icon_data.c
"""

import sys

ICON_W = 32
ICON_H = 32
TRANSPARENT = 16

# char -> VGA palette index. Lower case is the dark half of the palette,
# upper case the bright half, which keeps the art readable.
PAL = {
    'K': 0,   # black
    'b': 1,   # dark blue
    'g': 2,   # dark green
    'c': 3,   # dark cyan
    'r': 4,   # dark red
    'm': 5,   # dark magenta
    'y': 6,   # brown
    'L': 7,   # light grey
    'D': 8,   # dark grey
    'B': 9,   # blue
    'G': 10,  # green
    'C': 11,  # cyan
    'R': 12,  # red
    'M': 13,  # magenta
    'Y': 14,  # yellow
    'W': 15,  # white
    '.': TRANSPARENT,
}

RGB = [
    (0x00, 0x00, 0x00), (0x00, 0x00, 0x80), (0x00, 0x80, 0x00),
    (0x00, 0x80, 0x80), (0x80, 0x00, 0x00), (0x80, 0x00, 0x80),
    (0x80, 0x80, 0x00), (0xC0, 0xC0, 0xC0), (0x80, 0x80, 0x80),
    (0x00, 0x00, 0xFF), (0x00, 0xFF, 0x00), (0x00, 0xFF, 0xFF),
    (0xFF, 0x00, 0x00), (0xFF, 0x00, 0xFF), (0xFF, 0xFF, 0x00),
    (0xFF, 0xFF, 0xFF),
]

# A program group: a small window with six program items in it. Two rows of
# three, the way a group with a handful of programs in it looked.
GROUP = [
    "................................",
    "................................",
    "................................",
    "................................",
    ".KKKKKKKKKKKKKKKKKKKKKKKKKKKKKK.",
    ".KbbbbbbbbbbbbbbbbbbbbbbbbbbbbK.",
    ".KbbbbbbbbbbbbbbbbbbbbbbbbbbbbK.",
    ".KbbbbbbbbbbbbbbbbbbbbbbbbbbbbK.",
    ".KbbbbbbbbbbbbbbbbbbbbbbbbbbbbK.",
    ".KKKKKKKKKKKKKKKKKKKKKKKKKKKKKK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KWWWKKKKKKWWKKKKKKWWKKKKKKWWWK.",
    ".KWWWKRRRRKWWKGGGGKWWKBBBBKWWWK.",
    ".KWWWKRRRRKWWKGGGGKWWKBBBBKWWWK.",
    ".KWWWKRRRRKWWKGGGGKWWKBBBBKWWWK.",
    ".KWWWKKKKKKWWKKKKKKWWKKKKKKWWWK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KWWWKKKKKKWWKKKKKKWWKKKKKKWWWK.",
    ".KWWWKYYYYKWWKMMMMKWWKCCCCKWWWK.",
    ".KWWWKYYYYKWWKMMMMKWWKCCCCKWWWK.",
    ".KWWWKYYYYKWWKMMMMKWWKCCCCKWWWK.",
    ".KWWWKKKKKKWWKKKKKKWWKKKKKKWWWK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KWWWWWWWWWWWWWWWWWWWWWWWWWWWWK.",
    ".KKKKKKKKKKKKKKKKKKKKKKKKKKKKKK.",
    "................................",
    "................................",
    "................................",
    "................................",
]

# A generic application: a document with a folded corner and some lines of
# writing on it.
APP = [
    "................................",
    "................................",
    "................................",
    "......KKKKKKKKKKKKKKK...........",
    "......KWWWWWWWWWWWWWWKK.........",
    "......KWWWWWWWWWWWWWWKLK........",
    "......KWWWWWWWWWWWWWWKLLK.......",
    "......KWWWWWWWWWWWWWWKLLLK......",
    "......KWWWWWWWWWWWWWWKKKKK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKKKWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKKKWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKWWWWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKKKWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKKKWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKKKWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKWWWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKKKKKKKKWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KWKKKKKKKKKWWWWWWWWK......",
    "......KWWWWWWWWWWWWWWWWWWK......",
    "......KKKKKKKKKKKKKKKKKKKK......",
    "................................",
    "................................",
    "................................",
]

# Help: a closed book with its pages showing down the right and along the
# bottom, and a question mark on the cover. Drawn for 17.10's viewer.
HELP = [
    "................................",
    "................................",
    "................................",
    ".......KKKKKKKKKKKKKKKKKKK......",
    "......KbbbbbbbbbbbbbbbbbbbK.....",
    ".....KbBBBBBBBBBBBBBBBBBBbKK....",
    ".....KbBBBBBBBBBBBBBBBBBBbKWK...",
    ".....KbBBBBBBBYYYYYBBBBBBbKWK...",
    ".....KbBBBBBBYYKKKYYBBBBBbKWK...",
    ".....KbBBBBBYYKBBBKYYBBBBbKWK...",
    ".....KbBBBBBYYKBBBBYYKBBBbKWK...",
    ".....KbBBBBBBKKBBBBYYKBBBbKWK...",
    ".....KbBBBBBBBBBBBYYKBBBBbKWK...",
    ".....KbBBBBBBBBBBYYKBBBBBbKWK...",
    ".....KbBBBBBBBBBYYKBBBBBBbKWK...",
    ".....KbBBBBBBBBBYYKBBBBBBbKWK...",
    ".....KbBBBBBBBBBBKKBBBBBBbKWK...",
    ".....KbBBBBBBBBBBBBBBBBBBbKWK...",
    ".....KbBBBBBBBBBYYBBBBBBBbKWK...",
    ".....KbBBBBBBBBBYYKBBBBBBbKWK...",
    ".....KbBBBBBBBBBBKKBBBBBBbKWK...",
    ".....KbBBBBBBBBBBBBBBBBBBbKWK...",
    ".....KbBBBBBBBBBBBBBBBBBBbKWK...",
    ".....KbBBBBBBBBBBBBBBBBBBbKWK...",
    ".....KbbbbbbbbbbbbbbbbbbbbKWK...",
    ".....KKKKKKKKKKKKKKKKKKKKKKWK...",
    "......KWWWWWWWWWWWWWWWWWWWWLK...",
    ".......KLLLLLLLLLLLLLLLLLLLLK...",
    "........KKKKKKKKKKKKKKKKKKKK....",
    "................................",
    "................................",
    "................................",
]

# The MS-DOS Prompt: a monitor with a prompt on its screen. Drawn for
# 18.1, where the item stopped being a generic program.
DOS = [
    "................................",
    "................................",
    "................................",
    "..KKKKKKKKKKKKKKKKKKKKKKKKKKKK..",
    "..KLLLLLLLLLLLLLLLLLLLLLLLLLLK..",
    "..KLLLLLLLLLLLLLLLLLLLLLLLLLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKWWKKKWKKKWKKKKKKKKKLLK..",
    "..KLLKKWKKKWKWKKKKWKKKKKKKKLLK..",
    "..KLLKKWKKKKKKWKKKKWKKKKKKKLLK..",
    "..KLLKKWKKKWKKKWKKWKKKKKKKKLLK..",
    "..KLLKKKWWKKKKKWKWKKKKWWWKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLKKKKKKKKKKKKKKKKKKKKKKLLK..",
    "..KLLLLLLLLLLLLLLLLLLLLLLLLLLK..",
    "..KLLLLLLLLLLLLLLLLLLLLLLLLLLK..",
    "..KKKKKKKKKKKKKKKKKKKKKKKKKKKK..",
    "............KLLLLLLK............",
    "............KKKKKKKK............",
    "........KLLLLLLLLLLLLLLK........",
    "........KKKKKKKKKKKKKKKK........",
    "................................",
    "................................",
    "................................",
]

# Print Manager: a printer with a page going in and one coming out.
# Drawn for this project when Print Manager was written.
PRINTER = [
    "................................",
    "................................",
    "................................",
    "..........KKKKKKKKKKKK..........",
    "..........KWWWWWWWWWWK..........",
    "..........KWKKKKKKKKWK..........",
    "..........KWWWWWWWWWWK..........",
    "..........KWKKKKKKWWWK..........",
    "..........KWWWWWWWWWWK..........",
    "......KKKKKKKKKKKKKKKKKKKK......",
    ".....KWWWWWWWWWWWWWWWWWWWLK.....",
    "....KWLLLLLLLLLLLLLLLLLLLLDK....",
    "...KWLLLLLLLLLLLLLLLLLLLLLLDK...",
    "...KWLLLLLLLLLLLLLLLLLGGLLLDK...",
    "...KWLLLLLLLLLLLLLLLLLGGLLLDK...",
    "...KWLLLLLLLLLLLLLLLLLLLLLLDK...",
    "...KWLLDDDDDDDDDDDDDDDDDDLLDK...",
    "...KWLLKKKKKKKKKKKKKKKKKKLLDK...",
    "...KWLLLLLLLLLLLLLLLLLLLLLLDK...",
    "...KDDDDDDDDDDDDDDDDDDDDDDDDK...",
    "...KKKKKKKKKKKKKKKKKKKKKKKKKK...",
    "......KWWWWWWWWWWWWWWWWWWWK.....",
    "......KWKKKKKKKKKKKKKKKKWWK.....",
    "......KWWWWWWWWWWWWWWWWWWWK.....",
    "......KWKKKKKKKKKKKWWWWWWWK.....",
    "......KWWWWWWWWWWWWWWWWWWWK.....",
    "......KKKKKKKKKKKKKKKKKKKKK.....",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
]

# The Task List: its own window in miniature - a caption, the list with
# the active program highlighted, and the load graph under it, which is
# what milestone 41 grew the dialog to show.
TASKLIST = [
    "................................",
    "................................",
    "................................",
    "..KKKKKKKKKKKKKKKKKKKKKKKKKKK...",
    "..KbbbbbbbbbbbbbbbbbbbbbbbbbK...",
    "..KbbbbbbbbbbbbbbbbbbbbbbbbbKDD.",
    "..KbbbbbbbbbbbbbbbbbbbbbbbbbKDD.",
    "..KbbbbbbbbbbbbbbbbbbbbbbbbbKDD.",
    "..KKKKKKKKKKKKKKKKKKKKKKKKKKKDD.",
    "..KWWWWWWWWWWWWWWWWWWWWWWWWWKDD.",
    "..KWWKKKKKKKKKKKKKKKKKKKKKWWKDD.",
    "..KWWKbbWWWWWWWWWWWbbbbbbKWWKDD.",
    "..KWWKbbbbbbbbbbbbbbbbbbbKWWKDD.",
    "..KWWKWWWWWWWWWWWWWWWWWWWKWWKDD.",
    "..KWWKWWDDDDDDDDDDWWWWWWWKWWKDD.",
    "..KWWKWWWWWWWWWWWWWWWWWWWKWWKDD.",
    "..KWWKWWDDDDDDDDDDDDDWWWWKWWKDD.",
    "..KWWKKKKKKKKKKKKKKKKKKKKKWWKDD.",
    "..KWWWWWWWWWWWWWWWWWWWWWWWWWKDD.",
    "..KWWKKKKKKKKKKKKKKKKKKKKKWWKDD.",
    "..KWWKWWWWWWWWgWWWWWWWWWWKWWKDD.",
    "..KWWKWWWWgWWgWgWWgWWggWWKWWKDD.",
    "..KWWKLWgWLggWLWggLWgWLgLKWWKDD.",
    "..KWWKggWgWWWWWWWWWgWWWWgKWWKDD.",
    "..KWWKWWWWWWWWWWWWWWWWWWWKWWKDD.",
    "..KWWKKKKKKKKKKKKKKKKKKKKKWWKDD.",
    "..KWWWWWWWWWWWWWWWWWWWWWWWWWKDD.",
    "..KKKKKKKKKKKKKKKKKKKKKKKKKKKDD.",
    "....DDDDDDDDDDDDDDDDDDDDDDDDDDD.",
    "....DDDDDDDDDDDDDDDDDDDDDDDDDDD.",
    "................................",
    "................................",
]

# Network, milestone 46: two computers and the cable between them. Drawn
# for this project; 3.1 had no such program, so there is nothing of
# Microsoft's for it to be like or unlike.
NETWORK = [
    "................................",
    ".KKKKKKKKKKKKKK.................",
    ".KWWWWWWWWWWWLK.................",
    ".KWKKKKKKKKKKDK.................",
    ".KWKCCCCCCCCKDK.................",
    ".KWKCCCCCCCCKDK.................",
    ".KWKCCCCCCCCKDK.................",
    ".KWKCCCCCCCCKDK.................",
    ".KWKCCCCCCCCKDK.................",
    ".KWKKKKKKKKKKDK.................",
    ".KLDDDDDDDDDDDK.................",
    ".KKKKKKKKKKKKKK.................",
    "......KLLK......................",
    "...KKKKKKKKKK...................",
    "...KWLLLLLLDK...................",
    "...KKKKKKKKKK....KKKKKKKKKKKKKK.",
    ".......K.........KWWWWWWWWWWWLK.",
    ".......K.........KWKKKKKKKKKKDK.",
    ".......K.........KWKCCCCCCCCKDK.",
    ".......K.........KWKCCCCCCCCKDK.",
    ".......K.........KWKCCCCCCCCKDK.",
    ".......KKKKKKKKKKKWKCCCCCCCCKDK.",
    ".................KWKCCCCCCCCKDK.",
    ".................KWKKKKKKKKKKDK.",
    ".................KLDDDDDDDDDDDK.",
    ".................KKKKKKKKKKKKKK.",
    "......................KLLK......",
    "...................KKKKKKKKKK...",
    "...................KWLLLLLLDK...",
    "...................KKKKKKKKKK...",
    "................................",
    "................................",
]

ICONS = [('GROUP', GROUP), ('APP', APP), ('HELP', HELP), ('DOS', DOS),
         ('PRINTER', PRINTER), ('TASKLIST', TASKLIST), ('NETWORK', NETWORK)]


def build(name, art):
    if len(art) != ICON_H:
        raise SystemExit('%s: %d rows, need %d' % (name, len(art), ICON_H))

    out = []
    for y, row in enumerate(art):
        if len(row) != ICON_W:
            raise SystemExit('%s row %d: %d columns, need %d'
                             % (name, y, len(row), ICON_W))
        for ch in row:
            if ch not in PAL:
                raise SystemExit('%s row %d: unknown pixel %r' % (name, y, ch))
            out.append(PAL[ch])
    return out


def main():
    dest = sys.argv[1] if len(sys.argv) > 1 else 'src/kernel/icon_data.c'
    built = [(n, build(n, a)) for n, a in ICONS]

    o = []
    o.append('/*')
    o.append(' * icon_data.c - the icon bitmaps.')
    o.append(' *')
    o.append(' * GENERATED by tools/mkicon.py from the artwork in that file. Do not')
    o.append(' * edit the numbers here: redraw the icon there and regenerate.')
    o.append(' *')
    o.append(' * Drawn for this project. Recognisably the same idea as the originals,')
    o.append(' * because that is the point of a carbon copy, but not copies of them.')
    o.append(' */')
    o.append('')
    o.append('#include "icon.h"')
    o.append('')
    o.append('/* The sixteen VGA colours, as device RGB. */')
    o.append('const uint32_t g_icon_palette[16] = {')
    for i in range(0, 16, 4):
        row = ', '.join('0x%02X%02X%02X' % RGB[j] for j in range(i, i + 4))
        o.append('    %s,' % row)
    o.append('};')
    o.append('')
    o.append('/* One byte per pixel: a palette index, or ICON_TRANSPARENT. */')
    o.append('const uint8_t g_icon_bits[ICON_COUNT][ICON_W * ICON_H] = {')
    for name, px in built:
        o.append('    /* %s */ {' % name)
        for y in range(ICON_H):
            row = px[y * ICON_W:(y + 1) * ICON_W]
            o.append('        ' + ', '.join('%2d' % v for v in row) + ',')
        o.append('    },')
    o.append('};')
    o.append('')

    with open(dest, 'w', newline='\n') as f:
        f.write('\n'.join(o))
    print('mkicon: wrote %s, %d icons of %dx%d'
          % (dest, len(built), ICON_W, ICON_H))


if __name__ == '__main__':
    main()
