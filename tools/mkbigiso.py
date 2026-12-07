#!/usr/bin/env python3
"""
mkbigiso.py OUT - an ISO 9660 image larger than 4 GB, written SPARSE.

The check for milestone 21's images past 4 GB needs a disk image whose
bytes past the 4 GB mark are read, and writing four and a half gigabytes
of zeros to make one is a minute of disk for nothing. So this writes the
format by hand - ECMA-119's primary volume descriptor, a terminator, a
root directory and a path table - with HEAD.TXT in the first blocks and
TAIL.TXT at 4.5 GiB, and seeks over the gap, which a filesystem that has
holes keeps as one.

What the kernel's check reads (imgdev.c, img_big_selftest): both files'
text, the image's size, and a read of TAIL.TXT through an NTFS file past
4 GB - which is the path that was 32 bits until 21.
"""
import struct
import sys

BLOCK = 2048
HEAD = b'head of a big image\r\n'
TAIL = b'tail of a big image, past 4 GB\r\n'
TAIL_LBA = (4608 * 1024 * 1024) // BLOCK           # 4.5 GiB
VOLUME = TAIL_LBA + 1


def both16(v):
    return struct.pack('<H', v) + struct.pack('>H', v)


def both32(v):
    return struct.pack('<I', v) + struct.pack('>I', v)


def date7():
    return bytes([126, 12, 6, 12, 0, 0, 0])         # 2026-12-06 12:00


def record(name, lba, size, flags):
    body = (both32(lba) + both32(size) + date7() + bytes([flags, 0, 0])
            + both16(1) + bytes([len(name)]) + name)
    length = 1 + 1 + len(body)
    if length % 2:
        body += b'\0'
        length += 1
    return bytes([length, 0]) + body


def pvd(root):
    d = bytearray(BLOCK)
    d[0] = 1
    d[1:6] = b'CD001'
    d[6] = 1
    d[8:40] = b'MULLION'.ljust(32)
    d[40:72] = b'BIGCD'.ljust(32)
    d[80:88] = both32(VOLUME)
    d[120:124] = both16(1)
    d[124:128] = both16(1)
    d[128:132] = both16(BLOCK)
    d[132:140] = both32(10)                          # path table size
    d[140:144] = struct.pack('<I', 19)
    d[148:152] = struct.pack('>I', 20)
    d[156:156 + len(root)] = root
    d[881] = 1
    return bytes(d)


def main():
    out = sys.argv[1]
    root_self = record(b'\0', 18, BLOCK, 2)
    root_dir = (root_self + record(b'\1', 18, BLOCK, 2)
                + record(b'HEAD.TXT;1', 21, len(HEAD), 0)
                + record(b'TAIL.TXT;1', TAIL_LBA, len(TAIL), 0))
    term = bytearray(BLOCK)
    term[0] = 255
    term[1:6] = b'CD001'
    term[6] = 1
    ptl = bytes([1, 0]) + struct.pack('<I', 18) + struct.pack('<H', 1) + b'\0\0'
    ptm = bytes([1, 0]) + struct.pack('>I', 18) + struct.pack('>H', 1) + b'\0\0'

    with open(out, 'wb') as f:
        f.truncate(VOLUME * BLOCK)
        f.seek(16 * BLOCK)
        f.write(pvd(root_self))
        f.write(bytes(term))
        f.write(root_dir.ljust(BLOCK, b'\0'))
        f.write(ptl.ljust(BLOCK, b'\0'))
        f.write(ptm.ljust(BLOCK, b'\0'))
        f.seek(21 * BLOCK)
        f.write(HEAD)
        f.seek(TAIL_LBA * BLOCK)
        f.write(TAIL.ljust(BLOCK, b'\0'))
    print('mkbigiso: %s, %d bytes, TAIL.TXT at block %d'
          % (out, VOLUME * BLOCK, TAIL_LBA))


main()
