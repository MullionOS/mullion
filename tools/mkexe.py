#!/usr/bin/env python3
"""
mkexe.py - wrap a flat 16-bit binary in a real, runnable NE.

tools/mkne.py builds a synthetic module for exercising the dumper; its code
segment is filler and is never executed. This builds the other kind: a
module whose code really runs, with relocations that really have to be
applied correctly, so that the in-kernel loader is tested by something that
fails loudly rather than by a diff of a dump.

    mkexe.py <code.bin> <code.sym> <out.exe>

The symbol file is nm output over the linked 16-bit object, used to find
the patch sites by name. Keeping the sites as symbols rather than constants
means editing hello.S cannot silently move a relocation somewhere harmless.
"""

import struct
import sys

ALIGN_SHIFT = 9
SECTOR = 1 << ALIGN_SHIFT

NE_BASE = 0x40
NE_HDR_LEN = 0x40

MESSAGE = b'hello from a real NE module'

# Address types.
NR_LOBYTE, NR_SELECTOR, NR_FAR_ADDR, NR_OFFSET = 0, 2, 3, 5
# Relocation types.
NRT_INTERNAL, NRT_ORDINAL, NRT_NAME, NRT_OSFIXUP = 0, 1, 2, 3
NRT_ADDITIVE = 0x04


# The OS fixup kinds. The letter is the segment register the site's
# instruction uses - E is ES, C is CS, S is SS - and D is the plain case
# with no override, W a wait of its own. See neload.c, where the loader
# checks a site holds the instruction its kind names.
FP_FIDRQQ = 5
FP_FIERQQ = 4
FP_FIWRQQ = 6

# The offset in DGROUP where the coprocessor's operands live, kept clear
# of the message above it.
FP_DATA = 0x20


def w(v):
    return struct.pack('<H', v)


def pstr(s):
    b = s.encode('ascii') if isinstance(s, str) else s
    return bytes([len(b)]) + b


def read_symbols(path):
    """nm output to {name: value}. Only the patch sites are of interest."""
    syms = {}
    for line in open(path):
        parts = line.split()
        if len(parts) == 3:
            value, _type, name = parts
            try:
                syms[name] = int(value, 16)
            except ValueError:
                pass
    return syms


