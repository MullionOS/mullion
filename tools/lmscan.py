#!/usr/bin/env python3
"""What the shipped applications ask the LOCAL heap for.

Two questions, in one file so that they cannot drift apart - which is
the rule `neimports.py` follows for the same reason:

  - WHICH of the local-heap entry points each binary imports, and in
    particular whether it ever calls LocalLock. A program that allocates
    a MOVEABLE block and never locks it is reading the handle itself,
    which in Windows is a handle-table entry holding the block's address
    and here IS the block. That is the difference 16.2 recorded as one
    "a program cannot tell", and WRITE.EXE is the program that tells.

  - WHICH LocalAlloc call sites ask for LMEM_MOVEABLE. The flags are the
    FIRST of two PASCAL arguments, so they are pushed before the size and
    land further from the call.

**The stated limitation**: the second half reads the immediate pushes in
the sixteen bytes before each patched far call rather than decoding the
frame, so a flags word computed at run time is invisible and counts as
unknown. It under-reports MOVEABLE and never over-reports it, which is
the right direction to be wrong in for sizing work.

  usage: lmscan.py <module.exe> [more.exe ...]
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import neimports as ni

CALLS = ['LOCALALLOC', 'LOCALLOCK', 'LOCALUNLOCK', 'LOCALREALLOC',
         'LOCALFREE', 'LOCALSIZE', 'LOCALFLAGS', 'LOCALHANDLEDELTA',
         'LOCALINIT', 'LOCALCOMPACT', 'LOCALHANDLE', 'LOCALSHRINK']

WANT_ALLOC = set(['KERNEL.5', 'KERNEL.LOCALALLOC'])
FLAGBITS = 0x0FFF                       # nothing above LMEM_DISCARDABLE
LMEM_MOVEABLE = 0x0002


def imports_of(path, names):
    """The local-heap entry points one binary imports, in CALLS order.

    `wanted_by` is keyed by (module, NAME) rather than by module, which
    is what 16.36 recorded costing a measurement that read as a finding.
    """
    w = ni.wanted_by(path, names)
    have = set(n for (mod, n) in w if mod == 'KERNEL')
    return [c for c in CALLS if c in have]


def alloc_sites(d):
    """Every patched LocalAlloc call site, as (segment, bytes, offset)."""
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
        sector, flen, flags, alloc = struct.unpack_from('<HHHH', d, e)
        if flags & 1:                   # DATA
            continue
        foff = sector << shift
        n = flen or 0x10000
        seg = d[foff:foff + n]

        p = foff + n
        count = struct.unpack_from('<H', d, p)[0]
        p += 2
        for _ in range(count):
            atype, rtype, off, t1, t2 = struct.unpack_from('<BBHHH', d, p)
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


def immediates(seg, call):
    """The immediate pushes in the sixteen bytes before a call."""
    out = []
    i = max(0, call - 16)
    while i < call:
        if seg[i] == 0x6A and i + 1 < call:
            out.append(seg[i + 1])
            i += 2
        elif seg[i] == 0x68 and i + 2 < call:
            out.append(struct.unpack_from('<H', seg, i + 1)[0])
            i += 3
        else:
            i += 1
    return out


def flags_of(seg, site):
    """'moveable', 'fixed' or 'unknown' for one LocalAlloc site."""
    call = site - 1                     # the 9A of the far call
    if call < 0 or seg[call] != 0x9A:
        return 'unknown'
    imm = [v for v in immediates(seg, call) if not (v & ~FLAGBITS)]
    if len(imm) < 2:
        return 'unknown'
    return 'moveable' if imm[-2] & LMEM_MOVEABLE else 'fixed'


def main():
    paths = sys.argv[1:]
    if not paths:
        print(__doc__)
        print('usage: lmscan.py <module.exe> [more.exe ...]')
        return 1

    names = ni.win16_names(ni.lib_paths())
    tot = {'moveable': 0, 'fixed': 0, 'unknown': 0}
    rows, never_lock, moveable_never_lock = [], [], []

    print('%-14s %5s %9s %6s %8s  %s'
          % ('MODULE', 'sites', 'moveable', 'fixed', 'unknown', 'imports'))

    for path in paths:
        b = os.path.basename(path)
        d = open(path, 'rb').read()
        if d[:2] != b'MZ':
            continue
        nepos = struct.unpack_from('<I', d, 0x3C)[0]
        if d[nepos:nepos + 2] != b'NE':
            continue

        imp = imports_of(path, names)
        if not imp:
            continue

        n = {'moveable': 0, 'fixed': 0, 'unknown': 0}
        for _seg_no, seg, site in alloc_sites(d):
            n[flags_of(seg, site)] += 1
        for k in n:
            tot[k] += n[k]

        if 'LOCALALLOC' in imp and 'LOCALLOCK' not in imp:
            never_lock.append(b)
            if n['moveable']:
                moveable_never_lock.append(b)

        rows.append(b)
        print('%-14s %5d %9d %6d %8d  %s'
              % (b, sum(n.values()), n['moveable'], n['fixed'], n['unknown'],
                 ' '.join(c[5:] for c in imp)))

    print()
    print('%d of %d binaries use the local heap' % (len(rows), len(paths)))
    print('%d LocalAlloc sites: %d MOVEABLE, %d fixed, %d not readable here'
          % (sum(tot.values()), tot['moveable'], tot['fixed'],
             tot['unknown']))
    print('%d allocate and NEVER lock: %s'
          % (len(never_lock), ', '.join(never_lock) or '-'))
    print('%d of those ask for MOVEABLE, so they read the handle itself: %s'
          % (len(moveable_never_lock),
             ', '.join(moveable_never_lock) or '-'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
