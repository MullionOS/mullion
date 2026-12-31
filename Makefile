# Mullion - build rules
#
#   make          build kernel.elf
#   make iso      build a bootable ISO (needs grub-mkrescue + xorriso)
#   make run      boot the ISO in QEMU with serial on stdio
#   make tools    build the host-side NE tools
#   make clean

CC      := gcc
CXX     := g++
LD      := ld
# -mno-red-zone, -mno-sse and -mcmodel=small are not optional in a 64-bit
# kernel. The red zone is 128 bytes below RSP that a leaf function may use
# without adjusting the stack, and an interrupt lands right on top of it.
# SSE is on by default for x86-64 and gcc will emit it for something as
# ordinary as a structure copy, but CR4 has never enabled it, so the first
# such instruction is an invalid-opcode fault. -mcmodel=small keeps 32-bit
# relocations, which the kernel can have because it links at 1MB.
#
# -Wframe-larger-than=16384 is a QUARTER OF A STACK, which is what makes
# it a rule rather than a number tuned to what the tree currently holds:
# every stack here is 64KB, so no single frame may take a quarter of one.
# Both frames that overflowed the old 16KB stack in 16.53 violate it -
# pm_load's whole group table at 30,208 bytes and rgn_combine's band
# edges at 16,480 - and the largest frame today is half of it, which is
# one NTFS cluster buffer. The compiler answers this without a boot,
# which is the cheap half of the pair; the other half is the watermark
# main.c prints, because a frame small enough to pass says nothing about
# a chain of them.
CFLAGS  := -m64 -std=c99 -ffreestanding -fno-pie -fno-stack-protector \
           -fno-asynchronous-unwind-tables -fno-builtin \
           -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel \
           -Wall -Wextra -Wno-unused-parameter -O2 -Iinclude -MMD -MP \
           -Wframe-larger-than=16384
ASFLAGS := -m64
LDFLAGS := -m elf_x86_64 -T linker.ld -nostdlib -z noexecstack

# Open Watcom, for the milestone 8 module. Optional: without it the kernel
# still builds and boots, just with one fewer module to load. Point WATCOM
# somewhere else if it is installed elsewhere.
WATCOM      ?= /opt/watcom
WCC         := $(WATCOM)/binl64/wcc
WCC386      := $(WATCOM)/binl64/wcc386
WLINK       := $(WATCOM)/binl64/wlink
HAVE_WATCOM := $(shell test -x $(WCC) && echo yes)

# The NE modules GRUB hands the kernel at boot.
MODULES := build/hello.exe
#
# THE WATCOM MODULES ARE REAL DEPENDENCIES WHEN WATCOM IS THERE.
#
# They were picked up with $(wildcard), which makes the toolchain
# optional - and which also meant that editing apitest.c and rebuilding
# left the OLD module on the ISO, because a wildcard is not a
# prerequisite. The check then ran against a stale binary and PASSED,
# which is the same failure as the stale ISO in the gotchas and is worse
# for being silent: a green result out of a file nobody rebuilt.
#
# So the toolchain is detected once and the modules become ordinary
# targets when it is present. Without Watcom the wildcards stay and
# nothing is lost but three modules.
#
# HAVE_WATCOM is already defined above, as "yes" or empty. Defining it
# again here as a PATH is what broke the later ifeq and quietly dropped
# hellow.exe, sqlite.elf and the font off the ISO - a second definition
# of a variable that already meant something.
#
#
# wclock.exe is a SHIPPED APPLICATION rather than a check - milestone
# 17.1 - and it is on this list for the same reason winapp.exe is:
# every boot then loads it, relocates it and runs it, so the answer to
# "does the Clock still start" is a line in the log rather than an
# opinion. Program Manager starts it as well, which is where somebody
# actually uses it.
#
ifeq ($(HAVE_WATCOM),yes)
MODULES += build/winapp.exe build/apitest.exe build/apidll.dll
MODULES += build/wclock.exe build/wnotepad.exe build/wcalc.exe
MODULES += build/wwinmine.exe build/wsol.exe
MODULES += build/wcontrol.exe build/wpbrush.exe build/wwrite.exe
MODULES += build/wcharmap.exe build/wcardfil.exe build/wpifedit.exe
MODULES += build/wrecord.exe build/wrecdll.dll build/wterm.exe
MODULES += build/wclipbrd.exe build/wwifi.exe
else
MODULES += $(wildcard build/winapp.exe)
MODULES += $(wildcard build/apitest.exe)
MODULES += $(wildcard build/wclock.exe)
MODULES += $(wildcard build/wnotepad.exe)
MODULES += $(wildcard build/wcalc.exe)
MODULES += $(wildcard build/wwinmine.exe)
MODULES += $(wildcard build/wsol.exe)
MODULES += $(wildcard build/wcontrol.exe)
MODULES += $(wildcard build/wpbrush.exe)
MODULES += $(wildcard build/wwrite.exe)
MODULES += $(wildcard build/wcharmap.exe)
MODULES += $(wildcard build/wcardfil.exe)
MODULES += $(wildcard build/wpifedit.exe)
MODULES += $(wildcard build/wrecord.exe)
MODULES += $(wildcard build/wrecdll.dll)
MODULES += $(wildcard build/wterm.exe)
MODULES += $(wildcard build/wclipbrd.exe)
MODULES += $(wildcard build/wwifi.exe)
endif

# A REAL 1993 APPLICATION, if one has been put there. Picked up the way
# build/sqlite.elf is and for the same reason: the measurement is worth
# reproducing and the binary is not ours to ship. Decision 9 says no
# Microsoft asset belongs in this tree, and a shipped application is
# the clearest case of one - so the hook is checked in and whatever it
# finds is somebody's own lawfully held copy.
#
#   expand it off the install media into build/calc.exe, then make iso
MODULES += $(wildcard build/calc.exe)
MODULES += $(wildcard build/clock.exe)
MODULES += $(wildcard build/winver.exe)
MODULES += $(wildcard build/winmine.exe)
MODULES += $(wildcard build/sol.exe)
MODULES += $(wildcard build/charmap.exe)
MODULES += $(wildcard build/pifedit.exe)
MODULES += $(wildcard build/notepad.exe)
MODULES += $(wildcard build/control.exe)
MODULES += $(wildcard build/sysedit.exe)
MODULES += $(wildcard build/wintutor.exe)
MODULES += $(wildcard build/regedit.exe)

# The thing every other application's Help menu calls, which is what
# made it milestone 16.25's target: it was the closest real application
# after MPLAYER, and MPLAYER's remainder is MMSYSTEM.
MODULES += $(wildcard build/winhelp.exe)

# And the one milestone 16.26 was for: TERMINAL.EXE was the closest real
# application at fifteen entry points, and twelve of the fifteen were
# the COMM API - one subsystem plus three singles, which is the shape
# worth taking on.
MODULES += $(wildcard build/terminal.exe)
#
# A COMPANION LIBRARY, which is the thing 16.24 found that 16.19 had ruled
# out. RECORDER.EXE and PBRUSH.EXE have STATIC imports from RECORDER.DLL
# and PBRUSH.DLL - not LoadLibrary calls, imports the loader has to
# resolve before the program runs - so the library has to be on the
# machine for the application to start at all. Same terms as the
# applications: somebody's own lawfully held copy, never committed.
MODULES += $(wildcard build/recorder.exe)
MODULES += $(wildcard build/recorder.dll)
#
# THE FOURTEENTH, and it is milestone 16.29's: MPLAYER.EXE wanted
# eight entry points after 16.27, of which 16.28 closed five - the
# device census and the clock - and the three left are MCI. Same
# terms as every other one of these: somebody's own lawfully held
# copy, picked up if it is there and ignored if it is not.
MODULES += $(wildcard build/mplayer.exe)
MODULES += $(wildcard build/soundrec.exe)
#
# THE SIXTEENTH, and it is milestone 16.33's: PBRUSH.EXE is the largest
# of the twenty-four by import count, and PBRUSH.DLL is the second
# companion library after RECORDER.DLL - it calls itself the Virtual
# bitmap manager in its own non-resident name table, and it is what
# wants Get and SetBitmapBits. Both files, on the same terms.
MODULES += $(wildcard build/pbrush.exe)
MODULES += $(wildcard build/pbrush.dll)
#
# THE SEVENTEENTH, and it is milestone 16.35's: CARDFILE.EXE is 37 entry
# points from running and **all thirty-seven are OLECLI** - nothing else
# in the module is missing, which is what made it the right application
# to build the OLE client against. Same terms as every other one of
# these: somebody's own lawfully held copy, picked up if it is there and
# ignored if it is not.
MODULES += $(wildcard build/cardfile.exe)
#
# THE EIGHTEENTH AND NINETEENTH, and they are milestone 16.36's: after
# 16.35 the two closest applications were five entry points apiece and
# neither set was a subsystem - WRITE wanted three USER and two GDI
# singles, PACKAGER three SHELL and the TOOLHELP notification pair. Ten
# between them, and one of the ten was the joint most-wanted thing
# missing from the whole desktop. Same terms as every other one of these.
MODULES += $(wildcard build/write.exe)
MODULES += $(wildcard build/packager.exe)
#
# AND CLIPBOOK VIEWER, 17.9, as the instrument for its own recreation:
# CLIPBRD.EXE with the three libraries it imports statically - COMMCTRL
# for its toolbar and status bar, DDEML and NDDEAPI for the ClipBook
# server it cannot reach here. Same terms as every other one of these.
MODULES += $(wildcard build/clipbrd.exe)
MODULES += $(wildcard build/commctrl.dll)
MODULES += $(wildcard build/ddeml.dll)
MODULES += $(wildcard build/nddeapi.dll)
MODULES += build/hello64.elf
MODULES += $(wildcard build/hellomusl.elf)
MODULES += $(wildcard build/hellocpp.elf)
MODULES += $(wildcard build/hellothread.elf)
MODULES += $(wildcard build/hellosmp.elf)
MODULES += $(wildcard build/hellofile.elf)
MODULES += $(wildcard build/hellonet.elf)
MODULES += $(wildcard build/hellopoll.elf)
MODULES += $(wildcard build/hellosig.elf)
MODULES += $(wildcard build/hellodyn.elf)
MODULES += $(wildcard build/hellopie.elf)
MODULES += $(wildcard build/helloexec.elf)
MODULES += $(wildcard build/ld-musl-x86_64.so.1)
ifeq ($(HAVE_WATCOM),yes)
MODULES += build/hellow.exe build/hello32.exe build/w32crt.exe build/w32dll.dll \
           build/w32msv.exe build/w32win.exe build/w32seh.exe build/w32plug.exe
