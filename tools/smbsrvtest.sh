#!/bin/sh
# smbsrvtest.sh - the folder-sharing server, milestone 45, from the outside.
#
# A self-test boot is told to share C:\ of the test disks as PUB with a
# password (fw_cfg opt/mullion/smbshare); QEMU forwards the host's
# 127.0.0.1:14450 to the guest's 445; and Samba's own smbclient - somebody
# else's client - lists it, reads a file, writes one and reads it back,
# makes and removes a directory and renames, once in every dialect, with
# signing required. A wrong password must be refused. A 3.x session is
# sealed - CCM for 3.0 and 3.0.2, GCM for 3.1.1 - and a 2.x one signed.
#
#   sh tools/smbsrvtest.sh
#   ENC=require sh tools/smbsrvtest.sh   2.1 refused, 3.1.1 sealed
#   ENC=off sh tools/smbsrvtest.sh       3.1.1 signed and not sealed
#
# Needs smbclient, the test disks (make disks) and mullion.iso.

set -u
cd "$(dirname "$0")/.." || exit 1
LOG=build/smbsrv.log
T=$(mktemp -d /tmp/smbsrvtest.XXXXXX)
PORT=14450
PASS=Secret-45
CAP=240
FAIL=0
ENC=${ENC:-}

say() { echo "$*"; }
bad() { echo "   WRONG: $*"; FAIL=1; }

command -v smbclient >/dev/null || { echo "smbsrvtest: no smbclient" >&2; exit 1; }
[ -s build/disk.img ] || { echo "smbsrvtest: no test disks - make disks" >&2; exit 1; }
if pgrep -f qemu-system-x86_64 >/dev/null 2>&1; then
    echo "smbsrvtest: a guest is already running" >&2; exit 1
fi

rm -f "$LOG"
qemu-system-x86_64 -cdrom mullion.iso \
    -drive file=build/disk.img,format=raw,if=ide,index=0 \
    -drive file=build/gpt.img,format=raw,if=ide,index=1 \
    -netdev "user,id=n0,hostfwd=tcp:127.0.0.1:$PORT-:445" \
    -device e1000,netdev=n0 \
    -fw_cfg name=opt/mullion/selftest,string=1 -smp 4 \
    -fw_cfg "name=opt/mullion/smbshare,string=PUB C:\\ $PASS" \
    ${ENC:+-fw_cfg name=opt/mullion/smbenc,string=$ENC} \
    -boot d -serial file:"$LOG" -display none -m 512M -no-reboot \
    >/dev/null 2>&1 &
QPID=$!

n=0
while [ "$n" -lt "$CAP" ]; do
    grep -aq "entering message loop" "$LOG" 2>/dev/null && break
    kill -0 "$QPID" 2>/dev/null || break
    sleep 1
    n=$((n + 1))
done
sleep 3
say "== boot ($n s)"
tr -d '\r' < "$LOG" | grep -aE "^smbsrv:" | head -4

sc() {    # PROTO COMMANDS
    smbclient "//127.0.0.1/PUB" -p "$PORT" -U "test%$PASS" -m "$1" \
        --option="client min protocol=$1" --option="client signing=required" \
        -c "$2" 2>&1
}

# A policy other than the default: what it lets in and how it seals.
if [ -n "$ENC" ]; then
    out=$(sc SMB3_11 "ls")
    echo "$out" | grep -q "MULLION *D" && say "   $ENC: 3.1.1 lists" \
        || { bad "$ENC: 3.1.1 no listing"; echo "$out" | tail -3; }
    sleep 1
    case "$ENC" in
    require)
        out=$(sc SMB2_10 "ls")
        echo "$out" | grep -q "MULLION *D" && bad "require: 2.1 was let in" \
            || say "   require: 2.1 refused"
        tr -d '\r' < "$LOG" | grep -q "dialect 311, encrypted" \
            && say "   require: 3.1.1 sealed" || bad "require: 3.1.1 not sealed" ;;
    off)
        tr -d '\r' < "$LOG" | grep -q "dialect 311, signed" \
            && say "   off: 3.1.1 signed, not sealed" || bad "off: 3.1.1 sealed" ;;
    esac
    kill "$QPID" 2>/dev/null
    rm -rf "$T"
    if [ "$FAIL" = 0 ]; then echo "smbsrvtest: OK"; else echo "smbsrvtest: WRONG"; fi
    exit "$FAIL"
