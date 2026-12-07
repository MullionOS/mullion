#!/usr/bin/env python3
"""
icoscan.py - what is actually inside an icon, and how many kinds there are.

The 16.14 question asked of the one resource type 16.14 left out. That
milestone wrote a reader for the DIB inside an RT_ICON and said what was
still missing: "an HICON that is an object rather than an index into a
two-entry table". This is the measurement that sizes the rest of it.

**AN ICON IS TWO RESOURCES, NOT ONE**, which is the whole reason
LoadIcon could not simply call the DIB reader. RT_GROUP_ICON is a
DIRECTORY - a list of sizes and depths, each naming an RT_ICON resource
by id - and the program names the group. Picking one entry out of that
list is what LoadIcon does, and a reader that went straight to RT_ICON
would have to guess which of them the program meant.

    RT_GROUP_ICON            RT_GROUP_CURSOR
      WORD reserved, 0         the same header
      WORD type, 1             type 2
      WORD count               count
      count x 14 bytes:      count x 14 bytes:
        BYTE  width             WORD width
        BYTE  height            WORD height    <- DOUBLE, like the DIB
        BYTE  colours           WORD planes
        BYTE  reserved          WORD bits
        WORD  planes            DWORD bytes
        WORD  bits              WORD id
        DWORD bytes
        WORD  id

**AND THE TWO DIRECTORY ENTRIES ARE DIFFERENT SHAPES FOR THE SAME
FOURTEEN BYTES**, which is the trap: a cursor's width and height are
words where an icon's are bytes, so a reader that uses one layout for
both gets a cursor whose height is its own width times 256.

**A CURSOR'S RESOURCE HAS TWO WORDS IN FRONT OF THE DIB** - the hotspot
- and an icon's does not. Handing a cursor to the icon path reads the
hotspot as the first four bytes of a BITMAPINFOHEADER, which is a header
size of 0 or 1 and a refusal rather than a picture; handing an icon to
the cursor path draws it two pixels off and loses the bottom two rows.

    python3 tools/icoscan.py [DIR]
"""
import collections
import os
import struct
import sys

RT_CURSOR = 1
RT_BITMAP = 2
RT_ICON = 3
RT_GROUP_CURSOR = 12
RT_GROUP_ICON = 14


def ne_resources(blob):
    """Every resource in an NE, as (type, id, offset, length).

    The same walk `neres.c` does, kept here rather than shelled out to
    nedump because what this measures is the CONTENT and nedump prints
    the table.
    """
    if len(blob) < 0x40 or blob[:2] != b'MZ':
        return []
    ne = struct.unpack_from('<H', blob, 0x3C)[0]
    if ne + 0x40 > len(blob) or blob[ne:ne + 2] != b'NE':
        return []

    rt = ne + struct.unpack_from('<H', blob, ne + 0x24)[0]
    rn = ne + struct.unpack_from('<H', blob, ne + 0x26)[0]
    if rt >= rn or rt + 2 > len(blob):
        return []

    shift = struct.unpack_from('<H', blob, rt)[0]
    at = rt + 2
    out = []
    while at + 8 <= len(blob):
        tid, count = struct.unpack_from('<HH', blob, at)
        if tid == 0:
            break
        at += 8
        for _ in range(count):
            if at + 12 > len(blob):
                return out
            off, ln, _flags, rid = struct.unpack_from('<HHHH', blob, at)
            at += 12
            out.append((tid & 0x7FFF if tid & 0x8000 else None,
                        rid & 0x7FFF if rid & 0x8000 else None,
                        off << shift, ln << shift))
    return out