else
MODULES += $(wildcard build/hellow.exe) $(wildcard build/hello32.exe) \
           $(wildcard build/w32crt.exe) $(wildcard build/w32dll.dll)
endif

# A real third-party program, built by hand against our musl - see
# "Measuring the fork" in CLAUDE.md. Not built by this Makefile, because
# it needs a network and a quarter of a million lines of somebody else's
# source; when it is absent nothing here changes.
#
# NEITHER THIS NOR THE FONT HAS ANYTHING TO DO WITH OPEN WATCOM, and
# both were inside its ifeq: the block above had been opened TWICE and
# closed once, so a machine without the 16-bit compiler silently lost
# SQLite and the typeface as well. That is the same fault 16.4 recorded
# as fixed, in the same variable, reintroduced by the fix - and it
# cannot be seen on a machine that has Watcom, which is every machine
# this has been built on.
MODULES += $(wildcard build/sqlite.elf)

# The font. Bitstream Vera licensed, which permits redistribution with
# the notice in fonts/LICENSE-DejaVu.txt - see "A font we are allowed to
# ship" in CLAUDE.md, because which typeface may be shipped is a licence
# question rather than a technical one.
MODULES += fonts/DejaVuSans.ttf

# And the faces a program can ask CreateFont for: Liberation, under the
# SIL Open Font License in fonts/LICENSE-Liberation.txt. The chrome never
# draws with these - see tfont.h.
MODULES += $(sort $(wildcard fonts/Liberation*.ttf))

# The C runtimes Photoshop 3's disc ships, Microsoft's: put in build/ by
# whoever holds the disc, they let W32MSV.EXE check Win32s stage 2
# against the real thing. See src/win32/w32msv.c.
MODULES += $(wildcard build/msvcrt10.dll) $(wildcard build/crtdll.dll)

# The builder's own copies of Microsoft's programs, picked up above when
# they are in build/. A release leaves them out (decision 9), and so does
# any image made with PUBLIC=1 - a release's mullion.iso and mullion.img,
# whose C: tools/mkdisk.sh then fills with the Windows directory alone:
# no test fixtures, no build/wifi.ini and its passphrase, none of the
# builder's own Microsoft files. Here, before any rule names MODULES,
# because a prerequisite list is expanded when the rule is read.
FOREIGN_MODULES := calc.exe cardfile.exe charmap.exe clipbrd.exe clock.exe \
    commctrl.dll control.exe ddeml.dll mplayer.exe nddeapi.dll notepad.exe \
    packager.exe pbrush.dll pbrush.exe pifedit.exe recorder.dll recorder.exe \
    regedit.exe sol.exe soundrec.exe sysedit.exe terminal.exe winhelp.exe \
    winmine.exe wintutor.exe winver.exe write.exe msvcrt10.dll crtdll.dll
ifeq ($(PUBLIC),1)
MODULES := $(filter-out $(addprefix build/,$(FOREIGN_MODULES)),$(MODULES))
endif
export PUBLIC

OBJS := build/boot.o build/main.o build/serial.o build/screenlog.o build/fb.o
OBJS += build/version.o
OBJS += build/splash.o build/splash_data.o build/fwcfg.o build/lzexpand.o build/ver.o
OBJS += build/isr.o build/idt.o build/timer.o build/ps2.o
OBJS += build/event.o build/cursor.o build/wm.o build/font.o build/font_data.o build/font8_data.o
OBJS += build/cpu.o build/elf.o build/uproc.o build/vma.o build/ustack.o build/futex.o
OBJS += build/syscall.o build/syscall_s.o
OBJS += build/mem.o build/vm.o build/addrspace.o build/kalloc.o build/gdiobj.o build/dc.o
OBJS += build/sched.o build/switch.o build/smp.o build/smpboot.o build/klock.o build/msi.o
OBJS += build/blt.o build/shape.o
OBJS += build/window.o build/defwnd.o build/msgq.o
OBJS += build/shell.o build/progman.o build/taskman.o build/sensors.o
OBJS += build/move.o build/menu.o build/icon.o build/icon_data.o
OBJS += build/scroll.o build/filemgr.o build/fmglyph_data.o build/obm.o
OBJS += build/rtc.o build/wave.o build/riff.o build/mci.o
OBJS += build/avi.o build/cvid.o build/vdec.o build/mciavi.o
OBJS += build/iv3.o build/iv3tab_gen.o build/rt21.o
OBJS += build/pe.o build/win32.o build/win32api.o build/w32kernel.o build/w32kernel2.o \
        build/w32user.o build/w32user2.o build/w32gdi.o build/w32res.o \
        build/w32kernel3.o build/w32misc.o build/w32ver.o build/w32ut.o build/seh32.o build/thunk32_gen.o
OBJS += build/wing.o
OBJS += build/midi.o build/fmsynth.o build/fmbank_gen.o build/seq.o
OBJS += build/stubs_gen.o
OBJS += build/mmio.o build/olesvr.o build/olecli.o
OBJS += build/shellexec.o build/toolhelp.o
OBJS += build/hlp.o build/winhelp.o build/dosprompt.o build/le.o build/dpmi.o
OBJS += build/x86.o build/vga.o build/dosrm.o
OBJS += build/opl.o build/opl_tab.o build/adlib.o build/sb.o build/mpu401.o build/lpt.o build/dosdpmi.o build/dosmouse.o
OBJS += build/pci.o build/snd.o build/ac97.o build/hda.o build/net.o build/e1000.o build/virtio_net.o build/realtek.o
OBJS += build/dhcp.o build/dns.o build/tcp.o
OBJS += build/sha256.o build/sha512.o build/aes.o build/x25519.o build/ed25519.o build/rand.o
OBJS += build/md5.o build/cmac.o build/ntlm.o build/smb2.o build/smbsrv.o build/netview.o build/netpub.o build/smbfs.o build/srvsvc.o build/netbrowse.o build/netuse.o
OBJS += build/cryptotest.o
OBJS += build/rsa.o build/x509.o build/roots_gen.o build/tls.o
OBJS += build/certtest.o build/certtest_gen.o
OBJS += build/ttf.o build/raster.o build/glyph.o build/ttfhint.o build/hinttest.o build/hinttest_gen.o build/text.o build/tfont.o build/t1.o build/t1test.o build/t1test_gen.o
OBJS += build/ttftest.o build/ttftest_gen.o
OBJS += build/inflate.o build/deflate.o build/pdf.o build/prdc.o build/prdlg.o build/pwg.o build/ipp.o build/mdns.o build/png.o build/jpeg.o
OBJS += build/imagetest.o build/imagetest_gen.o
OBJS += build/gfx.o build/gfxtest.o
OBJS += build/sysname.o build/fd.o build/sock.o build/poll.o build/signal.o build/exec.o
OBJS += build/win16name.o build/win16names_gen.o
OBJS += build/blk.o build/ata.o build/ahci.o build/nvme.o build/virtio_gpu.o build/usb.o build/xhci.o build/ehci.o build/usbhid.o build/usbmsd.o build/bootlog.o build/acpi.o build/acpibridge.o build/sysexit.o build/part.o build/vfs.o build/fat.o
OBJS += build/ntfs.o build/iso.o build/imgdev.o build/exfat.o build/ab.o
OBJS += build/update.o
OBJS += build/vfstest.o build/dosfs.o
OBJS += build/gdt.o build/ldt.o build/win16.o build/win16api.o
OBJS += build/win16user.o build/win16gdi.o build/win16kernel.o build/win16misc.o
OBJS += build/compat.o
OBJS += build/dosint.o build/neres.o build/wintimer.o build/profile.o
OBJS += build/winexec.o build/task.o build/winsetup.o build/install.o build/errrep.o build/pwl.o build/logon.o build/winsock.o build/ddeml.o build/selfload.o build/atm.o build/control.o build/dialog.o
OBJS += build/dbwin.o
OBJS += build/printman.o build/pmglyph_data.o
OBJS += build/win87em.o build/dib.o build/voice.o build/keyboard.o
OBJS += build/caret.o build/edit.o build/listbox.o build/clipboard.o
OBJS += build/combo.o build/ctlmsg_gen.o build/commdlg.o build/fontdlg.o build/win16shell.o build/hook.o
OBJS += build/mdi.o build/region.o build/gdirgn.o build/rgntest.o
OBJS += build/registry.o build/nedll.o build/metafile.o build/atom.o
OBJS += build/uart.o build/comm.o
OBJS += build/thunks_gen.o build/thunktab_gen.o build/test16.o build/neload.o
OBJS += build/wifikern.o build/wlan.o

