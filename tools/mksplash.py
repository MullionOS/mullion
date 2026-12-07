#!/usr/bin/env python3
"""
mksplash.py - the boot splash, as artwork generated into C.

    python3 tools/mksplash.py src/kernel/splash_data.c [preview.png]

The screen the kernel shows from the moment it has a framebuffer until
Program Manager is up: Mullion's emblem and wordmark, centred on white,
with a progress groove under them - in the spirit of the logo screen 3.1
showed while it loaded, and in its sixteen colours. Nothing here is
Microsoft's (decision 9): the emblem is computed and the lettering is
rendered from Liberation, which fonts/LICENSE-Liberation.txt permits.

  - THE EMBLEM IS A MULLIONED WINDOW, COMPUTED: a navy frame, a mullion
    and a transom dividing it into four panes, and each pane a sky
    dithered between blue and cyan the way a 16-colour screen made a
    gradient - an ordered 4x4 Bayer matrix, so it is formulaic rather than
    typed, on the terms mkclockico.py set for a clock face.
  - THE LETTERING IS LIBERATION, BILEVEL, because 3.1 drew TrueType in
    black and white (see "A font we are allowed to ship"), and a renderer
    rather than hand-typed rows because a 72-pixel wordmark is a hundred
    rows nobody could check by eye.
  - THE GROOVE IS DRAWN HERE AND FILLED BY THE KERNEL: its rectangle is
    in the generated header, so splash.c knows where progress goes.

The picture is 640 by 480 of palette indices, run-length coded into
(count, index) pairs because most of it is white; splash.c decodes it once
and scales it with fb_panel_blit8, which is what the DOS paths use.
"""

import sys
from PIL import Image, ImageDraw, ImageFont

W, H = 640, 480

# The VGA palette, in the order this kernel's own sixteen are.
PAL = [
    (0x00, 0x00, 0x00), (0x80, 0x00, 0x00), (0x00, 0x80, 0x00), (0x80, 0x80, 0x00),
    (0x00, 0x00, 0x80), (0x80, 0x00, 0x80), (0x00, 0x80, 0x80), (0xC0, 0xC0, 0xC0),
    (0x80, 0x80, 0x80), (0xFF, 0x00, 0x00), (0x00, 0xFF, 0x00), (0xFF, 0xFF, 0x00),
    (0x00, 0x00, 0xFF), (0xFF, 0x00, 0xFF), (0x00, 0xFF, 0xFF), (0xFF, 0xFF, 0xFF),
]
BLACK, NAVY, GREY, DKGREY, BLUE, CYAN, WHITE = 0, 4, 7, 8, 12, 14, 15

BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]

FONTS = 'fonts/'