def inverting(blob, roff, rlen):
    """How many pixels of one RT_ICON are the THIRD state.

    Mask set with a non-zero colour, which flips what is underneath -
    the state a reader is most likely to fold into "transparent",
    because folding it in leaves almost every icon in the distribution
    looking exactly right.
    """
    if roff + 40 > len(blob):
        return 0
    hsize, w, h, planes, bits = struct.unpack_from('<IiiHH', blob, roff)
    if hsize != 40 or h < 2 or h % 2 or bits not in (1, 4, 8):
        return 0
    h //= 2
    ncol = 1 << bits
    stride = ((w * bits + 31) // 32) * 4
    mstride = ((w + 31) // 32) * 4
    cbase = roff + 40 + ncol * 4
    mbase = cbase + stride * h
    if mbase + mstride * h > roff + rlen:
        return 0

    n = 0
    for y in range(h):
        crow = cbase + stride * y
        mrow = mbase + mstride * y
        for x in range(w):
            if not (blob[mrow + (x >> 3)] >> (7 - (x & 7))) & 1:
                continue
            if bits == 4:
                b = blob[crow + (x >> 1)]
                v = (b >> 4) if not x & 1 else (b & 0x0F)
            elif bits == 1:
                v = (blob[crow + (x >> 3)] >> (7 - (x & 7))) & 1
            else:
                v = blob[crow + x]
            if v:
                n += 1
    return n


def scan(path, tally):
    try:
        blob = open(path, 'rb').read()
    except OSError:
        return
    res = ne_resources(blob)
    if not res:
        return

    byid = {}
    for tid, rid, off, ln in res:
        if tid is not None and rid is not None:
            byid[(tid, rid)] = (off, ln)

    for tid, rid, off, ln in res:
        if tid not in (RT_GROUP_ICON, RT_GROUP_CURSOR):
            continue
        if off + 6 > len(blob):
            continue
        _r, kind, n = struct.unpack_from('<HHH', blob, off)
        tally['groups'] += 1
        tally['entries_per'][n] += 1
        if kind not in (1, 2):
            tally['bad_kind'] += 1
        depths = []

        for i in range(n):
            e = off + 6 + i * 14
            if e + 14 > len(blob):
                break
            if tid == RT_GROUP_ICON:
                w, h, cols, _res2, planes, bits, nbytes, nid = \
                    struct.unpack_from('<BBBBHHIH', blob, e)
                w = w or 256
                h = h or 256
            else:
                w, h, planes, bits, nbytes, nid = \
                    struct.unpack_from('<HHHHIH', blob, e)
                cols = 0
                h //= 2            # a cursor directory stores double

            tally['size'][(w, h)] += 1
            tally['bits'][bits] += 1
            tally['planes'][planes] += 1
            depths.append(bits)

            want = RT_ICON if tid == RT_GROUP_ICON else RT_CURSOR
            hit = byid.get((want, nid))
            if not hit:
                tally['dangling'] += 1
                continue
            roff, rlen = hit
            tally['found'] += 1
            if rlen < nbytes:
                tally['short'] += 1

            # What the resource itself begins with. A cursor has the
            # hotspot in front of the header and an icon does not, so
            # the header size lands four bytes later.
            hdr = roff + (4 if want == RT_CURSOR else 0)
            if hdr + 4 <= len(blob):
                hsize = struct.unpack_from('<I', blob, hdr)[0]
                tally['hdrsize'][hsize] += 1
            if want == RT_CURSOR and roff + 4 <= len(blob):
                hx, hy = struct.unpack_from('<HH', blob, roff)
                tally['hotspot'][(hx, hy)] += 1

            if want == RT_ICON:
                tally['images'] += 1
                n_inv = inverting(blob, roff, rlen)
                if n_inv:
                    tally['invert'] += 1
                    tally['invert_where'][os.path.basename(path)] += 1

        # **THE ORDER THE ENTRIES COME IN IS NOT A RULE**, which is the
        # one thing about a directory a chooser can be tempted to lean
        # on. Both orders are present, so "take the first" and "take
        # the last" are each wrong on about half the distribution.
        tally['depths'][tuple(depths)] += 1


def cursor_ink(blob, roff, rlen):
    """(w, h, hotspot, ink box, counts, row profile) for one RT_CURSOR.

    What a cursor DRAWS, as against how big its cell is - which are
    different numbers and were conflated for five years: every cursor in
    the distribution is 32x32, and the ink inside that is between 7x17
    and 24x24.

    **THE ROW PROFILE IS WHAT IDENTIFIES A SHAPE WITHOUT READING IT**,
    which is what decision 9 needs. Knowing WHICH cursor a resource is,
    so that the right thing can be recreated, is not the same as reading
    the artwork: wide-narrow-wide is an hourglass, head-shaft-head is a
    double arrow, serif-stem-serif is an I-beam, and one row of nineteen
    among rows of one is a cross.

    A cursor resource is two words of hotspot and then a DIB of DOUBLED
    height, the colour plane with the AND mask under it. Mask 0 is
    opaque; mask 1 with a non-zero colour is the third state, INVERT.
    """
    if roff + 4 + 40 > len(blob):
        return None
    hx, hy = struct.unpack_from('<HH', blob, roff)
    p = roff + 4
    hsize, w, h, planes, bits = struct.unpack_from('<IiiHH', blob, p)
    if hsize != 40 or h < 2 or h % 2 or bits != 1:
        return None
    h //= 2
    stride = ((w * bits + 31) // 32) * 4
    mstride = ((w + 31) // 32) * 4
    cbase = p + 40 + (1 << bits) * 4
    mbase = cbase + stride * h
    if mbase + mstride * h > roff + rlen:
        return None

    black = white = inv = 0
    x0, y0, x1, y1 = w, h, -1, -1
    prof = [0] * h
    for y in range(h):
        crow = cbase + stride * y
        mrow = mbase + mstride * y
        for x in range(w):
            m = (blob[mrow + (x >> 3)] >> (7 - (x & 7))) & 1
            c = (blob[crow + (x >> 3)] >> (7 - (x & 7))) & 1
            if m and not c:
                continue                      # transparent
            if not m:
                if c: white += 1
                else: black += 1
            else:
                inv += 1
            ty = h - 1 - y                    # rows run bottom to top
            prof[ty] += 1
            x0 = min(x0, x); x1 = max(x1, x)
            y0 = min(y0, ty); y1 = max(y1, ty)

    if x1 < 0:
        return (w, h, (hx, hy), None, (0, 0, 0), prof)
    return (w, h, (hx, hy), (x0, y0, x1, y1), (black, white, inv), prof)


def cursors(path):
    """Every cursor in one file, measured.

    **THE PREDEFINED ELEVEN ARE THE DISPLAY DRIVER'S, NOT USER'S**, which
    16.47 found with this: USER.EXE carries two cursors and VGA.DRV and
    five of its siblings carry eleven each - exactly the number of IDC_
    constants the vendor's own header declares. A cursor was device
    dependent, so the shapes shipped with the device.
    """
    blob = open(path, 'rb').read()
    cur = [r for r in ne_resources(blob) if r[0] == RT_CURSOR]
    print('%s: %d RT_CURSOR' % (os.path.basename(path), len(cur)))
    print('  %-6s %-7s %-8s %-14s %-6s %s'
          % ('id', 'cell', 'hotspot', 'ink box', 'ink', 'black/white/invert'))
    for _t, rid, off, ln in sorted(cur, key=lambda r: str(r[1])):
        got = cursor_ink(blob, off, ln)
        if not got:
            print('  %-6s (not a one-bit cursor)' % rid)
            continue
        w, h, hs, box, counts, prof = got
        if box is None:
            print('  %-6s %dx%-4d (%d,%d)  empty' % (rid, w, h, hs[0], hs[1]))
            continue
        print('  %-6s %dx%-4d (%2d,%2d)   %2d,%2d..%2d,%2d  %2dx%-2d  %d/%d/%d'
              % (rid, w, h, hs[0], hs[1], box[0], box[1], box[2], box[3],
                 box[2] - box[0] + 1, box[3] - box[1] + 1,
                 counts[0], counts[1], counts[2]))
        print('         profile %s'
              % ' '.join(str(n) for n in prof[box[1]:box[3] + 1]))


def bitmap_ink(blob, off, rlen):
    """The ink box and the per-row ink count of one RT_BITMAP.

    **THE BACKGROUND IS THE COMMONEST COLOUR**, which is not a guess so
    much as the only thing a bitmap with no mask can offer: an icon and a
    cursor say which pixels are theirs and a plain bitmap does not. For
    the predefined set that is right by construction, because every one
    of them is a glyph on a field of button face or white.

    This answers the 16.47 question for the other resource type: what a
    bitmap DRAWS as, rather than how big its cell is. The profile is what
    says which of the thirty-four a resource is without reading the
    artwork - an up arrow's row counts grow and a down arrow's shrink,
    and the ink box says where in the cell the glyph sits, which is what
    has to be reproduced.
    """
    if off + 12 > len(blob):
        return None
    hsize, = struct.unpack_from('<I', blob, off)
    if hsize == 12:
        w, h, planes, bits = struct.unpack_from('<hhHH', blob, off + 4)
        pal, psz = (1 << bits) if bits <= 8 else 0, 3
    elif hsize == 40:
        _, w, h, planes, bits = struct.unpack_from('<IiiHH', blob, off)
        pal, psz = (1 << bits) if bits <= 8 else 0, 4
    else:
        return None
    if bits not in (1, 4, 8) or w <= 0 or h <= 0 or planes != 1:
        return None

    stride = ((w * bits + 31) // 32) * 4
    base = off + hsize + pal * psz
    if base + stride * h > off + rlen or base + stride * h > len(blob):
        return None

    def px(x, y):
        o = base + stride * y
        if bits == 1:
            return (blob[o + (x >> 3)] >> (7 - (x & 7))) & 1
        if bits == 4:
            b = blob[o + (x >> 1)]
            return (b >> 4) if not (x & 1) else (b & 0x0F)
        return blob[o + x]

    hist = collections.Counter(px(x, y) for y in range(h) for x in range(w))
    back = hist.most_common(1)[0][0]

    # The DARKEST index present, which for a VGA palette is 0 and is what
    # a glyph is drawn in. It is tracked separately because **a
    # predefined arrow is a whole BUTTON rather than a glyph** - bevel,
    # face and all - so the ink of the one is the frame of the other, and
    # a single profile is dominated by the border.
    ink = min(hist)
    prof, cols = [0] * h, [0] * w
    gprof, gcols = [0] * h, [0] * w
    x0, y0, x1, y1 = w, h, -1, -1
    gx0, gy0, gx1, gy1 = w, h, -1, -1
    for y in range(h):
        ty = h - 1 - y                        # rows run bottom to top
        for x in range(w):
            c = px(x, y)
            if c == ink and ink != back:
                gprof[ty] += 1
                gcols[x] += 1
                gx0 = min(gx0, x); gx1 = max(gx1, x)
                gy0 = min(gy0, ty); gy1 = max(gy1, ty)
            if c == back:
                continue
            prof[ty] += 1
            cols[x] += 1
            x0 = min(x0, x); x1 = max(x1, x)
            y0 = min(y0, ty); y1 = max(y1, ty)
    box = None if x1 < 0 else (x0, y0, x1, y1)
    gbox = None if gx1 < 0 else (gx0, gy0, gx1, gy1)
    return (w, h, bits, hsize, back, len(hist), box, prof, cols,
            ink, gbox, gprof, gcols)


def bitmaps(path):
    """Every RT_BITMAP in one file, with its size and what it draws.

    16.30 left the predefined bitmaps as a refusal with a number
    attached, because "what is missing is the SIZE each of those bitmaps
    is, which a program is entitled to blit at and which no capture on
    hand settles". They are the display driver's too: 34 of them,
    numbered contiguously, and the vendor's header names exactly 34 ids
    in that range.

    16.47 measured the sizes and left the shapes; the ink box and the
    profile below are the shapes, on the terms the cursor profiles are -
    enough to say which glyph a resource is and how big it is, which is
    what decision 9 needs in order to recreate the right one.
    """
    blob = open(path, 'rb').read()
    res = [r for r in ne_resources(blob) if r[0] == RT_BITMAP]
    print('%s: %d RT_BITMAP' % (os.path.basename(path), len(res)))
    for _t, rid, off, ln in sorted(res, key=lambda r: str(r[1])):
        if off + 40 > len(blob):
            print('  %-8s (short)' % rid)
            continue
        hsize, w, h, planes, bits = struct.unpack_from('<IiiHH', blob, off)
        if hsize == 12:
            # The twelve-byte BITMAPCOREHEADER, which 16.14 measured as
            # almost half of the distribution's bitmaps.
            w, h, planes, bits = struct.unpack_from('<hhHH', blob, off + 4)
        print('  %-8s %3dx%-3d  %d bpp  %d planes  header %d  %d bytes'
              % (rid, w, h, bits, planes, hsize, ln))
        got = bitmap_ink(blob, off, ln)
        if not got:
            continue
        (_, _, _, _, back, ncol, box, prof, cols,
         ink, gbox, gprof, gcols) = got
        if box is None:
            print('           one colour throughout')
            continue
        print('           %d colours, background %d, ink %2d,%2d..%2d,%2d'
              '  %dx%d' % (ncol, back, box[0], box[1], box[2], box[3],
                           box[2] - box[0] + 1, box[3] - box[1] + 1))
        print('           rows %s'
              % ' '.join(str(n) for n in prof[box[1]:box[3] + 1]))
        print('           cols %s'
              % ' '.join(str(n) for n in cols[box[0]:box[2] + 1]))
        if gbox:
            print('           colour %d (darkest) %2d,%2d..%2d,%2d  %dx%d'
                  % (ink, gbox[0], gbox[1], gbox[2], gbox[3],
                     gbox[2] - gbox[0] + 1, gbox[3] - gbox[1] + 1))
            print('           rows %s'
                  % ' '.join(str(n) for n in gprof[gbox[1]:gbox[3] + 1]))
            print('           cols %s'
                  % ' '.join(str(n) for n in gcols[gbox[0]:gbox[2] + 1]))


def main():
    if len(sys.argv) > 2 and sys.argv[1] == '--cursors':
        for p in sys.argv[2:]:
            cursors(p)
        return
    if len(sys.argv) > 2 and sys.argv[1] == '--bitmaps':
        for p in sys.argv[2:]:
            bitmaps(p)
        return

    root = sys.argv[1] if len(sys.argv) > 1 else '/tmp/w311exp'
    tally = {
        'groups': 0, 'found': 0, 'dangling': 0, 'short': 0, 'bad_kind': 0,
        'entries_per': collections.Counter(),
        'size': collections.Counter(),
        'bits': collections.Counter(),
        'planes': collections.Counter(),
        'hdrsize': collections.Counter(),
        'hotspot': collections.Counter(),
        'depths': collections.Counter(),
        'invert': 0, 'images': 0,
        'invert_where': collections.Counter(),
    }
    files = 0
    for name in sorted(os.listdir(root)):
        p = os.path.join(root, name)
        if not os.path.isfile(p):
            continue
        files += 1
        scan(p, tally)

    print('%d files read' % files)
    print('%d icon and cursor DIRECTORIES, naming %d resources'
          % (tally['groups'], tally['found'] + tally['dangling']))
    print('  %d resolve, %d dangle, %d shorter than the directory says, '
          '%d with a type that is neither' %
          (tally['found'], tally['dangling'], tally['short'],
           tally['bad_kind']))

    for what in ('entries_per', 'size', 'bits', 'planes', 'hdrsize'):
        print()
        print('%s:' % what)
        for k, v in tally[what].most_common(12):
            print('  %-14s %d' % (k, v))

    print()
    print('the DEPTHS a directory offers, in the order it lists them:')
    for k, v in tally['depths'].most_common(12):
        print('  %-14s %d' % (','.join(str(d) for d in k), v))

    print()
    print('%d of %d icon images have INVERT pixels, in:'
          % (tally['invert'], tally['images']))
    for k, v in tally['invert_where'].most_common(8):
        print('  %-14s %d' % (k, v))

    print()
    print('cursor hotspots, most common:')
    for k, v in tally['hotspot'].most_common(6):
        print('  %-14s %d' % (str(k), v))


if __name__ == '__main__':
    main()
