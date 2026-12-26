#!/bin/sh
#
# mkgrubcfg.sh - the boot menu, which is also the resolution menu.
#
#   usage: tools/mkgrubcfg.sh OUT MODULE...
#
# Milestone 14.5. "The display" settled long ago that mode setting is
# the firmware's job - VESA needs real mode and long mode has none - and
# that offering a choice AT BOOT is the sensible version of a Display
# applet. GRUB is what asks the firmware: under BIOS through VBE, under
# UEFI through the Graphics Output Protocol, by the same `gfxpayload`
# variable - which the `multiboot2` command sets from the kernel's own
# header, so the menu's has to be set after it. One mechanism, both
# firmwares.
#
# Each entry also passes `mode=WxH` on the kernel's command line. Under
# VBE or GOP that changes nothing - the mode is already set - and under
# virtio-gpu it is the size the driver sets the scanout to, since there
# the firmware's mode is only the one the machine booted in. "Native"
# passes no mode, so virtio-gpu asks the display what it wants, and GRUB
# picks the firmware's preferred mode, which on a panel is its own.
#
# The first entry is the one a timeout boots and is the size this
# project has always booted at, so every harness behaves as it did.
#
# GRUB writes its menu to COM1 as well as the screen, which puts it at
# the top of the kernel's own log - so a harness can wait for the menu
# rather than guess when it is up, and a log says which entry booted.

#
# SLOTS=1 makes the menu for mullion.img, milestone 24.3: the kernel and
# its modules are read from /slots/A or /slots/B, whichever GRUB's
# environment block chooses, and the kernel is told which by `slot=`. The
# live image, mullion.iso, has one system in /boot and no slots.

OUT=${1:?usage: mkgrubcfg.sh OUT MODULE...}
shift

if [ "${SLOTS:-0}" = 1 ]; then
    BOOTDIR='/slots/${slot}'
    SLOTARG='slot=${slot} '
    # DISK=1 is the menu an installed disk boots, milestone 25: the same,
    # telling the kernel which volumes are its own (see vfs.h), so that a
    # stick plugged in beside the disk is not taken for them.
    [ "${DISK:-0}" = 1 ] && SLOTARG='slot=${slot} sys=MULLIONDSK home=MULLION '
else
    BOOTDIR=/boot
    SLOTARG=
fi

entry() {
    title=$1 payload=$2 arg=$3
    echo "menuentry \"Mullion - $title\" {"
    # Two lines on GRUB's own text screen, which is still up while it
    # reads from the stick: the sixth real boot went black after the
    # menu with nothing to say whether GRUB stalled reading the files or
    # the kernel stalled before it could draw. The second line is the
    # last thing GRUB prints before it jumps.
    if [ "${SLOTS:-0}" = 1 ]; then
        # The slot's own list (tools/mkslot.sh), so that an update which
        # adds or drops a module brings the list with it - milestone 24.4.
        echo "    echo \"Mullion: loading the kernel and its modules from slot \${slot}...\""
        echo "    multiboot2 $BOOTDIR/kernel.elf $SLOTARG$arg"
        echo "    source $BOOTDIR/modules.cfg"
    else
        # A public live image is a release's, and a release has no build
        # stamp; a slot decides that from its own VERSION (update.c).
        pub=
        [ "${PUBLIC:-0}" = 1 ] && pub=" nowatermark"
        echo "    echo \"Mullion: loading the kernel and $(echo $MODS | wc -w) modules...\""
        echo "    multiboot2 $BOOTDIR/kernel.elf $SLOTARG$arg$pub"
        for m in $MODS; do
            b=$(basename "$m")
            echo "    module2 $BOOTDIR/$b $b"
        done
    fi
    echo "    echo \"Mullion: loaded, starting the kernel\""
    # The debug entries hold that line up long enough to photograph,
    # because otherwise it is on the screen for the time a mode set takes.
    case "$arg" in *log=screen*) echo "    sleep 3" ;; esac
    # AFTER multiboot2, which was measured: loading the kernel copies
    # the size its own header asks for INTO gfxpayload, so a menu entry
    # that sets it first boots at 800x600 whatever it says.
    # And a FALLBACK: under UEFI GRUB can set only the modes the firmware's
    # Graphics Output Protocol lists, which on a laptop may be the panel's
    # own and little else - the EliteBook 820 G3 stopped at "no suitable
    # video mode found" for 800x600. So the size asked for, then the
    # common sizes down to 800x600, then whatever the firmware prefers;
    # the kernel draws at whatever it is given and scales.
    #
    # EVERY STEP SAYS x32, which was measured: a step of "any depth"
    # under OVMF reached all_video's bochs driver, which offers packed
    # 24 bpp, and fb.c refuses anything but 32 - so the fallback booted
    # to "no usable framebuffer" where the old config at least said why.
    case "$payload" in
        auto) echo "    set gfxpayload=auto" ;;
        *)    echo "    set gfxpayload=\"$payload;$FALLBACK;auto\"" ;;
    esac
    echo "    boot"
    echo "}"
    echo ""
}

