#!/bin/sh
#
# sticktest.sh - boot from the ISO written to a USB stick, the way the
# first real machine boots, and read the log back off the stick.
#
# The ISO is copied to an image larger than itself - a real stick is -
# and attached as a usb-storage device that the firmware boots from, so
# GRUB comes off it through the BIOS and then the kernel takes the
# controller away from the firmware and reads and writes the same stick
# through its own driver. What it wrote is then read back on the host
# with mtools, out of the MULLIONLOG partition, and compared with what
# the serial port saw.
#
#   HC=ehci sh tools/sticktest.sh       (the default: what the floor has)
#   HC=xhci sh tools/sticktest.sh
#   BOOTS=2 sh tools/sticktest.sh       (boot twice: BOOT0001, BOOT0002)
#
# It prints one verdict line per boot and exits non-zero on any failure.

cd "$(dirname "$0")/.." || exit 1

HC=${HC:-ehci}
BOOTS=${BOOTS:-1}
IMG=build/stick.img
LOG=build/stick.log

case "$HC" in
    ehci) CTRL="-device usb-ehci,id=hc" ;;
    xhci) CTRL="-device qemu-xhci,id=hc" ;;
    *)    echo "sticktest: HC is ehci or xhci"; exit 1 ;;
esac

[ -f mullion.iso ] || { echo "sticktest: no mullion.iso, make iso first"; exit 1; }
if pgrep -f "qemu-system-x86_64 -" >/dev/null; then
    echo "sticktest: a guest is already running, refused"
    exit 1
fi

cp mullion.iso "$IMG"
truncate -s ">64M" "$IMG"     # extend only: the ISO outgrew 64M

# Where the log partition starts, read off the image rather than assumed:
# it moves whenever the ISO grows.
START=$(/sbin/fdisk -l "$IMG" 2>/dev/null |
        awk -v d="${IMG}4" '$1 == d { print $2 }')
[ -n "$START" ] || { echo "sticktest: no fourth partition in the image"; exit 1; }
OFF=$((START * 512))

fail=0
n=1
while [ "$n" -le "$BOOTS" ]; do
    rm -f "$LOG"
    {
        i=0
        while [ $i -lt 400 ]; do
            grep -q "entering message loop" "$LOG" 2>/dev/null && break
            sleep 1
            i=$((i + 1))
        done
        # Past the loop's own flush and at least one more from PeekMessage.
        sleep 5
        echo quit
    } | qemu-system-x86_64 -machine pc $CTRL \
        -drive if=none,id=stick,file="$IMG",format=raw \
        -device usb-storage,bus=hc.0,drive=stick,bootindex=0 \
        -audiodev none,id=snd0 -device AC97,audiodev=snd0 \
        -fw_cfg name=opt/mullion/selftest,string=1 \
        -serial "file:$LOG" -serial file:build/com2.log \
        -monitor stdio -display none -m 256M -no-reboot >/dev/null 2>&1

    sleep 1
    [ -s "$LOG" ] || { echo "sticktest: boot $n wrote no serial log"; exit 1; }

    # by number: since December 2026 the name carries the date and time
    # too, BOOT0001 2026-12-06 16.21.LOG, which mtools matches by wildcard
    name=$(printf "BOOT%04d*.LOG" "$n")
    if ! mtype -i "$IMG@@$OFF" "::$name" > build/stick-file.log 2>/dev/null; then
        echo "sticktest: boot $n: $name is not on the stick"
        grep -aE "usb: |bootlog:|vfs: [C-Z]:" "$LOG" | tr -d '\r' | head -30
        fail=1
        n=$((n + 1))
        continue
    fi

    # From the kernel's first line in both: GRUB draws its menu down the
    # serial port too, and none of that ever passes through kprintf.
    K='=== Mullion kernel starting ==='
    tr -d '\r' < "$LOG" | sed -n "/$K/,\$p" | sed "1s/.*$K/$K/" \
        > build/stick-serial.txt
    tr -d '\r' < build/stick-file.log | sed -n "/$K/,\$p" \
        > build/stick-file.txt
    serial=$(wc -l < build/stick-serial.txt)
    file=$(wc -l < build/stick-file.txt)
    # The file must BEGIN where the serial log begins - the ring holds
    # the boot from its first line - and must reach the message loop.
    first_ok=0
    [ "$(head -1 build/stick-serial.txt)" = "$(head -1 build/stick-file.txt)" ] && first_ok=1
    loop_ok=0
    grep -q "entering message loop" build/stick-file.txt && loop_ok=1
    # And every line it has must be the serial log's line at that place,
    # because a flush that wrote a range twice or skipped one is the
    # failure this exists to catch.
    same=0
    head -n "$file" build/stick-serial.txt | cmp -s - build/stick-file.txt && same=1
    if [ $file -gt 0 ] && [ "$(tail -c1 build/stick-file.txt)" != "" ]; then
        # The last line may be cut mid-way by the last flush.
        head -n $((file - 1)) build/stick-serial.txt > /tmp/st.a
        head -n $((file - 1)) build/stick-file.txt > /tmp/st.b
        cmp -s /tmp/st.a /tmp/st.b && same=1
    fi

    if [ $first_ok = 1 ] && [ $loop_ok = 1 ] && [ $same = 1 ]; then
        echo "sticktest: boot $n OK on $HC, $name holds $file of the serial log's $serial lines"
    else
        echo "sticktest: boot $n WRONG on $HC: $name has $file lines of $serial, starts right $first_ok, reaches the loop $loop_ok, matches $same"
        fail=1
    fi
    grep -aE "usb: usb0|bootlog:|is MULLIONLOG" "$LOG" | tr -d '\r'
    n=$((n + 1))
done

mdir -i "$IMG@@$OFF" :: 2>/dev/null | grep -i "LOG" | head
exit $fail