def emblem(px, x0, y0, w, h):
    """
    A tall arched window divided by one mullion - the form the word names,
    and deliberately NOT four square panes, which is a mark Microsoft uses.
    A stone frame in two greys with a black edge, a mullion down the middle
    and a transom across it, and each light a sky dithered from cyan above
    to blue below.
    """
    r = w / 2.0                                 # the arch is a half circle
    cx = (w - 1) / 2.0
    frame, bar = 7, 5
    tr = h * 0.62                               # the transom's height

    def inside(x, y, inset):
        """Within the arched outline shrunk by `inset`."""
        if x < inset or x > w - 1 - inset or y > h - 1 - inset:
            return False
        if y >= r:
            return True
        dx, dy = x - cx, y - r
        return dx * dx + dy * dy <= (r - inset) ** 2

    for y in range(h):
        for x in range(w):
            if not inside(x, y, 0):
                continue
            if not inside(x, y, 1):
                c = BLACK
            elif not inside(x, y, frame - 1):
                c = GREY if (x < cx and y > 4) else DKGREY
            elif not inside(x, y, frame):
                c = BLACK
            elif abs(x - cx) <= bar / 2.0 or abs(y - tr) <= bar / 2.0:
                c = DKGREY if x > cx + 1 else GREY
            else:
                t = int(max(0, min(15, (y - frame) * 16 // (h - 2 * frame))))
                c = BLUE if t > BAYER[y & 3][x & 3] else CYAN
            px[x0 + x, y0 + y] = c


def text(img, xy, s, path, size, colour, anchor='la'):
    d = ImageDraw.Draw(img)
    d.fontmode = '1'                            # bilevel, as 3.1 drew TrueType
    f = ImageFont.truetype(FONTS + path, size)
    d.text(xy, s, fill=colour, font=f, anchor=anchor)
    return d.textbbox(xy, s, font=f, anchor=anchor)


def build():
    img = Image.new('P', (W, H), WHITE)
    flat = []
    for c in PAL:
        flat += list(c)
    img.putpalette(flat + [0] * (768 - len(flat)))
    px = img.load()

    # Emblem and wordmark side by side, centred as a pair.
    ew, eh = 84, 132
    f = ImageFont.truetype(FONTS + 'LiberationSerif-Bold.ttf', 80)
    fv = ImageFont.truetype(FONTS + 'LiberationSerif-Bold.ttf', 40)
    probe = ImageDraw.Draw(img)
    ww = probe.textlength('Mullion', font=f)
    vw = probe.textlength('3.x', font=fv)
    gap = 30
    total = ew + gap + ww + 12 + vw
    x0 = int((W - total) // 2)
    top = 120
    emblem(px, x0, top, ew, eh)
    base = top + eh - 22                        # the wordmark's baseline
    b = text(img, (x0 + ew + gap, base), 'Mullion', 'LiberationSerif-Bold.ttf', 80,
             BLACK, 'ls')
    text(img, (b[2] + 12, base), '3.x', 'LiberationSerif-Bold.ttf', 40, NAVY, 'ls')

    text(img, (W // 2, top + eh + 34),
         '16-bit applications, natively, on a 64-bit kernel',
         'LiberationSans-Regular.ttf', 16, DKGREY, 'ma')

    # The groove: black above and left, white below and right, grey inside.
    gx0, gy0, gx1, gy1 = 170, 340, 470, 356
    d = ImageDraw.Draw(img)
    d.rectangle([gx0, gy0, gx1, gy1], fill=GREY)
    d.line([gx0, gy0, gx1, gy0], fill=DKGREY)
    d.line([gx0, gy0, gx0, gy1], fill=DKGREY)
    d.line([gx0, gy1, gx1, gy1], fill=WHITE)
    d.line([gx1, gy0, gx1, gy1], fill=WHITE)
    d.rectangle([gx0 + 1, gy0 + 1, gx1 - 1, gy1 - 1], outline=BLACK)

    text(img, (W // 2, 446), 'A clean-room project. It contains no Microsoft code or artwork.',
         'LiberationSans-Regular.ttf', 11, DKGREY, 'ma')
    return img, (gx0 + 2, gy0 + 2, gx1 - 2, gy1 - 2)


def rle(data):
    out = []
    i = 0
    while i < len(data):
        v = data[i]
        n = 1
        while i + n < len(data) and data[i + n] == v and n < 255:
            n += 1
        out += [n, v]
        i += n
    return out


def main():
    if len(sys.argv) < 2:
        sys.exit('usage: mksplash.py OUT.c [preview.png]')
    img, bar = build()
    data = list(img.tobytes())
    enc = rle(data)
    with open(sys.argv[1], 'w', newline='\n') as f:
        f.write('/*\n * splash_data.c - GENERATED by tools/mksplash.py, do not hand-edit.\n'
                ' *\n * The boot splash: %d by %d palette indices, run-length coded as\n'
                ' * (count, index) pairs, %d bytes for %d pixels.\n */\n\n'
                % (W, H, len(enc), W * H))
        f.write('#include "splash.h"\n\n')
        f.write('const uint32_t splash_w = %d, splash_h = %d;\n' % (W, H))
        f.write('const uint32_t splash_bar[4] = { %d, %d, %d, %d };\n' % bar)
        f.write('const uint32_t splash_pal[16] = {\n')
        for i in range(0, 16, 4):
            f.write('    ' + ', '.join('0x%06x' % (r << 16 | g << 8 | b)
                                      for r, g, b in PAL[i:i + 4]) + ',\n')
        f.write('};\n')
        f.write('const uint32_t splash_rle_len = %d;\n' % len(enc))
        f.write('const uint8_t splash_rle[] = {\n')
        for i in range(0, len(enc), 16):
            f.write('    ' + ', '.join('%d' % v for v in enc[i:i + 16]) + ',\n')
        f.write('};\n')
    if len(sys.argv) > 2:
        img.convert('RGB').resize((W * 2, H * 2), Image.NEAREST).save(sys.argv[2])
    print('splash: %dx%d, %d bytes of runs' % (W, H, len(enc)))


if __name__ == '__main__':
    main()