# WI-FI: OpenBSD's net80211 (station only), its crypto and the iwn driver,
# ported under src/wifi with a BSD-shaped header tree in src/wifi/compat -
# see docs/notes/wifi.md. Built gnu99 because BSD code is, and with the
# warnings that fire on its idioms rather than on bugs switched off by
# name: OpenBSD's `bounded` attribute, signed/unsigned comparisons and
# pointer signedness it relies on, array parameters declared as pointers,
# and variables only its debug builds read. Everything else still warns.
WIFI_SRCS := $(wildcard src/wifi/*.c src/wifi/net80211/*.c src/wifi/crypto/*.c \
                        src/wifi/dev/pci/*.c src/wifi/kern/*.c \
                        src/wifi/dev/ic/*.c src/wifi/dev/i2c/*.c \
                        src/wifi/dev/hid/*.c src/wifi/dev/acpi/*.c)
WIFI_OBJS := $(patsubst %.c,build/wifi/%.o,$(notdir $(WIFI_SRCS)))
WIFI_CFLAGS := $(filter-out -std=c99,$(CFLAGS)) -std=gnu99 \
               -iquote src/wifi/compat -Isrc/wifi/compat -Isrc/wifi \
               -include bsd.h \
               -Wno-attributes -Wno-sign-compare -Wno-pointer-sign \
               -Wno-array-parameter -Wno-unused-but-set-variable \
               -Wno-missing-field-initializers -Wno-maybe-uninitialized \
               -Wno-implicit-fallthrough -Wno-empty-body \
               -Wno-address-of-packed-member -Wno-type-limits
OBJS += $(WIFI_OBJS)
vpath %.c src/wifi src/wifi/net80211 src/wifi/crypto src/wifi/dev/pci src/wifi/kern \
          src/wifi/dev/ic src/wifi/dev/i2c src/wifi/dev/hid src/wifi/dev/acpi

# ACPICA, Intel's ACPI reference implementation - milestone 40. Its files
# are byte-identical with release 20261217 under its BSD-3-Clause choice
# (src/acpica/NOTICE.md); everything Mullion adds is in src/acpica/compat
# and src/acpica/glue. It is built as Haiku, the one platform it carries
# that is written for a kernel - compat/KernelExport.h says why - so the
# host compiler's __linux__ is taken away. Its own C library is used, its
# names renamed so as not to meet the Wi-Fi port's memcpy. Its headers
# come first and the kernel's last, because both have an acpi.h; only
# include/acpibridge.h is meant to be found there.
# rsdump.c is the resource dumper, the debugger's: Linux leaves it out too.
ACPICA_SRCS := $(filter-out %/rsdump.c,$(wildcard src/acpica/components/*/*.c)) \
               $(wildcard src/acpica/glue/*.c)
ACPICA_OBJS := $(patsubst %.c,build/acpica/%.o,$(notdir $(ACPICA_SRCS)))
ACPICA_CLIB := memcmp memcpy memmove memset snprintf sprintf strcat strchr \
               strcmp strcpy strlen strncat strncmp strncpy strpbrk strstr \
               strtok strtoul tolower toupper vsnprintf
ACPICA_CFLAGS := $(filter-out -std=c99 -Iinclude,$(CFLAGS)) -std=gnu99 \
               -U__linux__ -U__linux -Ulinux -D__HAIKU__ -DACPI_USE_BUILTIN_STDARG \
               -Isrc/acpica/compat -Isrc/acpica/include -Isrc/acpica/include/platform \
               -idirafter include $(foreach f,$(ACPICA_CLIB),-D$(f)=AcpiCl_$(f)) \
               -Wno-maybe-uninitialized
OBJS += $(ACPICA_OBJS)
vpath %.c $(sort $(dir $(ACPICA_SRCS)))


all: kernel.elf

build:
	@mkdir -p build

build/boot.o: src/boot/boot.S | build
	$(CC) $(ASFLAGS) -c $< -o $@

# The Makefile is a dependency of every object, because CFLAGS lives in
# it: changing the code model and not rebuilding gives a link full of
# "relocation truncated to fit" against objects that are simply stale.
build/%.o: src/kernel/%.c Makefile | build
	$(CC) $(CFLAGS) -c $< -o $@

# Which build this is - see tools/mkversion.sh. Asked every time, and
# the header is rewritten only when the answer changes, so a new commit
# recompiles version.c and nothing else.
build/version.h: FORCE | build
	@sh tools/mkversion.sh $@
build/version.o: build/version.h
FORCE:

# The release key the updater trusts (update.h), as C. keys/release.pub
# is the project's; without one the kernel builds with none, and its
# updater refuses every manifest. Asked every build and rewritten only
# when it changes, as version.h is.
RELEASE_KEY ?= keys/release.pub
build/relkey_gen.h: FORCE | build
	@python3 -I tools/relsign.py header $(RELEASE_KEY) $@
# And the test channel's key, 24.6: what a test build is signed with,
# believed only by a machine whose Updates are set to Test builds. Its
# secret half is on the builder's machine, at TESTKEY below.
TEST_KEY ?= keys/test.pub
build/testkey_gen.h: FORCE | build
	@python3 -I tools/relsign.py header $(TEST_KEY) $@ g_test_key
build/update.o: build/relkey_gen.h build/testkey_gen.h

build/%.o: src/kernel/%.S | build
	$(CC) $(ASFLAGS) -c $< -o $@

build/wifi:
	@mkdir -p build/wifi

build/wifi/%.o: %.c Makefile | build/wifi
	$(CC) $(WIFI_CFLAGS) -c $< -o $@

build/acpica:
	@mkdir -p build/acpica

build/acpica/%.o: %.c Makefile | build/acpica
	$(CC) $(ACPICA_CFLAGS) -c $< -o $@

# iwn with one header forced in front of it, so that whether CCMP is the
# card's or net80211's is decided at run time - see src/wifi/iwnhook.h.
# The file itself is untouched.
build/wifi/if_iwn.o: WIFI_CFLAGS += -include iwnhook.h
build/wifi/if_iwn.o: src/wifi/iwnhook.h

# iwm likewise, so that every frame it receives passes the sniffer's tap
# on its way to net80211 - see src/wifi/iwmhook.h.
build/wifi/if_iwm.o: WIFI_CFLAGS += -include iwmhook.h

# The I2C touchpad, milestone 40: dwiic's softc names an ACPI node only
# under __HAVE_ACPI, and that node is ACPICA's, through i2cglue.c - see
# src/wifi/compat/dev/acpi. The ported files are untouched.
build/wifi/dwiic.o build/wifi/dwiic_pci.o build/wifi/i2cglue.o: \
    WIFI_CFLAGS += -D__HAVE_ACPI
build/wifi/if_iwm.o: src/wifi/iwmhook.h

# The first 64-bit user program. Built by the ordinary toolchain with
# nothing of this kernel in it - the system call numbers and register
# convention are all it needs to know, and those are Linux's.
#
# The default code model, and linked where a static executable normally
# goes. That is what the higher-half kernel bought: nothing about this
# build is special any more.
build/hello64.elf: src/user/hello64.c src/user/user.ld | build
	$(CC) -m64 -std=c99 -ffreestanding -nostdlib -fno-pie -no-pie \
	    -fno-stack-protector -fno-asynchronous-unwind-tables \
	    -Wall -Wextra -O2 \
	    -T src/user/user.ld -o $@ $<
	@echo "$@: `stat -c%s $@` bytes"

build/syscall_s.o: src/kernel/syscall.S | build
	$(CC) $(CFLAGS) -c $< -o $@

# ---- a real libc -------------------------------------------------
#
# musl, which is MIT and therefore compatible with this tree, built as
# an ordinary x86-64 Linux target and linked statically. There is NO
# PORT: the system call numbers and the register convention were chosen
# to be Linux's in 12.6, so a stock musl and a stock gcc produce a binary
# this kernel runs unmodified.
#
# It is fetched rather than vendored, and lives under build/ which is
# not in the repository. `make musl` is therefore the one step that
# needs a network, and nothing else in the build depends on it: without
# musl, hellomusl.elf simply is not one of the boot modules.
MUSL_VER := 1.2.5
MUSL_DIR := build/musl
MUSL_OUT := $(MUSL_DIR)/out

$(MUSL_OUT)/lib/libc.a:
	@mkdir -p $(MUSL_DIR)
	cd $(MUSL_DIR) && test -f musl-$(MUSL_VER).tar.gz || \
	    curl -sSLO https://musl.libc.org/releases/musl-$(MUSL_VER).tar.gz
	cd $(MUSL_DIR) && test -d musl-$(MUSL_VER) || \
	    tar xf musl-$(MUSL_VER).tar.gz
	cd $(MUSL_DIR)/musl-$(MUSL_VER) && \
	    ./configure --prefix=$(abspath $(MUSL_OUT)) >/dev/null && \
	    $(MAKE) -j4 >/dev/null && $(MAKE) install >/dev/null
	@echo "musl $(MUSL_VER) built in $(MUSL_OUT)"

# SHARED AS WELL AS STATIC, as of 12.21. It was --disable-shared until
# then because everything here was statically linked and the shared
# half was dead weight. It is the milestone now: musl's libc.so IS the
# dynamic linker - ld-musl-x86_64.so.1 is that same file - so building
# it is what makes a dynamically linked program possible to test at
# all.

musl: $(MUSL_OUT)/lib/libc.a

$(MUSL_OUT)/lib/libc.so: $(MUSL_OUT)/lib/libc.a

# A program built against it, with nothing of this kernel in it. -nostdinc
# and -nostdlib so that the host's headers and libc cannot be picked up by
# accident, which would produce something that links and then behaves like
# neither.
build/hellomusl.elf: src/user/hellomusl.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include \
	    -O2 -Wall -Wextra -o $@ \
	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< \
	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, built against musl $(MUSL_VER)"

# ---- C++, which is the runtime rather than the language ----------
#
# musl plus libsupc++ and libgcc_eh: the ABI layer and the unwinder. Not
# libstdc++, because the one on this machine is built against glibc and
# mixing two libcs in one binary either fails to link or, worse, does
# not. Containers and iostreams need nothing from a kernel; unwinding,
# RTTI, operator new and static initialisation are the parts that do.
#
# Three things here are not obvious and each cost a debugging session:
#
#   --eh-frame-hdr, because -nostdlib drops the spec that normally adds
#   it, and without PT_GNU_EH_FRAME the unwinder has no lookup table.
#
#   crtbeginT.o and crtend.o, because they terminate .eh_frame. Without
#   them the unwinder walks off the end of the table and aborts - after
#   static constructors, virtual calls and RTTI have all worked, which
#   makes it look like anything but a link-order problem.
#
#   --start-group, because libsupc++ and libc reference each other.
CXX_CRT  := /usr/lib/gcc/x86_64-linux-gnu/13
CXX_INC  := -isystem /usr/include/c++/13 \
            -isystem /usr/include/x86_64-linux-gnu/c++/13

build/hellocpp.elf: src/user/hellocpp.cc $(MUSL_OUT)/lib/libc.a | build
	$(CXX) -static -nostdinc -nostdinc++ -nostdlib \
	    -isystem $(MUSL_OUT)/include $(CXX_INC) \
	    "-D__GLIBC_PREREQ(a,b)=0" -fno-threadsafe-statics \
	    -O2 -Wall -Wl,--eh-frame-hdr -o $@ \
	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o \
	    $(CXX_CRT)/crtbeginT.o $< \
	    -Wl,--start-group -lsupc++ -lgcc -lgcc_eh \
	    $(MUSL_OUT)/lib/libc.a -Wl,--end-group \
	    $(CXX_CRT)/crtend.o $(MUSL_OUT)/lib/crtn.o
	@echo "$@: `stat -c%s $@` bytes, C++ over musl"

# Threads, through musl's pthreads, which is clone and futexes
# underneath and nothing this kernel invented on top.
build/hellothread.elf: src/user/hellothread.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include 	    -O2 -Wall -Wextra -o $@ 	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< 	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, pthreads over musl"

# One process's threads on two processors at once, and a mapping changed
# under the other one: SMP 37.2 step 4's TLB shootdown, from user mode.
build/hellosmp.elf: src/user/hellosmp.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include \
	    -O2 -Wall -Wextra -o $@ \
	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< \
	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, two processors at once"

build/hellofile.elf: src/user/hellofile.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include 	    -O2 -Wall -Wextra -o $@ 	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< 	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, pthreads over musl"

build/hellonet.elf: src/user/hellonet.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include 	    -O2 -Wall -Wextra -o $@ 	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< 	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, POSIX sockets over musl"

build/hellopoll.elf: src/user/hellopoll.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include 	    -O2 -Wall -Wextra -o $@ 	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< 	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, poll, select and epoll over musl"

build/hellosig.elf: src/user/hellosig.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include 	    -O2 -Wall -Wextra -o $@ 	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< 	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, signals over musl"

# The 12.20 check, and the program it starts.
#
# childprog.elf is NOT a boot module: it gets onto the machine by being
# copied onto the test disk, which is the whole point - "processes that
# come from a filesystem" is what the milestone is called.
build/helloexec.elf: src/user/helloexec.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include \
	    -O2 -Wall -Wextra -o $@ \
	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< \
	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, fork and execve over musl"

build/childprog.elf: src/user/childprog.c $(MUSL_OUT)/lib/libc.a | build
	$(CC) -static -nostdinc -nostdlib -isystem $(MUSL_OUT)/include \
	    -O2 -Wall -Wextra -o $@ \
	    $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< \
	    $(MUSL_OUT)/lib/libc.a $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, to be executed from a disk"


# DYNAMICALLY LINKED, which is the whole of milestone 12.21.
#
# -no-pie and crt1.o for a fixed-address executable, because that is the
# simpler of the two cases and the one to get right first; hellopie.elf
# below is the same program as a position-independent one, where every
# address in the file is an offset and the kernel has to choose a base.
#
# -lc against the SHARED libc, so that DT_NEEDED records the soname
# rather than the path the file happened to be at - and musl's linker
# then recognises "libc.so" as itself and loads nothing further, which
# is why a dynamic program here opens no library at all.
build/hellodyn.elf: src/user/hellodyn.c $(MUSL_OUT)/lib/libc.so | build
	$(CC) -no-pie -nostdinc -nostdlib -isystem $(MUSL_OUT)/include \
	    -O2 -Wall -Wextra \
	    -Wl,-dynamic-linker,/lib/ld-musl-x86_64.so.1 \
	    -o $@ $(MUSL_OUT)/lib/crt1.o $(MUSL_OUT)/lib/crti.o $< \
	    -L$(MUSL_OUT)/lib -lc $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, dynamically linked"

# THE SAME PROGRAM, POSITION-INDEPENDENT, which is what a binary built
# this decade actually is - every distribution turned PIE on by default
# years ago, and Firefox and Chromium ship one. The difference that
# matters to a kernel is that an ET_DYN has no address of its own: every
# p_vaddr in it is an offset, and the loader has to choose a base and
# add it to all of them. Scrt1.o rather than crt1.o, because the startup
# code has to be position-independent too.
build/hellopie.elf: src/user/hellodyn.c $(MUSL_OUT)/lib/libc.so | build
	$(CC) -pie -fPIE -nostdinc -nostdlib -isystem $(MUSL_OUT)/include \
	    -O2 -Wall -Wextra \
	    -Wl,-dynamic-linker,/lib/ld-musl-x86_64.so.1 \
	    -o $@ $(MUSL_OUT)/lib/Scrt1.o $(MUSL_OUT)/lib/crti.o $< \
	    -L$(MUSL_OUT)/lib -lc $(MUSL_OUT)/lib/crtn.o -lgcc
	@echo "$@: `stat -c%s $@` bytes, dynamic and position-independent"

# The interpreter itself, as a boot module, so that the check works on a
# machine with no disk. On a machine with one it is found on the disk
# instead - see read_interp in uproc.c.
build/ld-musl-x86_64.so.1: $(MUSL_OUT)/lib/libc.so | build
	cp $< $@
	@echo "$@: `stat -c%s $@` bytes, the dynamic linker"


kernel.elf: $(OBJS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)
	@echo "kernel.elf: $$(stat -c%s kernel.elf) bytes"

# The 16-bit payload: assembled, linked flat at 0, turned into a raw
# binary, then wrapped in NE headers. The symbol table goes along so
# mkexe.py can find the patch sites by name rather than by constant.
build/hello.bin: src/win16/hello.S | build
	$(CC) -m32 -c src/win16/hello.S -o build/hello16.o
	$(LD) -m elf_i386 -Ttext 0 -e _start -o build/hello16.elf build/hello16.o
	nm build/hello16.elf > build/hello16.sym
	objcopy -O binary build/hello16.elf build/hello.bin

build/hello.exe: build/hello.bin tools/mkexe.py
	python3 tools/mkexe.py build/hello.bin build/hello16.sym build/hello.exe

hello: build/hello.exe

# Two DOS programs that check the interpreter, run by hand at the MS-DOS
# Prompt: a 32-bit DPMI client's INT 21h with offsets past 64K, and BIOS
# text and the mouse pointer in graphics modes. `make dostests`.
build/%.com: src/dos/%.S | build
	as --32 -o build/$*.o $<
	ld -m elf_i386 -Ttext 0x100 -e _start --oformat binary -o $@ build/$*.o

dostests: build/dpmioff.com build/gfxtext.com build/emstest.com build/cdtest.com

# Milestone 8: the same job done by a toolchain that has never heard of us.
# No C runtime, because the startup code would want a real KERNEL; the entry
# point is the module's own function and the imports are the ones we control.
# The first Win32 program, Win32s stage 1: the NT target with no C
# runtime, so it imports exactly what it calls. See src/win32/hello32.c.
build/hello32.exe: src/win32/hello32.c | build
	$(WCC386) -bt=nt -zl -s -ox -i=$(WATCOM)/h -i=$(WATCOM)/h/nt \
	    -fo=build/hello32.obj src/win32/hello32.c
	$(WLINK) format windows nt runtime windows name build/hello32.exe \
	    file build/hello32.obj option start=_start option quiet \
	    libpath $(WATCOM)/lib386/nt library user32,kernel32

# Win32s stage 4: structured exceptions, with the program's own handlers
# on the chain by hand and no runtime's. See src/win32/w32seh.c.
build/w32seh.exe: src/win32/w32seh.c | build
	$(WCC386) -bt=nt -zl -s -ox -i=$(WATCOM)/h -i=$(WATCOM)/h/nt \
	    -fo=build/w32seh.obj src/win32/w32seh.c
	$(WLINK) format windows nt runtime windows name build/w32seh.exe \
	    file build/w32seh.obj option start=_start option quiet \
	    libpath $(WATCOM)/lib386/nt library user32,kernel32

# Win32s stage 5: what Photoshop 3's plug-ins needed - a library freed and
# loaded again, its own resources, a version block, file mapping - with no
# runtime, and resources of its own. See src/win32/w32plug.c.
build/w32plug.exe: src/win32/w32plug.c src/win32/w32plug.rc | build
	$(WCC386) -bt=nt -zl -s -ox -i=$(WATCOM)/h -i=$(WATCOM)/h/nt \
	    -fo=build/w32plug.obj src/win32/w32plug.c
	$(WATCOM)/binl64/wrc -q -r -bt=nt -i=$(WATCOM)/h -i=$(WATCOM)/h/nt \
	    src/win32/w32plug.rc -fo=build/w32plug.res
	$(WLINK) format windows nt runtime windows name build/w32plug.exe \
	    file build/w32plug.obj option start=_start option quiet \
	    option resource=build/w32plug.res \
	    libpath $(WATCOM)/lib386/nt library user32,kernel32,gdi32,version,comdlg32

# Win32s stage 2: Open Watcom's own C runtime over KERNEL32, and a
# library of ours it imports. See src/win32/w32crt.c.
build/w32dll.dll: src/win32/w32dll.c | build
	WATCOM=$(WATCOM) INCLUDE=$(WATCOM)/h:$(WATCOM)/h/nt PATH=$(WATCOM)/binl64:$(WATCOM)/binl:$$PATH \
	    wcl386 -q -bt=nt -bd -l=nt_dll -fo=build/w32dll.obj \
	    -fe=build/w32dll.dll src/win32/w32dll.c
	WATCOM=$(WATCOM) PATH=$(WATCOM)/binl64:$(WATCOM)/binl:$$PATH \
	    wlib -q -n build/w32dll.lib +build/w32dll.dll

build/w32crt.exe: src/win32/w32crt.c build/w32dll.dll | build
	WATCOM=$(WATCOM) INCLUDE=$(WATCOM)/h:$(WATCOM)/h/nt PATH=$(WATCOM)/binl64:$(WATCOM)/binl:$$PATH \
	    wcl386 -q -bt=nt -l=nt_win -fo=build/w32crt.obj \
	    -fe=build/w32crt.exe src/win32/w32crt.c build/w32dll.lib

build/w32win.exe: src/win32/w32win.c | build
	WATCOM=$(WATCOM) INCLUDE=$(WATCOM)/h:$(WATCOM)/h/nt PATH=$(WATCOM)/binl64:$(WATCOM)/binl:$$PATH \
	    wcl386 -q -bt=nt -l=nt_win -fo=build/w32win.obj \
	    -fe=build/w32win.exe src/win32/w32win.c

build/w32msv.exe: src/win32/w32msv.c | build
	WATCOM=$(WATCOM) INCLUDE=$(WATCOM)/h:$(WATCOM)/h/nt PATH=$(WATCOM)/binl64:$(WATCOM)/binl:$$PATH \
	    wcl386 -q -bt=nt -l=nt_win -fo=build/w32msv.obj \
	    -fe=build/w32msv.exe src/win32/w32msv.c

build/hellow.exe: src/win16/hello.c src/win16/hello.lnk | build
	$(WCC) -ms -zw -bt=windows -s -zl -fo=build/hellow.obj src/win16/hello.c
	$(WLINK) @src/win16/hello.lnk

# An ordinary Windows 3.x application, with the VENDOR'S runtime rather
# than none. NOTE THE FLAGS THAT ARE NOT HERE: hellow.exe is built with
# -zl, which suppresses the library references a compiler emits, and -s,
# which drops stack checking. Both are right for a module with no
# runtime and both would defeat the purpose of this one - -zl in
# particular is exactly what stops the C runtime being linked, and the
# runtime is the thing being measured. -zw is the Windows calling convention, -bt=windows the
# target; the difference from hellow.exe is entirely in the link script.
#
# This is not a boot module and is not meant to run yet. It is the
# measurement target for "what does a real Windows program import",
# which nothing in this project had ever asked.
build/winapp.exe: src/win16/winapp.c src/win16/winapp.lnk | build
	$(WCC) -ms -zw -bt=windows -i=$(WATCOM)/h/win \
	    -fo=build/winapp.obj src/win16/winapp.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/winapp.lnk

# Milestone 16.1: the acceptance check for the exposed API. Built with no
# C runtime, like hellow.exe, because the runtime wants InitTask - which
# is 16.2. -zp1 packs the WNDCLASS to the layout Windows defined.
build/apitest.exe: build/apidll.dll src/win16/apitest.c src/win16/apitest.lnk                    src/win16/apitest.rc src/win16/dibart_gen.h src/win16/apitest.ico src/win16/apitest.cur | build
	$(WCC) -ms -zw -zp1 -bt=windows -s -zl -fpi87 -i=src/win16 	    -fo=build/apitest.obj src/win16/apitest.c
	$(WLINK) @src/win16/apitest.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win 	    src/win16/apitest.rc build/apitest.exe

# A LIBRARY OF OUR OWN, so that 16.24's loader has a check that does not
# need somebody's install media. `format windows dll` is what sets the
# LIBMODULE and SINGLEDATA bits the loader reads, and the vendor's
# linker is what lays the entry table out.
build/apidll.dll: src/win16/apidll.c src/win16/apidll.lnk | build
	$(WCC) -ms -zw -zp1 -bt=windows -s -zl -fo=build/apidll.obj src/win16/apidll.c
	$(WLINK) @src/win16/apidll.lnk

# MILESTONE 17.1: the Clock, written here, because decision 9 means
# this project can never ship Microsoft's and "A desktop with nothing
# on it" says an empty Accessories group fails on authenticity as well
# as on usability.
#
# Built like winapp.exe rather than like apitest.exe - the vendor's
# runtime, the vendor's import library, nobody here choosing what it
# asks for - because that is what makes it a test of the runtime as
# well as a deliverable. -zp1 packs WNDCLASS to the layout Windows
# defined, which apitest.exe needs for the same reason.
#
# Its icon is drawn here and bound in by `wrc`, on 16.27's terms: what
# the kernel walks is a GROUP DIRECTORY, and one this project wrote is
# one it can be consistently wrong about.
build/wclock.exe: src/win16/clock.c src/win16/clock.lnk \
                  src/win16/clock.rc src/win16/clock.ico | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/clock.obj src/win16/clock.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/clock.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/clock.rc build/wclock.exe

# MILESTONE 17.2: Notepad, on exactly the Clock's terms.
# MILESTONE 19.2: printing, shared by the applications that print - the
# printer DC, Print Setup, the "Now Printing" box and Page Setup. One
# object, compiled once with the flags every application here uses.
build/prt.obj: src/win16/prt.c src/win16/prt.h | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/prt.obj src/win16/prt.c

build/wnotepad.exe: src/win16/notepad.c src/win16/notepad.lnk \
                    src/win16/notepad.rc src/win16/notepad.ico \
                    src/win16/prt.h build/prt.obj | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/notepad.obj src/win16/notepad.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/notepad.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/notepad.rc build/wnotepad.exe

# MILESTONE 17.3: the Calculator, on the same terms - and the first
# application written here that does FLOATING POINT, so -fpi87 rather
# than the integer arithmetic the Clock and Notepad needed. That is
# inline x87 with no emulator library, which is what 16.11 recorded as
# the right switch for a module built against this kernel.
build/wcalc.exe: src/win16/calc.c src/win16/calc.lnk \
                 src/win16/calc.rc src/win16/calc.ico | build
	$(WCC) -ms -zw -zp1 -fpi87 -bt=windows -i=$(WATCOM)/h/win \
	    -i=$(WATCOM)/h -fo=build/calc.obj src/win16/calc.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/calc.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/calc.rc build/wcalc.exe

# MILESTONE 17.5: Solitaire, and the largest of the five. Its deck is
# 52 card faces drawn here, which is why it carries the biggest
# generated artwork in this project.
build/wsol.exe: src/win16/sol.c src/win16/sol.lnk src/win16/sol.rc \
                src/win16/sol.ico src/win16/cardface.bmp \
                src/win16/cardback.bmp | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/sol.obj src/win16/sol.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/sol.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/sol.rc build/wsol.exe

# The deck: 52 faces and six backs at the 71 by 96 that CARDS.DLL's own
# bitmaps are. Mostly COMPUTED - a playing card is a formula with four
# typed shapes in it - and run by hand; the .bmp files are checked in.
cards:
	python3 tools/mkcards.py src/win16

solico:
	python3 tools/mksolico.py src/win16/sol.ico

# MILESTONE 17.7: PAINTBRUSH.
#
# The plan listed "Write (262) and Paintbrush (271)" in that order,
# which is by import count - and the import count is the wrong
# ranking. Write's Character menu is eleven items and this system can
# express two of them, because GDI has one font; Paintbrush is blocked
# on nothing, and the three drawing calls this kernel lacks - Arc, Pie
# and FloodFill - are exactly the three the real Paintbrush does not
# import either. See the header of pbrush.c.
build/wpbrush.exe: src/win16/pbrush.c src/win16/pbrush.lnk \
                   src/win16/pbrush.rc src/win16/pbrush.ico src/win16/prt.h build/prt.obj | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/pbrush.obj src/win16/pbrush.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/pbrush.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/pbrush.rc build/wpbrush.exe

# Its icon: a painter's palette with a brush across it, TYPED on
# Notepad's terms rather than computed on the Clock's. The TOOL glyphs
# are not here - nine of the eighteen are the shape the tool itself
# draws, so they are drawn in pbrush.c with the same call.
pbico:
	python3 tools/mkpbico.py src/win16/pbrush.ico

# MILESTONE 17.8: Write, on Paintbrush's terms. The document is in
# global blocks rather than DGROUP - a block is at most 64K here, and
# README.WRI is sixty thousand characters - so the small model still
# serves, with every pointer into the text spelled far.
build/wwrite.exe: src/win16/write.c src/win16/write.lnk \
                  src/win16/write.rc src/win16/write.ico src/win16/prt.h build/prt.obj | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/write.obj src/win16/write.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/write.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/write.rc build/wwrite.exe

# Its icon: a sheet with a capital and lines of text, and a pen across
# its corner. Typed, on Notepad's terms. Run by hand; checked in.
writeico:
	python3 tools/mkwriteico.py src/win16/write.ico

# MILESTONE 17.9: Character Map, the first of that group. Its grid is in
# no resource - it is arithmetic in the real one's code, read out of it -
# so the program is small and the dialog is the measured template.
build/wcharmap.exe: src/win16/charmap.c src/win16/charmap.lnk \
                    src/win16/charmap.rc src/win16/charmap.ico | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/charmap.obj src/win16/charmap.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/charmap.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/charmap.rc build/wcharmap.exe

# WIRELESS NETWORKS: a settings program for the Wi-Fi stack, on
# Character Map's shape - a dialog that is its own main window - and the
# WLAN module's four entry points.
build/wwifi.exe: src/win16/wifi.c src/win16/wifi.h src/win16/wifi.lnk \
                 src/win16/wifi.rc src/win16/wifi.ico | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/wifi.obj src/win16/wifi.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/wifi.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/wifi.rc build/wwifi.exe

# Its icon: a radio unit with an aerial and three arcs of signal,
# computed. Run by hand; checked in.
wifiico:
	python3 tools/mkwifiico.py src/win16/wifi.ico

# Its icon: a three by three table of characters with the middle one
# selected. The grid is computed and the glyphs typed. Run by hand.
charmapico:
	python3 tools/mkcharmapico.py src/win16/charmap.ico

# MILESTONE 17.9: Cardfile. Its card is a rule over the system font's
# metrics, read out of the real one's code, and its file is MGC, read
# off a file the real one saved here.
build/wcardfil.exe: src/win16/cardfile.c src/win16/cardfile.lnk \
                    src/win16/cardfile.rc src/win16/cardfile.ico src/win16/prt.h build/prt.obj | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/cardfile.obj src/win16/cardfile.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/cardfile.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/cardfile.rc build/wcardfil.exe

# Its icon: three cards stacked as the window stacks them. Computed.
cardico:
	python3 tools/mkcardico.py src/win16/cardfile.ico

# MILESTONE 17.9: PIF Editor. Its window, its status line and its
# scrolling are rules read out of the real one's code, and its file is
# the PIF the real one writes, read off files it saved here.
build/wpifedit.exe: src/win16/pifedit.c src/win16/pifedit.lnk \
                    src/win16/pifedit.rc src/win16/pifedit.ico | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/pifedit.obj src/win16/pifedit.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/pifedit.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/pifedit.rc build/wpifedit.exe

# Its icon: a form, and a DOS screen over its corner. Computed.
pifico:
	python3 tools/mkpifico.py src/win16/pifedit.ico

# MILESTONE 17.9: Recorder, and its companion library. TWO BINARIES
# for the reason the real one is two: a hook procedure that every
# task calls has to live in a library, whose data segment is the same
# whichever task is running. wrecord.exe imports wrecdll.dll by
# ordinal, as RECORDER.EXE imports RECORDER.DLL, and both are boot
# modules so the loader finds the library beside its application.
build/wrecord.exe: src/win16/recorder.c src/win16/recorder.lnk \
                   src/win16/recorder.rc src/win16/recorder.ico \
                   src/win16/recdll.h build/wrecdll.dll | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/recorder.obj src/win16/recorder.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/recorder.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/recorder.rc build/wrecord.exe

build/wrecdll.dll: src/win16/recdll.c src/win16/recdll.h \
                   src/win16/recdll.lnk | build
	$(WCC) -ms -zw -zp1 -zu -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/recdll.obj src/win16/recdll.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/recdll.lnk

# Its icon: a cine camera. Computed.
recico:
	python3 tools/mkrecico.py src/win16/recorder.ico

# MILESTONE 17.9: Terminal, in three files because it is three programs
# sharing a window - the settings and the line, the screen, and the
# transfers. Its .TRM is the real one's, read off forty-seven files the
# real one saved here.
TERM_OBJS = build/terminal.obj build/termemu.obj build/termxfer.obj
build/terminal.obj: src/win16/terminal.c src/win16/term.h | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=$@ $<
build/termemu.obj: src/win16/termemu.c src/win16/term.h | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=$@ $<
build/termxfer.obj: src/win16/termxfer.c src/win16/term.h | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=$@ $<
build/wterm.exe: $(TERM_OBJS) src/win16/terminal.lnk \
                 src/win16/terminal.rc src/win16/terminal.ico | build
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/terminal.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/terminal.rc build/wterm.exe

# Its icon: a telephone in front of a screen. Computed.
termico:
	python3 tools/mktermico.py src/win16/terminal.ico

# MILESTONE 17.9: ClipBook Viewer. An MDI frame with a toolbar and a
# status line drawn here to the real one's measured geometry, a
# Clipboard window on the viewer chain, and a Local ClipBook of pages
# kept as .CLP files - the network half greyed, being a non-goal.
build/wclipbrd.exe: src/win16/clipbrd.c src/win16/clipbrd.lnk \
                    src/win16/clipbrd.rc src/win16/clipbrd.ico \
                    src/win16/cbclip.ico src/win16/cbbook.ico \
                    src/win16/cbtool.bmp | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/clipbrd.obj src/win16/clipbrd.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/clipbrd.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/clipbrd.rc build/wclipbrd.exe

# Its artwork: three icons computed and six toolbar pictures typed.
cbico:
	python3 tools/mkcbico.py src/win16

# MILESTONE 17.6: Control Panel, and the first .CPL.
#
# TWO BINARIES, WHICH IS THE ARCHITECTURE: the shell finds its
# applets by scanning the system directory for *.CPL, loads each
# with LoadLibrary and calls CPlApplet in it - every step of that
# measured off the real CONTROL.EXE. So wmain.cpl is NOT a boot
# module and is not on the ISO: it reaches the machine by being
# copied onto the test disk, which is the only way to prove the
# scan does anything.
build/wcontrol.exe: src/win16/control.c src/win16/control.lnk \
                    src/win16/control.rc src/win16/control.ico \
                    build/wmain.cpl | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/control.obj src/win16/control.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/control.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/control.rc build/wcontrol.exe

# The applets. `system windows_dll` rather than `format windows
# dll`, which is the difference from 16.24's apidll.dll: this one
# carries the vendor runtime, so it can have a dialog in it.
build/wmain.cpl: src/win16/wmain.c src/win16/wmain.lnk \
                 src/win16/wmain.rc src/win16/cpintl.ico \
                 src/win16/cptime.ico src/win16/cpmouse.ico \
                 src/win16/cpupdate.ico src/win16/cppasswd.ico src/win16/cpnet.ico \
                 src/win16/cppower.ico src/win16/pwrac.ico \
                 src/win16/pwrbat.ico | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/wmain.obj src/win16/wmain.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/wmain.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/wmain.rc build/wmain.cpl

# Control Panel's icon and its three applets'. COMPUTED rather
# than typed - a panel, a globe, a calendar and a mouse are a
# rectangle, a circle, a grid and a blob - which makes four
# computed pieces of artwork here where mkclockico.py was one.
cpico:
	python3 tools/mkcpico.py src/win16

# MILESTONE 17.4: Minesweeper, on the same terms. It carries three
# BITMAP resources where the others carry none, which is what makes it
# the first application written here to exercise LoadBitmap and the DIB
# reader rather than only the window and drawing calls.
build/wwinmine.exe: src/win16/winmine.c src/win16/winmine.lnk \
                    src/win16/winmine.rc src/win16/winmine.ico \
                    src/win16/minetile.bmp src/win16/mineled.bmp \
                    src/win16/mineface.bmp | build
	$(WCC) -ms -zw -zp1 -bt=windows -i=$(WATCOM)/h/win -i=$(WATCOM)/h \
	    -fo=build/winmine.obj src/win16/winmine.c
	$(WLINK) libpath $(WATCOM)/lib286 libpath $(WATCOM)/lib286/win \
	    @src/win16/winmine.lnk
	$(WATCOM)/binl64/wrc -q -bt=windows -i=$(WATCOM)/h/win \
	    src/win16/winmine.rc build/wwinmine.exe

# Minesweeper's artwork: the tile, digit and face strips, at the sizes
# 17.4 measured out of the real one's own resources. The digits are
# COMPUTED - seven segments and a table of which are lit - and the rest
# is typed, which is the same split the icons already have. Run by
# hand; the .bmp files are checked in.
minebmp:
	python3 tools/mkminebmp.py src/win16

# File Manager's glyphs, drive icon and toolbar pictures, typed as art in
# tools/mkfmglyph.py at the sizes measured off the real one. Run by hand;
# the generated file is checked in.
fmglyph:
	python3 tools/mkfmglyph.py > src/kernel/fmglyph_data.c

# Print Manager's toolbar pictures and list glyphs, from the art in
# tools/mkpmglyph.py. Run by hand; the generated file is checked in.
pmglyph:
	python3 tools/mkpmglyph.py > src/kernel/pmglyph_data.c

mineico:
	python3 tools/mkmineico.py src/win16/winmine.ico

# The Calculator's icon, typed on Notepad's terms rather than computed
# on the Clock's. Run by hand; the .ico is checked in.
calcico:
	python3 tools/mkcalcico.py src/win16/calc.ico

# Notepad's icon, TYPED where the Clock's is computed - a page with a
# folded corner is not formulaic. Run by hand; the .ico is checked in.
notepadico:
	python3 tools/mknotepadico.py src/win16/notepad.ico

# The Clock's icon. Computed rather than typed, which is the one place
# this project does that and is argued in the generator: a clock face
# is formulaic where a glyph is not, and 16.47 is the reason not to
# keep a picture beside the arithmetic that produces it. Run by hand;
# the .ico is checked in so a machine without python still builds.
clockico:
	python3 tools/mkclockico.py src/win16/clock.ico

watcom: build/hellow.exe build/winapp.exe build/apitest.exe build/apidll.dll \
        build/wclock.exe build/wnotepad.exe build/wcalc.exe \
        build/wwinmine.exe build/wsol.exe \
        build/wcontrol.exe build/wmain.cpl build/wpbrush.exe \
        build/wwrite.exe build/wcharmap.exe build/wcardfil.exe \
        build/wpifedit.exe build/wrecord.exe build/wrecdll.dll \
        build/wterm.exe build/wclipbrd.exe build/wwifi.exe

# The test picture the DIB reader is checked against, held as ASCII art
# the way the font and the icons are. Run by hand: the generated header
# is checked in so that a machine without Watcom still has it.
dibart:
	python3 tools/mkdib.py

# The icon apitest checks itself against. Held as ASCII art on the same
# terms and generated into a .ICO rather than into resources directly,
# because what 16.27 reads is the GROUP DIRECTORY and `wrc` is what
# builds one - so the bytes the kernel walks were arranged by the
# vendor rather than by us.
ico:
	python3 tools/mkico.py src/win16/apitest.ico

# The cursor apitest checks itself against, on the same terms - and for
# a cursor the vendor's resource compiler earns its keep twice over: it
# MOVES the hotspot, from the two directory fields an icon uses for its
# plane count and depth into two words in front of the DIB. A reader
# that does not step over those four bytes parses them as the first
# half of a BITMAPINFOHEADER and refuses, which is the right failure
# for the wrong reason - and bytes this project laid out itself could
# not have caught it.
cur:
	python3 tools/mkcur.py src/win16/apitest.cur

# The sound milestone 16.29 checks itself against. The four the
# distribution ships are Microsoft's and decision 9 keeps them out of
# this tree, and MCI cannot be checked without an element - so one is
# generated, on the terms the font and the icons are: the artefact is
# the arithmetic that produces it. Checked in, and mkdisk.sh copies it
# onto every volume this project builds.
wav:
	python3 tools/mkwav.py src/win16/check.wav

# And the film the AVIVideo device checks itself against (milestone 32),
# the one on hand being Microsoft's - see tools/mkavi.py.
avi:
	python3 tools/mkavi.py src/win16/check.avi

# And the MIDI file the sequencer checks itself against (milestone 29),
# CANYON.MID being Microsoft's - see tools/mkmid.py.
mid:
	python3 tools/mkmid.py src/win16/check.mid

# The control message numbers - BM_, EM_, LB_ and CB_ - out of the
# vendor's own Win16 header. Run by hand for the same reason as
# win16names below, and the output is checked in.
#
# WHY IT EXISTS: four LB_ values and every BM_ and EM_ constant in
# user.h had been written from WIN32's numbering, which renumbered all
# of them - and apitest.exe carried the same wrong numbers, so the check
# agreed with the bug. A message is a number this kernel both sends and
# receives, so both halves being wrong together works perfectly.
# ctlmsg_check compares this table against one the compiler builds from
# our own macros, at every boot.
ctlmsgs:
	python3 tools/mkctlmsg.py \
	    $(WATCOM)/h/win/win16.h > src/kernel/ctlmsg_gen.c

# The API name table, out of an import library. Run by hand rather than
# by the build: it needs Open Watcom, and the generated file is checked
# in so that a machine without it still builds a kernel that can name
# what a module asked for.
# **NOT ONLY windows.lib.** That one holds KERNEL, USER, GDI, KEYBOARD,
# SOUND and WIN87EM, which is the system this project reimplements - and
# the twenty-four shipped applications import from thirteen other modules
# beside it. Until 16.17 the survey reported those as COMMDLG.@1 and
# SHELL.@9, which is a number rather than a fact, and the whole point of
# this table is that a number is not a fact. They are GetOpenFileName and
# DragAcceptFiles, and the second one is a surprise worth having: three
# of the five most-wanted missing entry points are drag and drop, and all
# three are a few lines each.
#
# Every library named here ships with Open Watcom and is an import
# library, which is to say a published mapping from an API name to a
# module and an ordinal. Nothing is transcribed.
WIN16LIBS = windows commdlg shell toolhelp ver mmsystem ddeml \
            olecli olesvr lzexpand winsock

# AND THE MODULES OPEN WATCOM HAS NO IMPORT LIBRARY FOR, which is the
# hole 16.28 found: COMMCTRL and SCONFIG are real modules that PRINTMAN,
# WINFILE and CLIPBRD import from, and every one of their ordinals read
# as a bare number - 16.17's finding a third time, at a smaller scale.
#
# A DLL says its own names, in its resident and non-resident name
# tables, so the second source is the module itself. These are
# somebody's own lawfully held copies and are never in this tree, so
# the variable is empty by default and the table is checked in:
#
#   make win16names WIN16DLLS="/tmp/w311exp/COMMCTRL.DLL ..."
WIN16DLLS ?=

win16names:
	python3 tools/mkwin16names.py \
	    $(patsubst %,$(WATCOM)/lib286/win/%.lib,$(WIN16LIBS)) \
	    $(WIN16DLLS) \
	    > src/kernel/win16names_gen.c

# grub.cfg is generated rather than checked in, so that what boots is
# exactly the module list above and the two cannot drift apart.
# **THE HELP FILES, WRITTEN HERE**, one per application and shell, in
# this project's own markup (src/help/*.txt) and compiled into the 3.1
# format by tools/mkhlp.py - milestone 17.10. They go into \MULLION on
# every volume this project builds, beside WIN.INI, which is where a
# program's WinHelp call finds them. build/help rather than build/hlp,
# which is where a builder's own copy of the media's files is kept.
HELPS := $(patsubst src/help/%.txt,build/help/%.hlp,$(wildcard src/help/*.txt))

build/help/%.hlp: src/help/%.txt tools/mkhlp.py
	@mkdir -p build/help
	python3 tools/mkhlp.py $< $@

helps: $(HELPS)

iso: kernel.elf $(MODULES) $(HELPS)
	@# From an empty directory, because grub-mkrescue takes all of it: a
	@# module dropped from MODULES - a PUBLIC=1 build's Microsoft files -
	@# would otherwise stay on every ISO made after it.
	@rm -rf isodir
	@mkdir -p isodir/boot/grub
	cp kernel.elf isodir/boot/
	@for m in $(MODULES); do cp $$m isodir/boot/; done
	@sh tools/mkgrubcfg.sh isodir/boot/grub/grub.cfg $(MODULES)
	@# The MULLIONLOG partition: a FAT16 volume every boot writes
	@# BOOTnnnn.LOG to, appended as a GPT partition of its own so that
	@# Etcher writes it with everything else and Windows mounts it as a
	@# drive. FAT16 because FAT12 is read-only here; 64MB with 4K
	@# clusters is FAT16 with room to spare - and for the DOS games a real
	@# machine is tested with, copied on by hand. See bootlog.c.
	@#
	@# And the Windows directory, the same files mkdisk.sh puts on the
	@# test disks: on a real machine this is the only volume this
	@# project built, so the kernel makes it C:. See vfs.c.
	@rm -f build/logpart.img
	@mkfs.fat -C -F 16 -s 8 -n MULLIONLOG build/logpart.img 65536 >/dev/null
	@sh tools/mkdisk.sh --fill build/logpart.img
	grub-mkrescue -o mullion.iso isodir -- \
	    -append_partition 4 0x0c build/logpart.img \
	    -boot_image any appended_part_as=gpt 2>/dev/null
	@echo "mullion.iso ready with modules: $(notdir $(MODULES))"

# mullion.img, milestone 24.3: the updatable stick - the system twice, in
# slots A and B on a FAT32 partition, booted by BIOS and UEFI alike and
# falling back to the good slot by itself. mullion.iso stays the live
# image. See tools/mkimg.sh.
# IMGOUT and LOGPART are for a builder's own image: another name, and a
# C: volume made elsewhere as partition 4.
IMGOUT ?= mullion.img
img: kernel.elf $(MODULES) $(HELPS) build/wmain.cpl
	LOGPART="$(LOGPART)" sh tools/mkimg.sh $(IMGOUT) kernel.elf $(MODULES)

# A release, milestone 24.4: one slot's files and MANIFEST.TXT, signed
# with SIGNKEY, into build/release - see tools/mkrelease.sh. The builder's
# own copies of Microsoft's programs are left out here, as FOREIGN_MODULES
# above says, and refused again there (decision 9).
RELEASE_MODULES = $(filter-out $(addprefix build/,$(FOREIGN_MODULES)),$(MODULES))
release: kernel.elf $(RELEASE_MODULES) $(HELPS) build/wmain.cpl
	sh tools/mkrelease.sh build/release "$(RELEASE)" "$(RELEASE_EXPIRES)" \
	    "$(SIGNKEY)" "$(RELEASE_BASE)" kernel.elf $(RELEASE_MODULES)

# A test build, 24.6: the same files into build/testrel, numbered after
# the last release tag and signed with the TEST key, whose secret half is
# kept on the builder's machine outside the repository. tools/pubtest.py
# puts it on the `test` pre-release.
TESTKEY  ?= $(HOME)/.mullion/test.key
TESTBASE ?= https://github.com/MullionOS/mullion/releases/download/test/
testbuild: kernel.elf $(RELEASE_MODULES) $(HELPS) build/wmain.cpl
	sh tools/mktestbuild.sh "$(TESTKEY)" "$(TESTVERSION)" "$(TESTBASE)" \
	    kernel.elf $(RELEASE_MODULES)

# A dev build, December 2026: the same, from the `dev` branch, into
# build/devrel, for the `dev` pre-release - `python tools/pubtest.py dev`.
# The test key signs it; the Dev channel is what believes it from there.
DEVBASE ?= https://github.com/MullionOS/mullion/releases/download/dev/
devbuild: kernel.elf $(RELEASE_MODULES) $(HELPS) build/wmain.cpl
	CHANNEL=dev sh tools/mktestbuild.sh "$(TESTKEY)" "$(DEVVERSION)" "$(DEVBASE)" \
	    kernel.elf $(RELEASE_MODULES)

# Both firmwares, a confirmed try and a cut-off one - on a COPY, so that
# mullion.img stays as it was made. See tools/abtest.sh.
test-img: img
	sh tools/abtest.sh

# The stick's C: grown to fill a stick, milestone 44: a first boot that
# grows it, a second that does not, and a cut after the format recovered -
# on a copy of mullion.img made 1 GB, checked by sgdisk and fsck.fat.
test-grow: img
	sh tools/growtest.sh

# An error report end to end: a boot that faults on purpose, the next one
# saving the report, and the report searched for what it must not hold -
# tools/reptest.sh, on a COPY of mullion.img.
test-report: img
	sh tools/reptest.sh

# Install Mullion end to end, milestone 25: the stick installing itself
# onto an empty disk, the disk checked from outside, and booted alone
# under both firmwares and beside the stick. NVME=1 for an NVMe target.
# See tools/insttest.sh.
test-install: img
	sh tools/insttest.sh

# The updater end to end, against a release served from this machine and
# signed with a throwaway key in build/ - see tools/updtest.sh.
test-update:
	sh tools/updtest.sh

run: iso
	qemu-system-x86_64 -cdrom mullion.iso $(QEMU_SOUND) $(QEMU_NET) -serial stdio $(QEMU_COM2) -display sdl -m 256M

run-headless: iso
	qemu-system-x86_64 -cdrom mullion.iso $(QEMU_SOUND) $(QEMU_NET) -serial stdio $(QEMU_COM2) -display none -m 256M

# The test disks the storage stack is checked against: an MBR disk with a
# FAT16 and a FAT32 partition, and a GPT disk. Built rather than checked
# in, because a 128MB binary in a repository is a poor way to say
# "mkfs made this".
DISKS := build/disk.img build/gpt.img

$(DISKS): tools/mkdisk.sh build/childprog.elf $(HELPS) | build
	sh tools/mkdisk.sh build

# **ASKING FOR THE DISKS REBUILDS THEM**, rather than depending on the
# files, because THE GUEST WRITES TO THESE IMAGES: the write self-check
# and every profile write land in them, so an image is routinely newer
# than the script that made it and the file rule above is satisfied for
# ever. 16.41 spent three readings on a stale WIN.INI whose generator had
# gained a section two hours after the image was built, and this is the
# mechanism behind it - `make disks` answered "Nothing to be done".
#
# `test-storage` and `test-kvm` still depend on the FILES, because what
# those runs want is a volume to read rather than a fresh one.
#
# **AND IT DEPENDS ON WHAT IT COPIES.** 17.6's `wmain.cpl` is a
# build artefact that lives on the volume rather than on the ISO -
# deliberately, because that is what makes Control Panel's own
# directory scan prove something - so a `disks` with no
# prerequisites copies whatever was there from the build BEFORE.
# `$(MODULES)` reaches it through `build/wcontrol.exe`, which
# names it, and the recipe still always runs: there is no file
# called `disks`, so asking for them rebuilds them exactly as
# before.
#
disks: $(MODULES) $(HELPS)
	sh tools/mkdisk.sh build

# Two IDE drives, which is what ata.c probes. Anything that can read
# these can read a partition out of a real machine.
# An EXPLICIT audio backend, and "none" on purpose. Without one QEMU
# picks whatever the invoking user's desktop session offers - and under
# sudo, which is how the KVM test runs, there is no session to offer
# anything. The device then never advances its DMA at all, so the
# playback check fails for a reason that has nothing to do with the
# kernel. A null backend still runs the timer that moves samples.
QEMU_SOUND = -audiodev none,id=snd0 -device AC97,audiodev=snd0

# User-mode networking: a NAT'd network entirely inside QEMU, with a
# gateway at 10.0.2.2 that answers ARP and ICMP itself. No host
# privileges and no tap device, so the network check runs anywhere -
# including under sudo, where the KVM test lives.
QEMU_NET = -netdev user,id=n0 -device e1000,netdev=n0

# A SECOND SERIAL PORT, so that there is one to drive. The first
# -serial is COM1 and is the kernel's log; uart.c will not touch that
# one, so without a second there is no port for a program to open and
# the 16.26 check has nothing to run on.
#
# It is a FILE rather than a null device on purpose. The chip's own
# loopback proves the path inside the part, and that is most of the
# check - but only a host that reads back what the guest sent can say
# a byte reached the wire. Same standard as the ping in 12.11: the last
# step is somebody else agreeing.
QEMU_COM2 = -serial file:build/com2.log

# A SELF-TEST BOOT, asked for through QEMU's firmware configuration
# rather than the boot menu, so that a harness letting the menu time out
# still gets every check and every boot module - a normal boot runs none
# of them. See fwcfg.c and g_selftest in main.c.
#
# And FOUR PROCESSORS, since SMP stage 1: every self-test boot starts the
# other three and smp_selftest says whether all of them reported in.
QEMU_SELFTEST = -fw_cfg name=opt/mullion/selftest,string=1 -smp 4
QEMU_DISKS = -drive file=build/disk.img,format=raw,if=ide,index=0              -drive file=build/gpt.img,format=raw,if=ide,index=1

test-storage: iso $(DISKS)
	@timeout 600 qemu-system-x86_64 -cdrom mullion.iso $(QEMU_SOUND) $(QEMU_NET) $(QEMU_DISKS) 		-boot d -serial file:build/storage.log $(QEMU_COM2) $(QEMU_SELFTEST) -display none -m 256M 		-no-reboot >/dev/null 2>&1 || true
	@grep -aE "blk:|ata:|part:|fat:|vfs:|ini:|reg:" build/storage.log || true

# The same disks on a machine with NO LEGACY IDE: QEMU's q35, whose only
# disk controller is an ICH9 AHCI, where `if=ide` puts each drive on an
# AHCI port of its own. So ata.c finds nothing and every byte the
# storage check reads back came through ahci.c - which is the target
# machine of milestone 14 rather than an emulator's convenience.
test-ahci: iso $(DISKS)
	@rm -f build/ahci.log
	@{ n=0; while [ $$n -lt 500 ]; do \
	     grep -q "entering message loop" build/ahci.log 2>/dev/null \
	         && break; \
	     sleep 1; n=$$((n + 1)); \
	   done; sleep 3; echo "quit"; } | \
		qemu-system-x86_64 -machine q35 -cdrom mullion.iso \
		$(QEMU_SOUND) $(QEMU_NET) $(QEMU_DISKS) -boot d \
		-serial file:build/ahci.log $(QEMU_COM2) $(QEMU_SELFTEST) -monitor stdio \
		-display none -m 256M -no-reboot >/dev/null 2>&1 || true
	@[ -s build/ahci.log ] || { echo "test-ahci: QEMU wrote no log"; exit 1; }
	@grep -aE "blk:|ata:|ahci:|part:|fat:|vfs:|ini:" build/ahci.log || true

# The same disks on two NVMe controllers, and the second formatted with
# 4096-byte blocks - so every 512-byte write the storage check makes to
# it is a read-modify-write in nvme.c, and a read that is not on a block
# boundary is the ordinary case rather than a corner. No IDE disk is
# attached, so every byte the check reads came through nvme.c.
QEMU_NVME = -drive file=build/disk.img,format=raw,if=none,id=nv0 \
	-device nvme,serial=w311a,drive=nv0 \
	-drive file=build/gpt.img,format=raw,if=none,id=nv1 \
	-device nvme,serial=w311b,drive=nv1,logical_block_size=4096,physical_block_size=4096

test-nvme: iso $(DISKS)
	@rm -f build/nvme.log
	@{ n=0; while [ $$n -lt 500 ]; do \
	     grep -q "entering message loop" build/nvme.log 2>/dev/null \
	         && break; \
	     sleep 1; n=$$((n + 1)); \
	   done; sleep 3; echo "quit"; } | \
		qemu-system-x86_64 -cdrom mullion.iso \
		$(QEMU_SOUND) $(QEMU_NET) $(QEMU_NVME) -boot d \
		-serial file:build/nvme.log $(QEMU_COM2) $(QEMU_SELFTEST) -monitor stdio \
		-display none -m 256M -no-reboot >/dev/null 2>&1 || true
	@[ -s build/nvme.log ] || { echo "test-nvme: QEMU wrote no log"; exit 1; }
	@grep -aE "blk:|ata:|nvme:|part:|fat:|vfs: (all|wrote|.:)|ini:" build/nvme.log || true

# Intel HD Audio in place of AC'97, which is what the target machine
# has. HDA_CODEC chooses QEMU's codec - hda-output, hda-duplex or
# hda-micro - and they are three different widget graphs, which is the
# point: the driver FINDS the path from a pin to a DAC rather than
# knowing it. The disks are attached so the waveform and MCI checks have
# CHECK.WAV to play through it.
#
# **AND NO NETWORK CARD**, on purpose: QEMU puts the e1000 on the same
# IRQ 11, its driver unmasks the line, and an HDA driver that never
# unmasked its own then passes the refill check anyway - measured. Alone
# on the line, the check sees it.
HDA_CODEC ?= hda-output
test-hda: iso $(DISKS)
	@rm -f build/hda.log
	@{ n=0; while [ $$n -lt 500 ]; do \
	     grep -q "entering message loop" build/hda.log 2>/dev/null \
	         && break; \
	     sleep 1; n=$$((n + 1)); \
	   done; sleep 3; echo "quit"; } | \
		qemu-system-x86_64 -cdrom mullion.iso \
		-audiodev none,id=snd0 -device intel-hda \
		-device $(HDA_CODEC),audiodev=snd0 \
		-nic none $(QEMU_DISKS) -boot d \
		-serial file:build/hda.log $(QEMU_COM2) $(QEMU_SELFTEST) -monitor stdio \
		-display none -m 256M -no-reboot >/dev/null 2>&1 || true
	@[ -s build/hda.log ] || { echo "test-hda: QEMU wrote no log"; exit 1; }
	@grep -aE "^(snd|hda|ac97|wave|mci):|APITEST|FAULT in" build/hda.log || true

# A USB keyboard and mouse on an xHCI controller, driven through the
# monitor and COUNTED - see tools/usbtest.sh. `MACHINE=q35` runs it on a
# machine whose PS/2 still exists but whose disks are AHCI; the keys go
# to USB either way, once the guest has configured the devices.
test-usb: iso
	sh tools/usbtest.sh

test-input: iso
	sh tools/boottest.sh

# The same boot, but with the guest's instructions decoded by the physical
# CPU rather than emulated. It waits for the kernel to say it reached the
# message loop rather than for a number of seconds, on the terms
# boottest.sh does and for the reason 16.16 found there: a fixed wait is
# chosen once and the boot goes on growing, and what it eventually buys
# is a green run that stopped before the checks. The 150 is a cap so a
# hung kernel still ends the run.
#
# Everything else here runs under TCG, which says
# nothing about what real silicon does with 16-bit compatibility mode -
# the mode the entire 64-bit port depends on.
#
# Needs /dev/kvm: nestedVirtualization=true in .wslconfig under WSL, then
# "sudo modprobe kvm_amd" or kvm_intel. -accel kvm carries no tcg fallback
# on purpose, so a missing /dev/kvm fails loudly rather than quietly
# emulating and looking like a pass.
test-kvm: iso $(DISKS)
	@sudo modprobe kvm_amd 2>/dev/null || sudo modprobe kvm_intel 2>/dev/null || true
	@# Without /dev/kvm QEMU refuses to start, every step below is
	@# "|| true", and the run exits 0 having booted nothing - which is
	@# what it did in 17.7. A run that cannot happen has to say so.
	@[ -e /dev/kvm ] || { echo "test-kvm: no /dev/kvm here, nothing was run"; \
	    echo "  (WSL: nestedVirtualization=true in .wslconfig, then wsl --shutdown)"; \
	    exit 1; }
	@rm -f build/kvm.log
	@{ n=0; while [ $$n -lt 500 ]; do \
	     grep -q "entering message loop" build/kvm.log 2>/dev/null \
	         && break; \
	     sleep 1; n=$$((n + 1)); \
	   done; sleep 3; echo "info kvm"; sleep 1; echo "quit"; } | \
		sudo qemu-system-x86_64 -accel kvm -cpu host -cdrom mullion.iso \
		$(QEMU_SOUND) $(QEMU_NET) \
		$(QEMU_DISKS) -boot d \
		-serial file:build/kvm.log $(QEMU_COM2) $(QEMU_SELFTEST) -monitor stdio -display none \
		-m 512M -no-reboot 2>&1 | grep -i "kvm support" || true
	@[ -s build/kvm.log ] || { echo "test-kvm: QEMU wrote no log"; exit 1; }
	@grep -aE "OK|exception|halted" build/kvm.log || true

debug: iso
	qemu-system-x86_64 -cdrom mullion.iso -serial stdio -display sdl -m 256M -s -S

tools: build/nedump

build/nedump: tools/ne.c | build
	cc -std=c99 -Wall -Wextra -O2 -o $@ $<

opltab:
	python3 tools/mkopltab.py src/kernel/opl_tab.c

# The MIDI synthesiser's instruments and tables - see tools/mkfmbank.py.
fmbank:
	python3 tools/mkfmbank.py src/kernel/fmbank_gen.c

font:
	python3 tools/mkfont.py src/kernel/font_data.c

font8:
	python3 tools/mkfont8.py src/kernel/font8_data.c

thunks:
	python3 tools/mkthunk.py spec/*.spec
	python3 tools/mkthunk32.py spec32/*.spec > src/kernel/thunk32_gen.c

# Logging stubs for every entry point no spec file answers, sized from
# the vendor SDK headers - then make thunks. See tools/mkstubs.py.
stubs:
	python3 tools/mkstubs.py

splash:
	python3 tools/mksplash.py src/kernel/splash_data.c

icons:
	python3 tools/mkicon.py src/kernel/icon_data.c

# The authorities this kernel is built trusting. Regenerating changes
# who this system believes about the identity of every site on the
# internet, so it is a deliberate act and not part of a build.
roots:
	python3 tools/mkroots.py /etc/ssl/certs src/kernel/roots_gen.c

# Refreeze the real certificate chain the refusal tests are run against.
# Needs a network. The frozen chain expires and the test does not care,
# because it judges against a pinned instant inside the validity window.
certtest:
	python3 tools/mkcerttest.py example.com src/kernel/certtest_gen.c

# What the font really contains, according to somebody else's parser.
# Needs python3-fonttools, and is run by hand when the font changes.
fonttest:
	python3 tools/mkfonttest.py fonts/DejaVuSans.ttf src/kernel/ttftest_gen.c

# Where FreeType's version 35 interpreter puts a set of hinted glyphs, the
# reference hinttest.c checks ttfhint.c against at boot. Needs libfreetype6
# and python3-fonttools; run by hand when a Liberation face changes.
hinttest:
	python3 tools/mkhinttest.py src/kernel/hinttest_gen.c

# Indeo 3's tables, computed from the rules in docs/notes/indeo3.md.
# `make iv3tab IR32=path/IR32.DLL` also says where a driver's own differ,
# which must be codebooks 8 and 16 to 19 and four re-quantisation bytes.
iv3tab:
	python3 tools/mkiv3tab.py > src/kernel/iv3tab_gen.c
	$(if $(IR32),python3 tools/mkiv3tab.py --check $(IR32))

# The Type 1 font t1.c's boot check reads, written by tools/mkt1.py.
t1test:
	python3 tools/mkt1.py src/kernel/t1test_gen.c

# Compressed streams and images, made by somebody else's encoders.
# Needs python3-pil. Run by hand, not by the build.
imagetest:
	python3 tools/mkimagetest.py src/kernel/imagetest_gen.c

test-ne: tools
	python3 tools/mkne.py build/test.exe
	./build/nedump -v build/test.exe

clean:
	rm -rf build isodir kernel.elf mullion.iso mullion.img

# Header dependencies, generated by -MMD alongside each object. Without
# these, editing a header leaves every object that included it stale, and the
# next failure is a confusing one: a link error about something the source
# plainly declares.
-include $(OBJS:.o=.d)

.PHONY: dostests font8 test-grow iv3tab hinttest t1test fmglyph pmglyph helps wav opltab win16names all iso img test-img test-report release testbuild devbuild test-update disks test-storage run run-headless test-input test-kvm debug tools test-ne font thunks stubs icons splash hello watcom clean
