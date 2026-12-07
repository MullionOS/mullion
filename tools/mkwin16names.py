#!/usr/bin/env python3
"""
mkwin16names.py - the Win16 API, name by ordinal, out of an import library.

WHY THIS EXISTS. When a module asks for KERNEL.91 and this kernel does
not have it, "no export KERNEL.91" is a number rather than a fact. The
same problem was solved for system calls in 12.15 by `sysname.c`, and the
lesson recorded there was that naming what was wanted turns "it stopped
here" into a list of work. This is that instrument for the 16-bit side.

WHERE THE NAMES COME FROM, which matters more than the code. They are
read out of Open Watcom's own `windows.lib` - an import library, whose
entire content is a mapping from a public API name to a public module
and ordinal. Nothing here is remembered, transcribed or inferred:
CLAUDE.md's rule is that an unknown value is a question to resolve
rather than a judgement call to make, and reciting Win16 ordinals from
memory is exactly the failure that produced the Windows 95 chrome twice.

Open Watcom is under the Sybase Open Watcom Public License and is open
source, so reading it is a licence question rather than a contamination
one - and the rule in decision 8 is about Microsoft's sources, which
this is not. What is extracted is in any case the published API surface
of Windows 3.x, which is documented in the SDK this project already
works from.

An OMF library is a sequence of records. An import definition is a
COMENT (0x88) with class 0xA0 and subtype 0x01:

    ordinal-flag  1 byte    1 = imported by ordinal, 0 = by name
    internal      pstring   what the linker calls it
    module        pstring   KERNEL, USER, GDI, ...
    ordinal       2 bytes   if the flag is set
    exported      pstring   otherwise; empty means "same as internal"
"""

import sys
import collections


def pstring(buf, i):
    n = buf[i]
    return buf[i + 1:i + 1 + n].decode('ascii', 'replace'), i + 1 + n


def imports(path):
    """Every (module, ordinal, name) an import library defines.

    FOUND BY SIGNATURE RATHER THAN BY WALKING THE RECORDS, which is the
    one thing here worth knowing. An OMF library is not a flat sequence:
    its members start on page boundaries with padding between them, so a
    reader that adds each record's length to find the next one desyncs at
    the first gap. The first version of this did exactly that and found
    two entry points out of nine hundred - a number small enough to
    notice, which is the only reason it did not quietly become the
    table.
    """
    buf = open(path, 'rb').read()
    out = []
    i = 0

    while True:
        i = buf.find(b'\x88', i)
        if i < 0 or i + 6 > len(buf):
            break

        length = buf[i + 1] | (buf[i + 2] << 8)
        body = buf[i + 3:i + 3 + length]
        i += 1

        if len(body) < 4 or body[1] != 0xA0 or body[2] != 0x01:
            continue

        try:
            by_ordinal = body[3]
            internal, j = pstring(body, 4)
            module, j = pstring(body, j)

            if by_ordinal:
                if j + 2 > len(body):
                    continue
                ordinal = body[j] | (body[j + 1] << 8)
                name = internal
            else:
                exported, j = pstring(body, j)
                ordinal = 0
                name = exported or internal
        except IndexError:
            continue

        if ordinal:
            out.append((module.upper(), ordinal, name.upper()))

    return out


