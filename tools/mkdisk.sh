#!/bin/sh
#
# mkdisk.sh - build the test disks the storage stack is checked against.
#
# Two images, because the interesting cases are the combinations rather
# than the parts:
#
#   build/disk.img   MBR, partition 1 FAT16, partition 2 FAT32
#   build/gpt.img    GPT, partition 1 FAT32, partition 2 NTFS
#
# A disk out of a machine built this decade is GPT, so reading one is most
# of what "works on modern hardware" means in practice. MBR is what the
# era's disks are. Both have to work, so both are on the test rig.
#
# The files on them have known contents and known lengths, because the
# acceptance check is that the kernel reads back exactly those bytes
# rather than that it reads something.

set -e

# `--fill IMG` puts the same files on one FAT image that already exists
# and builds no disks. That image is the boot stick's MULLIONLOG
# partition, which `make iso` formats: on a real machine it is the only
# volume this project built, so it is where the Windows directory has to
# be - and the kernel makes the volume holding \MULLION C:. See vfs.c.
FILL=
if [ "${1:-}" = "--fill" ]; then
    FILL=$2
    OUT=build
else
    OUT=${1:-build}
fi
mkdir -p "$OUT"

# ---- the content both disks carry ---------------------------------

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# Exactly 64 bytes, no trailing newline, so a short-read bug shows up as a
# length mismatch rather than as text that still looks plausible.
printf 'win311 storage stack test file, sixty-four bytes exactly......\015\012' \
    > "$WORK/HELLO.TXT"

# Larger than one cluster and larger than one sector, so the cluster chain
# walk is exercised rather than skipped. 9000 bytes of a repeating pattern
# whose offset can be checked at any point.
python3 -c "
import sys
data = bytearray()
i = 0
while len(data) < 9000:
    data += (b'%06d.' % i)
    i += 1
sys.stdout.buffer.write(bytes(data[:9000]))
" > "$WORK/BIG.DAT"

mkdir -p "$WORK/sub"
printf 'nested\015\012' > "$WORK/sub/DEEP.TXT"

# Three disk images, for imgdev.c's check: a 360K floppy, FAT12; a CD
# with a Joliet tree, whose one long name has capitals, small letters and
# spaces; and a CD with the primary tree alone, at level 2 so that a name
# is longer than 8.3. BIG.DAT goes on the first CD as well, because at
# 9000 bytes it is four whole 2048-byte blocks and part of a fifth.
mkdir -p "$WORK/fl/DIR" "$WORK/cd/SUBDIR" "$WORK/cd1"
printf 'floppy image\015\012' > "$WORK/fl/README.TXT"
printf 'inner\015\012'        > "$WORK/fl/DIR/INNER.TXT"
rm -f "$WORK/TEST.IMG" "$WORK/TEST.ISO" "$WORK/PRIMARY.ISO"
mkfs.fat -C -n TESTFLOPPY "$WORK/TEST.IMG" 360 > /dev/null
mcopy -s -i "$WORK/TEST.IMG" "$WORK/fl/README.TXT" "$WORK/fl/DIR" ::/
printf 'cd image\015\012'  > "$WORK/cd/README.TXT"
printf 'long name\015\012' > "$WORK/cd/Long File Name.txt"
printf 'long name\015\012' > "$WORK/cd1/LONGFILENAME.TXT"
printf 'deep\015\012'      > "$WORK/cd/SUBDIR/DEEP.TXT"
cp "$WORK/BIG.DAT" "$WORK/cd/BIG.DAT"
if command -v xorriso > /dev/null; then
    xorriso -as mkisofs -iso-level 2 -J -V TESTCD -o "$WORK/TEST.ISO" \
        "$WORK/cd" > /dev/null 2>&1
    xorriso -as mkisofs -iso-level 2 -V PRIMARY -o "$WORK/PRIMARY.ISO" \
        "$WORK/cd1" > /dev/null 2>&1
fi

# A long filename, for the VFAT entries. DOS sees the short alias.
printf 'long name\015\012' > "$WORK/LongFileName.txt"

