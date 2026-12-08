#!/bin/sh
#
# insttest.sh - Install Mullion end to end, milestone 25: `make test-install`.
#
# On a COPY of mullion.img, so that it stays as `make img` made it - the
# rule tools/abtest.sh learned when a test boot left five logs on the
# deliverable. The target is an empty sparse disk in /tmp, because /mnt/c
# has no holes.
#
#   1. The stick boots on q35, whose only disk controller is AHCI, with
#      the empty disk beside it and fw_cfg asking for an unattended
#      install (install.c's install_boot); the machine switches itself off
#      when it is done.
#   2. The disk is checked from outside: sgdisk -v, the partition table,
#      fsck.vfat on each of the three volumes, and what is on them.
#   3. The disk boots ALONE, under SeaBIOS and under OVMF, to the
#      desktop - from its own GRUB, with its own labels.
#   4. The disk boots with the stick still attached, which is the case the
#      labels exist for: the disk's system must not take the stick's
#      volumes for its own.
#
# NVME=1 puts the target on an NVMe controller instead of AHCI, for both
# the install and the boots from it - what most machines since about
# 2016 have, the EliteBook 820 G3 being the exception.
#
# Needs root for losetup, which fsck.vfat wants a device for.

set -e
STICK=/tmp/insttest-stick.img
DISK=/tmp/insttest-disk.img
OUT=build/insttest.txt
LOG=build/insttest.log
SIZE=${SIZE:-8G}

[ -s mullion.img ] || { echo "insttest: no mullion.img - make img first" >&2; exit 1; }
cp mullion.img "$STICK"
rm -f "$DISK"
truncate -s "$SIZE" "$DISK"
: > "$OUT"

# NAME FIRMWARE MARKER LIMIT QEMU-ARGS... - boots until MARKER is in the
# log, QEMU exits, or LIMIT seconds pass.
run() {
    name=$1 kind=$2 marker=$3 limit=$4
    shift 4
    rm -f "$LOG"
    fw=""
    if [ "$kind" = uefi ]; then
        cp /usr/share/OVMF/OVMF_VARS_4M.fd /tmp/insttest.vars
        fw="-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd"
        fw="$fw -drive if=pflash,format=raw,file=/tmp/insttest.vars"
    fi
    qemu-system-x86_64 -machine q35 $fw "$@" -nic none -m 512M \
        -display none -serial "file:$LOG" </dev/null >/dev/null 2>&1 &
    pid=$!
    i=0
    while [ $i -lt "$limit" ] && kill -0 $pid 2>/dev/null \
          && ! grep -aq "$marker" "$LOG" 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    kill $pid 2>/dev/null || true
    wait $pid 2>/dev/null || true
    sleep 1
    {
        echo "== $name ($kind, ${i}s)"
        grep -a "install: \|ab: \|vfs: [A-Z]: is\|cmdline\|FAULT\|FAILED\|msg: entering" "$LOG" \
            | tr -d '\r' | sed 's/\x1b\[[0-9;]*[A-Za-z]//g; s/^/   /'
    } >> "$OUT"
}

stick_drv="-drive file=$STICK,format=raw,if=none,id=stick"
disk_drv="-drive file=$DISK,format=raw,if=none,id=disk"
if [ "${NVME:-0}" = 1 ]; then
    dev_beside="-device nvme,serial=inst,drive=disk"
    dev_boot="-device nvme,serial=inst,drive=disk,bootindex=1"
else
    dev_beside="-device ide-hd,drive=disk,bus=ide.1"
    dev_boot="-device ide-hd,drive=disk,bus=ide.0,bootindex=1"
fi

run "the install" bios "install: unattended, switching off" 900 \
    $stick_drv -device ide-hd,drive=stick,bus=ide.0,bootindex=1 \
    $disk_drv  $dev_beside \
    -fw_cfg name=opt/mullion/autoinstall,string=1

{
    echo "== the disk from outside"
    sgdisk -v "$DISK" | grep -i "problem" | sed 's/^/   /'
    sgdisk -p "$DISK" | sed -n '/^Number/,$p' | sed 's/^/   /'
    for n in 2 3 4; do
        first=$(sgdisk -i $n "$DISK" | sed -n 's/^First sector: \([0-9]*\).*/\1/p')
        last=$(sgdisk -i $n "$DISK" | sed -n 's/^Last sector: \([0-9]*\).*/\1/p')
        dev=$(losetup -f --show -o $((first * 512)) \
              --sizelimit $(((last - first + 1) * 512)) "$DISK")
        r=$(fsck.vfat -n "$dev" 2>&1 | tail -1)
        echo "   p$n fsck: $r"
        losetup -d "$dev"
        echo "   p$n holds: $(mdir -b -i "$DISK@@$((first * 512))" :: | sed 's#^::/##' | tr '\n' ' ')"
    done
    off3=$(( $(sgdisk -i 3 "$DISK" | sed -n 's/^First sector: \([0-9]*\).*/\1/p') * 512 ))
    echo "   slot A: $(mdir -b -i "$DISK@@$off3" ::/slots/A | wc -l) files," \
         "slot B: $(mdir -b -i "$DISK@@$off3" ::/slots/B | wc -l)"
    echo "   grubenv: $(mtype -i "$DISK@@$off3" ::/boot/grub/grubenv | grep -v '^#' | tr '\n' ' ')"
} >> "$OUT"

run "the disk alone" bios "msg: entering message loop" 300 \
    $disk_drv $dev_boot
run "the disk alone" uefi "msg: entering message loop" 300 \
    $disk_drv $dev_boot
run "the disk, with the stick attached" bios "msg: entering message loop" 300 \
    $disk_drv  $dev_boot \
    $stick_drv -device ide-hd,drive=stick,bus=ide.1

cat "$OUT"
grep -q "install: done" "$OUT" \
    && grep -q "No problems found" "$OUT" \
    && [ "$(grep -c 'fsck: .*files' "$OUT")" -eq 3 ] \
    && [ "$(grep -c 'ab: booted slot A' "$OUT")" -ge 3 ] \
    && ! grep -q "FAULT\|FAILED" "$OUT" \
    && echo "insttest: OK" || { echo "insttest: FAILED"; exit 1; }
