#!/bin/sh
#
# updtest.sh - the updater end to end, milestone 24.4.
#
#   make test-update
#
# A throwaway release key, its public half in build/ (never the project's), a stick image
# whose slots hold release 2026.12.1 and whose kernel trusts that key,
# and release 2026.12.2 signed with it and served over HTTP from this
# machine - QEMU's user network puts the host at 10.0.2.2. UPDATE.INI on
# the image's C: points the updater there and waits one second.
#
#   1  a manifest with one byte changed    REFUSED, nothing written
#   2  a file that is not the manifest's   REFUSED, nothing written
#   3  the release                         into slot B, next=B
#   4  the boot after it                   tried and confirmed, B holds
#                                          2026.12.2, and that is the latest
#
# And the channels, 24.6, with a second throwaway key as the test key and
# test build 2026.12.2.3 served beside the release at /test/:
#
#   5  Releases only                       the test build not even asked for
#   6  Test builds, the test build signed  REFUSED: the test channel believes
#      with the RELEASE key                the test key alone
#   7  Test builds                         2026.12.2.3 into slot A, next=A
#   8  the boot after it                   tried and confirmed, A holds it
#
# Plain HTTP is the test's, so no certificate is needed: the signature is
# what the updater trusts, and that is what is being tested. It boots a
# copy and builds the kernel back with the real key file afterwards.

set -e
IMG=build/updtest.img
OUT=build/updtest.txt
SRV=build/updserve
SYSOFF=$(((2048 + 2048 + 65536) * 512))
LOGOFF=$(((2048 + 2048 + 65536 + 393216) * 512))
KEYS="RELEASE_KEY=build/testkey.pub TEST_KEY=build/testkey2.pub"

# the throwaway key's secret half outside the repository, where relsign.py
# insists any secret key goes
TESTSEC=/tmp/mullion-test.sec
[ -s $TESTSEC ] && [ -s build/testkey.pub ] \
    || { rm -f $TESTSEC; python3 -I tools/relsign.py genkey $TESTSEC build/testkey.pub; }
TESTSEC2=/tmp/mullion-test2.sec
[ -s $TESTSEC2 ] && [ -s build/testkey2.pub ] \
    || { rm -f $TESTSEC2; python3 -I tools/relsign.py genkey $TESTSEC2 build/testkey2.pub; }
: > "$OUT"
make $KEYS > build/updtest-build.log 2>&1
make img $KEYS RELEASE=2026.12.1 IMGOUT=$IMG >> build/updtest-build.log 2>&1
make release $KEYS RELEASE=2026.12.2 SIGNKEY=$TESTSEC >> build/updtest-build.log 2>&1
make testbuild $KEYS TESTKEY=$TESTSEC2 TESTVERSION=2026.12.2.3 TESTBASE= \
    >> build/updtest-build.log 2>&1
make devbuild $KEYS TESTKEY=$TESTSEC2 DEVVERSION=2026.12.2.5 DEVBASE= \
    >> build/updtest-build.log 2>&1

ini() {         # CHANNEL
    printf '[Update]\r\nSource=http://10.0.2.2:8000/MANIFEST.TXT\r\nTestSource=http://10.0.2.2:8000/test/MANIFEST.TXT\r\nDevSource=http://10.0.2.2:8000/dev/MANIFEST.TXT\r\nChannel=%s\r\nDelay=1\r\n' \
        "$1" > /tmp/upd.ini
    mcopy -o -i "$IMG@@$LOGOFF" /tmp/upd.ini ::/MULLION/UPDATE.INI
}
ini Release

serve() {       # DIR [TESTDIR [DEVDIR]]: what the "release server" holds now
    rm -rf "$SRV"; cp -r "$1" "$SRV"
    [ -z "${2:-}" ] || cp -r "$2" "$SRV/test"
    [ -z "${3:-}" ] || cp -r "$3" "$SRV/dev"
}
# Every file over a megabyte is cut off part way the first time it is
# served, so each download below is also a resumed one.
mkdir -p "$SRV"
python3 -I tools/updserve.py "$SRV" 8000 1000000 >/dev/null 2>&1 &
HTTP=$!
trap 'kill $HTTP 2>/dev/null || true' EXIT

boot() {        # LABEL MARKER
    rm -f build/updtest.log
    qemu-system-x86_64 -drive "file=$IMG,format=raw,if=ide" \
        -netdev user,id=n0 -device e1000,netdev=n0 \
        -m 512M -display none -serial file:build/updtest.log \
        </dev/null >/dev/null 2>&1 &
    pid=$!
    i=0
    while [ $i -lt 300 ] && ! grep -aq "$2" build/updtest.log 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    sleep 1
    kill $pid 2>/dev/null; wait $pid 2>/dev/null || true
    {
        echo "== $1 (${i}s)"
        grep -a "Mullion: trying\|ab: \|update: \|FAULT" build/updtest.log \
            | tr -d '\r' | sed 's/\x1b\[[0-9;]*[A-Za-z]//g; s/^/   /'
        echo "   env: $(mtype -i "$IMG@@$SYSOFF" ::/boot/grub/grubenv | grep -v '^#' | tr '\n' ' ')"
    } >> "$OUT"
}

