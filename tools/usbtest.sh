#!/bin/sh
#
# usbtest.sh - boot with a USB keyboard and mouse on an xHCI controller,
# drive them through the QEMU monitor, and COUNT what arrived.
#
# The monitor's keys and mouse go to the USB devices once the guest has
# configured them, which is what makes this a test of the USB path
# rather than of PS/2 - and `usb: key` is logged by usbhid.c before the
# event reaches ps2.c's shared state, so a keystroke that came the other
# way cannot be counted here.
#
# What is sent, and what each must produce:
#
#   a              down, up                              2 key lines
#   shift-b        Shift down, b down, b up, Shift up    4
#   up             an E0 key, down and up                2
#   c held 900ms   one press, then typematic REPEATS at  1 down, 1 up,
#                  33ms after a 500ms delay                and repeats
#   mouse          a move, a press, a release            3 mouse lines
#
# The repeat count is a range rather than a number: the timer drains the
# ring every 10ms and QEMU's hold is its own clock, so roughly twelve is
# what is expected and anything from five to twenty is a working repeat.
# Zero is the failure it exists to catch - a USB keyboard does not
# repeat by itself.
#
# Usage: tools/usbtest.sh [iso] [logfile]   MACHINE=q35 for no PS/2 at all
#
# HUB chooses where the two devices are, and the counts must not change:
#
#   HUB=0   both on root ports
#   HUB=1   both behind one hub: 1.1 and 1.2
#   HUB=2   the mouse behind one hub at 1.1, and the keyboard TWO tiers
#           down at 1.3.2, behind a hub on that hub - so a route string
#           with two nibbles in it
#
# QEMU's hub is FULL speed, which is what this cannot test: a slow
# device behind a HIGH-speed hub goes through that hub's transaction
# translator, and no hub QEMU offers has one.

#
# HC=ehci puts them on an EHCI controller instead, where they are
# HIGH-speed devices on root ports - which is the one EHCI path QEMU can
# reach. HUB is ignored there: QEMU's hub is full speed and its EHCI does
# no split transactions, so a hub on it is a configuration with nothing
# to test. The path a Sandy Bridge keyboard takes is therefore not here.

ISO=${1:-mullion.iso}
LOG=${2:-build/usb.log}
CAP=${CAP:-400}
HUB=${HUB:-0}
HC=${HC:-xhci}

if [ "$HC" = ehci ]; then
    CTRL="-device usb-ehci,id=ehci"
    B=ehci.0
    HUB=0
else
    CTRL="-device qemu-xhci,id=xhci"
    B=xhci.0
fi

case "$HUB" in
1) DEVS="-device usb-hub,bus=$B,port=1
         -device usb-kbd,bus=$B,port=1.1
         -device usb-mouse,bus=$B,port=1.2" ;;
2) DEVS="-device usb-hub,bus=$B,port=1
         -device usb-hub,bus=$B,port=1.3
         -device usb-mouse,bus=$B,port=1.1
         -device usb-kbd,bus=$B,port=1.3.2" ;;
*) DEVS="-device usb-kbd,bus=$B -device usb-mouse,bus=$B" ;;
esac

mkdir -p "$(dirname "$LOG")"
rm -f "$LOG"

{
    n=0
    while [ "$n" -lt "$CAP" ]; do
        grep -q "entering message loop" "$LOG" 2>/dev/null && break
        sleep 1; n=$((n + 1))
    done
    sleep 2
    echo "sendkey a";        sleep 0.5
    echo "sendkey shift-b";  sleep 0.5
    echo "sendkey up";       sleep 0.5
    echo "sendkey c 900";    sleep 1.5
    echo "mouse_move 20 10"; sleep 0.5
    echo "mouse_button 1";   sleep 0.5
    echo "mouse_button 0";   sleep 1
    echo "mouse_move 0 0 -1"; sleep 1
    echo "quit"
} | qemu-system-x86_64 -machine "${MACHINE:-pc}" -cdrom "$ISO" \
    -audiodev none,id=snd0 -device AC97,audiodev=snd0 \
    -fw_cfg name=opt/mullion/selftest,string=1 \
    $CTRL $DEVS \
    -boot d -serial "file:$LOG" -serial file:build/com2.log \
    -monitor stdio -display none -m 256M -no-reboot >/dev/null 2>&1

[ -s "$LOG" ] || { echo "usbtest: QEMU wrote no log"; exit 1; }

L=$(tr -d '\r' < "$LOG")
count() { printf '%s\n' "$L" | grep -ac "$1"; }

printf '%s\n' "$L" | grep -aE "^usb: ([0-9]|xHCI|EHCI|port|slot|hid selftest|no xHCI|nothing)"

# Not anchored to the start of a line: a report is handled from the timer
# interrupt and kprintf is atomic per CHARACTER rather than per line, so
# a key line can begin in the middle of a line the shell was printing.
# Anchored, EHCI read 19 of 20 three runs in a row with all twenty in
# the log - an instrument fault that looked exactly like a lost key.
hubs=$(count "is a hub, ")
keys=$(count "usb: key \(down\|up\) ")
cdown=$(count "usb: key down sc=0x2e")
mouse=$(count "usb: mouse dx=")
fault=$(count "FAULT in")
wheel=$(count "msg: a scroll ")
repeat=$((cdown - 1))

echo "usbtest: $hubs hubs, $keys key lines, c pressed once and repeated" \
     "$repeat times, $mouse mouse lines, $wheel scrolls routed, $fault faults"
printf '%s\n' "$L" | grep -a "msg: a scroll " | head -2

ok=1
[ "$hubs" -eq "$HUB" ] || ok=0
[ "$((keys - repeat))" -eq 10 ] || ok=0
[ "$repeat" -ge 5 ] && [ "$repeat" -le 20 ] || ok=0
# The move, the press and the release - and the wheel's notch, which
# QEMU sends as two more reports that the first-five logging catches.
[ "$mouse" -ge 3 ] || ok=0
[ "$(count 'usb: mouse dx=20 dy=-10 ')" -eq 1 ] || ok=0
[ "$(count 'usb: mouse dx=0 dy=0 .* buttons=1')" -eq 1 ] || ok=0
[ "$fault" -eq 0 ] || ok=0
[ "$wheel" -ge 1 ] || ok=0
printf '%s\n' "$L" | grep -q "usb: hid selftest OK" || ok=0

if [ "$ok" = 1 ]; then echo "usbtest: OK"; else echo "usbtest: WRONG"; exit 1; fi
