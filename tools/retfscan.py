#!/usr/bin/env python3
"""retfscan.py - how many argument bytes each exported function pops.

A PASCAL function cleans its caller's stack with `retf N`, so N is the
size of its arguments. For an entry point the SDK headers give no
prototype for - an undocumented or internal one - that number is the one
thing a stub needs and the one thing nothing else can say. It is read
here out of the module's own code: the entry table names where each
exported function begins, and the first far return after that is its
epilogue.

What is kept is NUMBERS ONLY - module, ordinal, name, bytes - which is
the black-box measurement this project has made of these binaries since
milestone 16; nothing of the code goes anywhere. The binaries are
somebody's own copy of the 3.11 media and are never in this tree.

    python3 tools/retfscan.py DIR            # writes spec/retf_gen.txt

DIR holds the expanded modules: KRNL386.EXE, USER.EXE, GDI.EXE and the
rest of MODULE_FILES. Needs objdump (binutils) for the 8086 decoding.

**The control** is every entry point whose size a hand-written spec file
already records: the scanner's answer for each is compared with it, and
the agreement is printed. A reading is kept only when it is certain:
every far return before the next exported function says the same N, the
first came before any unconditional far jump or near return, and none is
a bare `retf` - which USER's small functions use after popping their
arguments by hand, and which therefore says nothing. And the function
has to build its own frame (`mov bp,sp`) before it returns: USER's WNet
entries are nine bytes that call a shared helper and then `retf 8`, and
a helper reached that way can rearrange the stack itself.
"""

import os
import re
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MODULE_FILES = {
    'KERNEL': 'KRNL386.EXE', 'USER': 'USER.EXE', 'GDI': 'GDI.EXE',
    'KEYBOARD': 'KEYBOARD.DRV', 'COMMDLG': 'COMMDLG.DLL',
    'SHELL': 'SHELL.DLL', 'MMSYSTEM': 'MMSYSTEM.DLL',
    'TOOLHELP': 'TOOLHELP.DLL', 'LZEXPAND': 'LZEXPAND.DLL',
    'VER': 'VER.DLL', 'OLECLI': 'OLECLI.DLL', 'OLESVR': 'OLESVR.DLL',
    'WIN87EM': 'WIN87EM.DLL', 'DDEML': 'DDEML.DLL',
}

WALK = 4096          # bytes looked at past an entry before giving up


def find_file(d, name):
    for f in os.listdir(d):
        if f.upper() == name:
            return os.path.join(d, f)
    return None


def read_ne(path):
    d = open(path, 'rb').read()
    ne = struct.unpack_from('<H', d, 0x3C)[0]
    if d[ne:ne + 2] != b'NE':
        raise ValueError('%s is not an NE' % path)
    ent_off, ent_len = struct.unpack_from('<HH', d, ne + 0x04)
    nseg = struct.unpack_from('<H', d, ne + 0x1C)[0]
    seg_tab = ne + struct.unpack_from('<H', d, ne + 0x22)[0]
    res_names = ne + struct.unpack_from('<H', d, ne + 0x26)[0]
    shift = struct.unpack_from('<H', d, ne + 0x32)[0] or 9
    nonres = struct.unpack_from('<I', d, ne + 0x2C)[0]

    segs = []
    for i in range(nseg):
        off, ln, fl, mn = struct.unpack_from('<HHHH', d, seg_tab + i * 8)
        start = off << shift
        size = ln or (0x10000 if off else 0)
        segs.append({'data': bool(fl & 1), 'bytes': d[start:start + size]
                     if off else b''})

    entries = {}
    p, o, end = ne + ent_off, 1, ne + ent_off + ent_len
    while p < end:
        cnt, typ = d[p], d[p + 1]
        p += 2
        if cnt == 0:
            break
        if typ == 0:
            o += cnt
            continue
        for _ in range(cnt):
            if typ == 0xFF:
                if d[p + 1:p + 3] != b'\xcd\x3f':
                    raise ValueError('%s: a movable entry without INT 3Fh'
                                     % path)
                seg, off = d[p + 3], struct.unpack_from('<H', d, p + 4)[0]
                p += 6
            else:
                seg, off = typ, struct.unpack_from('<H', d, p + 1)[0]
                p += 3
            entries[o] = (seg, off)
            o += 1

    names = {}

    def name_table(q, limit=None):
        q0 = q
        while True:
            n = d[q]
            if n == 0 or (limit and q - q0 >= limit):
                return
            nm = d[q + 1:q + 1 + n].decode('latin-1')
            ordn = struct.unpack_from('<H', d, q + 1 + n)[0]
            names[ordn] = nm.upper()
            q += 3 + n
    name_table(res_names)
    if nonres:
        name_table(nonres)
    return segs, entries, names


