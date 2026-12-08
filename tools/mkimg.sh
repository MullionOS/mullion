#!/bin/sh
#
# mkimg.sh - mullion.img, the updatable stick, milestone 24.3.
#
#   usage: tools/mkimg.sh OUT KERNEL MODULE...
#
#   RELEASE=2026.12.1 says which release the slots hold, in their VERSION
#   file; without it they carry this tree's own number, the last release
#   and the commits since (tools/buildver.sh), so that the stick sorts
#   against releases, test builds and dev builds and can be updated.
#
#   LOGPART=FILE puts a FAT volume made elsewhere in as partition 4,
#   at its own size, instead of the 64 MiB one made here - which is how
#   a builder's own image with installed programs on its C: is made.
#
# mullion.iso is the live image: boot it, try it, change nothing - its
# system is on ISO 9660, which cannot be written. This is the other one,
# written to a stick the same way (Rufus in DD mode, dd, Etcher), with
# the system on FAT32 in two slots, so that an update can be written into
# the slot not running and fall back by itself if it does not come up.
# The installer will copy this layout onto an internal disk.
#
#   1  BIOS boot   1 MiB    GRUB's BIOS core image (tools/biosboot.py)
#   2  EFI         32 MiB   EFI/BOOT/BOOTX64.EFI
#   3  MULLIONSYS  192 MiB  /boot/grub: the menu, grubenv, GRUB's modules
#                           /slots/A and /slots/B: a kernel and its modules
#   4  MULLIONLOG  64 MiB   C:\MULLION and the boot logs, as on the ISO
#
# Both slots are filled at build time, so a fresh stick has a whole spare
# system. Both GRUB images carry the same three-line early config: find
# MULLIONSYS by its label and read the menu from there, which is what
# makes the two firmwares boot one menu.
#
# Built without root, in a directory on WSL's own filesystem - /mnt/c's
# sync has wedged partitioning tools here before - and copied out once.

set -e
OUT=${1:?usage: mkimg.sh OUT KERNEL MODULE...}
KERNEL=${2:?usage: mkimg.sh OUT KERNEL MODULE...}
shift 2
TOOLS=$(cd "$(dirname "$0")" && pwd)
HERE=$(pwd)

W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

MIB=2048                                # sectors
P1=2048;            P1N=$MIB
P2=$((P1 + P1N));   P2N=$((32 * MIB))
P3=$((P2 + P2N));   P3N=$((192 * MIB))
P4=$((P3 + P3N));   P4N=$((64 * MIB))
if [ -n "$LOGPART" ]; then
    [ -s "$LOGPART" ] || { echo "mkimg: no $LOGPART" >&2; exit 1; }
    P4N=$(( ($(stat -c %s "$LOGPART") / 512 + MIB - 1) / MIB * MIB ))
fi
TOTAL=$((P4 + P4N + MIB))               # room for the backup GPT

truncate -s $((TOTAL * 512)) "$W/disk.img"
# Not `-q`: with it this sgdisk answers success and writes NOTHING, not
# even the protective MBR - which tools/biosboot.py's signature check
# is what caught. Quiet by redirection instead.
sgdisk -o \
    -n 1:$P1:$((P1 + P1N - 1)) -t 1:EF02 -c 1:BIOSBOOT \
    -n 2:$P2:$((P2 + P2N - 1)) -t 2:EF00 -c 2:EFI \
    -n 3:$P3:$((P3 + P3N - 1)) -t 3:0700 -c 3:MULLIONSYS \
    -n 4:$P4:$((P4 + P4N - 1)) -t 4:0700 -c 4:MULLIONLOG \
    "$W/disk.img" >/dev/null
sgdisk -v "$W/disk.img" | grep -q "No problems found" \
    || { echo "mkimg: the partition table did not take" >&2; exit 1; }

# The early config both GRUB images carry.
cat > "$W/early.cfg" <<'EOF'
search --no-floppy --label MULLIONSYS --set=root
set prefix=($root)/boot/grub
EOF
CORE_MODS="part_gpt fat search search_label normal"
grub-mkimage -O i386-pc -o "$W/core.img" -c "$W/early.cfg" -p /boot/grub \
    biosdisk $CORE_MODS
grub-mkimage -O x86_64-efi -o "$W/BOOTX64.EFI" -c "$W/early.cfg" -p /boot/grub \
    $CORE_MODS
[ $(stat -c %s "$W/core.img") -le $((P1N * 512)) ] \
    || { echo "mkimg: the BIOS core image does not fit its partition" >&2; exit 1; }

# 2: the EFI system partition.
mkfs.fat -C -F 16 -n EFI "$W/esp.img" $((P2N / 2)) >/dev/null
mmd -i "$W/esp.img" ::/EFI ::/EFI/BOOT
mcopy -i "$W/esp.img" "$W/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI

# 3: MULLIONSYS - FAT32 with 512-byte clusters, which is what 192 MiB
# needs to be FAT32 at all.
mkfs.fat -C -F 32 -s 1 -n MULLIONSYS "$W/sys.img" $((P3N / 2)) >/dev/null
mmd -i "$W/sys.img" ::/boot ::/boot/grub ::/boot/grub/i386-pc \
    ::/boot/grub/x86_64-efi ::/slots ::/slots/A ::/slots/B
SLOTS=1 sh "$TOOLS/mkgrubcfg.sh" "$W/grub.cfg" "$@"
mcopy -i "$W/sys.img" "$W/grub.cfg" ::/boot/grub/grub.cfg
grub-editenv "$W/grubenv" create
grub-editenv "$W/grubenv" set slot=A
mcopy -i "$W/sys.img" "$W/grubenv" ::/boot/grub/grubenv
mcopy -i "$W/sys.img" /usr/lib/grub/i386-pc/*.mod /usr/lib/grub/i386-pc/*.lst \
    ::/boot/grub/i386-pc/
mcopy -i "$W/sys.img" /usr/lib/grub/x86_64-efi/*.mod /usr/lib/grub/x86_64-efi/*.lst \
    ::/boot/grub/x86_64-efi/
sh "$TOOLS/mkslot.sh" "$W/slot" "${RELEASE:-$(sh "$TOOLS/buildver.sh")}" "$KERNEL" "$@"
for s in A B; do
    mcopy -i "$W/sys.img" "$W/slot"/* ::/slots/$s/
done

# 4: MULLIONLOG, made as the ISO's is.
if [ -n "$LOGPART" ]; then
    cp "$LOGPART" "$W/log.img"
else
    mkfs.fat -C -F 16 -s 8 -n MULLIONLOG "$W/log.img" $((P4N / 2)) >/dev/null
    sh "$TOOLS/mkdisk.sh" --fill "$W/log.img"
fi

dd if="$W/esp.img" of="$W/disk.img" bs=512 seek=$P2 conv=notrunc status=none
dd if="$W/sys.img" of="$W/disk.img" bs=512 seek=$P3 conv=notrunc status=none
dd if="$W/log.img" of="$W/disk.img" bs=512 seek=$P4 conv=notrunc status=none
python3 "$TOOLS/biosboot.py" "$W/disk.img" /usr/lib/grub/i386-pc/boot.img \
    "$W/core.img" $P1

cp "$W/disk.img" "$HERE/$OUT"
echo "$OUT ready: $((TOTAL / 2048)) MiB, slots A and B, modules: $(for m in "$@"; do basename "$m"; done | tr '\n' ' ')"
