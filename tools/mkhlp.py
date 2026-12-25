#!/usr/bin/env python3
"""
mkhlp.py - a Windows 3.1 help file, written here. Milestone 17.10.

The help text of the applications written here is written here too,
because Microsoft's is copyrighted, and it has to be in the format the
3.1 help engine reads - so that Help, written here, can show it, and so
that the REAL WINHELP.EXE running on this kernel can show it as well,
which is the check. That format was never published and was measured
from the 41 help files on the 3.11 media; `tools/hlpscan.py` is the
instrument and its docstring says how each structure was established.

    python3 tools/mkhlp.py SOURCE.txt OUT.HLP

THE SOURCE is a small markup of this project's own:

    title: Notepad Help                 the window's title
    = contents | Contents for Notepad Help
                                        a topic: a context string, then
                                        its title, which is also drawn as
                                        the topic's first paragraph
    keywords: files; opening files      Search's entries for the topic
    map: 100                            a HELP_CONTEXT number for it

    A paragraph is lines of text up to a blank line.
    ## A heading                        bold, with room above it
    * [Opening a File](open)            a list item, hanging indent
    1. Type the text.                   a numbered step
       More about the step.             a further paragraph inside it

    [text](context)   a jump            {text}(context)  a popup
    **text**          bold
    {bmc FILE.BMP}    a picture in the line, as a character; {bml ...}
                      at the left margin and {bmr ...} at the right,
                      with the text beside it - the help compiler's own
                      spellings. FILE is a DIB, beside the source.

    || KIND MINW W,G W,G ...            a table's row: the kind, the
    |0 text                             minimum width ('-' for kinds 1
    |1:L,R text                         and 3) and a width and a gap per
    |2:L,R,A,B text                     column, as the file holds them;
                                        then a cell per line, in its
                                        column, with a left and a right
                                        indent when given, and space
                                        above and below. Two lines in
                                        one column are two paragraphs.

WHAT IT WRITES is the subset of the format the help files on the media
use for text: |SYSTEM, |TOPIC, |FONT, |CONTEXT, |TTLBTREE, |CTXOMAP and
the keyword trio. **The topics are not compressed and there is no
|Phrases** - MSFAX.HLP is a file the real help engine reads that way.
The paragraph values are the ones CALC.HLP's own paragraphs carry for a
title, body text, a heading and a hanging list, so that a page laid out
from them is laid out as 3.1's own were.

A PICTURE is written as the media's are, in the shape hlpscan.py
describes: |bmN, 'lP', one picture, a DIB at 96 by 96 dots an inch,
unpacked - packing 0, which 179 of the files on hand use - and in the
text a reference to N with no hotspots.
"""
import os
import re
import struct
import sys

# ---- compressed numbers, the inverse of hlpscan's -------------------- #


def comp_long(v):
    if -0x4000 <= v < 0x4000:
        return struct.pack('<H', (v + 0x4000) << 1)
    return struct.pack('<I', ((v + 0x40000000) << 1) | 1)


def comp_ushort(v):
    if v < 0x80:
        return bytes([v << 1])
    return struct.pack('<H', (v << 1) | 1)


def comp_ulong(v):
    if v < 0x8000:
        return struct.pack('<H', v << 1)
    return struct.pack('<I', (v << 1) | 1)


def comp_short(v):
    if -0x40 <= v < 0x40:
        return bytes([(v + 0x40) << 1])
    return struct.pack('<H', ((v + 0x4000) << 1) | 1)


def ctx_hash(s):
    """Read off WINHELP.EXE's own code; see hlpscan.py."""
    h = 0
    for ch in s.encode('latin-1'):
        c = ch - 256 if ch >= 128 else ch
        if c == ord('!'):
            v = 11
        elif c == ord('.'):
            v = 12
        elif c == ord('_'):
            v = 13
        elif c == ord('0'):
            v = 10
        elif c <= ord('Z'):
            v = c - 0x30
        else:
            v = c - 0x50
        h = (h * 43 + v) & 0xFFFFFFFF
    return h or 1


def signed(v):
    return v - (1 << 32) if v >= 1 << 31 else v


# ---- fonts ---------------------------------------------------------- #

