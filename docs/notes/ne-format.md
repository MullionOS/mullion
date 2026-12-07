# NE (New Executable) format notes

Working reference for the loader. Offsets in the NE header are relative to
the header itself, which sits at the file offset stored in the MZ stub's
`e_lfanew` (0x3C).

## Header fields that matter

| Offset | Field |
| --- | --- |
| 0x00 | signature 'NE' |
| 0x04 | entry table offset, length at 0x06 |
| 0x0C | program flags; bits 0-1 DGROUP kind, 0x8000 = DLL |
| 0x0E | auto data segment number (DGROUP) |
| 0x10 | initial heap, 0x12 initial stack |
| 0x14 | entry CS:IP, segment number in the high word |
| 0x18 | initial SS:SP |
| 0x1C | segment count, 0x1E module reference count |
| 0x22 | segment table, 0x24 resource table, 0x26 resident names |
| 0x28 | module reference table, 0x2A imported names |
| 0x2C | non-resident name table, absolute file offset |
| 0x32 | sector shift (usually 9, meaning 512 bytes) |

## Segment table

8 bytes per entry: sector offset (shift left by the sector shift; 0 means no
file data), length in file, flags, minimum allocation.

A length or allocation of 0 means 65536. Real binaries rely on this.

Flags: 0x0001 DATA, 0x0010 MOVEABLE, 0x0020 SHAREABLE, 0x0040 PRELOAD,
0x0100 has relocations, 0x1000 DISCARDABLE.

## Relocations

Immediately after a segment's file data, if the RELOCINFO flag is set: a
count word, then 8-byte records.

```
byte 0   address type: 0 LOBYTE, 2 SELECTOR, 3 FAR_ADDR, 5 OFFSET
byte 1   reloc type: 0 INTERNAL, 1 IMPORTORDINAL, 2 IMPORTNAME, 3 OSFIXUP
                     | 0x04 ADDITIVE
word 2   offset of the first patch site within the segment
words 4-7  target, per type
```

Targets:

- INTERNAL: segment byte (0xFF means a movable entry, resolved through the
  entry table), then offset word (or entry ordinal).
- IMPORTORDINAL: module index (1-based into the module reference table),
  ordinal.
- IMPORTNAME: module index, offset into the imported names table.

### The chain

This is the one that bites. For a non-additive fixup the word at the patch
site is not program data: it holds the offset of the next site needing the
same value. Walk it, writing the resolved value at each stop, reading the
next offset before overwriting. Terminate on 0xFFFF or on a self-reference.

Additive fixups have no chain: a single site, and the value is added to what
is already there rather than replacing it.

## Entry table

Bundles: `[count][type]`. A count of 0 ends the table.

- type 0x00: `count` unused ordinals, no per-entry data.
- type 0xFF: movable, 6 bytes each: flags, `CD 3F` (INT 3Fh), segment,
  offset word.
- otherwise: fixed in segment `type`, 3 bytes each: flags, offset word.

The `INT 3Fh` is the entry thunk. When the segment has been discarded,
executing it traps into the loader, which reloads the segment and patches
the thunk into a real far jump. Even if discarding is not implemented yet,
parse it correctly and assert on it.

## Name tables

Counted strings `[len][chars]` each followed by an ordinal word, terminated
by a zero length byte. The first entry in the resident table is the module
name with ordinal 0; the first in the non-resident table is the module
description.
