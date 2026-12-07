#!/usr/bin/env python3
"""
mkne.py - build a small synthetic NE binary for testing the parser.

Produces a two-segment module with a multi-site fixup chain, an additive
fixup, fixed and movable entry-table entries, two module references, and a
resource table. Useful for exercising a loader before pointing it at a real
1993 binary, where a bug looks like a crash three seconds later instead of
a diff in a dump.
"""

import struct
import sys

ALIGN_SHIFT = 9
SECTOR = 1 << ALIGN_SHIFT


def w(v):
    return struct.pack('<H', v)


def d(v):
    return struct.pack('<I', v)


def pstr(s):
    b = s.encode('ascii')
    return bytes([len(b)]) + b


# --- tables that live directly after the NE header ------------------------

NE_BASE = 0x40
NE_HDR_LEN = 0x40
tables = bytearray()


def rel():
    """Offset of the current end of tables, relative to the NE header."""
    return NE_HDR_LEN + len(tables)


# Segment table: filled in later once segment file offsets are known.
seg_tab_rel = rel()
tables += bytes(2 * 8)

# Resource table
rsrc_tab_rel = rel()
rsrc = bytearray()
rsrc += w(4)                                   # alignment shift
rsrc += w(0x8004) + w(1) + d(0)                # type MENU, 1 resource
rsrc_nameinfo_at = len(rsrc)
rsrc += w(0) + w(0) + w(0x0010) + w(0x8001) + w(0) + w(0)   # patched below
rsrc += w(0)                                   # end of type list
tables += rsrc

# Resident name table
res_tab_rel = rel()
tables += pstr('TESTAPP') + w(0)
tables += pstr('WINMAIN') + w(1)
tables += b'\x00'

# Module reference table (patched after the imported name table is laid out)
mod_tab_rel = rel()
tables += bytes(2 * 2)

# Imported name table
imp_tab_rel = rel()
imp = bytearray(b'\x00')                       # offset 0 is a null entry
off_kernel = len(imp); imp += pstr('KERNEL')
off_user = len(imp);   imp += pstr('USER')
off_createwindow = len(imp); imp += pstr('CreateWindow')
tables += imp

struct.pack_into('<HH', tables, mod_tab_rel - NE_HDR_LEN, off_kernel, off_user)

# Entry table
entry_off_rel = rel()
entry = bytearray()
entry += bytes([2, 1])                         # 2 fixed entries in segment 1
entry += bytes([1]) + w(0x0000)
entry += bytes([1]) + w(0x0120)
entry += bytes([1, 0xFF])                      # 1 movable entry
entry += bytes([1]) + b'\xCD\x3F' + bytes([1]) + w(0x0200)
entry += bytes([0])                            # end of bundles
entry_len = len(entry)
tables += entry

# --- segment images -------------------------------------------------------

CODE_LEN = 0x0400
DATA_LEN = 0x0100

code = bytearray(b'\x90' * CODE_LEN)

# Chained fixup: three patch sites threaded through the segment image.
# Each site holds the offset of the next; 0xFFFF ends the chain.
struct.pack_into('<H', code, 0x0010, 0x0040)
struct.pack_into('<H', code, 0x0040, 0x0080)
struct.pack_into('<H', code, 0x0080, 0xFFFF)

# Single-site chained fixup.
struct.pack_into('<H', code, 0x0100, 0xFFFF)

# Additive fixup site: real data, added to rather than chained through.
struct.pack_into('<H', code, 0x0140, 0x1234)

relocs = bytearray()
relocs += w(3)
#          addr type, reloc type,      site,   target words
relocs += bytes([3, 1]) + w(0x0010) + w(1) + w(91)                 # KERNEL.@91
relocs += bytes([5, 2]) + w(0x0100) + w(2) + w(off_createwindow)   # USER.CreateWindow
relocs += bytes([2, 0 | 4]) + w(0x0140) + w(2) + w(0x0000)         # additive, internal

code_with_relocs = bytes(code) + bytes(relocs)
data = bytes(DATA_LEN)

