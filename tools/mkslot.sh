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
cp LICENSE "$DIR/LICENSE.TXT"
cp fonts/LICENSE-DejaVu.txt "$DIR/LICENSE-DEJAVU.TXT"
cp fonts/LICENSE-Liberation.txt "$DIR/LICENSE-LIBERATION.TXT"
