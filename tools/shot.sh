#!/bin/sh
#
# shot.sh - boot the ISO, double-click a program item, and photograph it.
#
# "The paper" asks for a screenshot per milestone and recorded that they
# lived in a scratch directory and disappeared. What stood between a run
# and a committed picture was this: a boot, one mouse move, a double
# click and a `screendump`. It is here rather than retyped each time.
#
#   tools/shot.sh <x> <y> docs/screenshots/16-write.png
#   CLICKS=395,300 tools/shot.sh 125 179 docs/screenshots/16-write.png
#   CLICKS=176,72 SINGLE=1 tools/shot.sh 200 140 out.png
#   DRAG=358,316,520,460 tools/shot.sh 0 0 out.png
#
# KEYS is a list of monitor key names sent after the clicks and before
# the screendump - `KEYS="alt-e down down"`. 16.44 gave the menus a
# keyboard route and nothing here could press a key, so a picture of a
# menu opened from the keyboard could not be taken at all. The names are
# QEMU's own (`alt-f`, `down`, `ret`, `esc`, `spc`, `f10`), which is one
# fewer table than a mapping of our own would be.
#
# With KEYS set and no CLICKS the <x> <y> click is still made, because
# the thing to press a key at usually has to be given the focus first.
#
# DRAG=x1,y1,x2,y2 presses at the first point, travels to the second in
# steps and releases there, and is what a sizing border or a caption
# needs: 16.42 made a window's border draggable and nothing here could
# express a drag. **The steps are the point rather than tidiness** - a
# resize is tracked on WM_MOUSEMOVE, so a single jump from one end to
# the other exercises one move where a person's drag is dozens, and a
# tracking loop that only works for a large step would pass. With DRAG
# set the <x> <y> click is skipped, because a drag IS the gesture.
#
# **DRAG IS A LIST AS OF 17.7**, each entry a drag or - with two numbers
# rather than four - a single click, because a paint program's picture
# is several gestures: a shape, a tool, a cutout round the shape. One
# drag could photograph a box and not a box that had been cut out.
#
# X and Y are SCREEN coordinates of the thing to click last, and the
# script works out the relative moves itself. That last click is a
# DOUBLE one, because a program item is started by one; SINGLE=1 makes
# it a single click, which is what a menu item takes - and a double
# click on one selects it and then presses whatever was underneath.
#
# CLICKS is a list of points clicked first, in order, and it is not a
# convenience. A point may carry a `d` suffix - 350,179d - and is then a
# DOUBLE click rather than a single one, which is what starting a program
# takes. Without that there was no way to photograph a shipped
# application's own MENU: the last click has to be the bar item, so the
# double click that starts the program cannot also be the last one.
#
# Three things need the list:
#
#   - **The group windows overlap**, so the cell holding a program item
#     is routinely covered by the group in front of it. The first run of
#     this aimed at Accessories' first item and started File Manager,
#     because Main sits on top of that cell - a click that lands
#     somewhere plausible and wrong, which is the failure shape this
#     project keeps meeting. A click on a part of the wanted group that
#     nothing covers raises it first.
#
#     The obvious place for that is the group's caption, and for
#     Accessories there is none: the only part no other group covers is
#     the far right, and that is where the caption buttons are -
#     eighteen pixels each, packed from the frame. An empty corner of
#     its CLIENT area is what serves, which for Accessories is 395,300.
#
#   - **And a menu is two clicks**: the bar item, then the drop-down's.
#     Windows Tutorial was never a program item and is reached through
#     Program Manager's Help menu, which is what made this a list rather
#     than one raise point.
#
# **THE MONITOR'S MOUSE IS RELATIVE AND THE POINTER STARTS AT THE
# CENTRE**, because the guest's is PS/2. `ps2.c` puts it at
# fb_width()/2, fb_height()/2, which is the one position a script can
# count from - and the move is made ONCE, because QEMU accumulates
# pending motion while the guest clamps at the edges, so parking against
# a corner first and then moving leaves the unconsumed part of the park
# cancelling the move. boottest.sh records that at length.
#
# MACHINE names a QEMU machine type, and `MACHINE=q35` is the one that
# matters: its only disk controller is AHCI, so a picture taken there is
# one whose every file came through ahci.c rather than ata.c.
#
# The disks are attached because a program may need them: WRITE.EXE takes
# a scratch file through GetTempFileName before it will build its
# windows, which is what CARDFILE does too.

set -e

X=${1:-125}
Y=${2:-179}
OUT=${3:-build/shot.png}
ISO=${ISO:-mullion.iso}
# IMG=file boots a stick image (make img) as the only disk instead of the
# ISO with the test disks - which is what the updater needs, being idle
# on the live image. 24.5.
if [ -n "${IMG:-}" ]; then
    DRIVES="-drive file=$IMG,format=raw,if=ide,index=0"
else
    DRIVES="-cdrom $ISO -drive file=build/disk.img,format=raw,if=ide,index=0"
    DRIVES="$DRIVES -drive file=build/gpt.img,format=raw,if=ide,index=1 -boot d"
fi
LOG=build/shot.log
PPM=build/shot.ppm
BOOT_WAIT=${BOOT_WAIT:-240}

