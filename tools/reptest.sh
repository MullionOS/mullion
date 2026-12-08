#!/bin/sh
#
# reptest.sh - an error report, end to end. December 2026.
#
#   make test-report     (or: sh tools/reptest.sh, after make img)
#
# Three boots of a COPY of mullion.img, for abtest.sh's reason:
#
#   1. opt/mullion/crashtest: a line full of things a report must not
#      repeat - a network's name, a hardware address, IP addresses, a
#      printer's .local name and a document's path - and then a kernel
#      fault on purpose. The log is flushed by the fault reporter.
#   2. opt/mullion/autoreport: the boot finds the mark in the last log
#      and saves the report without asking, which is the dialog's Save.
#   3. a plain boot: the report is not offered again, because the log it
#      reads now is boot 2's, which stopped nowhere.
#
# and then the report is read back off MULLIONLOG and searched for every
# planted value - none may appear - and for what each became.

set -e
IMG=/tmp/reptest.img
OUT=build/reptest.txt
LOGOFF=$(((2048 + 2048 + 65536 + 393216) * 512))

[ -s mullion.img ] || { echo "reptest: no mullion.img - make img first" >&2; exit 1; }
cp mullion.img "$IMG"
: > "$OUT"

boot() {    # LABEL MARKER FWCFG...
    label=$1 marker=$2
    shift 2
    rm -f build/reptest.log
    qemu-system-x86_64 -drive "file=$IMG,format=raw,if=ide" "$@" \
        -nic none -m 256M -display none -serial file:build/reptest.log \
        </dev/null >/dev/null 2>&1 &
    pid=$!
    i=0
    while [ $i -lt 150 ] && ! grep -aq "$marker" build/reptest.log 2>/dev/null; do
        sleep 1; i=$((i + 1))
    done
    sleep 4         # the flush after the mark, and a box that might follow
    kill $pid 2>/dev/null; wait $pid 2>/dev/null || true
    {
        echo "== $label (${i}s)"
        grep -a "^report: \|kernel fault\|\*\*\* halted" build/reptest.log \
            | tr -d '\r' | sed 's/^/   /'
    } >> "$OUT"
}

boot "a boot that faults on purpose" "report: this boot stops here" \
    -fw_cfg name=opt/mullion/crashtest,string=1
boot "the boot after it, saving the report" "report: saved as\|msg: entering message loop" \
    -fw_cfg name=opt/mullion/autoreport,string=1
boot "the boot after that" "msg: entering message loop"
boot "a program that stops" "report: saved as\|report: offered" \
    -fw_cfg name=opt/mullion/appfaulttest,string=1 \
    -fw_cfg name=opt/mullion/autoreport,string=1

rm -rf /tmp/reptest.d; mkdir -p /tmp/reptest.d
REP=$(mdir -b -i "$IMG@@$LOGOFF" :: | grep -i "REPORT" | grep -vi "TESTAPP" | head -1 | sed 's#^::/##')
APP=$(mdir -b -i "$IMG@@$LOGOFF" :: | grep -i "REPORT.*TESTAPP" | head -1 | sed 's#^::/##')
echo "== the program's report: $APP" >> "$OUT"
if [ -n "$APP" ]; then
    mcopy -n -i "$IMG@@$LOGOFF" "::/$APP" /tmp/reptest.d/app.txt
    grep -aqF "TESTAPP stopped: a general protection fault at 0017:1234" /tmp/reptest.d/app.txt \
        && echo "   has: TESTAPP stopped: a general protection fault at 0017:1234" >> "$OUT" \
        || { echo "   MISSING: the program's stop"; } >> "$OUT"
    for bad in LETTERS PRIVATE 192.168.1.77; do
        grep -aqF "$bad" /tmp/reptest.d/app.txt && echo "   LEAKED: $bad" >> "$OUT"
    done
else
    echo "   MISSING: the program's report" >> "$OUT"
fi
echo "== the report: $REP" >> "$OUT"
[ -n "$REP" ] && mcopy -n -i "$IMG@@$LOGOFF" "::/$REP" /tmp/reptest.d/report.txt
R=/tmp/reptest.d/report.txt
ok=1
for bad in HomeNetwork 12:34:56:78:9a:bc 192.168.1.23 192.168.1.40 BRN3C2AF4 TAXES BANK; do
    if [ -s "$R" ] && grep -aq "$bad" "$R"; then
        echo "   LEAKED: $bad" >> "$OUT"; ok=0
    fi
done
for good in '"(hidden)"' xx:xx:xx:xx:xx:xx n.n.n.n '(hidden).local' 'ipp://n.n.n.n:631' \
            'C:\(hidden)\(hidden).TXT' 'kernel fault' '--- The hardware' 'pci:'; do
    if [ -s "$R" ] && grep -aqF -e "$good" "$R"; then
        echo "   has: $good" >> "$OUT"
    else
        echo "   MISSING: $good" >> "$OUT"; ok=0
    fi
done
cat "$OUT"
! grep -q "MISSING\|LEAKED" "$OUT" && [ -s "$R" ] && [ $ok = 1 ] \
    && grep -q "report: the last boot .* stopped" "$OUT" \
    && [ "$(grep -c 'report: the last boot' "$OUT")" -eq 1 ] \
    && echo "reptest: OK" || { echo "reptest: FAILED"; exit 1; }