def build(code_bin, syms, out_path):
    code = bytearray(open(code_bin, 'rb').read())

    for need in ('fix_dgroup', 'fix_add1', 'fix_add2', 'fix_string',
                 'fix_movable', 'hello_helper',
                 'fix_fp_ld', 'fix_fp_es', 'fix_fp_div', 'fix_fp_mul',
                 'fix_fp_st', 'fix_fp_wait'):
        if need not in syms:
            raise SystemExit('mkexe: %s is not in the symbol table' % need)

    fix_dgroup = syms['fix_dgroup']
    fix_add1 = syms['fix_add1']
    fix_add2 = syms['fix_add2']
    fix_string = syms['fix_string']
    fix_movable = syms['fix_movable']
    helper_off = syms['hello_helper']

    # --- tables after the NE header -------------------------------------
    tables = bytearray()

    def rel():
        return NE_HDR_LEN + len(tables)

    seg_tab_rel = rel()
    tables += bytes(2 * 8)

    #
    # An empty resource table is TWO words, not one: the alignment shift
    # comes first and the terminating type id second. Only the terminator
    # was emitted, so anything reading this found shift 0 and then took
    # the resident name table for a resource type - which nedump reported
    # as fifty-eight thousand reads past the end of the file.
    #
    # It never mattered to the kernel, whose loader does not read
    # resources, and that is exactly why it survived: a generator's
    # output is only as checked as the thing that consumes it.
    #
    rsrc_tab_rel = rel()
    tables += w(0)                              # alignment shift
    tables += w(0)                              # no resources: end of list

    res_tab_rel = rel()
    tables += pstr('HELLO') + w(0)
    tables += pstr('MAIN') + w(1)
    tables += b'\x00'

    mod_tab_rel = rel()
    tables += bytes(1 * 2)                      # one module reference

    imp_tab_rel = rel()
    imp = bytearray(b'\x00')                    # offset 0 is the null entry
    off_win311 = len(imp); imp += pstr('WIN311')
    off_teststring = len(imp); imp += pstr('TESTSTRING')
    tables += imp

    struct.pack_into('<H', tables, mod_tab_rel - NE_HDR_LEN, off_win311)

    #
    # Two bundles, so the loader has to walk rather than index: a fixed
    # entry at ordinal 1 and a MOVABLE one at ordinal 2.
    #
    # A movable entry is six bytes - flags, a literal INT 3Fh, the segment
    # number and the offset - and the INT 3Fh is what Windows executed
    # when the segment had been discarded, to trap into the loader and
    # bring it back. Nothing here discards, so it is never executed; it is
    # emitted because the format says so and because the loader treats it
    # as an assertion that the bundles were parsed correctly.
    #
    entry_off_rel = rel()
    entry = bytearray()
    entry += bytes([1, 1])                      # one fixed entry in segment 1
    entry += bytes([1]) + w(0)                  # @1 MAIN, offset 0
    entry += bytes([1, 0xFF])                   # one movable entry
    entry += bytes([1]) + b'\xCD\x3F' + bytes([1]) + w(helper_off)
    entry += bytes([0])                         # end of bundles
    entry_len = len(entry)
    tables += entry

    # --- the fixup chains, threaded through the code image --------------
    #
    # The word at a patch site is not data before the loader runs: it is
    # the offset of the next site needing the same value. 0xFFFF ends it.
    struct.pack_into('<H', code, fix_add1, fix_add2)
    struct.pack_into('<H', code, fix_add2, 0xFFFF)
    struct.pack_into('<H', code, fix_string, 0xFFFF)
    struct.pack_into('<H', code, fix_dgroup, 0xFFFF)
    struct.pack_into('<H', code, fix_movable, 0xFFFF)

    relocs = bytearray()
    relocs += w(10)
    relocs += bytes([NR_FAR_ADDR, NRT_ORDINAL]) + w(fix_add1) + w(1) + w(2)
    relocs += bytes([NR_FAR_ADDR, NRT_NAME]) + w(fix_string) \
            + w(1) + w(off_teststring)
    relocs += bytes([NR_SELECTOR, NRT_INTERNAL]) + w(fix_dgroup) \
            + bytes([2, 0]) + w(0)
    #
    # Segment 0xFF is not a segment: it means the target is an entry table
    # ORDINAL, and the loader looks up where that entry currently lives.
    #
    relocs += bytes([NR_FAR_ADDR, NRT_INTERNAL]) + w(fix_movable) \
            + bytes([0xFF, 0]) + w(2)

    # AN OS FIXUP OF OUR OWN, milestone 16.11.
    #
    # The shape is not a choice: every one of the 1204 OS fixups in the
    # shipped 3.11 distribution is an OFFSET address type with the
    # additive bit set, and the target's FIRST word is the kind. So this
    # emits exactly what a 1993 linker emitted, and the kernel's loader
    # meets the same record here that it meets in CALC.EXE.
    #
    # There is no chain. An additive relocation names one site, and in
    # any case the word at the site is an INSTRUCTION - writing a chain
    # link into it would be writing over the very thing being checked.
    for site, kind in ((syms['fix_fp_ld'],   FP_FIDRQQ),
                       (syms['fix_fp_es'],   FP_FIERQQ),
                       (syms['fix_fp_div'],  FP_FIDRQQ),
                       (syms['fix_fp_mul'],  FP_FIDRQQ),
                       (syms['fix_fp_st'],   FP_FIDRQQ),
                       (syms['fix_fp_wait'], FP_FIWRQQ)):
        relocs += bytes([NR_OFFSET, NRT_OSFIXUP | NRT_ADDITIVE]) \
                + w(site) + w(kind) + w(0)

    code_len = len(code)
    code_image = bytes(code) + bytes(relocs)

    data = bytearray(MESSAGE + b'\x00')

    # The three constants the coprocessor reads, and the word it writes
    # back. hello.S names them by their offsets, so they are laid at a
    # fixed place rather than wherever the message happens to end - and
    # the message not reaching them is checked rather than assumed.
    if len(data) > FP_DATA:
        raise SystemExit('mkexe: the message runs into the FP constants')
    data += bytes(FP_DATA - len(data))
    data += w(355) + w(113) + w(10000) + w(0)
    data_len = len(data)

    # --- assemble --------------------------------------------------------
    out = bytearray()

    mz = bytearray(0x40)
    struct.pack_into('<H', mz, 0x00, 0x5A4D)
    struct.pack_into('<H', mz, 0x02, 0x0040)
    struct.pack_into('<H', mz, 0x04, 0x0002)
    struct.pack_into('<I', mz, 0x3C, NE_BASE)
    out += mz

    out += bytearray(NE_HDR_LEN)
    out += tables

    while len(out) % SECTOR:
        out += b'\x00'
    code_off = len(out)
    out += code_image
    while len(out) % SECTOR:
        out += b'\x00'
    data_off = len(out)
    out += data
    while len(out) % SECTOR:
        out += b'\x00'

    nrname_off = len(out)
    nrn = pstr('HELLO, a runnable NE module') + w(0) + b'\x00'
    out += nrn

    # Segment table. The data segment asks for far more than it holds on
    # disk, because DGROUP carries the heap and the stack as well.
    seg_tab_abs = NE_BASE + seg_tab_rel
    struct.pack_into('<HHHH', out, seg_tab_abs,
                     code_off >> ALIGN_SHIFT, code_len, 0x0140, code_len)
    struct.pack_into('<HHHH', out, seg_tab_abs + 8,
                     data_off >> ALIGN_SHIFT, data_len, 0x0041, 0x2000)

    h = NE_BASE
    struct.pack_into('<H', out, h + 0x00, 0x454E)
    out[h + 0x02] = 5
    out[h + 0x03] = 30
    struct.pack_into('<H', out, h + 0x04, entry_off_rel)
    struct.pack_into('<H', out, h + 0x06, entry_len)
    struct.pack_into('<I', out, h + 0x08, 0)
    struct.pack_into('<H', out, h + 0x0C, 0x0001)       # SINGLEDATA
    struct.pack_into('<H', out, h + 0x0E, 2)            # DGROUP is segment 2
    struct.pack_into('<H', out, h + 0x10, 0x0400)       # heap
    struct.pack_into('<H', out, h + 0x12, 0x0800)       # stack
    struct.pack_into('<I', out, h + 0x14, (1 << 16) | 0x0000)   # CS:IP
    struct.pack_into('<I', out, h + 0x18, (2 << 16) | 0x0000)   # SS:SP
    struct.pack_into('<H', out, h + 0x1C, 2)            # segments
    struct.pack_into('<H', out, h + 0x1E, 1)            # module references
    struct.pack_into('<H', out, h + 0x20, len(nrn))
    struct.pack_into('<H', out, h + 0x22, seg_tab_rel)
    struct.pack_into('<H', out, h + 0x24, rsrc_tab_rel)
    struct.pack_into('<H', out, h + 0x26, res_tab_rel)
    struct.pack_into('<H', out, h + 0x28, mod_tab_rel)
    struct.pack_into('<H', out, h + 0x2A, imp_tab_rel)
    struct.pack_into('<I', out, h + 0x2C, nrname_off)
    struct.pack_into('<H', out, h + 0x30, 0)            # no movable entries
    struct.pack_into('<H', out, h + 0x32, ALIGN_SHIFT)
    struct.pack_into('<H', out, h + 0x34, 0)
    out[h + 0x36] = 2                                   # Windows
    out[h + 0x37] = 0

    open(out_path, 'wb').write(out)
    print('mkexe: wrote %s, %d bytes, code %d, chain %s -> %s -> end'
          % (out_path, len(out), code_len, hex(fix_add1), hex(fix_add2)))


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    build(sys.argv[1], read_symbols(sys.argv[2]), sys.argv[3])


if __name__ == '__main__':
    main()