# Several lines with DOS endings, for something to OPEN. A multi-line
# edit control that can hold a file is only demonstrated by a file, and
# this is one an editor started with it on its command line can show.
{
    printf 'MULLION README\015\012'
    printf '\015\012'
    printf 'A clean-room reimplementation of a 1993 desktop runtime\015\012'
    printf 'as a bootable 64-bit kernel that runs Win16 binaries in\015\012'
    printf 'compatibility mode, natively, with no interpreter.\015\012'
    printf '\015\012'
    printf 'This file is on a FAT16 volume, read through ata.c, and\015\012'
    printf 'is what a multi-line edit control was built to hold.\015\012'
} > "$WORK/README.TXT"

# **THE WINDOWS DIRECTORY, WHICH HAD BEEN A CLAIM RATHER THAN A PLACE.**
# GetWindowsDirectory answered C:\WIN311 from 16.19 (C:\MULLION since
# milestone 22) and the note beside it said this script put such a directory on the volumes. It did
# not. Nothing could see that until a program asked for the directory AND
# opened a file in it, which is SYSEDIT.
#
# The INI files are written here rather than by the kernel, because
# nothing has ever installed this system and a file the kernel writes at
# boot is not a configuration, it is a default with extra steps. What is
# in them is true of this machine: no swap file, no 386 enhanced mode, no
# network - see the non-goals.
mkdir -p "$WORK/mullion"

{
    printf '[windows]\015\012'
    printf 'load=\015\012'
    printf 'run=\015\012'
    printf 'Beep=yes\015\012'
    printf 'BorderWidth=3\015\012'
    printf 'DoubleClickSpeed=500\015\012'
    printf 'KeyboardDelay=2\015\012'
    printf 'KeyboardSpeed=31\015\012'
    printf 'CursorBlinkRate=530\015\012'
    #
    # **THE PRINTER, WHERE EVERY PROGRAM OF THE ERA LOOKS FOR IT**: the
    # default as "name,driver,port", the installed ones under [devices]
    # and [PrinterPorts] - the last with 3.1's two timeouts - and the
    # ports. The PDF Printer is the one this system has (prdc.c), and
    # FILE: is its port: a document asks for its file name when it
    # starts. No LPT or COM port is listed for it, because nothing here
    # prints to one.
    #
    printf 'device=PDF Printer,PDF,FILE:\015\012'
    printf '\015\012'
    printf '[devices]\015\012'
    printf 'PDF Printer=PDF,FILE:\015\012'
    printf '\015\012'
    printf '[PrinterPorts]\015\012'
    printf 'PDF Printer=PDF,FILE:,15,45\015\012'
    printf '\015\012'
    printf '[ports]\015\012'
    printf 'FILE:=\015\012'
    printf '\015\012'
    printf '[Desktop]\015\012'
    printf 'Wallpaper=(None)\015\012'
    printf 'Pattern=(None)\015\012'
    printf 'GridGranularity=0\015\012'
    printf 'IconSpacing=75\015\012'
    printf '\015\012'
    printf '[Extensions]\015\012'
    printf 'txt=notepad.exe ^.txt\015\012'
    printf 'ini=notepad.exe ^.ini\015\012'
    printf 'log=notepad.exe ^.log\015\012'
    printf 'cal=calendar.exe ^.cal\015\012'
    printf '\015\012'
    #
    # **FOUR KEYS WERE HERE AND THE APPLICATIONS WRITTEN HERE READ
    # EIGHT**, which is 17.6's finding and is 16.48's inverted. There
    # the border width was already in this file and the question was
    # whether the kernel should read it; here `sDecimal`, `iTime`,
    # `iTLZero`, `s1159` and `s2359` are READ - by the Calculator, by
    # the Clock twice over and by the Clock again - and were never
    # written, so all three have been falling back to a default
    # compiled into them. Nothing could have put them here, because
    # nothing could edit a setting until there was a Control Panel.
    #
    # The values are chosen to AGREE with `iCountry=44` rather than to
    # be the defaults: a British machine writes dates day-first, which
    # `sShortDate` already said, and uses a full stop for its decimal
    # point and a 24-hour clock. A file that said `iCountry=44` and
    # then set a 12-hour clock would be this project disagreeing with
    # itself about where it is, which is the shape 16.21 and 16.46 each
    # found one of.
    #
    printf '[Intl]\015\012'
    printf 'sLanguage=enu\015\012'
    printf 'iCountry=44\015\012'
    printf 'sTime=:\015\012'
    printf 'sShortDate=dd/MM/yy\015\012'
    printf 'iTime=1\015\012'
    printf 'iTLZero=1\015\012'
    printf 's1159=AM\015\012'
    printf 's2359=PM\015\012'
    printf 'sDecimal=.\015\012'
    printf '\015\012'
    #
    # **THIS IS HOW MPLAYER.EXE FINDS A DEVICE**, and it was measured
    # out of the binary rather than assumed: its own strings name
    # `[MCI Extensions]`, and what it looks up there is the extension of
    # whatever file somebody asked it to open. So the answer to "what
    # plays a .WAV" lives on the disk, exactly as CONTROL.EXE's applets
    # and WINHELP's own help file do.
    #
    # It names the two devices this kernel provides - on the same terms
    # the [boot] section below names svga.drv: `waveaudio`, and since
    # milestone 29 the MIDI `sequencer`, which plays .MID and .RMI, and
    # since 32 `AVIVideo`, Video for Windows' name for what plays .AVI.
    #
    printf '[MCI Extensions]\015\012'
    printf 'wav=waveaudio\015\012'
    printf 'mid=sequencer\015\012'
    printf 'rmi=sequencer\015\012'
    printf 'avi=AVIVideo\015\012'
    printf '\015\012'
    # And what sndPlaySound looks a NAME up in before it falls back to
    # treating it as a filename. The entry is ours: there is no system
    # sound artwork in this distribution, because each one would be a
    # file nobody has drawn.
    printf '[sounds]\015\012'
    printf 'SystemDefault=C:\\mullion\\check.wav, Default Beep\015\012'
} > "$WORK/mullion/WIN.INI"

