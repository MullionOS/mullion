#!/usr/bin/env python3
"""What the shipped applications ask the GLOBAL heap for.

The same pair of questions `lmscan.py` asks of the local heap, one heap
along, in one file so that the two halves cannot drift apart:

  - WHICH of the global-heap entry points each binary imports, and in
    particular whether it ever calls GlobalUnlock. A program that
    allocates a block, LOCKS it and FREES it without unlocking is
    telling us something about what Windows did: that free succeeded on
    the machine the program shipped for, or the program would not have
    worked.

  - WHICH GlobalAlloc call sites ask for GMEM_MOVEABLE and which for
    GMEM_FIXED. In Windows a FIXED global block has no lock count - the
    handle is the selector, nothing could move it, and there is nothing
    for a lock to pin - so GlobalLock on one is a pointer and not a
    reference. A kernel that counts a lock on every block refuses to
    free exactly the blocks a program is entitled to free.

GlobalAlloc's arguments are PASCAL, so they are pushed left to right:
the flags WORD first and then the size DWORD high word first, which puts
the flags THREE pushes before the call where LocalAlloc's are two.

**The stated limitation**, and it is the same one lmscan.py carries: the
second half reads the immediate pushes immediately before each patched
far call rather than decoding the frame, so a flags word computed at run
time is invisible and counts as unknown. It under-reports both answers
and invents neither, which is the right direction to be wrong in when
the question is whether the work is needed at all.

  usage: gmscan.py <module.exe> [more.exe ...]
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import neimports as ni

CALLS = ['GLOBALALLOC', 'GLOBALLOCK', 'GLOBALUNLOCK', 'GLOBALREALLOC',
         'GLOBALFREE', 'GLOBALSIZE', 'GLOBALFLAGS', 'GLOBALHANDLE',
         'GLOBALCOMPACT', 'GLOBALWIRE', 'GLOBALUNWIRE', 'GLOBALDOSALLOC',
         'GLOBALDOSFREE', 'GLOBALNOTIFY', 'LOCKSEGMENT', 'UNLOCKSEGMENT']

WANT_ALLOC = set(['KERNEL.15', 'KERNEL.GLOBALALLOC'])
GMEM_MOVEABLE = 0x0002


def imports_of(path, names):
    """The global-heap entry points one binary imports, in CALLS order.

    `wanted_by` is keyed by (module, NAME) rather than by module, which
    is what 16.36 recorded costing a measurement that read as a finding
    and 16.38 nearly repeated.
    """
    w = ni.wanted_by(path, names)
    have = set(n for (mod, n) in w if mod == 'KERNEL')
    return [c for c in CALLS if c in have]


def alloc_sites(d):
    """Every patched GlobalAlloc call site, as (segment number, code, site).

    The walk is `lmscan.py`'s - one relocation record can cover several
    sites through the non-additive chain, which is the thing milestone 7
    recorded and which a reader that takes one site per record gets
    wrong on the second call to an import.
    """
    nepos = struct.unpack_from('<I', d, 0x3C)[0]
    shift = struct.unpack_from('<H', d, nepos + 0x32)[0]
    nsegs = struct.unpack_from('<H', d, nepos + 0x1C)[0]
    segtab = nepos + struct.unpack_from('<H', d, nepos + 0x22)[0]
    modtab = nepos + struct.unpack_from('<H', d, nepos + 0x28)[0]
    nmods = struct.unpack_from('<H', d, nepos + 0x1E)[0]
    impnames = nepos + struct.unpack_from('<H', d, nepos + 0x2A)[0]

    def modname(i):
        if i < 1 or i > nmods:
            return '?'
        off = struct.unpack_from('<H', d, modtab + (i - 1) * 2)[0]
        p = impnames + off
        return d[p + 1:p + 1 + d[p]].decode('latin-1')

    def impname(off):
        p = impnames + off
        return d[p + 1:p + 1 + d[p]].decode('latin-1')

    out = []
    for s in range(1, nsegs + 1):
        e = segtab + (s - 1) * 8
        sector, flen, flags, _alloc = struct.unpack_from('<HHHH', d, e)
        if flags & 1:                   # DATA
            continue
        foff = sector << shift
        n = flen or 0x10000
        seg = d[foff:foff + n]

        p = foff + n
        if p + 2 > len(d):
            continue
        count = struct.unpack_from('<H', d, p)[0]
        p += 2
        for _ in range(count):
            if p + 8 > len(d):
                break
            _atype, rtype, off, t1, t2 = struct.unpack_from('<BBHHH', d, p)
            p += 8
            if rtype & 3 == 1:
                what = '%s.%d' % (modname(t1), t2)
            elif rtype & 3 == 2:
                what = '%s.%s' % (modname(t1), impname(t2).upper())
            else:
                continue
            if what not in WANT_ALLOC:
                continue

            if rtype & 4:               # additive: one site, no chain
                chain = [off]
            else:
                seen, cur, chain = set(), off, []
                while (cur != 0xFFFF and cur not in seen
                       and cur + 2 <= len(seg)):
                    seen.add(cur)
                    chain.append(cur)
                    cur = struct.unpack_from('<H', seg, cur)[0]
            for c in chain:
                out.append((s, seg, c))
    return out


def push_run(seg, call):
    """The longest run of immediate pushes ending exactly at `call`.

    Walking backwards is ambiguous, because 0x68 and 0x6A are both a
    push and either byte can be somebody else's operand - so every start
    in the window is tried and only a decode that lands exactly on the
    call counts. Returns the pushed values in program order.
    """
    best = []
    for start in range(max(0, call - 24), call):
        i, vals = start, []
        while i < call:
            if seg[i] == 0x6A and i + 2 <= call:
                vals.append(seg[i + 1])
                i += 2
            elif seg[i] == 0x68 and i + 3 <= call:
                vals.append(struct.unpack_from('<H', seg, i + 1)[0])
                i += 3
            else:
                break
        if i == call and len(vals) > len(best):
            best = vals
    return best


def flags_of(seg, site):
    """'moveable', 'fixed' or 'unknown' for one GlobalAlloc site."""
    call = site - 1                     # the 9A of the far call
    if call < 1 or seg[call] != 0x9A:
        return 'unknown'
    run = push_run(seg, call)
    if len(run) < 3:
        return 'unknown'
    return 'moveable' if run[-3] & GMEM_MOVEABLE else 'fixed'


def main():
    paths = sys.argv[1:]
    if not paths:
        print(__doc__)
        return 1

    names = ni.win16_names(ni.lib_paths())
    tot = {'moveable': 0, 'fixed': 0, 'unknown': 0}
    rows, never_unlock, fixed_never_unlock = [], [], []

    print('%-14s %5s %9s %6s %8s  %s'
          % ('MODULE', 'sites', 'moveable', 'fixed', 'unknown', 'imports'))

    for path in paths:
        b = os.path.basename(path)
        try:
            d = open(path, 'rb').read()
        except OSError:
            continue
        if d[:2] != b'MZ' or len(d) < 0x40:
            continue
        nepos = struct.unpack_from('<I', d, 0x3C)[0]
        if nepos + 0x40 > len(d) or d[nepos:nepos + 2] != b'NE':
            continue

        imp = imports_of(path, names)
        if not imp:
            continue

        n = {'moveable': 0, 'fixed': 0, 'unknown': 0}
        for _seg_no, seg, site in alloc_sites(d):
            n[flags_of(seg, site)] += 1
        for k in n:
            tot[k] += n[k]

        if ('GLOBALLOCK' in imp and 'GLOBALFREE' in imp
                and 'GLOBALUNLOCK' not in imp):
            never_unlock.append(b)
            if n['fixed']:
                fixed_never_unlock.append(b)

        rows.append(b)
        print('%-14s %5d %9d %6d %8d  %s'
              % (b, sum(n.values()), n['moveable'], n['fixed'], n['unknown'],
                 ' '.join(c[6:] for c in imp)))

    print()
    print('%d of %d binaries use the global heap' % (len(rows), len(paths)))
    print('%d GlobalAlloc sites: %d MOVEABLE, %d fixed, %d not readable here'
          % (sum(tot.values()), tot['moveable'], tot['fixed'],
             tot['unknown']))
    print('%d lock and free and NEVER unlock: %s'
          % (len(never_unlock), ', '.join(never_unlock) or '-'))
    print('%d of those allocate a FIXED block, so a free of one must'
          ' succeed while locked: %s'
          % (len(fixed_never_unlock), ', '.join(fixed_never_unlock) or '-'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
