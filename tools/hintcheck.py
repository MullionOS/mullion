#!/usr/bin/env python3
"""
hintcheck.py - ttfhint.c's hinted outlines against FreeType's.

    python3 tools/hintcheck.py build/hintcheck.txt FONT.TTF

FreeType is the instrument and nothing else: its library is called
through ctypes, as a black box, with the TrueType interpreter set to
version 35 - the classic one, which runs a font's programs as written -
and the load asking for monochrome hinting, which is what GETINFO tells
the font here. Nothing of FreeType is in this tree or read for it; only
its public interface is used, the structures by their documented layout,
and that layout is checked against the font before anything is compared.

Every glyph and size compared point by point in 26.6. A glyph is EXACT
when every coordinate agrees, NEAR when none is more than NEAR_UNITS
apart, and otherwise DIFFERS - which prints the glyph and the worst
point so it can be chased.
"""

import ctypes
import sys
from collections import defaultdict

NEAR_UNITS = 2

FT_LOAD_NO_BITMAP = 0x8
FT_LOAD_NO_AUTOHINT = 0x8000
FT_LOAD_TARGET_MONO = 2 << 16
FT_LOAD_NO_HINTING = 0x2


def freetype():
    lib = ctypes.CDLL("libfreetype.so.6")
    lib.FT_Init_FreeType.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
    lib.FT_New_Face.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_long,
                                ctypes.POINTER(ctypes.c_void_p)]
    lib.FT_Property_Set.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                                    ctypes.c_char_p, ctypes.c_void_p]
    lib.FT_Set_Pixel_Sizes.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_uint]
    lib.FT_Load_Glyph.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int32]
    lib.FT_Get_Glyph.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    lib.FT_Done_Glyph.argtypes = [ctypes.c_void_p]
    return lib


def rd(addr, ctype):
    return ctype.from_address(addr).value


class Face:
    # FT_FaceRec on a 64-bit host: seven longs and pointers, an int, a
    # pointer, an int, a pointer, FT_Generic (two pointers), FT_BBox (four
    # longs), eight shorts, then the glyph slot.
    NUM_GLYPHS = 32
    UNITS_PER_EM = 136
    GLYPH = 152
    # FT_OutlineGlyphRec: FT_GlyphRec (library, class, format, advance)
    # is 40 bytes, then FT_Outline: n_contours, n_points, points, tags,
    # contours.
    OUTLINE = 40

    def __init__(self, ft, path):
        self.ft = ft
        self.lib = ctypes.c_void_p()
        if ft.FT_Init_FreeType(ctypes.byref(self.lib)):
            raise SystemExit("FT_Init_FreeType failed")
        v = ctypes.c_uint(35)
        if ft.FT_Property_Set(self.lib, b"truetype", b"interpreter-version",
                              ctypes.byref(v)):
            raise SystemExit("cannot select interpreter version 35")
        self.face = ctypes.c_void_p()
        if ft.FT_New_Face(self.lib, path.encode(), 0, ctypes.byref(self.face)):
            raise SystemExit("FT_New_Face failed on " + path)

    def num_glyphs(self):
        return rd(self.face.value + self.NUM_GLYPHS, ctypes.c_long)

    def upem(self):
        return rd(self.face.value + self.UNITS_PER_EM, ctypes.c_ushort)

    def load(self, gid, ppem, hinted=True):
        ft = self.ft
        if ft.FT_Set_Pixel_Sizes(self.face, 0, ppem):
            return None
        flags = FT_LOAD_NO_BITMAP | FT_LOAD_NO_AUTOHINT
        flags |= FT_LOAD_TARGET_MONO if hinted else FT_LOAD_NO_HINTING
        if ft.FT_Load_Glyph(self.face, gid, flags):
            return None
        slot = rd(self.face.value + self.GLYPH, ctypes.c_void_p)
        g = ctypes.c_void_p()
        if ft.FT_Get_Glyph(slot, ctypes.byref(g)):
            return None
        o = g.value + self.OUTLINE
        n = rd(o + 2, ctypes.c_short)
        pts = rd(o + 8, ctypes.c_void_p)
        tags = rd(o + 16, ctypes.c_void_p)
        out = []
        for i in range(n):
            x = rd(pts + 16 * i, ctypes.c_long)
            y = rd(pts + 16 * i + 8, ctypes.c_long)
            on = rd(tags + i, ctypes.c_ubyte) & 1
            out.append((x, y, on))
        ft.FT_Done_Glyph(g)
        return out


def main():
    ours_path, font = sys.argv[1], sys.argv[2]
    ft = freetype()
    face = Face(ft, font)

    # The layout check: the face's own numbers, and an unhinted glyph
    # whose points must be its font units scaled.
    from fontTools.ttLib import TTFont
    tt = TTFont(font)
    if face.num_glyphs() != tt["maxp"].numGlyphs or face.upem() != tt["head"].unitsPerEm:
        raise SystemExit("FreeType's structures are not where this expects them")
    order = tt.getGlyphOrder()
    gid = order.index("H") if "H" in order else 1
    coords = tt["glyf"][order[gid]].getCoordinates(tt["glyf"])[0]
    un = face.load(gid, 64, hinted=False)
    upem = tt["head"].unitsPerEm
    if un is None or len(un) != len(coords) or any(
            abs(p[0] - x * 64 * 64 / upem) > 1 for p, (x, y) in zip(un, coords)):
        raise SystemExit("an unhinted glyph does not read back as its own points")

    stats = defaultdict(lambda: [0, 0, 0, 0])      # ppem: exact near differs refused
    worst = []
    for line in open(ours_path):
        f = line.split()
        if not f:
            continue
        g, ppem = int(f[1]), int(f[2])
        ref = face.load(g, ppem)
        if f[0] == "F":
            stats[ppem][3] += 1
            continue
        ours = [tuple(int(v) for v in p.split(",")) for p in f[4:]]
        if ref is None or len(ref) != len(ours):
            stats[ppem][2] += 1
            worst.append((10 ** 6, g, ppem, "point count %d against %d" %
                          (len(ours), -1 if ref is None else len(ref))))
            continue
        d, at = 0, -1
        for i, (a, b) in enumerate(zip(ours, ref)):
            e = max(abs(a[0] - b[0]), abs(a[1] - b[1]))
            if e > d:
                d, at = e, i
        if d == 0:
            stats[ppem][0] += 1
        elif d <= NEAR_UNITS:
            stats[ppem][1] += 1
        else:
            stats[ppem][2] += 1
            worst.append((d, g, ppem, "point %d: ours %s, FreeType %s" %
                          (at, ours[at][:2], ref[at][:2])))

    total = [0, 0, 0, 0]
    for ppem in sorted(stats):
        s = stats[ppem]
        print("%3d ppem: %5d exact, %4d near, %4d differ, %3d refused" %
              (ppem, s[0], s[1], s[2], s[3]))
        total = [a + b for a, b in zip(total, s)]
    print("all:      %5d exact, %4d near, %4d differ, %3d refused" % tuple(total))
    worst.sort(reverse=True)
    for d, g, ppem, what in worst[:15]:
        print("  glyph %d (%s) at %d ppem, %d units out: %s" %
              (g, order[g], ppem, d, what))
    return 0 if total[2] == 0 and total[3] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
