#!/bin/sh
#
# growtest.sh - the stick's C: grown to fill the stick, milestone 44.
#
#   make test-grow        (or: sh tools/growtest.sh, after make img)
#
# On a COPY of mullion.img made 1 GB, as abtest.sh's reason gives:
#
#   first boot          C: grows; the GPT, the FAT32 and every file are
#                       checked from the host - sgdisk -v, fsck.fat -n,
#                       and the file list against the image's own
#   second boot         nothing to grow
#   a cut after format  a fresh copy, stopped by opt/mullion/growstop
#                       just after the format; the next boot writes the
#                       files back from the index and restarts
#
# Needs root for losetup, which fsck.fat wants a device for.

set -e
IMG=/tmp/growtest.img
OUT=build/growtest.txt
LOGOFF=$(((2048 + 2048 + 65536 + 393216) * 512))
SIZE=${SIZE:-1G}
FAIL=0

[ -s mullion.img ] || { echo "growtest: no mullion.img - make img first" >&2; exit 1; }
: > "$OUT"
say() { echo "$*" | tee -a "$OUT"; }

# Every path on partition 4, sorted - in capitals, because a name mtools
# wrote as 8.3 with Windows NT's lowercase flag (bin, lib) comes back in
# capitals: the VFS does not carry the flag, and File Manager shows every
# name in small letters anyway.
files() {    # IMG
    mdir -/ -b -i "$1@@$LOGOFF" :: 2>/dev/null | sed 's#^::##' \
        | tr a-z A-Z | sort
}

boot() {    # LABEL MARKER [QEMU ARGS...]
    label=$1; marker=$2; shift 2
    rm -f build/growtest.log
    qemu-system-x86_64 -drive "file=$IMG,format=raw,if=ide" "$@" \
        -nic none -m 512M -display none -serial file:build/growtest.log \
        </dev/null >/dev/null 2>&1 &
    pid=$!
    i=0
    while [ $i -lt 180 ] && ! grep -aq "$marker" build/growtest.log 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    sleep 2
    kill $pid 2>/dev/null; wait $pid 2>/dev/null || true
    say "== $label (${i}s)"
    grep -a "grow: \|vfs: C:\|FAULT" build/growtest.log | tr -d '\r' \
        | sed 's/^/   /' | tee -a "$OUT"
}

check() {    # what the host sees
    if sgdisk -v "$IMG" 2>&1 | grep -q "No problems found"; then
        say "   sgdisk: no problems"
    else
        say "   sgdisk: PROBLEMS"; sgdisk -v "$IMG" | tee -a "$OUT"; FAIL=1
    fi
    say "   partition 4: $(sgdisk -i 4 "$IMG" | grep -E 'Partition size' | sed 's/.*: //')"
    loop=$(losetup -f --show -o "$LOGOFF" "$IMG")
    if fsck.fat -n "$loop" > /tmp/growtest.fsck 2>&1; then
        say "   fsck.fat: clean, $(grep -o 'FAT32\|FAT16' /tmp/growtest.fsck | head -1)$(file -s "$loop" | grep -o ' FAT (32 bit)')"
    else
        say "   fsck.fat: NOT CLEAN"; cat /tmp/growtest.fsck >> "$OUT"; FAIL=1
    fi
    losetup -d "$loop"
    files "$IMG" > /tmp/growtest.after
    missing=$(comm -23 /tmp/growtest.before /tmp/growtest.after | grep -v '^/BOOT' | wc -l)
    say "   files: $(wc -l < /tmp/growtest.after) on C:, $missing of the image's missing"
    [ "$missing" -eq 0 ] || { comm -23 /tmp/growtest.before /tmp/growtest.after >> "$OUT"; FAIL=1; }
}

cp mullion.img "$IMG"
files "$IMG" > /tmp/growtest.before
truncate -s "$SIZE" "$IMG"      # as dd leaves a bigger stick: GPT unmoved

boot "first boot" "entering message loop"
grep -aq "grow: C: is [0-9]* MB now" build/growtest.log || { say "   DID NOT GROW"; FAIL=1; }
check
boot "second boot" "entering message loop"
if grep -aq "growing it to the end" build/growtest.log; then
    say "   GREW AGAIN"; FAIL=1
fi

cp mullion.img "$IMG"; truncate -s "$SIZE" "$IMG"
boot "a cut after the format" "stopped after the format" \
    -fw_cfg name=opt/mullion/growstop,string=1
boot "the boot after the cut" "entering message loop"
grep -aq "writing back" build/growtest.log || { say "   NOT WRITTEN BACK"; FAIL=1; }
check

[ $FAIL -eq 0 ] && say "growtest: OK" || { say "growtest: WRONG"; exit 1; }