LINE = re.compile(r'^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(\S+)\s*(.*)$')


def disasm(blob, start, stop):
    with tempfile.NamedTemporaryFile(delete=False) as t:
        t.write(blob)
        tn = t.name
    try:
        out = subprocess.run(
            ['objdump', '-D', '-b', 'binary', '-m', 'i8086',
             '--start-address=%d' % start, '--stop-address=%d' % stop, tn],
            capture_output=True, text=True).stdout
    finally:
        os.unlink(tn)
    ins = []
    for ln in out.splitlines():
        m = LINE.match(ln)
        if m:
            ins.append((int(m.group(1), 16), m.group(3), m.group(4)))
    return ins


def args_of(seg, off, others):
    """Bytes popped by the function at OFF, or None when not certain.

    Every far return between OFF and the next exported function has to
    say the same N, and a bare `retf` says nothing: USER's small
    functions pop their arguments by hand and then return with one."""
    stop = min([x for x in others if x > off] + [off + WALK,
                                                   len(seg['bytes'])])
    seen, frame = set(), False
    for addr, op, rest in disasm(seg['bytes'], off, stop):
        if op == 'mov' and rest.replace(' ', '') == '%sp,%bp':
            frame = True
        if op == 'lret':
            m = re.match(r'\$0x([0-9a-f]+)', rest)
            if not m or not frame:
                return None
            seen.add(int(m.group(1), 16))
            continue
        if not seen and (op in ('ret', 'ljmp', 'iret', 'hlt')):
            return None
        if op.startswith('(bad'):
            break
    return seen.pop() if len(seen) == 1 else None


def scan(path):
    segs, entries, names = read_ne(path)
    starts = {}
    for o, (s, off) in entries.items():
        starts.setdefault(s, []).append(off)
    out = {}
    for o, (s, off) in sorted(entries.items()):
        if s == 0xFE or s < 1 or s > len(segs) or segs[s - 1]['data']:
            continue
        n = args_of(segs[s - 1], off, starts[s])
        if n is not None and n % 2 == 0 and n <= 64:
            out[o] = (names.get(o, '@%d' % o), n)
    return out


def read_specs():
    """(module, ordinal) -> argument bytes, from the hand-written specs -
    mkstubs.py's own reader, so the two cannot disagree about a spec."""
    sys.path.insert(0, os.path.join(ROOT, 'tools'))
    import mkstubs
    return {k: v[1] for k, v in mkstubs.read_specs().items()
            if v[1] is not None}


def main():
    if len(sys.argv) != 2 or not os.path.isdir(sys.argv[1]):
        raise SystemExit(__doc__)
    have = read_specs()
    rows, agree, checked, wrong = [], 0, 0, []
    for mod in sorted(MODULE_FILES):
        path = find_file(sys.argv[1], MODULE_FILES[mod])
        if not path:
            print('retfscan: no %s in %s' % (MODULE_FILES[mod], sys.argv[1]))
            continue
        got = scan(path)
        for o, (name, n) in sorted(got.items()):
            rows.append('%-9s %4d %-28s %d' % (mod, o, name, n))
            if (mod, o) in have:
                checked += 1
                if have[(mod, o)] == n:
                    agree += 1
                else:
                    wrong.append('%s.%d %s: the spec says %d, the code %d'
                                 % (mod, o, name, have[(mod, o)], n))
        print('retfscan: %-9s %4d entry points read' % (mod, len(got)))
    print('retfscan: the code agrees with %d of %d entry points the spec '
          'files size' % (agree, checked))
    for w in wrong:
        print('  ' + w)
    hdr = ['# retf_gen.txt - GENERATED by tools/retfscan.py, do not hand-edit.',
           '#',
           '# module, ordinal, name, and the argument bytes the function',
           "# pops, read off the `retf N` that ends it in the module's own",
           '# code. Numbers only; the binaries are never in this tree.',
           '# tools/mkstubs.py sizes a stub from here when the SDK has no',
           '# prototype for it.', '']
    open(os.path.join(ROOT, 'spec', 'retf_gen.txt'), 'w',
         newline='\n').write('\n'.join(hdr + rows) + '\n')
    print('retfscan: %d readings written to spec/retf_gen.txt' % len(rows))


if __name__ == '__main__':
    main()
