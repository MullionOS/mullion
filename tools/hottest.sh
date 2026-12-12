#!/bin/sh
#
# hottest.sh - USB plug and play, December 2026.
#
#   sh tools/hottest.sh            (HC=ehci for the EHCI controller)
#
# A normal boot with a USB controller and nothing on it. Once the desktop
# is up a stick is plugged in through the QEMU monitor, pulled out, and
# plugged in again: each arrival has to be mounted, and the departure let
# go of, without a restart. The stick is a FAT32 image labelled STRANGER,
# so it is mounted foreign - writable for a person, not for the system.
#
# Reads the ISO make iso left; builds nothing.

set -e
HC=${HC:-xhci}
if [ "$HC" = ehci ]; then CTRL="-device usb-ehci,id=hc"; else CTRL="-device qemu-xhci,id=hc"; fi
LOG=build/hottest.log
STICK=/tmp/hotstick.img
ISO=${ISO:-mullion.iso}

rm -f "$STICK" "$LOG"
truncate -s 64M "$STICK"
printf 'label: dos\nstart=2048, type=c\n' | sfdisk -q "$STICK" >/dev/null 2>&1
mkfs.vfat -F 32 -n STRANGER --offset 2048 "$STICK" >/dev/null 2>&1
echo "a file that was on the stick" > /tmp/hotfile.txt
mcopy -i "$STICK@@1048576" /tmp/hotfile.txt ::/HELLO.TXT

waitfor() {     # PATTERN SECONDS
    i=0
    while [ $i -lt "$2" ] && ! grep -aq "$1" "$LOG" 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    grep -aq "$1" "$LOG"
}

{
    i=0
    while [ $i -lt 120 ] && ! grep -aq "entering message loop" "$LOG" 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    sleep 3
    # File Manager, from Main: its item is at 125,179 and the pointer
    # starts in the middle of an 800 by 600 screen.
    echo "mouse_move -275 -121"; sleep 1
    echo "mouse_button 1"; echo "mouse_button 0"
    echo "mouse_button 1"; echo "mouse_button 0"
    waitfor "fm: C:" 20 || true
    sleep 3
    echo "drive_add 0 if=none,id=s1,format=raw,file=$STICK"
    echo "device_add usb-storage,bus=hc.0,drive=s1,id=stick"
    waitfor "volume(s) mounted" 30 || true
    sleep 2
    echo "device_del stick"
    waitfor "let go of" 20 || true
    sleep 2
    echo "drive_add 0 if=none,id=s2,format=raw,file=$STICK"
    echo "device_add usb-storage,bus=hc.0,drive=s2,id=stick2"
    i=0
    while [ $i -lt 30 ] && [ "$(grep -ac 'volume(s) mounted' "$LOG")" -lt 2 ]; do
        sleep 1; i=$((i + 1))
    done
    sleep 3
    echo "screendump /tmp/hotplug.ppm"
    sleep 2
    echo "quit"
} | qemu-system-x86_64 -machine pc -cdrom "$ISO" -boot d $CTRL \
    -drive file=build/disk.img,format=raw,if=ide,snapshot=on \
    -serial file:$LOG -monitor stdio -display none -m 512M -no-reboot \
    >/dev/null 2>&1 || true

grep -a "^usb: \|^vfs: [A-Z]: \|^blk: usb\|^part: usb\|FAULT" "$LOG" | tr -d '\r'
M=$(grep -ac "usb: usb0 plugged in, 1 volume(s) mounted" "$LOG" || true)
G=$(grep -ac "usb: usb0 let go of" "$LOG" || true)
F=$(grep -ac "is STRANGER on usb0p1, read-write for you, not the system" "$LOG" || true)
FM=$(grep -ac "fm: the drives changed" "$LOG" || true)
echo "mounted $M times, let go of $G times, foreign $F times, File Manager told $FM times"
[ -s /tmp/hotplug.ppm ] && python3 -I tools/ppm2png.py /tmp/hotplug.ppm build/hotplug.png
[ "$M" -eq 2 ] && [ "$G" -eq 1 ] && [ "$F" -eq 2 ] && [ "$FM" -eq 3 ] && echo "hottest: OK" \
    || { echo "hottest: FAILED"; exit 1; }
