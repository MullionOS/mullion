#!/bin/sh
#
# faultrun.sh - build, boot, and report, for one wrong-direction run.
#
# **EVERY MILESTONE SINCE 16.41 HAS WRITTEN THIS SCRIPT AGAIN**, and
# 16.49 wrote it three times in one afternoon, which is well past the
# two instances 16.37 set as the point where a probe stops being a
# probe. What is bespoke per milestone is the FAULT - a patch to one
# source file, which belongs in a throwaway beside the work. What is the
# same every time is this: build, check the build, boot, read the
# scores, and do not lie about any of it.
#
#   usage:  sh tools/faultrun.sh LABEL [MARKER]
#
# LABEL names the fault and is printed above its scores. MARKER is the
# log line to wait for, defaulting to the last line a boot prints; pass
# a nearer one when the run does not need the whole boot.
#
# It APPENDS to build/fault-results.txt, because 16.47 and 16.48 each
# lost a run that only printed at the end.
#
# **IT REMOVES THE SERIAL LOG FIRST**, which is the line the Makefile's
# own test-kvm has as its second and which a hand-written copy left out
# in 16.49: QEMU then failed to start, `|| true` swallowed it, and the
# script read an earlier session's log and reported a complete set of
# passing checks for a boot that never happened.
#
# **AND IT POLLS FOR THE MARKER RATHER THAN WAITING OUT A TIMEOUT.** A
# fixed wait is chosen once and the boot goes on growing - 12.19's KVM
# window, 16.16's input check, 16.23's storage run and two in 16.41 are
# the same gotcha five times over - so the cap here is only the bound on
# a kernel that has hung, and the ordinary run ends when the line it was
# waiting for appears.
#
set -e
cd "$(dirname "$0")/.."

LABEL=${1:?usage: faultrun.sh LABEL [MARKER]}
MARKER=${2:-msg: entering message loop}
CAP=${CAP:-300}
OUT=build/fault-results.txt
LOG=build/fault.log

mkdir -p build
echo "=== $LABEL" >> "$OUT"

# **CHECK THE BUILD LOG, NOT THE EXIT STATUS**, which 16.6 paid for and
# 16.30 met again: in this harness a shell has been observed returning 0
# for a make that plainly failed. `warning:` is in the pattern because a
# warning here is a defect like any other - the kernel is expected to
# build clean under -Wall -Wextra.
make -j8  >build/fault-mk.log 2>&1 || true
make iso >>build/fault-mk.log 2>&1 || true
if grep -aqE "Error![[:space:]]|Error [0-9]|error:|undefined reference|warning:" \
        build/fault-mk.log; then
    echo "  BUILD PROBLEM" >> "$OUT"
    grep -aE "Error![[:space:]]|Error [0-9]|error:|undefined reference|warning:" \
        build/fault-mk.log | head -5 >> "$OUT"
    exit 1
fi

# **AND IT REFUSES TO START BESIDE ANOTHER ONE.** A stray QEMU holds the
# write lock on the test disks, which is 12.10's gotcha - and the
# version of this that merely killed one first was worse, because two
# runs launched in parallel then shot each other: the second killed the
# first's guest part way through and then failed on the lock itself,
# and what both reported was "no self-check lines at all". Refusing is
# the only answer that cannot be read as a result.
if pgrep -f qemu-system-x86_64 >/dev/null 2>&1; then
    echo "  REFUSED: a QEMU is already running - one run at a time" >> "$OUT"
    exit 1
fi
sleep 1
rm -f "$LOG" build/fault2.log

qemu-system-x86_64 -cdrom mullion.iso \
    -audiodev none,id=snd0 -device AC97,audiodev=snd0 \
    -fw_cfg name=opt/mullion/selftest,string=1 -smp 4 \
    -drive file=build/disk.img,format=raw,if=ide,index=0 \
    -drive file=build/gpt.img,format=raw,if=ide,index=1 \
    -boot d -serial file:"$LOG" -serial file:build/fault2.log \
    -display none -m 256M -no-reboot ${QEMU_EXTRA:-} >/dev/null 2>&1 &
QPID=$!

n=0
while [ "$n" -lt "$CAP" ]; do
    grep -aq "$MARKER" "$LOG" 2>/dev/null && break
    kill -0 "$QPID" 2>/dev/null || break      # it died on its own
    sleep 1
    n=$((n + 1))
done
sleep 1
kill "$QPID" 2>/dev/null || true
pkill -f qemu-system-x86_64 >/dev/null 2>&1 || true
sleep 1
echo "  reached the marker after ${n}s" >> "$OUT"

# **THIS HARNESS GIVES THE GUEST NO NETWORK CARD**, deliberately: a
# fault run is about the milestone's own checks, and a TLS handshake to
# a real server is half a minute of somebody else's weather. It is said
# in the output rather than left to be noticed, because 16.41 spent
# three runs on a scratch harness that omitted COM2 and then reported
# APITEST WRONG about a module nothing had touched - **a harness that
# omits a device fails the check that needs it and names the check
# rather than the omission.**
echo "  no network card here, so net: TCP and TLS are absent" >> "$OUT"

# Every kernel-side check that reports a score, pass or fail, AND every
# shape of failure beside them - so a run cannot be read as clean
# because the pattern only matched the good news. That is the coverage
# rule the Monitor tool states and it applies to a grep just as much:
# if the kernel faulted right now, would this print anything?
tr -d '\r' < "$LOG" \
    | grep -aE "selftest (OK|WRONG)|SELFTEST WRONG|of [0-9]+$|^ne: APITEST|^elf:|^exec:|wrote and verified|FAULT|exception [0-9]|halted|WRONG" \
    >> "$OUT" || echo "  no self-check lines at all" >> "$OUT"

# **A FAILING apitest PASS DOES NOT SAY WHAT IT SCORED** - 16.42: the &&
# chain stops at the first pass that is not full and every pass after it
# answers 2, so the number wanted is the last that is not 2. After
# stripping the CR, because the serial log is CRLF and a `$` anchor
# never matches one.
echo "  last apitest pass: $(tr -d '\r' < "$LOG" | grep -a 'dlg: answered' \
    | grep -av 'answered 2$' | tail -1)" >> "$OUT"

tail -n +1 "$OUT" | tail -20