def exports(path):
    """Every (module, ordinal, name) an NE module EXPORTS, out of its own
    name tables.

    **THE SECOND SOURCE, AND IT EXISTS BECAUSE THE FIRST ONE HAS HOLES.**
    An import library is a vendor's statement about an API, and Open
    Watcom ships one for KERNEL, USER, GDI, COMMDLG, SHELL, MMSYSTEM,
    DDEML, TOOLHELP and VER - and for nothing else. COMMCTRL, OLECLI,
    OLESVR and SCONFIG are real modules that real applications import
    from, and every one of their ordinals read as a bare number: the
    same failure 16.17 found when the table was one library instead of
    ten, and which that milestone recorded as "a measurement that cannot
    name a thing plans around a guess about it".

    A Win16 DLL says its own names. The resident table holds the ones
    the loader keeps in memory and the non-resident table the rest, and
    between them they are the module's published surface - which is
    exactly what an import library is a copy of. Reading it is the same
    black-box observation as reading a module's imports, which this
    project has done since milestone 16, and decision 8 is about
    Microsoft's SOURCE rather than its binaries.

    Both tables are the same shape: a length byte, that many characters,
    a word of ordinal, and a zero length to end. The FIRST entry of each
    is not an export - it is the module's name in one and its
    description in the other, both with ordinal zero - which is why the
    walk keeps only non-zero ordinals rather than skipping a fixed
    number of bytes.

    **AND THE NON-RESIDENT TABLE'S DECLARED LENGTH IS NOT TO BE
    TRUSTED.** COMMCTRL.DLL says zero and has fifteen exports in it, and
    that is not one file being odd: of the 287 NE modules in the 3.11
    distribution, **157 declare a length of zero while having a table**.
    More than half. So the terminator is what bounds the walk and the
    length is a cap only when it is non-zero - which is the right way
    round anyway, because a zero-length field cannot be told from a
    field nobody filled in.
    """
    buf = open(path, 'rb').read()
    if len(buf) < 0x40 or buf[0:2] != b'MZ':
        return []
    hdr = int.from_bytes(buf[0x3C:0x40], 'little')
    if hdr + 0x40 > len(buf) or buf[hdr:hdr + 2] != b'NE':
        return []

    def table(at, end):
        found = []
        i = at
        while i < end and i < len(buf):
            n = buf[i]
            if not n:
                break
            if i + 1 + n + 2 > len(buf):
                break
            name = buf[i + 1:i + 1 + n].decode('ascii', 'replace')
            ordinal = int.from_bytes(buf[i + 1 + n:i + 3 + n], 'little')
            if ordinal:
                found.append((name.upper(), ordinal))
            i += n + 3
        return found

    resident = hdr + int.from_bytes(buf[hdr + 0x26:hdr + 0x28], 'little')
    nonres = int.from_bytes(buf[hdr + 0x2C:hdr + 0x30], 'little')
    nonres_len = int.from_bytes(buf[hdr + 0x30:hdr + 0x32], 'little')

    # The module's own name is the resident table's first entry, and it
    # is what an importer writes in its module reference table - not the
    # file's name, which may differ.
    module = None
    i = resident
    if i < len(buf) and buf[i]:
        module = buf[i + 1:i + 1 + buf[i]].decode('ascii', 'replace').upper()
    if not module:
        return []

    out = []
    for name, ordinal in table(resident, len(buf)):
        out.append((module, ordinal, name))
    end = nonres + nonres_len if nonres_len else len(buf)
    for name, ordinal in table(nonres, end):
        out.append((module, ordinal, name))
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        print('usage: mkwin16names.py <windows.lib> [more.lib ...] '
              '[COMMCTRL.DLL ...]')
        return 1

    #
    # AN IMPORT LIBRARY WINS OVER A MODULE'S OWN TABLE, which matters
    # in one direction only: a library is the name a PROGRAM was
    # compiled against, and a module may export the same ordinal under
    # an internal spelling as well. Where both speak, the vendor's
    # published name is the one a 1993 binary's author saw - so the
    # libraries are read first and `setdefault` keeps them.
    #
    seen = {}
    libs = [p for p in sys.argv[1:] if p.lower().endswith('.lib')]
    mods = [p for p in sys.argv[1:] if not p.lower().endswith('.lib')]

    for path in libs:
        for module, ordinal, name in imports(path):
            seen.setdefault((module, ordinal), name)
    for path in mods:
        for module, ordinal, name in exports(path):
            seen.setdefault((module, ordinal), name)

    by_mod = collections.defaultdict(dict)
    for (module, ordinal), name in seen.items():
        by_mod[module][ordinal] = name

    print('/*')
    print(' * win16names_gen.c - GENERATED by tools/mkwin16names.py.')
    print(' * Do not hand-edit: the source of truth is an import library,')
    print(' * and a name typed in here by hand is a name nobody measured.')
    print(' */')
    print()
    print('#include "win16name.h"')
    print()
    print('const struct win16_name g_win16_names[] = {')

    for module in sorted(by_mod):
        for ordinal in sorted(by_mod[module]):
            print('    { "%s", %d, "%s" },'
                  % (module, ordinal, by_mod[module][ordinal]))

    print('};')
    print()
    print('const int g_win16_name_count ='
          ' (int)(sizeof(g_win16_names) / sizeof(g_win16_names[0]));')

    total = sum(len(v) for v in by_mod.values())
    sys.stderr.write('mkwin16names: %d entry points across %d modules\n'
                     % (total, len(by_mod)))
    for module in sorted(by_mod, key=lambda k: -len(by_mod[k])):
        sys.stderr.write('  %-10s %4d\n' % (module, len(by_mod[module])))

    return 0


if __name__ == '__main__':
    sys.exit(main())
