#!/bin/sh
# mkbigdisk.sh OUT - a sparse 12 GB disk with two partitions, NTFS and
# exFAT, each holding \BIGIMAGE.ISO, an ISO 9660 image of 4.5 GB made by
# mkbigiso.py, itself sparse - and the storage check's own small files,
# so that the volumes pass it too. The check for disk images past 4 GB
# (imgdev.c) mounts each copy when the disk is attached; nothing else
# needs it, so it is not one of the disks `make disks` builds, and it
# belongs somewhere that keeps holes - not /mnt/c:
#
#   sh tools/mkbigdisk.sh /tmp/mullionbig.img
#   QEMU_EXTRA="-drive file=/tmp/mullionbig.img,format=raw,if=ide,index=2"
#
# Needs mkntfs, mkfs.exfat, sfdisk, an ntfs-3g mount and an exfat-fuse
# mount through sudo, and build/disk.img for the small files - `make
# disks` first. The image goes into the exFAT volume through
# tools/exfatput.py, because exfat-fuse fills every cluster of a file it
# grows; fsck.exfat checks what that wrote.
set -e
OUT=${1:-/tmp/mullionbig.img}
WORK=$(mktemp -d)
trap 'sudo umount "$WORK/mnt" 2>/dev/null || true; [ -n "$LOOP" ] && sudo losetup -d "$LOOP" 2>/dev/null; rm -rf "$WORK"' EXIT
LOOP=
SIX=$((6 * 1024 * 1024 * 1024))

python3 "$(dirname "$0")/mkbigiso.py" "$WORK/BIGIMAGE.ISO"
D=build/disk.img@@1048576
mkdir -p "$WORK/small/SUB"
for f in HELLO.TXT BIG.DAT LongFileName.txt; do mcopy -n -i $D "::/$f" "$WORK/small/"; done
mcopy -n -i $D ::/SUB/DEEP.TXT "$WORK/small/SUB/"

rm -f "$OUT"
truncate -s $((2 * SIX + 2 * 1048576)) "$OUT"
printf 'label: dos\nstart=2048, size=%d, type=7\nstart=%d, size=%d, type=7\n' \
    $((SIX / 512)) $((2048 + SIX / 512)) $((SIX / 512)) | sfdisk -q "$OUT"

# NTFS, through ntfs-3g, which keeps a sparse copy sparse.
truncate -s $SIX "$WORK/p1.img"
mkntfs -Q -F -L MULLIONBIG "$WORK/p1.img" > /dev/null 2>&1
mkdir -p "$WORK/mnt"
sudo ntfs-3g "$WORK/p1.img" "$WORK/mnt" -o loop
sudo cp --sparse=always "$WORK/BIGIMAGE.ISO" "$WORK/mnt/BIGIMAGE.ISO"
sudo cp -r "$WORK/small/." "$WORK/mnt/"
sudo umount "$WORK/mnt"
dd if="$WORK/p1.img" of="$OUT" bs=1M seek=1 conv=sparse,notrunc status=none
rm -f "$WORK/p1.img"

# exFAT: the small files through exfat-fuse, the image by hand.
truncate -s $SIX "$WORK/p2.img"
mkfs.exfat -L MULLIONBGX "$WORK/p2.img" > /dev/null
LOOP=$(sudo losetup -f --show "$WORK/p2.img")
sudo mount.exfat-fuse "$LOOP" "$WORK/mnt"
sudo cp -r "$WORK/small/." "$WORK/mnt/"
sudo umount "$WORK/mnt"
sudo losetup -d "$LOOP"; LOOP=
python3 "$(dirname "$0")/exfatput.py" "$WORK/p2.img" BIGIMAGE.ISO "$WORK/BIGIMAGE.ISO"
fsck.exfat -n "$WORK/p2.img" | tail -1
dd if="$WORK/p2.img" of="$OUT" bs=1M seek=$((1 + SIX / 1048576)) conv=sparse,notrunc status=none

echo "mkbigdisk: $OUT, $(du -h "$OUT" | cut -f1) on disk"