FACES = ['Helv']
# attributes, half points, family, face - the descriptors CALC.HLP's
# paragraphs use for the same jobs: body 10 point, bold 10, title bold 12.
FONT_BODY, FONT_BOLD, FONT_TITLE = 0, 1, 2
DESCRIPTORS = [(0x00, 20, 3, 0), (0x01, 20, 3, 0), (0x01, 24, 3, 0)]

# ---- paragraph styles, CALC.HLP's values ----------------------------- #

STYLE = {
    'title':   (0x003E, {1: 28, 2: 12, 3: -31, 4: 12, 5: 18}, None),
    'body':    (0x0034, {2: 6, 4: 12, 5: 18}, None),
    'heading': (0x0036, {1: 18, 2: 3, 4: 12, 5: 18}, None),
    'item':    (0x0274, {2: 4, 4: 40, 5: 18, 6: -27}, [40]),
    'step':    (0x0274, {2: 6, 4: 40, 5: 18, 6: -27}, [40]),
    'stepmore': (0x0034, {2: 6, 4: 40, 5: 18}, None),
    'cell':    (0x0000, {}, None),
}


class Para(object):
    """Commands and the text before each, as a paragraph record holds."""

    def __init__(self, style):
        self.style = style
        self.segs = []
        self.cmds = []
        self.cur = ''

    def cmd(self, code, arg=b''):
        self.segs.append(self.cur)
        self.cur = ''
        self.cmds.append(bytes([code]) + arg)

    def font(self, n):
        self.cmd(0x80, struct.pack('<H', n))

    def text(self, t):
        self.cur += t

    def finish(self):
        self.cmd(0x82)
        self.cmd(0xFF)

    rtype = 0x20

    def body(self, textoff=0):
        """The offset of its text, a word of nought, the flag word and its
        values, and the commands - what a paragraph and a table's cell
        share. The offset is a compressed number, always nought in a
        paragraph and where the cell's own text starts in a table's row:
        the real WINHELP.EXE draws the text it names."""
        flags, vals, tabs = (self.style if isinstance(self.style, tuple)
                             else STYLE[self.style])
        body = comp_long(textoff) + b'\x00\x00' + struct.pack('<H', flags)
        for bit in range(1, 8):
            if flags & (1 << bit):
                body += comp_short(vals[bit])
        if flags & 0x200:
            body += comp_short(len(tabs))
            for t in tabs:
                body += comp_ushort(t)
        body += b''.join(self.cmds)
        return body

    def encode(self):
        body = self.body()
        text = b''.join(s.encode('latin-1') + b'\0' for s in self.segs)
        ld1 = comp_long(len(body)) + comp_ushort(len(text)) + body
        return ld1, text


class Table(object):
    """A table's row, record type 0x23: the column count and kind, the
    minimum width for kinds 0 and 2, a width and a gap per column, and
    each cell as its column, a byte of 1, a compressed size and a
    paragraph's body; a column of -1 ends it. hlpscan.py's table()
    is the reading this inverts."""

    rtype = 0x23

    def __init__(self, kind, minw, cols):
        self.kind, self.minw, self.cols = kind, minw, cols
        self.cells = []

    def encode(self):
        body = bytes([len(self.cols), self.kind])
        if self.kind in (0, 2):
            body += struct.pack('<h', self.minw)
        for w, g in self.cols:
            body += struct.pack('<hh', w, g)
        segs = []
        for col, p in self.cells:
            pb = p.body(sum(len(q.encode('latin-1')) + 1 for q in segs))
            body += struct.pack('<h', col) + b'\x01' + comp_long(len(pb)) + pb
            segs += p.segs
        body += struct.pack('<h', -1)
        text = b''.join(s.encode('latin-1') + b'\0' for s in segs)
        ld1 = comp_long(len(body)) + comp_ushort(len(text)) + body
        return ld1, text


INLINE = re.compile(r'\[([^\]]+)\]\(([^)]+)\)|\{([^}]+)\}\(([^)]+)\)'
                    r'|\*\*(.+?)\*\*|\{bm([clr]) ([^}]+)\}')