{
    printf '[boot]\015\012'
    printf 'shell=progman.exe\015\012'
    printf 'display.drv=svga.drv\015\012'
    printf 'keyboard.drv=keyboard.drv\015\012'
    printf 'mouse.drv=mouse.drv\015\012'
    printf 'system.drv=system.drv\015\012'
    printf 'fonts.fon=vgasys.fon\015\012'
    printf '\015\012'
    printf '[boot.description]\015\012'
    printf 'display.drv=SVGA, 32 bit colour\015\012'
    printf 'keyboard.typ=PS/2 keyboard\015\012'
    printf 'mouse.drv=PS/2 mouse\015\012'
    printf '\015\012'
    printf '[keyboard]\015\012'
    printf 'subtype=\015\012'
    printf 'type=4\015\012'
    printf '\015\012'
    printf '[NonWindowsApp]\015\012'
    printf '; There is no DOS box here - see the non-goals.\015\012'
    printf '\015\012'
    #
    # The drivers MCI has. In 1993 each of these named a .DRV file and
    # MMSYSTEM loaded it; here the name is answered by the kernel
    # itself, which is the whole shape of 16.29 - be the driver rather
    # than load theirs. The section exists because a program reading it
    # to see whether anything is installed has to find something.
    #
    printf '[mci]\015\012'
    printf 'waveaudio=mciwave.drv\015\012'
    printf 'sequencer=mciseq.drv\015\012'
    printf 'AVIVideo=mciavi.drv\015\012'
} > "$WORK/mullion/SYSTEM.INI"

