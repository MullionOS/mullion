#!/bin/sh
#
# mkslot.sh - what one of mullion.img's system slots holds, milestone 24.4.
#
#   usage: tools/mkslot.sh DIR VERSION KERNEL MODULE...
#
# Written into DIR:
#
#   kernel.elf     the kernel
#   each module    under its own name
#   modules.cfg    the module2 lines GRUB's menu entries `source`, in
#                  the order given - so which modules load is a file in
#                  the slot, and an update that adds one needs no new menu
#   VERSION        the release, e.g. 2026.12.1, or "dev" for a build
#                  that is not one: the updater then checks and reports
#                  and never installs over it
#   LICENSE*.TXT   the notices the files above are distributed under
#
# And what installing this system on a disk needs, milestone 25 - in the
# slot rather than beside it, so that an update brings the installer's
# side along and a stick of any release can install the release it runs:
#
#   grub-disk.cfg    the menu an installed disk boots: this one, telling
#                    the kernel `sys=MULLIONDSK home=MULLION`
#   core-disk.img    GRUB's BIOS core image, finding MULLIONDSK, already
#   mbr-disk.bin     pointed at LBA 2048, and the MBR code that loads it
#   bootx64-disk.efi GRUB for UEFI, finding MULLIONDSK
#
# The same script makes both slots of mullion.img (tools/mkimg.sh) and
# a release (tools/mkrelease.sh), so the two cannot disagree about what
# a slot is.

set -e
DIR=${1:?usage: mkslot.sh DIR VERSION KERNEL MODULE...}
VERSION=${2:?usage: mkslot.sh DIR VERSION KERNEL MODULE...}
KERNEL=${3:?usage: mkslot.sh DIR VERSION KERNEL MODULE...}
shift 3

rm -rf "$DIR"
mkdir -p "$DIR"
cp "$KERNEL" "$DIR/kernel.elf"
: > "$DIR/modules.cfg"
for m in "$@"; do
    b=$(basename "$m")
    cp "$m" "$DIR/$b"
    # ${slot} is GRUB's, expanded when the menu entry sources this file
    printf 'module2 /slots/${slot}/%s %s\n' "$b" "$b" >> "$DIR/modules.cfg"
done
printf '%s\n' "$VERSION" > "$DIR/VERSION"
# The system's own files that live on C: - Control Panel's applets and
# the help - which the kernel copies out of the slot that booted, so that
# an update brings them as it brings the kernel (update.c, system_files).
# Not modules: GRUB loads only what modules.cfg names.
for h in build/help/*.hlp; do
    [ -f "$h" ] || continue
    cp "$h" "$DIR/$(basename "$h" .hlp | tr a-z A-Z).HLP"
done
[ -f build/wmain.cpl ] && cp build/wmain.cpl "$DIR/WMAIN.CPL"
# And the Wi-Fi cards' firmware, under the 8.3 names MAP.txt gives, so
# that a driver added in a release brings its firmware with it.
grep -v '^#' firmware/intel/MAP.txt | while read -r fw short; do
    [ -n "$fw" ] && cp "firmware/intel/$fw" "$DIR/$short"
done
cp LICENSE "$DIR/LICENSE.TXT"
cp fonts/LICENSE-DejaVu.txt "$DIR/LICENSE-DEJAVU.TXT"
cp fonts/LICENSE-Liberation.txt "$DIR/LICENSE-LIBERATION.TXT"

# The installer's pieces. The early config is the stick's with the
# installed disk's label; the BIOS core goes at LBA 2048, which is where
# src/kernel/install.c puts the BIOS boot partition.
TOOLS=$(cd "$(dirname "$0")" && pwd)
W=$(mktemp -d)
printf 'search --no-floppy --label MULLIONDSK --set=root\nset prefix=($root)/boot/grub\n' \
    > "$W/early.cfg"
grub-mkimage -O i386-pc -o "$W/core.img" -c "$W/early.cfg" -p /boot/grub \
    biosdisk part_gpt fat search search_label normal
grub-mkimage -O x86_64-efi -o "$DIR/bootx64-disk.efi" -c "$W/early.cfg" \
    -p /boot/grub part_gpt fat search search_label normal
python3 -I "$TOOLS/biosboot.py" --pieces "$DIR" /usr/lib/grub/i386-pc/boot.img \
    "$W/core.img" 2048 >/dev/null
SLOTS=1 DISK=1 sh "$TOOLS/mkgrubcfg.sh" "$DIR/grub-disk.cfg" "$@"
rm -rf "$W"
