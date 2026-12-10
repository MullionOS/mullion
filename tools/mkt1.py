"""mkt1.py - a small Type 1 font of this project's own, for t1.c's boot check.

    python3 tools/mkt1.py src/kernel/t1test_gen.c

Adobe's fonts cannot be in this tree, so the boot checks src/kernel/t1.c
against a font written here, whose every outline is arithmetic: a square,
a circle of four cubics, a flex, a hint replacement through OtherSubr 3,
a `div`, a multiple master blend through OtherSubr 14, and an accented
letter built by `seac`. Written in the binary .PFB form ATM installed,
encrypted the way the format says - eexec with 55665 and four leading
bytes, each charstring with 4330 and lenIV bytes.

tools/t1check.sh is the other half: t1.c against fontTools, on real fonts.
"""
import sys

OPS = {'hstem': [1], 'vstem': [3], 'vmoveto': [4], 'rlineto': [5],
       'hlineto': [6], 'vlineto': [7], 'rrcurveto': [8], 'closepath': [9],
       'callsubr': [10], 'return': [11], 'hsbw': [13], 'endchar': [14],
       'rmoveto': [21], 'hmoveto': [22], 'seac': [12, 6], 'div': [12, 12],
       'callothersubr': [12, 16], 'pop': [12, 17],
       'setcurrentpoint': [12, 33]}


def num(v):
    if -107 <= v <= 107:
        return [v + 139]
    if 108 <= v <= 1131:
        v -= 108
        return [247 + (v >> 8), v & 0xFF]
    if -1131 <= v <= -108:
        v = -v - 108
        return [251 + (v >> 8), v & 0xFF]
    return [255] + list((v & 0xFFFFFFFF).to_bytes(4, 'big'))


def charstring(src):
    out = []
    for tok in src.split():
        out += OPS[tok] if tok in OPS else num(int(tok))
    return bytes(out)


def encrypt(data, r, skip):
    out = bytearray()
    for c in bytes(skip) + data:
        e = c ^ (r >> 8)
        out.append(e)
        r = ((e + r) * 52845 + 22719) & 0xFFFF
    return bytes(out)


SUBRS = [
    '3 0 callothersubr pop pop setcurrentpoint return',     # flex ends
    '0 1 callothersubr return',                             # flex begins
    '0 2 callothersubr return',                             # a flex point
    '1 3 callothersubr pop callsubr return',                # hint replacement
    '0 100 hstem return',                                   # a hint set
]

GLYPHS = [
    ('.notdef', '0 0 hsbw endchar'),
    ('A', '20 600 hsbw 0 0 rmoveto 560 hlineto 700 vlineto -560 hlineto '
          'closepath endchar'),
    ('acute', '100 333 hsbw 0 0 rmoveto 133 hlineto 100 vlineto closepath '
              'endchar'),
    ('Aacute', '20 600 hsbw 100 180 800 65 194 seac'),
    ('square', '50 500 hsbw 0 0 rmoveto 400 hlineto 400 vlineto -400 hlineto '
               'closepath endchar'),
    ('disc', '0 1000 hsbw 900 400 rmoveto 0 221 -179 179 -221 0 rrcurveto '
             '-221 0 -179 -179 0 -221 rrcurveto 0 -221 179 -179 221 0 '
             'rrcurveto 221 0 179 179 0 221 rrcurveto closepath endchar'),
    ('flex', '0 1000 hsbw 100 0 rmoveto 1 callsubr '
             '200 0 rmoveto 2 callsubr -150 50 rmoveto 2 callsubr '
             '100 0 rmoveto 2 callsubr 50 0 rmoveto 2 callsubr '
             '50 0 rmoveto 2 callsubr 100 0 rmoveto 2 callsubr '
             '50 -50 rmoveto 2 callsubr 50 500 0 0 callsubr '
             '-400 hlineto closepath endchar'),
    ('hint', '0 600 hsbw 4 3 callsubr 100 0 rmoveto 200 hlineto '
             '200 vlineto -200 hlineto closepath endchar'),
    ('divide', '0 800 hsbw 0 0 rmoveto 2000 3 div hlineto 100 vlineto '
               'closepath endchar'),
    ('blend', '0 600 hsbw 100 200 2 14 callothersubr pop 0 rmoveto '
              '100 hlineto 100 vlineto closepath endchar'),
]

CODES = {'A': 65, 'acute': 66, 'Aacute': 67, 'square': 68, 'disc': 69,
         'flex': 70, 'hint': 71, 'divide': 72, 'blend': 73}


def font():
    clear = ['%!PS-AdobeFont-1.0: MullionTest 001.000',
             '12 dict begin',
             '/FontName /MullionTest def',
             '/FontType 1 def',
             '/FontMatrix [0.001 0 0 0.001 0 0] readonly def',
             '/FontBBox {0 -100 1000 900} readonly def',
             '/WeightVector [0.25 0.75] def',
             '/Encoding 256 array',
             '0 1 255 {1 index exch /.notdef put} for']
    clear += ['dup %d /%s put' % (c, n) for n, c in CODES.items()]
    clear += ['readonly def', 'currentdict end', 'currentfile eexec', '']
    clear = '\r'.join(clear).encode('latin1')

    priv = bytearray()

    def text(s):
        priv.extend(s.encode('latin1'))

    text('dup /Private 8 dict dup begin\r'
         '/RD{string currentfile exch readstring pop}executeonly def\r'
         '/ND{noaccess def}executeonly def\r'
         '/NP{noaccess put}executeonly def\r'
         '/lenIV 4 def\r'
         '/Subrs %d array\r' % len(SUBRS))
    for i, s in enumerate(SUBRS):
        b = encrypt(charstring(s), 4330, 4)
        text('dup %d %d RD ' % (i, len(b)))
        priv.extend(b)
        text(' NP\r')
    text('ND\r2 index /CharStrings %d dict dup begin\r' % len(GLYPHS))
    for n, s in GLYPHS:
        b = encrypt(charstring(s), 4330, 4)
        text('/%s %d RD ' % (n, len(b)))
        priv.extend(b)
        text(' ND\r')
    text('end\rend\rreadonly put\rnoaccess put\r'
         'dup/FontName get exch definefont pop\rmark currentfile closefile\r')
    binary = encrypt(bytes(priv), 55665, 4)
    trailer = ('0' * 64 + '\r') * 8 + 'cleartomark\r'
    trailer = trailer.encode('latin1')

    def seg(t, d):
        return bytes([0x80, t]) + len(d).to_bytes(4, 'little') + d

    return seg(1, clear) + seg(2, binary) + seg(1, trailer) + bytes([0x80, 3])


def main():
    data = font()
    out = ['/* GENERATED by tools/mkt1.py - do not hand-edit. A Type 1 font of',
           '   this project\'s own, the boot check of t1.c; see t1test.c. */',
           '',
           '#include "types.h"',
           '',
           'const uint32_t t1test_font_len = %d;' % len(data),
           'const uint8_t t1test_font[] = {']
    for i in range(0, len(data), 12):
        out.append('    ' + ' '.join('0x%02x,' % b for b in data[i:i + 12]))
    out.append('};')
    open(sys.argv[1], 'w', newline='\n').write('\n'.join(out) + '\n')


main()
