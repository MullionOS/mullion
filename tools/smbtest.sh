#!/bin/sh
# tools/smbtest.sh - the SMB client checked against a real Samba server,
# milestone 42.
#
# Starts smbd from a configuration of its own in /tmp/smbtest - its own
# password database, lock and state directories, listening on 127.0.0.1
# port 4450 alone, with signing REQUIRED - and boots a self-test kernel
# whose QEMU forwards the guest's 10.0.2.100:445 to it, one `nc` per
# connection. The kernel is told the share through firmware
# configuration, `opt/mullion/smbtest`, and prints its score as
# "smb: selftest".
#
# Nothing here serves the LAN: smbd binds the loopback address only and
# is killed when the boot ends. Run as root in WSL, with samba and
# smbclient installed; `make iso` first.
#
#   sh tools/smbtest.sh                 # dialects up to 3.1.1, the default
#   MAXPROTO=SMB2_10 sh tools/smbtest.sh    # a server that stops at 2.1
#   MAXPROTO=SMB3_00 sh tools/smbtest.sh    # and at 3.0
#   SERVER=impacket sh tools/smbtest.sh # impacket's pure-Python server in
#                                       # place of smbd: the second opinion,
#                                       # and the one whose share listing
#                                       # works under WSL, where Samba's RPC
#                                       # helper cannot make its sockets
#   SERVE=1 sh tools/smbtest.sh         # start the server and leave it,
#                                       # for a screenshot - shot.sh with
#   NETDEV="user,id=n0,guestfwd=tcp:10.0.2.100:445-cmd:nc 127.0.0.1 4450"
#   sh tools/smbtest.sh stop            # and stop it again

set -u
cd "$(dirname "$0")/.."

T=/tmp/smbtest

if [ "${1:-}" = stop ]; then
    pkill -f "smbd -s $T/smb.conf" >/dev/null 2>&1
    pkill -f "smbserver.py.*$T/share" >/dev/null 2>&1
    exit 0
fi
PASS=mullion-check-1
LOG=build/smbtest.log
MAXPROTO=${MAXPROTO:-SMB3_11}
# impacket answers the share listing and differs from Windows in three
# smaller things - a missing share's status, the read-only attribute,
# and a folder that is not empty being deleted - so with it only the
# listing is what the run is for.
LIST=
[ "${SERVER:-samba}" = impacket ] && LIST=list
# ENCRYPT=global makes Samba require encryption for the session, and
# ENCRYPT=share for the share alone - the two flags MS-SMB2 has for it -
# and the check then asks that the connection is encrypted. CIPHER=
# aes-128-ccm (with global) makes Samba use CCM even in 3.1.1.
GENC=
SENC=
case "${ENCRYPT:-}" in
    global) GENC="    server smb encrypt = required${CIPHER:+
    server smb3 encryption algorithms = $CIPHER}"; LIST=encrypted ;;
    share)  SENC="    server smb encrypt = required"; LIST=encrypted ;;
esac
CAP=${CAP:-400}

if [ -z "${SERVE:-}" ] && pgrep -f qemu-system-x86_64 >/dev/null 2>&1; then
    echo "REFUSED: a QEMU is already running - one run at a time"
    exit 1
fi
command -v smbd >/dev/null || { echo "no smbd: apt-get install samba"; exit 1; }

pkill -f "smbd.*$T/smb.conf" >/dev/null 2>&1
rm -rf "$T"
mkdir -p "$T/share" "$T/private" "$T/run" "$T/lock" "$T/state" \
         "$T/cache" "$T/ncalrpc"
printf 'Mullion SMB check\r\n' > "$T/share/README.TXT"
printf 'hello' > "$T/share/A long file name.txt"

cat > "$T/smb.conf" <<EOF
[global]
    workgroup = WORKGROUP
    netbios name = SMBCHECK
    server role = standalone server
    smb ports = 4450
    interfaces = 127.0.0.1
    bind interfaces only = yes
    disable netbios = yes
    server min protocol = SMB2_02
    server max protocol = $MAXPROTO
    server signing = mandatory
    pid directory = $T/run
    lock directory = $T/lock
    state directory = $T/state
    cache directory = $T/cache
    private dir = $T/private
    ncalrpc dir = $T/ncalrpc
    passdb backend = tdbsam:$T/private/passdb.tdb
    log file = $T/log.smbd
    log level = ${SMBLOG:-1}
    map to guest = never
    load printers = no
    printing = bsd
    printcap name = /dev/null
    disable spoolss = yes
$GENC
[TEST]
    path = $T/share
    read only = no
    valid users = root
    force user = root
$SENC
EOF

if [ "${SERVER:-samba}" = impacket ]; then
    IMP=/usr/share/doc/python3-impacket/examples/smbserver.py
    [ -f "$IMP" ] || { echo "no impacket: apt-get install python3-impacket"; exit 1; }
    setsid python3 "$IMP" -smb2support -port 4450 -ip 127.0.0.1 \
        -username root -password "$PASS" TEST "$T/share" \
        >"$T/smbd.out" 2>&1 &
    SPID=$!
else
printf '%s\n%s\n' "$PASS" "$PASS" | smbpasswd -c "$T/smb.conf" -s -a root \
    >/dev/null 2>&1 || { echo "smbpasswd failed"; exit 1; }
setsid smbd -s "$T/smb.conf" --foreground --no-process-group >"$T/smbd.out" 2>&1 &
SPID=$!
fi
sleep 2
if ! kill -0 "$SPID" 2>/dev/null; then
    echo "smbd did not start:"; cat "$T/smbd.out"; exit 1
fi
if [ -n "${SERVE:-}" ]; then
    echo "smbd serving $T/share on 127.0.0.1:4450 as root, $PASS"
    exit 0
fi

rm -f "$LOG"
qemu-system-x86_64 -cdrom mullion.iso \
    -netdev "user,id=n0,guestfwd=tcp:10.0.2.100:445-cmd:nc 127.0.0.1 4450" \
    -device e1000,netdev=n0 \
    -fw_cfg name=opt/mullion/selftest,string=1 -smp 4 \
    -fw_cfg "name=opt/mullion/smbtest,string=\\\\10.0.2.100\\TEST root $PASS $LIST" \
    -boot d -serial file:"$LOG" -display none -m 256M -no-reboot \
    >/dev/null 2>&1 &
QPID=$!

n=0
while [ "$n" -lt "$CAP" ]; do
    grep -aq "smb: selftest" "$LOG" 2>/dev/null && break
    kill -0 "$QPID" 2>/dev/null || break
    sleep 1
    n=$((n + 1))
done
sleep 1
kill "$QPID" 2>/dev/null
kill "$SPID" 2>/dev/null; pkill -f "smbd -s $T/smb.conf" >/dev/null 2>&1
pkill -f "smbserver.py.*$T/share" >/dev/null 2>&1
sleep 1
pkill -f "smbd.*$T/smb.conf" >/dev/null 2>&1

tr -d '\r' < "$LOG" | grep -aE "^smb:|^ntlm:|^vfs: N:|^vfs: O:|FAULT|exception [0-9]" \
    || echo "no smb lines at all"
echo "--- the server's own log:"
grep -E "error|denied|refus|fail" -i "$T/log.smbd" | tail -8