MODS="$*"
FALLBACK="1920x1080x32;1366x768x32;1280x720x32;1024x768x32;800x600x32"

{
    # The video drivers, loaded by hand: under BIOS GRUB finds VBE by
    # itself, and under UEFI it does NOT load the Graphics Output Protocol
    # driver unless asked - so `gfxpayload` had nothing to set, the
    # kernel was handed no framebuffer, and a UEFI machine went black
    # right after the menu. The EliteBook 820 G3 found it; OVMF agrees.
    echo "insmod all_video"
    echo "serial --unit=0 --speed=38400"
    echo "terminal_input console serial"
    echo "terminal_output console serial"
    if [ "${SLOTS:-0}" = 1 ]; then
        # The A/B choice, before the menu so that every entry boots the
        # slot it makes. `slot` is the good system; `next` asks for one
        # try of the other, which is recorded as `tried` and saved BEFORE
        # it boots - so a try that never reaches the desktop, where the
        # kernel confirms it (ab.c), is found still pending next time and
        # the good slot boots instead. See ab.h.
        cat <<'EOF'
set slot=A
load_env
if [ -n "${next}" ]; then
    set tried="${next}"
    set slot="${next}"
    set next=
    save_env next tried
    echo "Mullion: trying the new system in slot ${slot}"
elif [ -n "${tried}" ]; then
    echo "Mullion: slot ${tried} never reached the desktop - back to slot ${slot}"
    set tried=
    save_env tried
fi
EOF
    fi
    echo "set timeout=3"
    echo "set default=0"
    echo ""
    entry "800 x 600"            800x600x32   mode=800x600
    entry "1024 x 768"           1024x768x32  mode=1024x768
    entry "1280 x 720"           1280x720x32  mode=1280x720
    entry "1280 x 1024"          1280x1024x32 mode=1280x1024
    entry "1366 x 768"           1366x768x32  mode=1366x768
    entry "1600 x 900"           1600x900x32  mode=1600x900
    entry "1920 x 1080"          1920x1080x32 mode=1920x1080
    entry "2560 x 1440"          2560x1440x32 mode=2560x1440
    entry "3840 x 2160"          3840x2160x32 mode=3840x2160
    entry "the display's own resolution" auto ""
    # For a machine with no serial port: the log painted on the screen as
    # it is written, a stall watchdog, and a fault painted rather than
    # only printed. Last, so the entries above keep their numbers.
    entry "DEBUG, log on screen, 800 x 600"  800x600x32  "mode=800x600 log=screen"
    entry "DEBUG, log on screen, 1024 x 768" 1024x768x32 "mode=1024x768 log=screen"
    # The sixth real boot hung black after a change to the sound driver,
    # and this is the entry that says whether the driver is the cause:
    # the controller is found and left exactly as the firmware set it.
    entry "DEBUG, log on screen, no sound card" 800x600x32 "mode=800x600 log=screen hda=off"
    # Every entry above is a NORMAL boot: the desktop and nothing else.
    # This one is what every boot was until November 2026 - every self-
    # check and every boot module run - and its log goes to the stick
    # like any other. The QEMU harnesses ask for the same through the
    # firmware configuration rather than through this menu; see fwcfg.c.
    entry "SELF-TEST, every check and boot program, 800 x 600" 800x600x32 "mode=800x600 test"
    # The Wi-Fi card as a sniffer, November 2026: it joins nothing and
    # logs the frames on one channel to or from one station - WIFI.INI's
    # [Monitor] - into the boot log. Built to watch the ProBook from the
    # EliteBook; last, so the entries above keep their numbers.
    entry "DEBUG, Wi-Fi monitor (sniffer), 800 x 600" 800x600x32 "mode=800x600 wifimonitor"
    # SMP stage 1, December 2026: the other processors are started at
    # every boot, and one that faults while starting can reset the whole
    # machine. This entry leaves them as the firmware left them, which
    # says whether a machine that restarts at boot restarts there.
    entry "DEBUG, log on screen, one processor" 800x600x32 "mode=800x600 log=screen smp=off"
    # ACPICA, milestone 40: started at every boot since December 2026, and
    # this entry leaves the firmware in charge of ACPI - which says whether
    # a machine that hangs or restarts at boot does so there.
    entry "DEBUG, log on screen, no ACPI" 800x600x32 "mode=800x600 log=screen acpi=off"
} > "$OUT"
