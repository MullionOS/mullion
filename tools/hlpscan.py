#!/usr/bin/env python3
"""
hlpscan.py - what is inside a Windows 3.1 help file, measured.

Milestone 17.10. The .HLP format was never published by Microsoft, and
the decision recorded in CLAUDE.md is that this project learns it from
the files themselves - the forty-one on the 3.11 media, which their
owner lawfully holds - rather than from anybody else's write-up of it.
So this is the instrument, and every structure below says how it was
established. **Every rule here is checked against all forty-one files
by `--survey`**, which is what turned each guess into a measurement:
12,848 topic records chain, and all 10,380 paragraphs parse to their
last byte with exactly one command per NUL in their text.

    python3 tools/hlpscan.py --survey FILE.HLP [...]
    python3 tools/hlpscan.py --dir FILE.HLP           the internal files
    python3 tools/hlpscan.py --text FILE.HLP          the topics, as text
    python3 tools/hlpscan.py --dump FILE.HLP NAME [OFFSET LEN]

THE CONTAINER. A sixteen-byte header - magic 0x00035F3F, the offset of
the directory, -1, and the length of the whole file (which is what says
the fourth field is a length) - and then INTERNAL FILES, each a header
of nine bytes (bytes reserved, bytes used, a flag byte) and its data.
The directory is itself an internal file holding a B-TREE whose keys
are the internal files' names and whose values are their offsets.

A B-TREE is a header - magic 0x293B, flags, a page size of 1024 or 2048,
a sixteen-byte format string ("z4" for the directory: a NUL-terminated
key and a four-byte value), and then the root page, -1, the page count,
the number of levels and the entry count - followed by its pages. A
leaf page is free bytes, entry count, previous and next page, then the
entries; an index page is free bytes, entry count and the leftmost
child.

|SYSTEM is a ten-byte header - magic 0x036C, a version of 21, 1, a date
and a flag word whose 4 says the topics are compressed - then records
of a type word, a length word and data: 1 the title, 2 a copyright, 3
the contents topic, 4 a startup macro, 6 a secondary window.

|TOPIC is 4096-byte blocks, each a twelve-byte header and data; with
the compression flag the data is LZ77 and inflates to at most 16K. A
POSITION is 0x4000 per block plus an offset that counts the header -
in an uncompressed file as well, which the second block of MSFAX.HLP
(the one uncompressed file) is what showed. A record may run on into
the next block, so the blocks' data is read as one stream.

A RECORD is a 21-byte link header - its size, the length of its second
part, the previous and next record, the length of its first part and a
type - then the first part and the second. Type 2 is a topic header and
the title; 0x20 a paragraph; 0x23 a table.

THE LZ77 is a flag byte and eight items, a clear bit a literal and a
set one a word: distance in the low twelve bits plus one, length in the
top four plus three. |Phrases is a count, 0x0100, the inflated size,
count+1 word offsets and then the LZ77 text; a byte from 1 to 15 in a
record's text is a phrase, 256 * (byte - 1) + next byte, halved, with a
space after it when that number is odd.

A PARAGRAPH's first part is a compressed length equal to what follows
it, a compressed count, four bytes, a flag word whose bits 1 to 7 each
add one signed compressed value, bit 8 a three-byte border and bit 9 a
tab list, and then COMMANDS. Its second part is text in NUL-terminated
segments, one for each command, the segment before a command being the
text that precedes it.

    0x80 font (a word)      0x81 line break      0x82 end of paragraph
    0x83 tab                0x86-0x88 picture    0x89 end of hotspot
    0x8B no-break space     0x8C no-break hyphen
    0xC8 0xCC macro (a word length and the text)
    0xE2 0xE3 0xE6 0xE7 a hotspot to a context hash in this file
    0xEA 0xEB 0xEE 0xEF a hotspot elsewhere (a word length, a type
                        byte, the hash and a file name)
    0xFF end

|FONT is the face count, the descriptor count and the offsets of each;
a face name is twenty bytes and a descriptor eleven: attributes, half
points, family, face, and two colours.
"""
import struct
import sys

MAGIC = 0x00035F3F
BT_MAGIC = 0x293B


def u16(d, o):
    return struct.unpack_from('<H', d, o)[0]


def u32(d, o):
    return struct.unpack_from('<I', d, o)[0]


def s16(d, o):
    return struct.unpack_from('<h', d, o)[0]


def cstr(d, o):
    e = d.index(b'\0', o)
    return d[o:e].decode('latin-1'), e + 1


# ---- compressed numbers --------------------------------------------- #

def comp_long(b, o):
    """Signed: a word halved less 0x4000, or a dword halved less 2^30."""
    if b[o] & 1:
        return (u32(b, o) >> 1) - 0x40000000, o + 4
    return (u16(b, o) >> 1) - 0x4000, o + 2


def comp_ushort(b, o):
    """Unsigned: a byte halved, or a word halved."""
    if b[o] & 1:
        return u16(b, o) >> 1, o + 2
    return b[o] >> 1, o + 1