# 800x600 is what boot.S asks GRUB for, so the pointer starts here -
# unless the boot menu chose another size, in which case SCREEN says
# which, since the pointer starts at the centre of whatever it is.
SCREEN=${SCREEN:-800x600}
PX=$((${SCREEN%x*} / 2))
PY=$((${SCREEN#*x} / 2))

# Every move is a DELTA from wherever the last one left the pointer, so
# the deltas are worked out in order and the script carries the position
# along with them. A move computed from the centre a second time is the
# one mistake this invites.
MOVES=""
for P in ${CLICKS:-}; do
    KIND=1
    case $P in *d) KIND=2; P=${P%d} ;; esac
    CX=${P%,*}
    CY=${P#*,}
    MOVES="$MOVES $((CX - PX)),$((CY - PY)),$KIND"
    PX=$CX
    PY=$CY
done

DX=$((X - PX))
DY=$((Y - PY))

rm -f "$LOG" "$PPM"
mkdir -p "$(dirname "$OUT")"

{
    # GRUBKEYS picks a boot menu entry - `GRUBKEYS="down down ret"` is
    # the third. GRUB writes its menu to COM1 as well as the screen, so
    # this waits for the menu to be in the log rather than guessing when
    # it is up; a key sent to a BIOS that is still starting is lost.
    if [ -n "${GRUBKEYS:-}" ]; then
        waited=0
        while [ "$waited" -lt 60 ]; do
            grep -aq "GNU GRUB" "$LOG" 2>/dev/null && break
            sleep 1
            waited=$((waited + 1))
        done
        sleep 1
        for K in $GRUBKEYS; do echo "sendkey $K"; sleep 0.3; done
    fi

    waited=0
    while [ "$waited" -lt "$BOOT_WAIT" ]; do
        if grep -aq "entering message loop" "$LOG" 2>/dev/null; then
            break
        fi
        sleep 1
        waited=$((waited + 1))
    done
    sleep 3

    for M in $MOVES; do
        MK=${M##*,}
        MP=${M%,*}
        echo "mouse_move ${MP%,*} ${MP#*,}"; sleep 0.5
        echo "mouse_button 1"; sleep 0.2
        echo "mouse_button 0"
        if [ "$MK" = 2 ]; then
            sleep 0.1
            echo "mouse_button 1"; sleep 0.1
            echo "mouse_button 0"
            # A program started from here has to finish building its
            # windows before the next click goes anywhere near them.
            sleep "${LOAD:-6}"
        else
            sleep 1
        fi
    done

    if [ -n "${DRAG:-}" ]; then
        # A list of gestures, each a drag `x1,y1,x2,y2` or a single
        # click `x,y` - which is what a paint program needs, where a
        # shape, a tool and a cutout are three gestures in a row. Every
        # move is a delta from where the last one left the pointer.
        cx=$PX; cy=$PY
        for G in $DRAG; do
            set -- $(echo "$G" | tr ',' ' ')
            echo "mouse_move $(($1 - cx)) $(($2 - cy))"; sleep 0.5
            cx=$1; cy=$2
            if [ $# -eq 2 ]; then
                echo "mouse_button 1"; sleep 0.2
                echo "mouse_button 0"; sleep 1
                continue
            fi
            # Eight steps, because the tracking loop runs on every move
            # and a single jump would exercise one of them.
            echo "mouse_button 1"; sleep 0.3
            i=1
            while [ "$i" -le 8 ]; do
                nx=$(($1 + ($3 - $1) * i / 8))
                ny=$(($2 + ($4 - $2) * i / 8))
                echo "mouse_move $((nx - cx)) $((ny - cy))"; sleep 0.2
                cx=$nx; cy=$ny
                i=$((i + 1))
            done
            sleep 0.3
            echo "mouse_button 0"; sleep 0.5
        done
    elif [ -n "${SINGLE:-}" ]; then
        echo "mouse_move $DX $DY"; sleep 0.5
        echo "mouse_button 1"; sleep 0.2
        echo "mouse_button 0"
    else
        echo "mouse_move $DX $DY"; sleep 0.5
        # Two presses inside the double-click time, which is the
        # documented 500 ms - see "Fidelity: still unverified" for the
        # slop.
        echo "mouse_button 1"; sleep 0.1
        echo "mouse_button 0"; sleep 0.1
        echo "mouse_button 1"; sleep 0.1
        echo "mouse_button 0"
    fi

    # And time for the program to load, relocate and build its windows.
    # WINTUTOR has 22 segments and a 57K data file, which is why this is
    # a knob rather than a constant.
    sleep "${LOAD:-6}"

    # Keys go last, because the thing they are aimed at has to exist and
    # hold the focus. A pause between them rather than a burst: a menu
    # opened by one keystroke is painted before the next arrives, which
    # is what makes an intermediate state photographable at all.
    # `wait` is not a key: it is three seconds for a program started by
    # the keys before it to build its windows. And `click=X,Y` is a single
    # click at a screen point, so that a program the keys started can
    # then be driven by the pointer - counted from where the last click
    # before the keys left it.
    kx=$X; ky=$Y
    for K in ${KEYS:-}; do
        case $K in
        wait) sleep 3; continue ;;
        # `pause=N` is N seconds, for a program that takes a while to
        # reach the next thing to press - an installer, Office 4.2's.
        pause=*) sleep "${K#pause=}"; continue ;;
        # `mon=CMD` sends one monitor command, with `_` for its spaces -
        # `mon=info_registers` - and its answer lands in build/shot-mon.log.
        mon=*) echo "${K#mon=}" | tr _ ' '; sleep 1; continue ;;
        # `powerdown` presses the ACPI power button, milestone 40 - its own
        # name, because `mon=` turns the command's underscore into a space.
        powerdown) echo system_powerdown; sleep 1; continue ;;
        # `shot=NAME` takes a picture part way through, to build/NAME.ppm,
        # so that one boot can walk an installer through several dialogs
        # and photograph each; tools/ppm2png.py turns them into PNGs.
        shot=*) echo "screendump build/${K#shot=}.ppm"; sleep 2; continue ;;
        click=*)
            P=${K#click=}
            echo "mouse_move $((${P%,*} - kx)) $((${P#*,} - ky))"; sleep 0.5
            echo "mouse_button 1"; sleep 0.2
            echo "mouse_button 0"; sleep 1
            kx=${P%,*}; ky=${P#*,}
            continue ;;
        # `dclick=X,Y` is the same as a DOUBLE click, which is what
        # restoring a minimised program from its icon takes - Recorder
        # minimises itself to record, 17.9.
        dclick=*)
            P=${K#dclick=}
            echo "mouse_move $((${P%,*} - kx)) $((${P#*,} - ky))"; sleep 0.5
            echo "mouse_button 1"; sleep 0.1
            echo "mouse_button 0"; sleep 0.1
            echo "mouse_button 1"; sleep 0.1
            echo "mouse_button 0"; sleep 1
            kx=${P%,*}; ky=${P#*,}
            continue ;;
        # `hold=X,Y` presses and does NOT release, and `move=X,Y` moves
        # with the button still down - so that something that exists only
        # while the button is held can be photographed at all. Character
        # Map's zoom is the first such thing, in 17.9; the screendump is
        # taken with the button still pressed.
        hold=*|move=*)
            P=${K#*=}
            echo "mouse_move $((${P%,*} - kx)) $((${P#*,} - ky))"; sleep 0.5
            case $K in hold=*) echo "mouse_button 1"; sleep 1 ;; esac
            kx=${P%,*}; ky=${P#*,}
            continue ;;
        # `rel=DX,DY` moves the mouse by a relative amount and nothing
        # else - what a DOS game reads, which counts motion rather than
        # pointing at a place (18.7). It does not move the reckoning
        # `click=` counts from, since the desktop pointer stays put while
        # a DOS program has the mouse.
        rel=*)
            P=${K#rel=}
            echo "mouse_move ${P%,*} ${P#*,}"; sleep 0.3
            continue ;;
        # `wheel=N` turns the wheel N notches and moves nothing - which
        # only a USB mouse can send, so QEMU_EXTRA has to give one
        # (`-device qemu-xhci,id=xh -device usb-mouse,bus=xh.0`): the
        # PS/2 mouse here is not put into its wheel mode. Positive is
        # away from the hand, which scrolls up.
        wheel=*) echo "mouse_move 0 0 ${K#wheel=}"; sleep 1; continue ;;
        # `KEY@MS` holds the keys for MS milliseconds. QEMU's own hold is
        # a tenth of a second, and a program that asks whether Ctrl is
        # still down when it sees the Break - Recorder does, 17.9 - finds
        # it already released.
        *@*)
            echo "sendkey ${K%@*} ${K#*@}"; sleep 1.5
            continue ;;
        esac
        echo "sendkey $K"; sleep 0.6
    done
    [ -n "${KEYS:-}" ] && sleep 1
    # SETTLE is seconds more before the picture, for a program that
    # works for a while after the last key - an installer copying files.
    [ -n "${SETTLE:-}" ] && sleep "$SETTLE"

    echo "screendump $PPM"; sleep 2
    echo "quit"
} | qemu-system-x86_64 ${MACHINE:+-machine "$MACHINE"} ${QEMUCPU:+-cpu "$QEMUCPU"} \
        -vga "${VGA:-std}" \
        $DRIVES \
        -audiodev none,id=snd0 -device AC97,audiodev=snd0 \
        ${SELFTEST:+-fw_cfg name=opt/mullion/selftest,string=1} ${QEMU_EXTRA:-} \
        -netdev "${NETDEV:-user,id=n0}" -device e1000,netdev=n0 \
        ${EXTRADISK:+-drive file=$EXTRADISK,format=raw,if=ide,index=3} \
        -serial "file:$LOG" -serial "file:build/com2.log" \
        -monitor stdio -display none \
        -m 256M -no-reboot >build/shot-mon.log 2>&1 || true

if [ ! -s "$PPM" ]; then
    echo "shot: no screendump was written" >&2
    exit 1
fi

python3 tools/ppm2png.py "$PPM" "$OUT"