# --- assemble -------------------------------------------------------------

out = bytearray()

# MZ stub
mz = bytearray(0x40)
struct.pack_into('<H', mz, 0x00, 0x5A4D)
struct.pack_into('<H', mz, 0x02, 0x0040)
struct.pack_into('<H', mz, 0x04, 0x0002)
struct.pack_into('<I', mz, 0x3C, NE_BASE)
out += mz

ne = bytearray(NE_HDR_LEN)
out += ne
out += tables

# Pad to a sector boundary, then lay down the segment images.
while len(out) % SECTOR:
    out += b'\x00'
code_off = len(out)
out += code_with_relocs
while len(out) % SECTOR:
    out += b'\x00'
data_off = len(out)
out += data
while len(out) % SECTOR:
    out += b'\x00'

# Resource data, aligned to the resource shift.
while len(out) % 16:
    out += b'\x00'
rsrc_off = len(out)
rsrc_data = b'MENU' + bytes(28)
out += rsrc_data

# Non-resident name table.
nrname_off = len(out)
nrn = pstr('TESTAPP synthetic NE module') + w(0) + b'\x00'
out += nrn

# Patch the segment table.
seg_tab_abs = NE_BASE + seg_tab_rel
struct.pack_into('<HHHH', out, seg_tab_abs,
                 code_off >> ALIGN_SHIFT, CODE_LEN, 0x0140, CODE_LEN)  # CODE|PRELOAD|RELOCS
struct.pack_into('<HHHH', out, seg_tab_abs + 8,
                 data_off >> ALIGN_SHIFT, DATA_LEN, 0x0051, DATA_LEN + 0x400)  # DATA|MOVEABLE|PRELOAD

# Patch the resource nameinfo now that the data offset is known.
struct.pack_into('<HH', out, NE_BASE + rsrc_tab_rel + rsrc_nameinfo_at,
                 rsrc_off >> 4, (len(rsrc_data) + 15) >> 4)

# NE header.
h = NE_BASE
struct.pack_into('<H', out, h + 0x00, 0x454E)
out[h + 0x02] = 5
out[h + 0x03] = 30
struct.pack_into('<H', out, h + 0x04, entry_off_rel)
struct.pack_into('<H', out, h + 0x06, entry_len)
struct.pack_into('<I', out, h + 0x08, 0)
struct.pack_into('<H', out, h + 0x0C, 0x0001)      # SINGLEDATA, application
struct.pack_into('<H', out, h + 0x0E, 2)           # DGROUP is segment 2
struct.pack_into('<H', out, h + 0x10, 0x0400)      # heap
struct.pack_into('<H', out, h + 0x12, 0x0800)      # stack
struct.pack_into('<I', out, h + 0x14, (1 << 16) | 0x0000)   # CS:IP
struct.pack_into('<I', out, h + 0x18, (2 << 16) | 0x0000)   # SS:SP
struct.pack_into('<H', out, h + 0x1C, 2)
struct.pack_into('<H', out, h + 0x1E, 2)
struct.pack_into('<H', out, h + 0x20, len(nrn))
struct.pack_into('<H', out, h + 0x22, seg_tab_rel)
struct.pack_into('<H', out, h + 0x24, rsrc_tab_rel)
struct.pack_into('<H', out, h + 0x26, res_tab_rel)
struct.pack_into('<H', out, h + 0x28, mod_tab_rel)
struct.pack_into('<H', out, h + 0x2A, imp_tab_rel)
struct.pack_into('<I', out, h + 0x2C, nrname_off)
struct.pack_into('<H', out, h + 0x30, 1)           # movable entry count
struct.pack_into('<H', out, h + 0x32, ALIGN_SHIFT)
struct.pack_into('<H', out, h + 0x34, 0)
out[h + 0x36] = 2                                  # Windows
out[h + 0x37] = 0

path = sys.argv[1] if len(sys.argv) > 1 else 'test.exe'
open(path, 'wb').write(out)
print(f'wrote {path}, {len(out)} bytes')
