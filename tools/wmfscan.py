#!/usr/bin/env python3
"""
wmfscan.py - what is actually inside a Windows metafile.

The 16.14 question asked of a different format. Before a line of the
player in `src/kernel/metafile.c` was written, every file in the
shipped 3.11 distribution was scanned for a metafile and every record
inside one was counted, so that the scope of the player is a fact about
the files rather than a reading of the SDK's list of eighty-odd record
kinds.

**The answer is a finding rather than a table**: 569 files hold TWO
metafiles between them, both in PRINTMAN.EXE and both the same one.
A metafile is something a program MAKES - it is how a picture moved
between programs at runtime, onto the clipboard or into an OLE
container - so almost nothing on an install disk contains one.

Which makes its eighty-eight records worth more rather than less. They
are what a 1993 GDI actually wrote, and with `--dump` they are also
what settled META_EXTTEXTOUT's parameter layout, LOGPEN's and
LOGBRUSH's - see metafile.h, where the rule those records break is
stated.

    python3 tools/wmfscan.py [DIR]           count them across a tree
    python3 tools/wmfscan.py --dump FILE AT  one metafile, record by
                                             record, at a byte offset

A metafile header is:

    WORD  mtType        1 = memory, 2 = disk
    WORD  mtHeaderSize  always 9 words
    WORD  mtVersion     0x0300 for 3.x, 0x0100 for 1.x
    DWORD mtSize        the whole thing, IN WORDS
    WORD  mtNoObjects
    DWORD mtMaxRecord   the largest record, in words
    WORD  mtNoParameters

and each record is a DWORD size in words, a WORD function, then
size - 3 words of parameters. Function 0 ends it.
"""
import collections
import os
import struct
import sys

#
# **THE HIGH BYTE OF A RECORD NUMBER IS HOW MANY WORDS THE CALL
# PUSHED** and the low byte is GDI's own function index, which is why
# these numbers look the way they do: Rectangle takes four words after
# the DC and is 0x041B, SaveDC takes none and is 0x001E.
#
NAMES = {
    0x0000: 'EOF', 0x001E: 'SAVEDC', 0x0035: 'REALIZEPALETTE',
    0x0037: 'SETPALENTRIES', 0x00F7: 'CREATEPALETTE',
    0x00F8: 'CREATEBRUSH',
    0x0102: 'SETBKMODE', 0x0103: 'SETMAPMODE', 0x0104: 'SETROP2',
    0x0105: 'SETRELABS', 0x0106: 'SETPOLYFILLMODE',
    0x0107: 'SETSTRETCHBLTMODE', 0x0108: 'SETTEXTCHAREXTRA',
    0x0127: 'RESTOREDC', 0x012A: 'INVERTREGION', 0x012B: 'PAINTREGION',
    0x012C: 'SELECTCLIPREGION', 0x012D: 'SELECTOBJECT',
    0x012E: 'SETTEXTALIGN', 0x0139: 'RESIZEPALETTE',
    0x0142: 'DIBCREATEPATTERNBRUSH',
    0x01F0: 'DELETEOBJECT', 0x01F9: 'CREATEPATTERNBRUSH',
    0x0201: 'SETBKCOLOR', 0x0209: 'SETTEXTCOLOR',
    0x020A: 'SETTEXTJUSTIFICATION', 0x020B: 'SETWINDOWORG',
    0x020C: 'SETWINDOWEXT', 0x020D: 'SETVIEWPORTORG',
    0x020E: 'SETVIEWPORTEXT', 0x020F: 'OFFSETWINDOWORG',
    0x0211: 'OFFSETVIEWPORTORG', 0x0213: 'LINETO', 0x0214: 'MOVETO',
    0x0220: 'OFFSETCLIPRGN', 0x0228: 'FILLREGION',
    0x0231: 'SETMAPPERFLAGS', 0x0234: 'SELECTPALETTE',
    0x02FA: 'CREATEPENINDIRECT', 0x02FB: 'CREATEFONTINDIRECT',
    0x02FC: 'CREATEBRUSHINDIRECT', 0x02FD: 'CREATEBITMAPINDIRECT',
    0x0324: 'POLYGON', 0x0325: 'POLYLINE',
    0x0410: 'SCALEWINDOWEXT', 0x0412: 'SCALEVIEWPORTEXT',
    0x0415: 'EXCLUDECLIPRECT', 0x0416: 'INTERSECTCLIPRECT',
    0x0418: 'ELLIPSE', 0x0419: 'FLOODFILL', 0x041B: 'RECTANGLE',
    0x041F: 'SETPIXEL', 0x0429: 'FRAMEREGION', 0x0436: 'ANIMATEPALETTE',
    0x0521: 'TEXTOUT', 0x0538: 'POLYPOLYGON',
    0x0548: 'EXTFLOODFILL', 0x061C: 'ROUNDRECT',
    0x061D: 'PATBLT', 0x0626: 'ESCAPE',
    0x06FE: 'CREATEBITMAP', 0x06FF: 'CREATEREGION',
    0x0817: 'ARC', 0x081A: 'PIE', 0x0830: 'CHORD',
    0x0922: 'BITBLT', 0x0940: 'DIBBITBLT',
    0x0A32: 'EXTTEXTOUT', 0x0B23: 'STRETCHBLT', 0x0B41: 'DIBSTRETCHBLT',
    0x0D33: 'SETDIBTODEV', 0x0F43: 'STRETCHDIB',
}


