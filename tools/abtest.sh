#!/bin/sh
#
# abtest.sh - mullion.img's two slots, booted and counted. Milestone 24.3.
#
#   make test-img        (or: sh tools/abtest.sh, after make img)
#
# **IT BOOTS A COPY.** The first version of this check booted mullion.img
# itself, so the stick written from it afterwards carried five boot logs
# from QEMU and slot B as its good slot - which is what the first real
# machine to boot one found. mullion.img stays as `make img` made it.
#
# The scenario, each boot switched off once MARKER is in the serial log:
#
#   first boot, BIOS and UEFI          slot A, nothing to confirm
#   next=B                             tried, reaches the desktop, confirmed
#   the boot after it                  B, by itself
#   next=A, power cut as GRUB starts   left pending
#   the boot after the cut             reported, back to B
#
# and then the logs those boots wrote, by name.

set -e
IMG=/tmp/abtest.img
OUT=build/abtest.txt
SYSOFF=$(((2048 + 2048 + 65536) * 512))
LOGOFF=$(((2048 + 2048 + 65536 + 393216) * 512))

[ -s mullion.img ] || { echo "abtest: no mullion.img - make img first" >&2; exit 1; }
cp mullion.img "$IMG"
: > "$OUT"

env_show() {
    mtype -i "$IMG@@$SYSOFF" ::/boot/grub/grubenv | grep -v '^#' | tr '\n' ' '
}
env_set() {
    rm -f /tmp/abtest.env
    mcopy -n -i "$IMG@@$SYSOFF" ::/boot/grub/grubenv /tmp/abtest.env
    grub-editenv /tmp/abtest.env set "$1"
    mcopy -o -i "$IMG@@$SYSOFF" /tmp/abtest.env ::/boot/grub/grubenv
}

boot() {    # LABEL FIRMWARE MARKER
    rm -f build/abtest.log
    fw=""
    if [ "$2" = uefi ]; then
        cp /usr/share/OVMF/OVMF_VARS_4M.fd /tmp/abtest.vars
        fw="-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd"
        fw="$fw -drive if=pflash,format=raw,file=/tmp/abtest.vars"
    fi
    qemu-system-x86_64 $fw -drive "file=$IMG,format=raw,if=ide" \
        -nic none -m 256M -display none -serial file:build/abtest.log \
        </dev/null >/dev/null 2>&1 &
    pid=$!
    i=0
    while [ $i -lt 120 ] && ! grep -aq "$3" build/abtest.log 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    kill $pid 2>/dev/null; wait $pid 2>/dev/null || true
    {
        echo "== $1 ($2, ${i}s)"
        grep -a "Mullion: trying\|Mullion: slot\|ab: \|date: \|FAULT" build/abtest.log \
            | tr -d '\r' | sed 's/\x1b\[[0-9;]*[A-Za-z]//g; s/^/   /'
        echo "   env: $(env_show)"
    } >> "$OUT"
}

boot "first boot" bios "ab: booted"
boot "first boot" uefi "ab: booted"
env_set next=B
boot "a try of B" bios "ab: slot"
boot "the boot after it" uefi "ab: booted"
env_set next=A
boot "a try of A, power cut as the kernel starts" bios "starting the kernel"
boot "the boot after the cut" bios "ab: booted"

{
    echo "== the logs those boots wrote"
    mdir -b -i "$IMG@@$LOGOFF" :: | grep -i "BOOT" | sed 's#^::/#   #'
} >> "$OUT"

cat "$OUT"
grep -q "ab: slot B reached the desktop" "$OUT" \
    && grep -q "slot A never reached the desktop - back to slot B" "$OUT" \
    && [ "$(grep -c 'ab: booted slot B' "$OUT")" -ge 2 ] \
    && echo "abtest: OK" || { echo "abtest: FAILED"; exit 1; }
