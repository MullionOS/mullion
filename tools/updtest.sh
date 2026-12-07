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
# Plain HTTP is the test's, so no certificate is needed: the signature is
# what the updater trusts, and that is what is being tested. It boots a
# copy and builds the kernel back with the real key file afterwards.

set -e
IMG=build/updtest.img
OUT=build/updtest.txt
SRV=build/updserve
SYSOFF=$(((2048 + 2048 + 65536) * 512))
LOGOFF=$(((2048 + 2048 + 65536 + 393216) * 512))
KEYS="RELEASE_KEY=build/testkey.pub"

# the throwaway key's secret half outside the repository, where relsign.py
# insists any secret key goes
TESTSEC=/tmp/mullion-test.sec
[ -s $TESTSEC ] && [ -s build/testkey.pub ] \
    || { rm -f $TESTSEC; python3 -I tools/relsign.py genkey $TESTSEC build/testkey.pub; }
: > "$OUT"
make $KEYS > build/updtest-build.log 2>&1
make img $KEYS RELEASE=2026.12.1 IMGOUT=$IMG >> build/updtest-build.log 2>&1
make release $KEYS RELEASE=2026.12.2 SIGNKEY=$TESTSEC >> build/updtest-build.log 2>&1

printf '[Update]\r\nSource=http://10.0.2.2:8000/MANIFEST.TXT\r\nDelay=1\r\n' > /tmp/upd.ini
mcopy -o -i "$IMG@@$LOGOFF" /tmp/upd.ini ::/MULLION/UPDATE.INI

serve() {       # DIR: what the "release server" holds from now on
    rm -rf "$SRV"; cp -r "$1" "$SRV"
}
python3 -m http.server 8000 --bind 127.0.0.1 --directory "$SRV" >/dev/null 2>&1 &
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

# 3 and 4: the release
serve build/release
boot "the release" "will be tried at the next start\|FAILED"
boot "the boot after it" "is the latest release\|REFUSED\|FAILED"

echo "== slot B holds: $(mtype -i "$IMG@@$SYSOFF" ::/slots/B/VERSION)" >> "$OUT"
make > build/updtest-build.log 2>&1 || true     # the real key file again
cat "$OUT"
grep -q "signature does not verify" "$OUT" \
    && grep -q "its SHA-256 is not the manifest's" "$OUT" \
    && grep -q "2026.12.2 is in slot B and will be tried" "$OUT" \
    && grep -q "slot B reached the desktop and is the good slot now" "$OUT" \
    && grep -q "2026.12.2 is the latest release, and this is 2026.12.2" "$OUT" \
    && [ "$(grep -c 'next=[AB]' "$OUT")" -eq 1 ] \
    && echo "updtest: OK" || { echo "updtest: FAILED"; exit 1; }
