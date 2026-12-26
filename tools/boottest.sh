#!/bin/sh
#
# boottest.sh - boot the ISO headless and drive input through the QEMU
# monitor, so that a boot log alone says whether input works.
#
# A graphical result nobody can see is not evidence, and neither is a
# keyboard nobody pressed. This sends a known sequence and leaves the
# serial log to be compared against it:
#
#   a            unshifted letter
#   shift-a      shifted letter, exercises the shift table
#   1 / shift-1  digit and its punctuation
#   ret esc      control characters
#   up           an E0-prefixed extended key
#   f1           a function key, no character
#   mouse        two moves, then a left press and release
#
# Usage: tools/boottest.sh [iso] [logfile]

set -e

ISO=${1:-mullion.iso}
LOG=${2:-build/boot.log}
BOOT_WAIT=${BOOT_WAIT:-120}

if [ ! -f "$ISO" ]; then
    echo "boottest: $ISO not found, run 'make iso' first" >&2
    exit 1
fi

mkdir -p "$(dirname "$LOG")"
rm -f "$LOG"

{
    # Let GRUB hand over and the kernel reach its message loop first.
    #
    # **WAIT FOR THE LOG TO SAY SO, NOT FOR A NUMBER.** This was a fixed
    # six seconds, chosen when the boot was short, and the boot has been
    # growing ever since - every module and every self-check added to it.
    # By milestone 16.16 it took the better part of a minute, so the keys
    # were being sent before the keyboard existed, every one of them was
    # lost, and the check reported a clean run with nothing in it. A
    # harness that stops early reports success for what it never saw.
    #
    # BOOT_WAIT is the cap rather than the wait, so a kernel that hangs
    # still ends the run.
    waited=0
    while [ "$waited" -lt "$BOOT_WAIT" ]; do
        if grep -q "entering message loop" "$LOG" 2>/dev/null; then
            break
        fi
        sleep 1
        waited=$((waited + 1))
    done
    sleep 2

    echo "sendkey a";        sleep 0.3
    echo "sendkey shift-a";  sleep 0.3
    echo "sendkey 1";        sleep 0.3
    echo "sendkey shift-1";  sleep 0.3
    echo "sendkey ret";      sleep 0.3
    echo "sendkey esc";      sleep 0.3
    echo "sendkey up";       sleep 0.3
    echo "sendkey f1";       sleep 0.3

    echo "mouse_move 20 15"; sleep 0.3
    echo "mouse_move -8 -40"; sleep 0.3
    echo "mouse_button 1";   sleep 0.3
    echo "mouse_button 0";   sleep 0.5

    echo "quit"
#
# **AND A SOUND CARD, BECAUSE WITHOUT ONE THE SOUND CHECKS DO NOT RUN.**
# They say so rather than passing silently - which is the rule they were
# written to - but a skip that appears in every ordinary boot is a check
# nobody is reading. `test-storage` and `test-kvm` have had the device
# since 12.10 and this, the one run per edit, did not; the waveform
# device in 16.28 is the first thing that made that worth fixing, because
# its whole check is watching a queue drain while the card plays.
#
# `-audiodev none` is a null backend and is deliberate: there is nobody
# to listen to a headless QEMU, and the ring, the interrupt and the
# refills all run exactly the same without one.
#
} | qemu-system-x86_64 -cdrom "$ISO" \
        -audiodev none,id=snd0 -device AC97,audiodev=snd0 \
        -fw_cfg name=opt/mullion/selftest,string=1 -smp 4 \
        -serial "file:$LOG" \
        -serial "file:build/com2.log" \
        -monitor stdio \
        -display none \
        -m 256M >/dev/null 2>&1 || true

if [ ! -s "$LOG" ]; then
    echo "boottest: no serial output captured" >&2
    exit 1
fi

#
# **AND THE SECOND PORT, WHICH IS THE ONE THE HOST CAN ANSWER FOR.**
#
# The loopback checks in uart.c prove the path INSIDE the chip - the
# divisor, the FIFO, the interrupts, the modem lines - and that is most
# of it, but a part in loopback puts nothing on the wire. The only thing
# that can say a byte left is something on the other end, which is the
# standard the ping in 12.11 set: the last step is an agreement with
# something outside the machine.
#
# So the kernel writes one line to COM2 out of loopback and this looks
# for it in what QEMU captured.
#
if ! grep -aq "MULLION COM2 WITNESS" build/com2.log 2>/dev/null; then
    echo "boottest: nothing arrived on COM2 - the witness line is missing" >&2
    cat "$LOG"
    exit 1
fi
echo "boottest: the COM2 witness line arrived on the host"

cat "$LOG"