# The pictures a source names, in the order it first names them: the
# index is the N of |bmN. And the directory they are looked for in.
PICS = []
SRCDIR = ['.']


def picture_file(path):
    """|bmN for a DIB file: one picture, unpacked, no hotspots."""
    d = open(os.path.join(SRCDIR[0], path), 'rb').read()
    if d[:2] != b'BM':
        raise SystemExit('%s: not a bitmap' % path)
    off = struct.unpack_from('<I', d, 10)[0]
    hsize, w, h, planes, bits, comp = struct.unpack_from('<IiiHHI', d, 14)
    used = struct.unpack_from('<I', d, 46)[0]
    if hsize != 40 or h <= 0 or planes != 1 or comp != 0 \
            or bits not in (1, 4, 8, 24):
        raise SystemExit('%s: not a plain bottom-up DIB' % path)
    ncol = used or (1 << bits if bits <= 8 else 0)
    colours = d[14 + 40:14 + 40 + 4 * ncol]
    px = d[off:off + (w * bits + 31) // 32 * 4 * h]
    hdr = (bytes([6, 0]) + comp_ulong(96) + comp_ulong(96)
           + comp_ushort(1) + comp_ushort(bits) + comp_ulong(w)
           + comp_ulong(h) + comp_ulong(ncol) + comp_ulong(0)
           + comp_ulong(len(px)) + comp_ulong(0))
    hdr += struct.pack('<II', len(hdr) + 8 + len(colours), 0)
    return b'lP' + struct.pack('<HI', 1, 8) + hdr + colours + px


def inline(p, text, base_font):
    """Jumps, popups and bold inside a paragraph's text."""
    pos = 0
    for m in INLINE.finditer(text):
        p.text(text[pos:m.start()])
        if m.group(1) is not None:
            p.cmd(0xE3, struct.pack('<I', ctx_hash(m.group(2))))
            p.text(m.group(1))
            p.cmd(0x89)
        elif m.group(3) is not None:
            p.cmd(0xE2, struct.pack('<I', ctx_hash(m.group(4))))
            p.text(m.group(3))
            p.cmd(0x89)
        elif m.group(6) is not None:
            name = m.group(7).strip()
            low = [q.lower() for q in PICS]
            if name.lower() not in low:
                PICS.append(name)
                low.append(name.lower())
            n = low.index(name.lower())
            p.cmd({'c': 0x86, 'l': 0x87, 'r': 0x88}[m.group(6)],
                  b'\x22' + comp_long(4) + comp_ushort(1)
                  + struct.pack('<HH', 0, n))
        else:
            p.font(FONT_BOLD)
            p.text(m.group(5))
            p.font(base_font)
        pos = m.end()
    p.text(text[pos:])


# ---- the source ----------------------------------------------------- #

class Topic(object):
    def __init__(self, ctx, title):
        self.ctx = ctx
        self.title = title
        self.keywords = []
        self.maps = []
        self.paras = []


def parse(path):
    title = ''
    topics = []
    block = []
    cur = None

    def flush():
        if not block or cur is None:
            del block[:]
            return
        lines = block[:]
        del block[:]
        first = lines[0]
        if first.startswith('|| '):
            f = first[3:].split()
            kind = int(f[0])
            minw = 0 if f[1] == '-' else int(f[1])
            cols = [tuple(int(v) for v in c.split(',')) for c in f[2:]]
            t = Table(kind, minw, cols)
            for l in lines[1:]:
                m = re.match(r'\|(\d+)(?::(-?\d+),(-?\d+)'
                             r'(?:,(-?\d+),(-?\d+))?)? ?(.*)', l)
                if not m:
                    continue
                if m.group(4) is not None:
                    style = (0x0036, {1: int(m.group(4)), 2: int(m.group(5)),
                                      4: int(m.group(2)), 5: int(m.group(3))},
                             None)
                elif m.group(2) is not None:
                    style = (0x0030, {4: int(m.group(2)), 5: int(m.group(3))},
                             None)
                else:
                    style = 'cell'
                c = Para(style)
                c.font(FONT_BODY)
                inline(c, m.group(6), FONT_BODY)
                c.finish()
                t.cells.append((int(m.group(1)), c))
            cur.paras.append(t)
            return
        if first.startswith('## '):
            # A heading is its line alone; what follows it in the block is
            # a block of its own, usually the list the heading introduces.
            p = Para('heading')
            p.font(FONT_BOLD)
            inline(p, first[3:].strip(), FONT_BOLD)
            p.finish()
            cur.paras.append(p)
            if lines[1:]:
                block.extend(lines[1:])
                flush()
            return
        if first.startswith('   '):
            # A further paragraph of the step above it, at its indent.
            p = Para('stepmore')
            p.font(FONT_BODY)
            inline(p, ' '.join(l.strip() for l in lines), FONT_BODY)
            p.finish()
            cur.paras.append(p)
            return
        if first.startswith('* ') or re.match(r'\d+\. ', first):
            # A list: one paragraph per item; any other line continues
            # the item it follows.
            items = []
            for l in lines:
                m = re.match(r'(\d+)\. (.*)', l)
                if m:
                    items.append(['step', m.group(1), m.group(2)])
                elif l.startswith('* '):
                    items.append(['item', None, l[2:]])
                elif items:
                    items[-1][2] += ' ' + l.strip()
            for style, num, text in items:
                item = Para(style)
                item.font(FONT_BODY)
                if num:
                    item.text(num)
                    item.cmd(0x83)
                inline(item, text, FONT_BODY)
                item.finish()
                cur.paras.append(item)
            return
        p = Para('body')
        p.font(FONT_BODY)
        inline(p, ' '.join(l.strip() for l in lines), FONT_BODY)
        p.finish()
        cur.paras.append(p)

    for raw in open(path, encoding='latin-1'):
        line = raw.rstrip('\n').rstrip('\r')
        if line.startswith('#!') or line.startswith('//'):
            continue
        if cur is None and line.startswith('title:'):
            title = line[6:].strip()
            continue
        if line.startswith('= '):
            flush()
            ctx, _, ttl = line[2:].partition('|')
            cur = Topic(ctx.strip(), ttl.strip())
            p = Para('title')
            p.font(FONT_TITLE)
            p.text(cur.title)
            p.font(FONT_BODY)
            p.finish()
            cur.paras.append(p)
            topics.append(cur)
            continue
        if cur is not None and not block and line.startswith('keywords:'):
            cur.keywords += [k.strip() for k in line[9:].split(';') if k.strip()]
            continue
        if cur is not None and not block and line.startswith('map:'):
            cur.maps += [int(v) for v in line[4:].split()]
            continue
        if not line.strip():
            flush()
            continue
        # A step's further paragraph is separated by a blank line and
        # indented, so it belongs to the list block before it.
        block.append(line)
    flush()
    return title, topics


# ---- |TOPIC ----------------------------------------------------------- #

BLOCK = 4096
DATA = BLOCK - 12


def build_topic(topics):
    """The |TOPIC file, and each topic's offset for the indexes."""
    recs = []                    # (type, ld1, ld2, topic index or None)
    for ti, t in enumerate(topics):
        recs.append((2, None, t.title.encode('latin-1'), ti))
        for p in t.paras:
            ld1, ld2 = p.encode()
            recs.append((p.rtype, ld1, ld2, None))

    # Lay the records out in the stream to know every position first.
    sizes = []
    for ty, ld1, ld2, ti in recs:
        n1 = 28 if ty == 2 else len(ld1)
        sizes.append(21 + n1 + len(ld2))
    starts = []
    off = 0
    for s in sizes:
        starts.append(off)
        off += s

    def pos(stream_off):
        b, r = divmod(stream_off, DATA)
        return b * 0x4000 + 12 + r

    header_idx = [i for i, r in enumerate(recs) if r[0] == 2]

    # Topic offsets: per block, the paragraph counts before the header.
    offsets = {}
    block = -1
    chars = 0
    for i, (ty, ld1, ld2, ti) in enumerate(recs):
        b = pos(starts[i]) // 0x4000
        if b != block:
            block, chars = b, 0
        if ty == 2:
            offsets[ti] = block * 0x8000 + chars
        else:
            chars += len(ld2)

    stream = bytearray()
    for i, (ty, ld1, ld2, ti) in enumerate(recs):
        prev = pos(starts[i - 1]) if i else -1
        nxt = pos(starts[i + 1]) if i + 1 < len(recs) else -1
        if ty == 2:
            k = header_idx.index(i)
            last = k + 1 == len(header_idx)
            end = starts[header_idx[k + 1]] if not last else off
            nxt_topic = pos(starts[header_idx[k + 1]]) if not last else -1
            scroll = pos(starts[i + 1]) if i + 1 < len(recs) else -1
            ld1 = struct.pack('<IiiIiii', end - starts[i], -1, -1, ti, -1,
                              scroll, nxt_topic)
        stream += struct.pack('<IIiiIB', sizes[i], len(ld2), prev, nxt,
                              21 + len(ld1), ty)
        stream += ld1 + ld2

    # Into blocks, each with its header.
    out = bytearray()
    nblocks = (len(stream) + DATA - 1) // DATA
    for b in range(nblocks):
        lo, hi = b * DATA, (b + 1) * DATA
        first = next((pos(s) for s in starts if lo <= s < hi), -1)
        before = [s for s in starts if s < lo]
        last_link = pos(before[-1]) if before else -1
        hdrs = [starts[i] for i in header_idx if starts[i] < lo]
        last_hdr = pos(hdrs[-1]) if hdrs else 0
        out += struct.pack('<iii', last_link, first, last_hdr)
        out += stream[lo:hi]
    return bytes(out), offsets


# ---- B-trees ------------------------------------------------------------ #

def btree(entries, keyfmt, valbytes, pagesize, flags, fmt):
    """entries: list of (key bytes, value bytes) in key order."""
    leaves = []
    cur = []
    used = 8
    for k, v in entries:
        sz = len(k) + len(v)
        if cur and used + sz > pagesize:
            leaves.append(cur)
            cur, used = [], 8
        cur.append((k, v))
        used += sz
    leaves.append(cur)

    pages = []
    for i, lf in enumerate(leaves):
        body = b''.join(k + v for k, v in lf)
        prev = i - 1 if i else 0xFFFF
        nxt = i + 1 if i + 1 < len(leaves) else 0xFFFF
        page = struct.pack('<HHHH', pagesize - 8 - len(body), len(lf),
                           prev, nxt) + body
        pages.append(page.ljust(pagesize, b'\0'))

    levels = 1
    level = [(lf[0][0], i) for i, lf in enumerate(leaves)]
    root = 0
    while len(level) > 1:
        levels += 1
        nxt_level = []
        group = []
        used = 6
        groups = []
        for k, child in level:
            sz = len(k) + 2
            if group and used + sz > pagesize:
                groups.append(group)
                group, used = [], 6
            group.append((k, child))
            used += sz
        groups.append(group)
        for g in groups:
            body = b''.join(k + struct.pack('<H', c) for k, c in g[1:])
            page = struct.pack('<HHH', pagesize - 6 - len(body), len(g) - 1,
                               g[0][1]) + body
            nxt_level.append((g[0][0], len(pages)))
            pages.append(page.ljust(pagesize, b'\0'))
        level = nxt_level
        root = level[0][1]

    head = struct.pack('<HHH', 0x293B, flags, pagesize)
    head += fmt.encode().ljust(16, b'\0')
    head += struct.pack('<HHHhHHI', 0, 0, root, -1, len(pages), levels,
                        len(entries))
    return head + b''.join(pages)


# ---- the container ----------------------------------------------------- #

def container(files):
    """files: dict of name -> bytes. Returns the whole .HLP."""
    names = sorted(files, key=lambda n: n.encode('latin-1'))
    body = bytearray()
    offsets = {}
    at = 16
    for n in names:
        offsets[n] = at
        data = files[n]
        # The first word is the space RESERVED, which counts the nine-byte
        # header: every internal file of the forty-one has reserved equal
        # to used plus nine, and WINHELP.EXE refuses a file otherwise.
        body += struct.pack('<IIB', len(data) + 9, len(data), 0) + data
        at += 9 + len(data)
    dir_entries = [(n.encode('latin-1') + b'\0', struct.pack('<I', offsets[n]))
                   for n in names]
    directory = btree(dir_entries, 'z', 4, 1024, 0x0402, 'z4')
    dir_off = at
    body += struct.pack('<IIB', len(directory) + 9, len(directory), 4) + directory
    total = 16 + len(body)
    return struct.pack('<IiiI', 0x00035F3F, dir_off, -1, total) + bytes(body)


def build(src):
    del PICS[:]
    SRCDIR[0] = os.path.dirname(os.path.abspath(src))
    title, topics = parse(src)
    if not topics:
        raise SystemExit('%s: no topics' % src)
    topic, offs = build_topic(topics)

    # |SYSTEM: magic, version 21, 1, a date of nought, no compression.
    system = struct.pack('<HHHIH', 0x036C, 21, 1, 0, 0)
    for t, d in ((1, title.encode('latin-1') + b'\0'), (2, b'\0'),
                 (3, struct.pack('<I', offs[0]))):
        system += struct.pack('<HH', t, len(d)) + d

    # |FONT
    font = struct.pack('<HHHH', len(FACES), len(DESCRIPTORS), 8,
                       8 + 20 * len(FACES))
    for f in FACES:
        font += f.encode('latin-1').ljust(20, b'\0')
    for attr, hp, fam, face in DESCRIPTORS:
        font += struct.pack('<BBBH', attr, hp, fam, face) + b'\0' * 6

    # |CONTEXT: hash -> offset, sorted as signed longs.
    ctx = {}
    for i, t in enumerate(topics):
        h = ctx_hash(t.ctx)
        if h in ctx:
            raise SystemExit('%s: context %r collides' % (src, t.ctx))
        ctx[h] = offs[i]
    context = btree([(struct.pack('<i', signed(h)), struct.pack('<I', o))
                     for h, o in sorted(ctx.items(), key=lambda x: signed(x[0]))],
                    'L', 4, 2048, 2, 'L4')

    ttl = btree([(struct.pack('<i', offs[i]),
                  t.title.encode('latin-1') + b'\0')
                 for i, t in sorted(enumerate(topics), key=lambda x: offs[x[0]])],
                'L', None, 2048, 2, 'Lz')

    maps = [(m, offs[i]) for i, t in enumerate(topics) for m in t.maps]
    ctxomap = struct.pack('<H', len(maps)) + b''.join(
        struct.pack('<II', m, o) for m, o in maps)

    files = {'|SYSTEM': system, '|TOPIC': topic, '|FONT': font,
             '|CONTEXT': context, '|TTLBTREE': ttl, '|CTXOMAP': ctxomap}
    for n, name in enumerate(PICS):
        files['|bm%d' % n] = picture_file(name)

    kw = {}
    for i, t in enumerate(topics):
        for k in t.keywords:
            kw.setdefault(k, []).append(offs[i])
    if kw:
        order = sorted(kw, key=lambda k: k.lower())
        kwdata = bytearray()
        ents = []
        for k in order:
            ents.append((k.encode('latin-1') + b'\0',
                         struct.pack('<HI', len(kw[k]), len(kwdata))))
            for o in kw[k]:
                kwdata += struct.pack('<I', o)
        kwb = btree(ents, 'z', 6, 2048, 2, 'i24')
        # |KWMAP: per leaf page, the number of its first keyword.
        hd_pages = struct.unpack_from('<H', kwb, 30)[0]
        levels = struct.unpack_from('<H', kwb, 32)[0]
        kwmap = bytearray()
        first = 0
        count = 0
        for pg in range(hd_pages):
            po = 38 + pg * 2048
            n = struct.unpack_from('<H', kwb, po + 2)[0]
            if levels > 1 and pg == struct.unpack_from('<H', kwb, 26)[0]:
                continue
            kwmap += struct.pack('<IH', first, pg)
            first += n
            count += 1
            if levels == 1:
                break
        files['|KWBTREE'] = kwb
        files['|KWDATA'] = bytes(kwdata)
        files['|KWMAP'] = struct.pack('<H', count) + bytes(kwmap)

    return container(files)


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    data = build(sys.argv[1])
    open(sys.argv[2], 'wb').write(data)
    print('%s: %d bytes' % (sys.argv[2], len(data)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