#
# **AND ONE APPLICATION'S OWN INI, WHICH IS A DECISION RATHER THAN
# TIDINESS.** MPLAYER.EXE reads `[mci]` above to find out which devices
# exist and then asks its OWN file for a description of each one - and a
# device with no description it drops, so with no MPLAYER.INI it says
# "There are no MCI device drivers installed on your system" about a
# machine that has one. That sentence is false here, and the file is
# what makes it true again.
#
# It is written because these are volumes THIS PROJECT BUILDS, labelled
# MULLION and used by its own checks, and because what the file says is
# true of this machine. It is not written to anybody's own disk: nothing
# in this kernel creates it, and a real installation's own MPLAYER.INI
# is its own.
#
{
    printf '[Options]\015\012'
    printf 'Scale=1\015\012'
    printf 'SysIni=1\015\012'
    printf '\015\012'
    printf '[Devices]\015\012'
    printf 'waveaudio=16,Sound\015\012'
    printf 'sequencer=16,MIDI Sequencer\015\012'
} > "$WORK/mullion/MPLAYER.INI"

# The dynamic linker, at the path a binary's PT_INTERP actually names.
# This is the "filesystem laid out the way a dynamic linker expects"
# half of milestone 12.21: the kernel loads the interpreter by opening the
# file the program asked for, which means the file has to be there.
# Absent when musl has not been built, in which case the kernel falls
# back to the boot module and says so.
LDSO=build/musl/out/lib/libc.so
CHILDPROG=build/childprog.elf

#
# **PUBLIC=1 IS AN IMAGE FOR SOMEBODY ELSE**: a release's mullion.iso and
# mullion.img. It carries the Windows directory and nothing of the test
# rig's or the builder's own - no fixtures, no build/wifi.ini, which holds
# a builder's Wi-Fi passphrase, and none of the builder's own copies of
# Microsoft's files (decision 9). Each of those is left out by name below,
# so a file added to this function is in the public image unless it says
# otherwise.
#
put_files() {
    img=$1
    [ "${PUBLIC:-}" = 1 ] || put_fixtures "$img"
    put_system "$img"
}

put_fixtures() {
    img=$1
    mmd   -i "$img" ::/SUB
    mcopy -i "$img" "$WORK/HELLO.TXT"          ::/HELLO.TXT
    mcopy -i "$img" "$WORK/BIG.DAT"            ::/BIG.DAT
    mcopy -i "$img" "$WORK/sub/DEEP.TXT"       ::/SUB/DEEP.TXT
    mcopy -i "$img" "$WORK/LongFileName.txt"   ::/LongFileName.txt
    mcopy -i "$img" "$WORK/README.TXT"         ::/README.TXT
    mmd   -i "$img" ::/IMAGES
    mcopy -i "$img" "$WORK/TEST.IMG"           ::/IMAGES/TEST.IMG
    if [ -f "$WORK/TEST.ISO" ]; then
        mcopy -i "$img" "$WORK/TEST.ISO"       ::/IMAGES/TEST.ISO
        mcopy -i "$img" "$WORK/PRIMARY.ISO"    ::/IMAGES/PRIMARY.ISO
    fi

    # A shipped application's own data file, if whoever is building this
    # has one. Decision 9 keeps Microsoft's assets out of the tree, so
    # this is the `$(wildcard build/calc.exe)` arrangement one layer
    # down: present it if it is there, say nothing if it is not.
    if [ -f build/wintutor.dat ]; then
        mcopy -i "$img" build/wintutor.dat ::/WINTUTOR.DAT
    fi

    # And a help file, on the same terms: WINHELP.EXE is given one to
    # open, and what is in it is whoever is building this's own copy.
    if [ -f build/calc.hlp ]; then
        mcopy -i "$img" build/calc.hlp ::/CALC.HLP
    fi

    if [ -f "$LDSO" ]; then
        mmd   -i "$img" ::/lib
        mcopy -i "$img" "$LDSO" ::/lib/ld-musl-x86_64.so.1
    fi

    # A program to be executed from here rather than loaded at boot,
    # which is what milestone 12.20 is about.
    if [ -f "$CHILDPROG" ]; then
        mmd   -i "$img" ::/bin
        mcopy -i "$img" "$CHILDPROG" ::/bin/childprog.elf
    fi
}