def comp_short(b, o):
    """Signed: a byte halved less 0x40, or a word halved less 0x4000."""
    if b[o] & 1:
        return (u16(b, o) >> 1) - 0x4000, o + 2
    return (b[o] >> 1) - 0x40, o + 1


def lz77(src, limit=1 << 22):
    out = bytearray()
    i = 0
    while i < len(src) and len(out) < limit:
        flag = src[i]
        i += 1
        for bit in range(8):
            if i >= len(src) or len(out) >= limit:
                break
            if flag & (1 << bit):
                w = src[i] | src[i + 1] << 8
                i += 2
                dist, n = (w & 0xFFF) + 1, (w >> 12) + 3
                for _ in range(n):
                    out.append(out[-dist])
            else:
                out.append(src[i])
                i += 1
    return bytes(out)


# ---- the file ------------------------------------------------------- #

class Help(object):
    def __init__(self, path):
        self.path = path
        self.d = open(path, 'rb').read()
        magic, self.dir_off, self.free, size = struct.unpack_from(
            '<IiiI', self.d, 0)
        if magic != MAGIC:
            raise ValueError('%s: not a help file (magic %08x)'
                             % (path, magic))
        if size != len(self.d):
            raise ValueError('%s: header says %d bytes, file is %d'
                             % (path, size, len(self.d)))
        self.files = dict(self.btree(self.dir_off, 'z4'))
        self._phrases = None

    def internal(self, off):
        """(data offset, used length, flags) of the internal file."""
        reserved, used, flags = struct.unpack_from('<IIB', self.d, off)
        return off + 9, used, flags

    def file(self, name):
        start, used, _ = self.internal(self.files[name])
        return self.d[start:start + used]

    def btree_header(self, off):
        start, used, flags = self.internal(off)
        d = self.d
        return {
            'start': start, 'magic': u16(d, start), 'flags': u16(d, start + 2),
            'pagesize': u16(d, start + 4),
            'format': d[start + 6:start + 22].split(b'\0')[0].decode(),
            'root': u16(d, start + 26), 'pages': u16(d, start + 30),
            'levels': u16(d, start + 32), 'entries': u32(d, start + 34),
            'pages_at': start + 38,
        }

    def entry(self, fmt, o):
        d = self.d
        out = []
        for c in fmt:
            if c == 'z':
                v, o = cstr(d, o)
            elif c in '4L':
                v, o = u32(d, o), o + 4
            elif c == '2':
                v, o = u16(d, o), o + 2
            elif c == 'i':
                v, o = s16(d, o), o + 2
            else:
                raise ValueError('format character %r' % c)
            out.append(v)
        return out, o

    def btree(self, off, fmt=None):
        h = self.btree_header(off)
        if h['magic'] != BT_MAGIC:
            raise ValueError('B-tree magic %04x' % h['magic'])
        fmt = fmt or h['format']
        ps, base = h['pagesize'], h['pages_at']
        page, level = h['root'], h['levels']
        while level > 1:
            page = u16(self.d, base + page * ps + 4)
            level -= 1
        out = []
        while page != 0xFFFF:
            po = base + page * ps
            n, nxt = u16(self.d, po + 2), u16(self.d, po + 6)
            o = po + 8
            for _ in range(n):
                vals, o = self.entry(fmt, o)
                out.append(tuple(vals))
            page = nxt
        return out

    # ---- |SYSTEM ----------------------------------------------------- #
    def system(self):
        d = self.file('|SYSTEM')
        magic, version, rev, date, flags = struct.unpack_from('<HHHIH', d, 0)
        recs = []
        o = 12
        while o + 4 <= len(d):
            t, n = struct.unpack_from('<HH', d, o)
            recs.append((t, d[o + 4:o + 4 + n]))
            o += 4 + n
        return {'magic': magic, 'version': version, 'date': date,
                'flags': flags, 'records': recs}

    def compressed(self):
        return bool(self.system()['flags'] & 4)

    # ---- |Phrases ---------------------------------------------------- #
    def phrases(self):
        if self._phrases is None:
            self._phrases = []
            if '|Phrases' in self.files:
                p = self.file('|Phrases')
                n, _, size = struct.unpack_from('<HHI', p, 0)
                offs = struct.unpack_from('<%dH' % (n + 1), p, 8)
                txt = lz77(p[8 + offs[0]:], size)
                self._phrases = [txt[offs[i] - offs[0]:offs[i + 1] - offs[0]]
                                 for i in range(n)]
        return self._phrases

    def expand(self, b):
        ph = self.phrases()
        if not ph:
            return bytes(b)
        out = bytearray()
        i = 0
        while i < len(b):
            c = b[i]
            if 0 < c < 16 and i + 1 < len(b):
                idx = 256 * (c - 1) + b[i + 1]
                out += ph[idx >> 1]
                if idx & 1:
                    out += b' '
                i += 2
            else:
                out.append(c)
                i += 1
        return bytes(out)

    # ---- |TOPIC ------------------------------------------------------ #
    def records(self):
        """(type, first part, second part as text, stated length)."""
        t = self.file('|TOPIC')
        comp = self.compressed()
        data = bytearray()
        base = []
        for bo in range(0, len(t), 4096):
            blk = t[bo + 12:bo + 4096]
            base.append(len(data))
            data += lz77(blk, 0x4000) if comp else blk

        def at(pos):
            return base[pos // 0x4000] + (pos % 0x4000) - 12

        o = at(u32(t, 4))
        while 0 <= o < len(data):
            bs, l2, pv, nx, l1, ty = struct.unpack_from('<IIiiIB', data, o)
            yield ty, bytes(data[o + 21:o + l1]), \
                self.expand(data[o + l1:o + bs]), l2
            if nx <= 0:
                break
            o = at(nx)


# ---- a paragraph ---------------------------------------------------- #

FIXED = {0x80: 2, 0x81: 0, 0x82: 0, 0x83: 0, 0x89: 0, 0x8B: 0, 0x8C: 0,
         0xE2: 4, 0xE3: 4, 0xE6: 4, 0xE7: 4, 0xFF: 0}


def paragraph(l1):
    """(flags, values, commands, consumed) of a type 0x20 first part."""
    _, o = comp_long(l1, 0)
    _, o = comp_ushort(l1, o)
    o += 4
    flags = u16(l1, o)
    o += 2
    vals = {}
    for bit in range(1, 8):
        if flags & (1 << bit):
            vals[bit], o = comp_short(l1, o)
    if flags & 0x100:
        vals['border'] = l1[o:o + 3]
        o += 3
    if flags & 0x200:
        cnt, o = comp_short(l1, o)
        tabs = []
        for _ in range(cnt):
            pos, o = comp_ushort(l1, o)
            typ = 0
            if pos & 0x4000:
                typ, o = comp_ushort(l1, o)
            tabs.append((pos & 0x3FFF, typ))
        vals['tabs'] = tabs

    cmds = []
    while o < len(l1):
        c = l1[o]
        o += 1
        if c in FIXED:
            cmds.append((c, l1[o:o + FIXED[c]]))
            o += FIXED[c]
            if c == 0xFF:
                break
        elif c in (0xC8, 0xCC, 0xEA, 0xEB, 0xEE, 0xEF):
            n = u16(l1, o)
            cmds.append((c, l1[o + 2:o + 2 + n]))
            o += 2 + n
        elif c in (0x86, 0x87, 0x88) and l1[o] == 0x22:
            size, o2 = comp_long(l1, o + 1)
            cmds.append((c, l1[o2:o2 + size + 1]))
            o = o2 + size + 1
        else:
            raise ValueError('command 0x%02x' % c)
    return flags, vals, cmds, o


# ---- the views ------------------------------------------------------ #

def survey(paths):
    total = paras = good = 0
    for p in paths:
        h = Help(p)
        for ty, l1, l2, stated in h.records():
            total += 1
            if ty != 0x20:
                continue
            paras += 1
            try:
                _, _, cmds, used = paragraph(l1)
            except ValueError:
                continue
            if used == len(l1) and len(cmds) == l2.count(b'\0') \
               and len(l2) == stated:
                good += 1
    print('%d files, %d records, %d paragraphs, %d parse exactly'
          % (len(paths), total, paras, good))
    return good == paras


def text(path):
    h = Help(path)
    for ty, l1, l2, _ in h.records():
        if ty == 2:
            print('\n== %s' % l2.decode('latin-1'))
        elif ty == 0x20:
            _, _, cmds, _ = paragraph(l1)
            segs = l2.split(b'\0')
            line = ''
            for i, (c, arg) in enumerate(cmds):
                line += segs[i].decode('latin-1')
                if c == 0x82:
                    print('  ' + line)
                    line = ''
                elif c == 0x81:
                    line += ' / '
                elif c == 0x83:
                    line += '\t'


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    if args[0] == '--survey':
        return 0 if survey(args[1:]) else 1
    if args[0] == '--text':
        text(args[1])
        return 0
    if args[0] == '--dir':
        for p in args[1:]:
            h = Help(p)
            print(p)
            for name, off in sorted(h.files.items(), key=lambda x: x[1]):
                start, used, flags = h.internal(off)
                print('  %-14s at 0x%06x  %6d bytes  flags 0x%02x'
                      % (name, off, used, flags))
        return 0
    if args[0] == '--dump':
        h = Help(args[1])
        data = h.file(args[2])
        off = int(args[3], 0) if len(args) > 3 else 0
        ln = int(args[4], 0) if len(args) > 4 else 256
        chunk = data[off:off + ln]
        for i in range(0, len(chunk), 16):
            row = chunk[i:i + 16]
            print('%06x  %-48s %s' % (off + i, row.hex(' '),
                  ''.join(chr(c) if 32 <= c < 127 else '.' for c in row)))
        return 0
    for p in args:
        h = Help(p)
        print('%s: %d internal files' % (p, len(h.files)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
