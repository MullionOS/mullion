#!/usr/bin/env python3
"""mcitab.py - an MCI driver's command table, read out of its resource.

    python3 tools/mcitab.py DRIVER.DRV OFFSET LENGTH

**A DRIVER'S COMMAND TABLE IS A MEASUREMENT OF WHAT IT ANSWERED.** An
MCI driver that adds commands carries them as an RCDATA resource, which
the string interface parses: each entry a NUL-terminated keyword, a
DWORD value and a WORD type - a command and its message number, then
its flags, integers, strings and rectangles with their bits, closed by
an end marker. So every command and flag MCIAVI.DRV answered can be read
without running it, which is what milestone 32 built the AVIVideo
device from rather than from a memory of digitalv.h.

The offset and length are the resource's, as `build/nedump` prints them
(MCIAVI.DRV's is RCDATA "MCIAVI"). The driver is somebody's own copy;
none is in this tree.
"""
import struct
import sys

TYPES = {0: 'COMMAND', 1: 'STRING', 2: 'INTEGER', 3: 'END_COMMAND',
         4: 'RETURN', 5: 'FLAG', 6: 'END_LIST', 7: 'RECT', 8: 'CONSTANT',
         9: 'END_CONSTANT'}


def main(path, off, ln):
    b = open(path, 'rb').read()[off:off + ln]
    p = 0
    while p < len(b):
        e = b.find(b'\0', p)
        if e < 0:
            break
        name = b[p:e].decode('latin1')
        p = e + 1
        if p + 6 > len(b):
            break
        val, typ = struct.unpack('<IH', b[p:p + 6])
        p += 6
        t = TYPES.get(typ, str(typ))
        if t == 'COMMAND':
            print('%-14s 0x%04x' % (name, val))
        elif t == 'END_LIST':
            print('end of list')
            break
        elif t != 'END_COMMAND':
            print('    %-12s %-22s 0x%08x' % (t, name, val))


if __name__ == '__main__':
    main(sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3]))
