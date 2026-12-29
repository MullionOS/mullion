#!/bin/sh
# tools/netpubtest.sh - this computer found by others while it shares a
# folder, milestone 46.
#
# Twice. A self-test boot shares C:\ (fw_cfg opt/mullion/smbshare, as
# smbsrvtest.sh does), which starts netpub.c, and QEMU forwards LLMNR and
# the metadata's TCP port to 127.0.0.1 for tools/netpubtest.py. Then a
# normal boot on tools/netpublan.py's pretend network, which carries the
# multicast QEMU's user network cannot. Run in WSL, as root, after
# `make iso` and `make disks`.
set -u
cd "$(dirname "$0")/.."
LOG=build/netpubtest.log

if pgrep -f qemu-system-x86_64 >/dev/null 2>&1; then
    echo "netpubtest: a guest is already running" >&2; exit 1
fi
rm -f "$LOG"
qemu-system-x86_64 -cdrom mullion.iso \
    -drive file=build/disk.img,format=raw,if=ide,index=0 \
    -drive file=build/gpt.img,format=raw,if=ide,index=1 \
    -netdev "user,id=n0,hostfwd=udp:127.0.0.1:15355-:5355,hostfwd=tcp:127.0.0.1:15357-:5357" \
    -device e1000,netdev=n0 \
    -fw_cfg name=opt/mullion/selftest,string=1 -smp 4 \
    -fw_cfg "name=opt/mullion/smbshare,string=PUB C:\\ Secret-46" \
    -boot d -serial file:"$LOG" -display none -m 512M -no-reboot \
    >/dev/null 2>&1 &
Q=$!
n=0
# answered from the message loop, so asked once the boot's own checks are
# done with it rather than while they hold the machine
while [ "$n" -lt 500 ] && ! grep -aq "entering message loop" "$LOG" 2>/dev/null; do
    sleep 2; n=$((n + 2))
done
echo "== boot ($n s)"
tr -d '\r' < "$LOG" | grep -a "netpub" | head -4
sleep 8
# The name it announced. A fresh disk's computer is unnamed, so it names
# itself MULLION and the last two bytes of its card's address - QEMU's
# 52:54:00:12:34:56 - and writes that down, so the second boot below,
# on the same disks, answers to the same name.
NAME=$(tr -d '\r' < "$LOG" | sed -n 's/^netpub: \([^ ]*\) announced.*/\1/p' | head -1)
NAME=${NAME:-MULLION}
if [ "$NAME" = MULLION-3456 ]; then echo "   named itself $NAME"
else echo "   WRONG: named $NAME, not MULLION-3456"; fi
python3 -I tools/netpubtest.py "$NAME"
R=$?
[ "$NAME" = MULLION-3456 ] || R=1
kill $Q 2>/dev/null; wait $Q 2>/dev/null

# And the multicast, on a pretend network of its own: a NORMAL boot, the
# share given the same way, frames carried over 230.0.0.1 on loopback.
echo "== the pretend network"
ip link set lo multicast on 2>/dev/null
rm -f build/netpublan.log
qemu-system-x86_64 -cdrom mullion.iso \
    -drive file=build/disk.img,format=raw,if=ide,index=0 \
    -drive file=build/gpt.img,format=raw,if=ide,index=1 \
    -netdev "socket,id=n0,mcast=230.0.0.1:12346,localaddr=127.0.0.1" \
    -device e1000,netdev=n0,mac=52:54:00:12:34:56 \
    -fw_cfg "name=opt/mullion/smbshare,string=PUB C:\\ Secret-46" -smp 4 \
    -boot d -serial file:build/netpublan.log -display none -m 512M -no-reboot \
    >/dev/null 2>&1 &
Q=$!
python3 -I tools/netpublan.py "$NAME"
R2=$?
kill $Q 2>/dev/null; wait $Q 2>/dev/null
tr -d '\r' < build/netpublan.log | grep -a "netpub\|wired address" | head -4
[ $R = 0 ] && [ $R2 = 0 ] && echo "netpubtest: OK" || { echo "netpubtest: FAILED"; exit 1; }