fi

head -c 200000 /dev/urandom > "$T/up.bin"
for P in SMB2_02 SMB2_10 SMB3_00 SMB3_02 SMB3_11; do
    out=$(sc "$P" "ls")
    echo "$out" | grep -q "MULLION *D" || { bad "$P: no listing"; echo "$out" | tail -3; continue; }
    rm -f "$T/down.bin" "$T/hello.txt"
    out=$(sc "$P" "lcd $T; get HELLO.TXT hello.txt; put up.bin UP$P.BIN; get UP$P.BIN down.bin; mkdir D$P; rename UP$P.BIN D$P\\MOVED.BIN; ls D$P\\*; del D$P\\MOVED.BIN; rmdir D$P")
    if ! cmp -s "$T/up.bin" "$T/down.bin"; then bad "$P: what came back is not what was written"; echo "$out" | tail -4; continue; fi
    [ -s "$T/hello.txt" ] || { bad "$P: HELLO.TXT"; continue; }
    echo "$out" | grep -q "MOVED.BIN" || { bad "$P: rename"; echo "$out" | tail -4; continue; }
    echo "$out" | grep -q "NT_STATUS" && { bad "$P: $(echo "$out" | grep NT_STATUS | head -1)"; continue; }
    left=$(sc "$P" "ls D$P" 2>&1)
    echo "$left" | grep -q "NT_STATUS_NO_SUCH_FILE\|NT_STATUS_OBJECT_NAME_NOT_FOUND\|NT_STATUS_OBJECT_PATH_NOT_FOUND" \
        || { bad "$P: the directory was not removed"; echo "$left" | tail -2; continue; }
    say "   $P: list, read, write 200000 bytes and read back, mkdir, rename, del, rmdir"
done

out=$(smbclient -L 127.0.0.1 -p "$PORT" -U "test%$PASS" -m SMB3_11 2>&1)
if echo "$out" | grep -q "PUB *Disk *Shared by a self-test" && echo "$out" | grep -q "IPC\$ *IPC"; then
    say "   the share list: PUB and IPC\$"
else
    bad "the share list"; echo "$out" | tail -6
fi

# The read-only share: readable with its own password, not writable, and
# not opened by the other share's password.
ro() { smbclient "//127.0.0.1/RO" -p "$PORT" -U "test%$1" -m SMB3_11 -c "$2" 2>&1; }
echo hello > "$T/w.txt"
out=$(ro "$PASS-ro" "ls")
if ! echo "$out" | grep -q "blocks available"; then bad "RO: not readable"; echo "$out" | tail -2
else
    out=$(ro "$PASS-ro" "lcd $T; put w.txt W.TXT")
    echo "$out" | grep -q "NT_STATUS_ACCESS_DENIED" && say "   RO: read, and writing refused" \
        || { bad "RO: a write was not refused"; echo "$out" | tail -2; }
fi
out=$(ro "$PASS" "ls")
echo "$out" | grep -q "NT_STATUS_ACCESS_DENIED" && say "   RO: the other share's password refused" \
    || { bad "RO: opened with the other share's password"; echo "$out" | tail -2; }

out=$(smbclient "//127.0.0.1/PUB" -p "$PORT" -U "test%wrong" -c ls 2>&1)
echo "$out" | grep -q "NT_STATUS_LOGON_FAILURE" && say "   a wrong password: refused" \
    || { bad "a wrong password was not refused"; echo "$out" | tail -2; }

# how each dialect's sessions went: 2.x signed, 3.0 and 3.0.2 sealed
# with CCM, 3.1.1 with GCM
for d in "202, signed" "210, signed" "300, encrypted with AES-128-CCM" \
         "302, encrypted with AES-128-CCM" "311, encrypted with AES-128-GCM"; do
    tr -d '\r' < "$LOG" | grep -q "a logon, dialect $d" \
        && say "   dialect $d" || bad "no logon: dialect $d"
done

kill "$QPID" 2>/dev/null
sleep 2
tr -d '\r' < "$LOG" | grep -aE "FAULT|exception [0-9]|signature is wrong|unsigned request" | head -5
rm -rf "$T"
if [ "$FAIL" = 0 ]; then echo "smbsrvtest: OK"; else echo "smbsrvtest: WRONG"; fi
exit "$FAIL"
