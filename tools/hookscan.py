#!/usr/bin/env python3
"""Which hooks a set of NE binaries actually installs.

16.19 measured this and named four hook types across thirteen call
sites, and 16.40 found FOUR more - WH_KEYBOARD, WH_JOURNALRECORD,
WH_GETMESSAGE and WH_SHELL - three of them in a file it never opened:
RECORDER.DLL, which is where a macro recorder's hooks live rather than
in RECORDER.EXE, which has no SetWindowsHook call site at all. So this takes a COMPANION LIBRARY beside each binary
the way tools/neimports.py learned to in 16.24 - and for the same
reason, which is that a static import is resolved by the loader rather
than by a call a program makes, so a library is part of the program
whether or not anything says its name.

The hook id is the FIRST argument of SetWindowsHook and PASCAL pushes
left to right, so at a call site it is the push furthest from the call -
three pushes back, because the second argument is a far pointer and
takes two. Anything that computes it rather than pushing an immediate is
reported as unreadable rather than guessed at, which is the rule
tools/lmscan.py already follows for LocalAlloc's flags.

The SECOND argument is that far pointer, so --procs prints the OFFSET
half of it - which is what the site pushes, in whichever segment the
relocation there names, rather than an entry number this tool resolves.
That is enough to find the procedure and disassemble it, which is what
makes the cost of refusing a hook measurable rather than estimated:
16.39 read WINTUTOR's CBT procedure that way and found eight of its nine
cases returning zero, and 16.40 read RECORDER.DLL's three.
"""
import re
import subprocess
import sys
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NEDUMP = os.path.join(ROOT, 'build/nedump')

NAMES = {
    -1: 'WH_MSGFILTER',     0: 'WH_JOURNALRECORD', 1: 'WH_JOURNALPLAYBACK',
    2: 'WH_KEYBOARD',       3: 'WH_GETMESSAGE',    4: 'WH_CALLWNDPROC',
    5: 'WH_CBT',            6: 'WH_SYSMSGFILTER',  7: 'WH_MOUSE',
    8: 'WH_HARDWARE',       9: 'WH_DEBUG',
}

SEGLINE = re.compile(r'^\s*(\d+)\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)')
RELOC = re.compile(r'USER\.@121\s+(.*)')
OFFS = re.compile(r'0x([0-9a-f]{4})')
DIS = re.compile(r'^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*(.*)$')


def segments(path):
    """The code segments: number, file offset, file length."""
    out = subprocess.run([NEDUMP, path], capture_output=True, text=True).stdout
    segs, on = [], False
    for line in out.splitlines():
        if line.startswith('Segment table'):
            on = True
            continue
        if on:
            m = SEGLINE.match(line)
            if not m:
                if segs:
                    break
                continue
            if 'CODE' in line:
                segs.append((int(m.group(1)), int(m.group(2), 16),
                             int(m.group(3), 16)))
    return segs


def call_sites(path):
    """Every SetWindowsHook call, as (segment, operand offset)."""
    out = subprocess.run([NEDUMP, '-v', path],
                         capture_output=True, text=True).stdout
    sites, seg = [], None
    for line in out.splitlines():
        if line.startswith('Relocations for segment'):
            seg = int(line.split()[3])
        m = RELOC.search(line)
        if m and seg is not None:
            for o in OFFS.findall(m.group(1)):
                sites.append((seg, int(o, 16)))
    return sites


def disasm(path, off, length):
    with open(path, 'rb') as f:
        f.seek(off)
        blob = f.read(length)
    tmp = '/tmp/hookscan.bin'
    with open(tmp, 'wb') as f:
        f.write(blob)
    out = subprocess.run(['objdump', '-D', '-b', 'binary', '-m', 'i8086',
                          '-M', 'intel', tmp], capture_output=True,
                         text=True).stdout
    code = {}
    order = []
    for line in out.splitlines():
        m = DIS.match(line)
        if m:
            a = int(m.group(1), 16)
            code[a] = m.group(2).strip()
            order.append(a)
    return code, sorted(order)


