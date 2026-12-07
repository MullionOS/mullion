#!/usr/bin/env python3
"""
mkavatar.py - Mullion's picture for the GitHub organization, and for
anywhere else the project needs a square mark.

    python3 tools/mkavatar.py OUTDIR

Writes avatar-emblem.png, 480 by 480: the splash screen's own emblem -
the arched window with its mullion and transom, computed by
tools/mksplash.py rather than drawn - scaled up three times with nothing
interpolated, which is how this project shows a 1993 pixel on a modern
panel (see "Scaling on modern panels"), centred on white. A profile
picture is shown at forty pixels as often as at four hundred, so it is
the emblem alone.

Nothing here is Microsoft's: the emblem is computed.
"""

import os
import sys

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mksplash  # noqa: E402

S = 480
EW, EH = 84, 132                    # the emblem at the splash's own size


def palette_image(w, h, fill):
    img = Image.new('P', (w, h), fill)
    flat = []
    for c in mksplash.PAL:
        flat += list(c)
    img.putpalette(flat + [0] * (768 - len(flat)))
    return img


def emblem(scale):
    img = palette_image(EW, EH, mksplash.WHITE)
    mksplash.emblem(img.load(), 0, 0, EW, EH)
    return img.resize((EW * scale, EH * scale), Image.NEAREST), img


def avatar_emblem():
    big, _ = emblem(3)
    out = palette_image(S, S, mksplash.WHITE)
    out.paste(big, ((S - big.width) // 2, (S - big.height) // 2))
    return out


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else '.'
    path = os.path.join(out, 'avatar-emblem.png')
    avatar_emblem().convert('RGB').save(path)
    print('avatar: %s' % path)


if __name__ == '__main__':
    main()
