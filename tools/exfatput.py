#!/usr/bin/env python3
"""
exfatput.py IMG NAME SRC - one file into the root of an exFAT volume image.

What milestone 23's check of an image past 4 GB on exFAT needs, and what
nothing on this host could do without writing every zero: exfat-fuse
fills a file's clusters as it grows it. So this writes the format by hand
- the clusters taken in the allocation bitmap as one contiguous run, a
File, Stream Extension and File Name entry set in the root with its name
hash and set checksum, NoFatChain set - and copies SRC's data in, seeking
over any megabyte that is all zeros so that a sparse source stays sparse.

It is a second implementation of exFAT's directory arithmetic, written
beside the kernel's, which is why `fsck.exfat -n` is run on what it makes
by the script that calls it: that is somebody else's reading of the same
specification.

NAME is ASCII, and its up-cased form is computed as capitals, which is
what every exFAT up-case table does for ASCII.
"""
import struct
import sys

img, name, src = sys.argv[1], sys.argv[2], sys.argv[3]
f = open(img, 'r+b')
boot = f.read(512)
if boot[3:11] != b'EXFAT   ':
    sys.exit('exfatput: %s is not exFAT' % img)
sec = 1 << boot[108]
cbytes = sec << boot[109]
fat_off = struct.unpack_from('<I', boot, 80)[0] * sec
heap = struct.unpack_from('<I', boot, 88)[0] * sec
count = struct.unpack_from('<I', boot, 92)[0]
root = struct.unpack_from('<I', boot, 96)[0]


def cl_off(c):
    return heap + (c - 2) * cbytes


def fat(c):
    f.seek(fat_off + 4 * c)
    return struct.unpack('<I', f.read(4))[0]


def chain(c):
    out = []
    while 2 <= c < count + 2 and len(out) < 1 << 20:
        out.append(c)
        c = fat(c)
    return out


# The root's entries, and where each is.
slots = []
for c in chain(root):
    f.seek(cl_off(c))
    data = f.read(cbytes)
    for i in range(0, cbytes, 32):
        slots.append((cl_off(c) + i, data[i:i + 32]))

bm = None
for off, e in slots:
    if e[0] == 0:
        break
    if e[0] == 0x81 and not e[1] & 1:
        bm = struct.unpack_from('<IQ', e, 20)
if not bm:
    sys.exit('exfatput: no allocation bitmap')

# The bitmap, through its chain.
bm_cl = chain(bm[0])
bitmap = bytearray()
for c in bm_cl:
    f.seek(cl_off(c))
    bitmap += f.read(cbytes)

size = __import__('os').path.getsize(src)
need = max(1, (size + cbytes - 1) // cbytes)


def free(i):
    return not bitmap[i >> 3] & (1 << (i & 7))


start = run = 0
for i in range(count):
    if free(i):
        if not run:
            start = i
        run += 1
        if run == need:
            break
    else:
        run = 0
if run < need:
    sys.exit('exfatput: no run of %d free clusters' % need)
for i in range(start, start + need):
    bitmap[i >> 3] |= 1 << (i & 7)
for k, c in enumerate(bm_cl):
    f.seek(cl_off(c))
    f.write(bitmap[k * cbytes:(k + 1) * cbytes])
first = start + 2

# The entry set.
u = [ord(ch) for ch in name]
upc = [ord(ch.upper()) for ch in name]
h = 0
for ch in upc:
    for b in (ch & 0xFF, ch >> 8):
        h = (((h & 1) << 15) + (h >> 1) + b) & 0xFFFF
nn = (len(u) + 14) // 15
n = 2 + nn
s = bytearray(32 * n)
stamp = (46 << 25) | (12 << 21) | (6 << 16) | (12 << 11)   # 2026-12-06 12:00
s[0] = 0x85
s[1] = n - 1
struct.pack_into('<H', s, 4, 0x20)
struct.pack_into('<III', s, 8, stamp, stamp, stamp)
s[32] = 0xC0
s[33] = 0x03                            # AllocationPossible, NoFatChain
s[35] = len(u)
struct.pack_into('<H', s, 36, h)
struct.pack_into('<Q', s, 40, size)
struct.pack_into('<I', s, 52, first)
struct.pack_into('<Q', s, 56, size)
for i, ch in enumerate(u):
    e = 64 + (i // 15) * 32
    s[e] = 0xC1
    struct.pack_into('<H', s, e + 2 + 2 * (i % 15), ch)
cs = 0
for i, b in enumerate(s):
    if i in (2, 3):
        continue
    cs = (((cs & 1) << 15) + (cs >> 1) + b) & 0xFFFF
struct.pack_into('<H', s, 2, cs)

run = 0
for k, (off, e) in enumerate(slots):
    run = run + 1 if not e[0] & 0x80 else 0
    if run == n:
        for j in range(n):
            f.seek(slots[k - n + 1 + j][0])
            f.write(s[32 * j:32 * j + 32])
        break
else:
    sys.exit('exfatput: no room in the root')

# The data, holes kept.
CH = 1 << 20
with open(src, 'rb') as g:
    pos = 0
    while True:
        b = g.read(CH)
        if not b:
            break
        if b.count(0) != len(b):
            f.seek(cl_off(first) + pos)
            f.write(b)
        pos += len(b)
f.close()
print('exfatput: %s, %d bytes in %d clusters from %d' % (name, size, need, first))