def hook_at(code, order, call):
    """The id three pushes before the call, and the procedure's offset.

    Returns (id, proc) with either half None when it was computed rather
    than pushed as an immediate. The procedure's offset is the LAST push
    - PASCAL pushes left to right, so the far pointer's offset ends up
    nearest the call - and it is an offset into whichever segment the
    relocation at that site names, which the entry table resolves.
    """
    i = 0
    while i < len(order) and order[i] < call:
        i += 1
    if i >= len(order) or order[i] != call:
        return None
    # order[i] IS the call, so the pushes start at i - 1. Starting at
    # i - 2 skips one and every site then reads as unreadable, which is
    # a uniform answer and therefore a symptom rather than a finding.
    pushes = []
    j = i - 1
    while j >= 0 and len(pushes) < 3:
        text = code[order[j]]
        if not text.startswith('push '):
            return (None, None)
        pushes.append(text)
        j -= 1
    if len(pushes) < 3:
        return (None, None)

    def imm(text):
        arg = text.split()[1]
        try:
            return int(arg, 16) if arg.startswith('0x') else int(arg)
        except ValueError:
            return None

    v = imm(pushes[-1])
    proc = imm(pushes[0])
    if v is not None and v > 0x8000:
        v -= 0x10000
    return (v, proc)


def companions(path):
    """The libraries that ship beside this binary.

    A static import names a module rather than a file, so the loader
    looks for NAME.DLL next to the executable - which is what nedll.c
    does and what 16.24 had to teach neimports.py. A survey that reads
    only the .EXE files in a distribution therefore cannot see a hook a
    library installs, and RECORDER is exactly that case: the .EXE has
    no SetWindowsHook site at all and the .DLL has four.
    """
    out = subprocess.run([NEDUMP, '-v', path],
                         capture_output=True, text=True).stdout
    here = os.path.dirname(os.path.abspath(path))
    found, seen = [], set()
    on = False
    for line in out.splitlines():
        if line.startswith('Module reference table'):
            on = True
            continue
        if not on:
            continue
        # The table is "  1  NAME" and ends at the first line that is not.
        # Gate on the header rather than on that shape: a line of the same
        # shape elsewhere in the dump would otherwise be read as a module,
        # and a regex that matches nothing at all is indistinguishable
        # from a distribution with no companion libraries in it.
        m = re.match(r'^\s*\d+\s+([A-Za-z0-9_]+)\s*$', line)
        if not m:
            break
        name = m.group(1).upper()
        if name in ('KERNEL', 'USER', 'GDI', 'KEYBOARD', 'SOUND'):
            continue
        for cand in (name + '.DLL', name + '.EXE', name + '.DRV'):
            p = os.path.join(here, cand)
            if os.path.exists(p) and p.upper() != path.upper():
                if p.upper() not in seen:
                    seen.add(p.upper())
                    found.append(p)
                break
    return found


def scan(path, total, procs):
    sites = call_sites(path)
    if not sites:
        return
    segs = {n: (o, l) for n, o, l in segments(path)}
    for seg, operand in sites:
        if seg not in segs:
            continue
        off, length = segs[seg]
        code, order = disasm(path, off, length)
        v, proc = hook_at(code, order, operand - 1)
        name = NAMES.get(v, 'unreadable' if v is None else 'hook %d' % v)
        extra = ''
        if procs and proc is not None:
            extra = '   proc at 0x%04x' % proc
        print('%-24s seg %-3d 0x%04x  %-20s%s'
              % (os.path.basename(path), seg, operand - 1, name, extra))
        total[name] = total.get(name, 0) + 1


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    procs = '--procs' in sys.argv[1:]
    total, done = {}, set()
    for path in args:
        for p in [path] + companions(path):
            if p.upper() in done:
                continue
            done.add(p.upper())
            scan(p, total, procs)
    print()
    for name, n in sorted(total.items(), key=lambda kv: -kv[1]):
        print('%4d  %s' % (n, name))


main()
