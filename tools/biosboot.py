#!/usr/bin/env python3
"""
biosboot.py - GRUB's BIOS boot code into a GPT disk image, milestone 24.3.

    usage: biosboot.py DISK BOOT_IMG CORE_IMG CORE_LBA

What grub-bios-setup does, which is not installed here and comes in a
package that wants to manage the host's own bootloader. Three writes:

  - boot.img's code into the first 440 bytes of the MBR - the partition
    table and the protective GPT entry after them are kept;
  - the LBA of the core image's first sector into boot.img's kernel
    sector field, at 0x5C, eight bytes little-endian;
  - and the core image itself at CORE_LBA, with ITS first sector's
    blocklist - the last twelve bytes: the start sector (8), the count
    of sectors (2) and the load segment (2) - pointed at the rest.

The core image goes in the BIOS boot partition, where nothing else lives,
so it is one contiguous run and one blocklist entry describes it.
"""
import struct
import sys

disk, boot_img, core_img, core_lba = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])

boot = open(boot_img, 'rb').read()
core = open(core_img, 'rb').read()
assert len(boot) == 512, "boot.img is not one sector"
if len(core) % 512:
    core += b'\0' * (512 - len(core) % 512)
sectors = len(core) // 512
assert 1 < sectors < 0x10000, "core.img of %d sectors" % sectors

with open(disk, 'r+b') as f:
    mbr = bytearray(f.read(512))
    assert mbr[510:512] == b'\x55\xaa', "no MBR signature - partition the disk first"
    mbr[0:440] = boot[0:440]
    struct.pack_into('<Q', mbr, 0x5C, core_lba)
    f.seek(0)
    f.write(mbr)

    first = bytearray(core[0:512])
    start, count, seg = struct.unpack_from('<QHH', first, 0x1F4)
    assert seg == 0x820, "the core image's first sector is not diskboot (segment %#x)" % seg
    struct.pack_into('<QHH', first, 0x1F4, core_lba + 1, sectors - 1, seg)
    f.seek(core_lba * 512)
    f.write(bytes(first) + core[512:])

print("biosboot: boot code in the MBR, core image of %d sectors at LBA %d" % (sectors, core_lba))