# 1: the manifest with its version changed after signing
rm -rf /tmp/upd-bad; cp -r build/release /tmp/upd-bad
sed -i 's/^version 2026.12.2$/version 2026.12.9/' /tmp/upd-bad/MANIFEST.TXT
serve /tmp/upd-bad
boot "a manifest with one byte changed" "manifest REFUSED\|will be tried"

# 2: a file changed after signing
rm -rf /tmp/upd-bad; cp -r build/release /tmp/upd-bad
sed -i '1s/^module2/modulE2/' /tmp/upd-bad/modules.cfg     # the same length
serve /tmp/upd-bad
boot "a file that is not the manifest's" "SHA-256 is not\|did not download\|will be tried"

# 3 and 4: the release - served at first without its kernel, so the
# download fails, and put right while the updater waits to try again:
# it must try again by itself and install it
rm -rf /tmp/upd-part; cp -r build/release /tmp/upd-part
rm -f /tmp/upd-part/kernel.elf
serve /tmp/upd-part
( sleep 45; serve build/release ) &
FIX=$!
boot "the release" "will be tried at the next start\|FAILED"
wait $FIX       # this job alone: a bare wait waits for the server too
boot "the boot after it" "is the latest release\|REFUSED\|FAILED"

echo "== slot B holds: $(mtype -i "$IMG@@$SYSOFF" ::/slots/B/VERSION)" >> "$OUT"

# 5: a newer test build on the server, and the machine on Releases only
serve build/release build/testrel
boot "Releases only, a test build served" "is the latest release\|REFUSED\|FAILED"
RELONLY=$(grep -ac "asking http://10.0.2.2:8000/test/" build/updtest.log || true)
echo "== Releases only asked the test channel $RELONLY times" >> "$OUT"

# 6: the test build signed with the release key, on Test builds
rm -rf /tmp/upd-imp; cp -r build/testrel /tmp/upd-imp
python3 -I tools/relsign.py manifest /tmp/upd-imp 2026.12.2.3 \
    "$(date -u -d '+30 days' +%Y-%m-%d)" $TESTSEC >> build/updtest-build.log
serve build/release /tmp/upd-imp
ini Test
boot "Test builds, signed with the release key" "test manifest REFUSED\|will be tried"

# 7 and 8: the test build
serve build/release build/testrel
boot "Test builds" "will be tried at the next start\|FAILED"
boot "the boot after the test build" "is the latest release\|REFUSED\|FAILED"
echo "== slot A holds: $(mtype -i "$IMG@@$SYSOFF" ::/slots/A/VERSION)" >> "$OUT"

# The dev channel, December 2026: Test never asks for the dev manifest,
# and Dev asks the dev and test manifests, never the release one.
serve build/release build/testrel build/devrel
boot "Test builds, a dev build served" "is the latest release\|REFUSED\|FAILED"
TESTONLY=$(grep -ac "asking http://10.0.2.2:8000/dev/" build/updtest.log || true)
echo "== Test builds asked the dev channel $TESTONLY times" >> "$OUT"
ini Dev
boot "Dev builds" "will be tried at the next start\|FAILED"
DEVONLY=$(grep -ac "asking http://10.0.2.2:8000/MANIFEST.TXT" build/updtest.log || true)
DEVTEST=$(grep -ac "asking http://10.0.2.2:8000/test/" build/updtest.log || true)
echo "== Dev builds asked the release channel $DEVONLY times, the test channel $DEVTEST" >> "$OUT"
boot "the boot after the dev build" "is the latest release\|REFUSED\|FAILED"
echo "== slot B holds: $(mtype -i "$IMG@@$SYSOFF" ::/slots/B/VERSION)" >> "$OUT"

make > build/updtest-build.log 2>&1 || true     # the real key files again
cat "$OUT"
grep -q "signature does not verify" "$OUT" \
    && grep -q "its SHA-256 is not the manifest's" "$OUT" \
    && grep -q "2026.12.2 is in slot B and will be tried" "$OUT" \
    && grep -q "broke off at 1000000 of .* bytes; asking for the rest" "$OUT" \
    && grep -q "the download did not finish; trying again in 60 s" "$OUT" \
    && grep -q "slot B reached the desktop and is the good slot now" "$OUT" \
    && grep -q "2026.12.2 is the latest release, and this is 2026.12.2" "$OUT" \
    && [ "$RELONLY" -eq 0 ] \
    && grep -q "test manifest REFUSED - the signature does not verify" "$OUT" \
    && grep -q "the test build 2026.12.2.3 is the newest" "$OUT" \
    && grep -q "2026.12.2.3 is in slot A and will be tried" "$OUT" \
    && [ "$TESTONLY" -eq 0 ] \
    && [ "$DEVONLY" -eq 0 ] \
    && [ "$DEVTEST" -gt 0 ] \
    && grep -q "the dev build 2026.12.2.5 is the newest" "$OUT" \
    && grep -q "2026.12.2.5 is in slot B and will be tried" "$OUT" \
    && grep -q "2026.12.2.5 is the latest release, and this is 2026.12.2.5" "$OUT" \
    && grep -q "slot A reached the desktop and is the good slot now" "$OUT" \
    && grep -q "2026.12.2.3 is the latest release, and this is 2026.12.2.3" "$OUT" \
    && grep -q "slot A holds: 2026.12.2.3" "$OUT" \
    && [ "$(grep -c 'next=[AB]' "$OUT")" -eq 3 ] \
    && echo "updtest: OK" || { echo "updtest: FAILED"; exit 1; }