put_system() {
    img=$1
    mmd   -i "$img" ::/MULLION
    mcopy -i "$img" "$WORK/mullion/WIN.INI"     ::/MULLION/WIN.INI
    mcopy -i "$img" "$WORK/mullion/SYSTEM.INI"  ::/MULLION/SYSTEM.INI
    mcopy -i "$img" "$WORK/mullion/MPLAYER.INI" ::/MULLION/MPLAYER.INI
    # The sound milestone 16.29 checks itself against, generated by
    # tools/mkwav.py - because the four the distribution ships are
    # Microsoft's and MCI cannot be checked without an element.
    if [ -f src/win16/check.wav ]; then
        mcopy -i "$img" src/win16/check.wav   ::/MULLION/CHECK.WAV
    fi
    # And milestone 32's film, from tools/mkavi.py: SAMPLE.AVI is
    # Microsoft's.
    if [ -f src/win16/check.avi ]; then
        mcopy -i "$img" src/win16/check.avi   ::/MULLION/CHECK.AVI
    fi
    # And the MIDI file milestone 29's sequencer checks itself against,
    # from tools/mkmid.py, for the same reason: CANYON.MID is Microsoft's.
    if [ -f src/win16/check.mid ]; then
        mcopy -i "$img" src/win16/check.mid   ::/MULLION/CHECK.MID
    fi

    #
    # **THE SYSTEM DIRECTORY, AND THE FIRST THING THAT HAS EVER BEEN IN
    # IT.** `GetSystemDirectory` has answered `C:\MULLION\SYSTEM` since
    # 16.19 and nothing had ever put a file there - which is where 3.x
    # kept its `.CPL` applets and where Control Panel scans. So this is
    # the only way `wmain.cpl` reaches the machine: it is NOT a boot
    # module, deliberately, because a module on the ISO would be found
    # by `mod_image` and the directory scan would prove nothing.
    #
    # Milestone 12.20's `childprog.elf` is on the disk for exactly the
    # same reason, one subsystem along.
    #
    # The help files, written here and compiled by tools/mkhlp.py:
    # Windows Help finds a file named without a path in the Windows
    # directory, which is OpenFile's own search. Milestone 17.10.
    for h in build/help/*.hlp; do
        [ -f "$h" ] || continue
        n=$(basename "$h" .hlp | tr a-z A-Z)
        mcopy -i "$img" "$h" "::/MULLION/$n.HLP"
    done

    mmd -i "$img" ::/MULLION/SYSTEM
    if [ -f build/wmain.cpl ]; then
        mcopy -i "$img" build/wmain.cpl ::/MULLION/SYSTEM/WMAIN.CPL
    fi

    # The Wi-Fi cards' own firmware, which the driver loads into the card
    # at startup. Intel's, redistributed unmodified under the licence
    # that travels with it - see docs/notes/wifi.md. The names are 8.3
    # on the volume because the kernel looks them up by those, which
    # firmware/intel/MAP.txt lists.
    mmd -i "$img" ::/MULLION/SYSTEM/FIRMWARE
    # The test disks are 32 MB, so they carry of iwx's 23 MB only the file
    # the kernel's file request check reads; the stick's C: has them all.
    grep -v '^#' firmware/intel/MAP.txt | while read -r fw short; do
        [ -n "$fw" ] || continue
        if [ -z "$FILL" ]; then
            case "$short" in IWXCC.FW) ;; IWX*) continue ;; esac
        fi
        mcopy -i "$img" "firmware/intel/$fw" \
            "::/MULLION/SYSTEM/FIRMWARE/$short"
    done
    mcopy -i "$img" firmware/intel/LICENCE.iwlwifi_firmware \
        ::/MULLION/SYSTEM/FIRMWARE/LICENCE.TXT

    # The network to join, empty: with no SSID the card only scans and
    # logs what it sees, which is the first thing to check on a machine.
    # Somebody joining a network fills these two lines in themselves.
    #
    # Or a builder's own, from build/wifi.ini when it is there - which is
    # how a test machine keeps its network across rebuilt images. build/
    # is ignored by git, so a passphrase put there never reaches a commit.
    if [ -f build/wifi.ini ] && [ "${PUBLIC:-}" != 1 ]; then
        mcopy -i "$img" build/wifi.ini ::/MULLION/WIFI.INI
        echo "mkdisk: WIFI.INI from build/wifi.ini" >&2
    else
        printf '%s\r\n' "; Mullion's Wi-Fi. Name a network and its WPA2 passphrase:" \
            "; SSID=HomeNetwork" "; Passphrase=correct horse battery staple" \
            "; Left empty, the card only scans and logs what is in range." \
            "[Network]" "SSID=" "Passphrase=" > "$WORK/wifi.ini"
        mcopy -i "$img" "$WORK/wifi.ini" ::/MULLION/WIFI.INI
    fi

    # A builder's own image follows the dev builds, December 2026: the
    # machines it goes on are the ones trying the newest work, and an
    # image that waited for releases would sit still until the next one.
    # A public image carries no UPDATE.INI, and so takes releases only.
    if [ "${PUBLIC:-}" != 1 ]; then
        printf '%s\r\n' "[Update]" "Channel=Dev" > "$WORK/update.ini"
        mcopy -i "$img" "$WORK/update.ini" ::/MULLION/UPDATE.INI
    fi
}

if [ -n "$FILL" ]; then
    put_files "$FILL"
    exit 0
fi

# ---- MBR disk: FAT16 then FAT32 ------------------------------------
#
# FAT32 needs more clusters than a small partition can hold, so the second
# partition is deliberately large enough to be formatted as one: the
# distinction between FAT16 and FAT32 is the cluster count, not a flag,
# and mkfs picks accordingly.

DISK="$OUT/disk.img"
rm -f "$DISK"
dd if=/dev/zero of="$DISK" bs=1M count=128 status=none

# The partitioners end with sync(), which under WSL waits on /mnt/c and
# has wedged there for good - so they get tools/nosync.c, which makes it
# a no-op, when there is a compiler to build it with. See that file.
NOSYNC=
if cc -shared -fPIC -o "$WORK/nosync.so" "$(dirname "$0")/nosync.c" 2>/dev/null
then
    NOSYNC="$WORK/nosync.so"
fi

LD_PRELOAD=$NOSYNC sfdisk --quiet "$DISK" <<EOF
label: dos
start=2048,  size=65536, type=6
start=67584, size=190464, type=c
EOF

# Format each partition in place, through a loop-free offset copy: mkfs
# and mtools both take an offset, so no loop device and no root is needed.
dd if=/dev/zero of="$WORK/p1.img" bs=512 count=65536 status=none
dd if=/dev/zero of="$WORK/p2.img" bs=512 count=190464 status=none

mkfs.vfat -F 16 -n MULLIONF16 "$WORK/p1.img" >/dev/null
mkfs.vfat -F 32 -n MULLIONF32 "$WORK/p2.img" >/dev/null
put_files "$WORK/p1.img"
put_files "$WORK/p2.img"

dd if="$WORK/p1.img" of="$DISK" bs=512 seek=2048  conv=notrunc status=none
dd if="$WORK/p2.img" of="$DISK" bs=512 seek=67584 conv=notrunc status=none

# ---- GPT disk: FAT32, NTFS, then exFAT ----------------------------
#
# NTFS is here because a disk out of a machine built this decade has one,
# and because it is the filesystem whose short names cannot be relied on:
# modern Windows does not create 8.3 aliases on a non-system volume, and
# mkntfs does not either, so the driver has to cope with their absence.

GPT="$OUT/gpt.img"
rm -f "$GPT"
dd if=/dev/zero of="$GPT" bs=1M count=384 status=none

LD_PRELOAD=$NOSYNC sgdisk --new=1:2048:+100M --typecode=1:0700 --change-name=1:MULLIONGPT \
       --new=2:206848:+120M --typecode=2:0700 --change-name=2:MULLIONNTFS \
       --new=3:452608:+100M --typecode=3:0700 --change-name=3:MULLIONEXF \
       "$GPT" >/dev/null 2>&1

dd if=/dev/zero of="$WORK/g1.img" bs=512 count=204800 status=none
mkfs.vfat -F 32 -n MULLIONGPT "$WORK/g1.img" >/dev/null
put_files "$WORK/g1.img"
dd if="$WORK/g1.img" of="$GPT" bs=512 seek=2048 conv=notrunc status=none

# mkntfs writes into a plain file happily: -F skips the "not a block
# device" refusal and -Q skips the surface scan. ntfscp is the only way
# to put files in without mounting it.
dd if=/dev/zero of="$WORK/g2.img" bs=512 count=245760 status=none
mkntfs -Q -F -L MULLIONNTFS "$WORK/g2.img" >/dev/null 2>&1

# ntfscp cannot create a directory, and the subdirectory is the only way
# to exercise walking an index into a child. Mounting through ntfs-3g is
# the way in; if FUSE is unavailable the files still land, and only the
# directory case is missed.
NTMNT=$WORK/mnt
mkdir -p "$NTMNT"
if sudo ntfs-3g "$WORK/g2.img" "$NTMNT" -o loop 2>/dev/null; then
    sudo mkdir -p "$NTMNT/SUB"
    sudo cp "$WORK/HELLO.TXT"        "$NTMNT/HELLO.TXT"
    sudo cp "$WORK/BIG.DAT"          "$NTMNT/BIG.DAT"
    sudo cp "$WORK/LongFileName.txt" "$NTMNT/LongFileName.txt"
    sudo cp "$WORK/sub/DEEP.TXT"     "$NTMNT/SUB/DEEP.TXT"
    sudo umount "$NTMNT"
else
    echo "mkdisk: no ntfs-3g mount, NTFS gets files but no subdirectory" >&2
    ntfscp "$WORK/g2.img" "$WORK/HELLO.TXT" /HELLO.TXT >/dev/null 2>&1
    ntfscp "$WORK/g2.img" "$WORK/BIG.DAT"   /BIG.DAT   >/dev/null 2>&1
    ntfscp "$WORK/g2.img" "$WORK/LongFileName.txt" /LongFileName.txt         >/dev/null 2>&1
fi

dd if="$WORK/g2.img" of="$GPT" bs=512 seek=206848 conv=notrunc status=none

# **exFAT, milestone 23**: what large USB sticks are, and a third
# filesystem with no short names. mkfs.exfat writes into a plain file;
# the files go in through exfat-fuse on a loop device, because this WSL's
# kernel has no exFAT of its own - an independent implementation, which
# is worth more here than one written beside the driver. Without it the
# volume is still made, and the storage check reports the files missing.
dd if=/dev/zero of="$WORK/g3.img" bs=512 count=204800 status=none
mkfs.exfat -L MULLIONEXF "$WORK/g3.img" >/dev/null
EXMNT=$WORK/exmnt
mkdir -p "$EXMNT"
LOOP=$(sudo -n losetup -f --show "$WORK/g3.img" 2>/dev/null || true)
if [ -n "$LOOP" ] && sudo -n mount.exfat-fuse "$LOOP" "$EXMNT" 2>/dev/null; then
    sudo mkdir -p "$EXMNT/SUB"
    sudo cp "$WORK/HELLO.TXT"        "$EXMNT/HELLO.TXT"
    sudo cp "$WORK/BIG.DAT"          "$EXMNT/BIG.DAT"
    sudo cp "$WORK/LongFileName.txt" "$EXMNT/LongFileName.txt"
    sudo cp "$WORK/sub/DEEP.TXT"     "$EXMNT/SUB/DEEP.TXT"
    sudo umount "$EXMNT"
else
    echo "mkdisk: no exfat-fuse mount, exFAT gets no files" >&2
fi
[ -n "$LOOP" ] && sudo -n losetup -d "$LOOP"
fsck.exfat -n "$WORK/g3.img" >/dev/null 2>&1 || echo "mkdisk: fsck.exfat finds the exFAT image unclean" >&2
dd if="$WORK/g3.img" of="$GPT" bs=512 seek=452608 conv=notrunc status=none

echo "mkdisk: $DISK (MBR, FAT16 + FAT32) and $GPT (GPT, FAT32 + NTFS + exFAT)"