def records(blob, off, end):
    out = []
    while off + 6 <= end:
        size, fn = struct.unpack_from('<IH', blob, off)
        if size < 3 or off + size * 2 > end:
            break
        out.append(fn)
        if fn == 0:
            break
        off += size * 2
    return out


def scan(blob):
    """Every plausible metafile in a blob, as (offset, words, records).

    A header is recognised by its first two words - a type of 1 or 2
    and a header size of nine - and then CONFIRMED by walking the
    records to an EOF that lands exactly where mtSize says. Without
    that second test any pair of bytes in a code segment reads as one.
    """
    found = []
    i = 0
    n = len(blob)
    while i + 18 <= n:
        j = blob.find(b'\x01\x00\x09\x00', i)
        k = blob.find(b'\x02\x00\x09\x00', i)
        if j < 0 and k < 0:
            break
        at = min(x for x in (j, k) if x >= 0)
        i = at + 2
        ver, size = struct.unpack_from('<HI', blob, at + 4)
        if ver not in (0x0100, 0x0300):
            continue
        if size < 9 or at + size * 2 > n:
            continue
        r = records(blob, at + 18, at + size * 2)
        if len(r) >= 2 and r[-1] == 0:
            found.append((at, size, r))
            i = at + size * 2
    return found


def dump(path, at):
    """One metafile, record by record. This is the view that settled
    META_EXTTEXTOUT: `053b 06af 0022 0000` in front of thirty-four
    characters says the third word is the length and not the options."""
    blob = open(path, 'rb').read()
    typ, hs, ver, size, nobj, maxrec, npar = struct.unpack_from(
        '<HHHIHIH', blob, at)
    print('type %d hdr %d ver %04x size %d words nobj %d maxrec %d npar %d'
          % (typ, hs, ver, size, nobj, maxrec, npar))

    off = at + 18
    end = at + size * 2
    n = 0
    while off + 6 <= end:
        rs, fn = struct.unpack_from('<IH', blob, off)
        if rs < 3:
            break
        parms = blob[off + 6: off + rs * 2]
        words = struct.unpack_from('<%dH' % (len(parms) // 2), parms) \
            if len(parms) >= 2 else ()
        print('%4d %-22s %4dw  %s' % (n, NAMES.get(fn, '0x%04X?' % fn),
                                      rs - 3,
                                      ' '.join('%04x' % w for w in words[:14])))
        if fn in (0x0521, 0x0A32, 0x02FB):
            print('        "%s"' % ''.join(
                chr(c) if 32 <= c < 127 else '.' for c in parms))
        n += 1
        if fn == 0:
            break
        off += rs * 2


def main():
    if len(sys.argv) > 1 and sys.argv[1] == '--dump':
        dump(sys.argv[2], int(sys.argv[3], 0))
        return

    root = sys.argv[1] if len(sys.argv) > 1 else '/tmp/w311exp'
    per_file = collections.Counter()
    per_rec = collections.Counter()
    files = 0
    mfs = 0
    for name in sorted(os.listdir(root)):
        p = os.path.join(root, name)
        if not os.path.isfile(p):
            continue
        try:
            blob = open(p, 'rb').read()
        except OSError:
            continue
        files += 1
        got = scan(blob)
        if not got:
            continue
        mfs += len(got)
        seen = set()
        for _, _, r in got:
            for fn in r:
                per_rec[fn] += 1
                seen.add(fn)
        for fn in seen:
            per_file[fn] += 1
        for at, size, r in got:
            print('%-16s at %d, %d words, %d records' %
                  (name, at, size, len(r)))

    print()
    print('%d files read, %d metafiles found' % (files, mfs))
    print()
    print('%-6s %6s %6s  %s' % ('fn', 'uses', 'files', 'record'))
    for fn, n in per_rec.most_common():
        print('0x%04X %6d %6d  %s' % (fn, n, per_file[fn],
                                      NAMES.get(fn, '?')))


if __name__ == '__main__':
    main()
