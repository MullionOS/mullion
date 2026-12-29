<p align="center">
  <img src="docs/brand/avatar-emblem.png" width="160" alt="The Mullion emblem: an arched window with a mullion and a transom">
</p>

<h1 align="center">Mullion</h1>

<p align="center">
  <b>The Windows 3.1 environment, rebuilt from scratch on a modern 64-bit kernel.</b><br>
  Unmodified 16-bit Windows programs run natively on the processor, inside a desktop<br>
  that is a pixel-for-pixel recreation of 1993 - on hardware from 2011 to today.
</p>

<p align="center">
  <a href="https://mullionos.github.io"><b>mullionos.github.io</b></a> ·
  <a href="https://github.com/MullionOS/mullion/releases/latest">Download</a>
</p>

<p align="center">
  <img src="docs/screenshots/18-splash.png" width="640" alt="Mullion's boot screen">
</p>

---

Mullion is a clean-room reimplementation of the Windows 3.1 runtime - KERNEL,
USER and GDI, the shell and its applications - as a bootable operating system
for x86-64 PCs. It loads real Win16 NE executables and runs their code
**natively**, in the processor's 16-bit protected mode, under a 64-bit kernel
that also speaks enough Linux to run modern programs.

It is an educational and preservation project. The goal is behavioural and
visual parity with the original, not modernisation: if it did not look like
that in 1993, it is a bug. What is underneath is free to be modern - USB,
NVMe, Wi-Fi, TLS 1.3, signed updates - as long as nobody looking at the
screen would notice.

> **No Microsoft code, binaries, fonts or artwork are in this repository.**
> Every program, icon, cursor and font that ships with Mullion was written or
> drawn for this project. Microsoft's own Windows programs run on it too, if
> you supply copies you lawfully own.

## Contents

- [Screenshots](#screenshots)
- [What it does](#what-it-does)
- [How it works](#how-it-works)
- [Trying it](#trying-it)
- [Building from source](#building-from-source)
- [Hardware](#hardware)
- [Updates and privacy](#updates-and-privacy)
- [Status](#status)
- [Documentation](#documentation)
- [Contributing and reporting problems](#contributing-and-reporting-problems)
- [Licence and third-party components](#licence-and-third-party-components)
- [Trademarks and clean-room statement](#trademarks-and-clean-room-statement)

## Screenshots

<table>
  <tr>
    <td><img src="docs/screenshots/20-filemgr.png" alt="File Manager"></td>
    <td><img src="docs/screenshots/17-pbrush.png" alt="Paintbrush"></td>
  </tr>
  <tr>
    <td align="center">File Manager, with its tree, toolbar and drive bar</td>
    <td align="center">Paintbrush, written for Mullion</td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/17-write.png" alt="Write"></td>
    <td><img src="docs/screenshots/17-calc.png" alt="Calculator"></td>
  </tr>
  <tr>
    <td align="center">Write, reading and writing the .WRI format</td>
    <td align="center">Calculator, on the x87 through the Win16 thunks</td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/18-doom.png" alt="DOOM"></td>
    <td><img src="docs/screenshots/18-dosprompt.png" alt="MS-DOS Prompt"></td>
  </tr>
  <tr>
    <td align="center">DOOM, run natively with Mullion as its DOS extender</td>
    <td align="center">The MS-DOS Prompt</td>
  </tr>
  <tr>
    <td><img src="docs/screenshots/17-winhelp.png" alt="Windows Help"></td>
    <td><img src="docs/screenshots/24-updates.png" alt="Updates in Control Panel"></td>
  </tr>
  <tr>
    <td align="center">Help, reading the 3.1 .HLP format</td>
    <td align="center">Signed updates, set from Control Panel</td>
  </tr>
</table>

More than a hundred screenshots, one per milestone, are in
[`docs/screenshots`](docs/screenshots).

## What it does

### A Windows 3.1 desktop

- **Program Manager and File Manager**, written for Mullion: groups and
  program items, Change Icon, saved settings; a File Manager with a directory
  tree, drag and drop, copy, move, rename, search and file associations.
- **A Task List** on Ctrl+Esc, 3.1's dialog with the load of each processor,
  memory, disk, network and temperatures below it.
- **Networking the Windows for Workgroups way**: File Manager connects to
  other computers' shared folders and shares its own, and a Network program
  shows the computers around it.
- **The applications, written from scratch** in the originals' image.
  Fourteen are real Win16 programs, built with Open Watcom and run through
  the same API a 1993 program uses: Notepad, Write, Paintbrush, Calculator,
  Clock, Cardfile, Character Map, Terminal, Recorder, PIF Editor, ClipBook
  Viewer, Solitaire, Minesweeper and Control Panel with its applets.
  Windows Help, Print Manager and the MS-DOS Prompt are native, like the
  two shells.
- **The 3.1 chrome, measured rather than remembered**: the frame, caption,
  buttons, menus and colours were corrected band by band against captures of
  the original, and recorded as measured or still unverified.
- **Integer scaling** on modern panels, so a 1993 pixel becomes a crisp
  square block at 1080p and 4K rather than a blur.

### Real Windows programs

Unmodified NE executables run natively. More than 900 Win16 entry points are
implemented across KERNEL, USER, GDI, KEYBOARD, SOUND, MMSYSTEM, COMMDLG,
SHELL, OLE and more - generated from spec files into thunks. Microsoft's own
3.1 accessories run on it (Write, Paintbrush, Cardfile, Terminal, Help, Media
Player, Sound Recorder and the rest), and so do **Word 6 and Excel 5 from
Office 4.2**, side by side, cooperatively scheduled as in 3.1. Netscape 1.0,
Acrobat 2.0 and Office 4.3 install from their own disks.

- **Visual Basic 3 programs** run.
- **Win32s programs** run, as far as Win32s itself went: one address space
  and no threads. **Adobe Photoshop 3** is the one tested, with its 16- and
  32-bit plug-in filters and its printing.
- **WinG games** run on Mullion's own WinG, SimCity 2000 for Windows among
  them.
- **Video for Windows films** play with their sound: Cinepak, Microsoft
  Video 1, RLE and Intel Indeo 2.1 and 3. Indeo 2.1, and a few Indeo 3 films,
  need Intel's own driver file beside them.
- **Windows Sockets, DDE, OLE, MIDI and TrueType with its hinting** are
  answered by Mullion itself.

### DOS programs

- **32-bit DOS games run natively**: Mullion is its own DOS/4GW, loading the
  LE behind the extender's stub and answering DPMI itself. DOOM and Descent
  run full screen with Sound Blaster sound and AdLib music.
- **Real-mode DOS programs run in an 8086 interpreter** checked instruction
  by instruction against the physical processor: Commander Keen, Wolfenstein
  3D, Prince of Persia, SimCity 2000, Duke Nukem 3D, Police Quest 3 and
  Blue Force, with a planar VGA, a Sound Blaster 2.0, an OPL2 and a mouse.
- A DOS program double-clicked in File Manager opens in its own DOS window,
  as it did in 3.1.

### Underneath

- **A 64-bit kernel** with a higher-half layout, processes, threads,
  preemptive scheduling for kernel work and cooperative scheduling for Win16.
  Every processor is started, and 64-bit programs run on the others.
- **A Linux system-call personality**: musl, dynamic linking, C++ with
  exceptions, pthreads, sockets, poll and epoll, signals, fork and execve.
  SQLite runs unmodified.
- **Networking of its own**: Ethernet and Intel Wi-Fi (WPA2), DHCP, DNS, TCP,
  and **TLS 1.3** with certificate verification against a built-in root
  store.
- **Shared folders**: an SMB 2 and 3 client and server written from the
  published documents, signed, and encrypted where both sides can.
- **Power**: ACPI through Intel's ACPICA - the power button, battery, mains
  adapter and lid.
- **Storage**: AHCI, NVMe, ATA and USB sticks; MBR and GPT; FAT12, FAT16,
  FAT32 and exFAT read and write, NTFS read-only, and ISO 9660 with Joliet.
  Sticks may be plugged in and pulled out while it runs, and floppy and CD
  images mount as drives.
- **Printing** to a PDF file or to a network printer over IPP, with printers
  found by mDNS and a Print Manager queue.
- **Sound** on AC'97 and Intel HD Audio, mixed for Windows and DOS programs
  alike.

## How it works

The idea the project rests on is that **long mode can run 16-bit code**.
64-bit Windows dropped Win16 and the usual explanation is that long mode
cannot execute it. In fact its compatibility sub-mode runs 16-bit
protected-mode segments with segmentation enforced, so the kernel is 64-bit
and Win16 code runs at ring 3 out of LDT descriptors - no CPU emulator. That
was proved first by a standalone spike (`spike/longmode`) on QEMU, under KVM
and on bare metal, and then became the kernel.

```
  Win16 program (ring 3, 16-bit protected mode, LDT selectors)
        |  far call into a generated thunk (PASCAL convention)
        v
  INT 30h --> 64-bit kernel: KERNEL / USER / GDI in C
        |
        +--> window manager, GDI rasteriser, message queues
        +--> VFS --> FAT / exFAT / NTFS / ISO --> AHCI / NVMe / USB
        +--> sound, network, TLS, printing, DOS extender and interpreter
```

API entry points are declared in spec files (`spec/*.spec`) and the 16-bit
stubs and dispatch tables are generated from them at build time. Everything
the screen shows - the font, the icons, the cursors, the splash - is drawn as
readable art in Python generators under `tools/`, so anyone can see that every
pixel was made here.

## Trying it

Mullion comes as two images:

| Image | What it is |
|---|---|
| `mullion.iso` | The **live image**: boot it, try it, change nothing. |
| `mullion.img` | The **updatable stick**: the system in two slots, A and B, so updates install into the slot not running and fall back by themselves if they do not start. Its drive C: grows to fill the stick at the first start, and it can install itself onto a disk. |

Both are attached to every release on
[GitHub Releases](https://github.com/MullionOS/mullion/releases/latest), and
the [website](https://mullionos.github.io) walks through writing a stick and
running them in QEMU. You can also build the images yourself (below).

**On a PC:** write either image to a USB stick with
[Rufus](https://rufus.ie) (choose *DD Image* mode),
[balenaEtcher](https://etcher.balena.io) or `dd`, and boot from it. Both BIOS
and UEFI are supported; Secure Boot must be off. The boot menu offers several
screen resolutions, debug entries and a full self-test.

**In QEMU:**

```sh
qemu-system-x86_64 -m 512M -cdrom mullion.iso \
    -netdev user,id=n0 -device e1000,netdev=n0 \
    -audiodev none,id=a0 -device AC97,audiodev=a0
```

or, for the stick image, `-drive file=mullion.img,format=raw` in place of
`-cdrom`.

The images contain Mullion's own programs only. To run Microsoft's Windows
programs or DOS games, copy them from media you own onto a FAT or exFAT
drive, onto the stick's own `MULLIONLOG` partition, which is drive C:, or
across the network from a shared folder.

## Building from source

Mullion builds on Linux (Debian, Ubuntu, or WSL on Windows):

```sh
sudo apt-get install build-essential gcc-multilib binutils python3 python3-pil \
    grub-pc-bin grub-efi-amd64-bin grub-common xorriso mtools dosfstools \
    gdisk qemu-system-x86 ovmf
```

The 16-bit applications are built with [Open Watcom](https://github.com/open-watcom/open-watcom-v2),
expected in `/opt/watcom` (set `WATCOM=` otherwise). Without it the kernel
still builds and boots, with fewer programs.

```sh
make            # the kernel
make iso        # mullion.iso, the live image
make img        # mullion.img, the updatable stick
make run        # boot the ISO in QEMU, serial log on stdout
```

Checks:

```sh
make test-input     # boot with keyboard and mouse driven through QEMU's monitor
make test-storage   # read and write test disks: FAT16, FAT32, GPT, exFAT
make test-img       # the A/B slots: a try confirmed, a failed try rolled back
make test-install   # the stick installing itself onto an empty disk
make test-update    # the updater end to end, against a locally served release
```

The boot menu's **SELF-TEST** entry (or QEMU's `-fw_cfg
name=opt/mullion/selftest,string=1`) runs more than fifty built-in checks -
cryptography against published vectors, the rasteriser against arithmetic,
the interpreter, the file systems, and an API test program - and prints the
results on the serial port and into the boot log.

## Hardware

Mullion targets PCs from **2011 (Sandy Bridge) to the present**, and runs in
virtual machines. It discovers what a machine has rather than assuming it.

| Area | Supported |
|---|---|
| Processor | x86-64, every core; SSE2 required, AVX/AVX2, XSAVE, NX and SMEP used where present |
| Firmware | BIOS and UEFI (Secure Boot off) |
| Display | VBE and GOP framebuffers at 32 bpp, virtio-gpu; integer scaling to 3x |
| Storage | AHCI (SATA), NVMe, legacy ATA, USB mass storage |
| USB | xHCI and EHCI, hubs, boot-protocol keyboards and mice, sticks hot-plugged |
| Input | PS/2 keyboard, mouse and touchpad; USB HID; I2C touchpads via OpenBSD's dwiic, ihidev and ims * |
| Wired network | Intel Gigabit via OpenBSD's em (e1000 to I219); Intel I225 and I226 via igc *; Realtek RTL8169, 8168/8111 and 810x *; virtio-net |
| Wi-Fi | Intel, via OpenBSD's iwn and iwm (e.g. Centrino 6205, Wireless 8260), and iwx for Wi-Fi 6, 6E and 7 * |
| Sound | Intel HD Audio, AC'97 |
| Power | ACPI: power button, battery, mains adapter, lid |
| Printing | PDF to file; IPP network printers (PWG Raster) |

\* Written or ported, and not yet run on a real device; reports are very
welcome.

It has been run on real hardware - Sandy Bridge and Skylake notebooks, from
USB sticks under BIOS and UEFI - as well as under QEMU with and without KVM.
Hardware support is the area that grows fastest; native graphics drivers are
the largest thing still on the roadmap.

## Updates and privacy

The updatable stick checks for new releases in the background and installs
them into its spare slot, to be used at the next start. Updates are
**signed** with an Ed25519 key kept offline; a release is believed only if its
manifest's signature verifies, every file matches its SHA-256, the version is
newer and the manifest has not expired. A release that does not reach the
desktop is never confirmed, and the previous system boots again by itself.

**Mullion collects no telemetry, ever.** An update check is one HTTPS request
for the latest release's manifest, identified only as "Mullion" - no version,
no machine, no identifier. Checking can be set to install, to ask first, or to
stay off, in Control Panel's **Updates**.

If a boot or a program stops on a fault, Mullion offers to write an error
report. It is scrubbed of names and addresses, shown in full and saved for
you to attach by hand; nothing is sent. Saved passwords are kept encrypted,
unlocked by a logon password.

## Status

Mullion is a working system and a work in progress. The desktop, its
applications and a large part of the Win16 API are in daily use under
emulation and on real notebooks; many Microsoft programs and DOS games run.
It is not a product, it has rough edges, and hardware outside what is listed
above may not boot. Expect things to break, and please report it when they do.

## Documentation

- [`CLAUDE.md`](CLAUDE.md) - the project's working notes: the architecture
  decisions, the fidelity ledger (what is measured and what is not), the
  hardware and display rules, the full milestone list and the gotchas paid
  for along the way.
- [`docs/milestones.md`](docs/milestones.md) - every milestone written up at
  length: what was measured before it started, what it found, and which
  earlier claim it had to correct.
- [`docs/notes`](docs/notes) - format notes in reference form.

## Contributing and reporting problems

Bug reports are very welcome, especially from real hardware - the issue
templates ask for what helps, and [CONTRIBUTING.md](CONTRIBUTING.md) says how
to send a change. A security problem goes through private reporting; see
[SECURITY.md](SECURITY.md).

Every boot writes a log to the stick's `MULLIONLOG` partition (it appears as
a drive when the stick is plugged back into another computer) - `BOOTnnnn
date time.LOG`. Attaching it to an issue is the single most useful thing a report
can contain. Logs can contain the names of nearby Wi-Fi networks and local
network addresses; remove anything you would rather not publish.

Pull requests are welcome too. The rules that matter most:

- **Clean room.** Public documentation only - the SDK headers and the
  classic books. Do not copy from Wine, TWIN or HX-DOS, and do not contribute
  anything derived from Microsoft's source code or extracted from Microsoft's
  binaries. Permissively licensed open source (MIT, BSD, ISC) may be ported,
  with its notice kept.
- **No Microsoft assets.** Icons, cursors, bitmaps and fonts are drawn here,
  as art in the generators under `tools/`.
- **Fidelity.** A value that is not known for certain is a question to
  resolve, not a guess - see "Visual fidelity" in `CLAUDE.md`.

## Licence and third-party components

Mullion is released under the [MIT License](LICENSE).

It includes the following, each under its own licence:

| Component | Where | Licence |
|---|---|---|
| DejaVu Sans | `fonts/` | Bitstream Vera licence ([`fonts/LICENSE-DejaVu.txt`](fonts/LICENSE-DejaVu.txt)) |
| Liberation Sans, Serif and Mono | `fonts/` | SIL Open Font License 1.1 ([`fonts/LICENSE-Liberation.txt`](fonts/LICENSE-Liberation.txt)) |
| OpenBSD's net80211 and its network and I2C touchpad drivers | `src/wifi/` | ISC and BSD ([`src/wifi/NOTICE.md`](src/wifi/NOTICE.md)) |
| Intel ACPICA | `src/acpica/` | BSD 3-Clause ([`src/acpica/NOTICE.md`](src/acpica/NOTICE.md)) |
| Intel wireless firmware | `firmware/intel/` | Intel redistribution licence ([`firmware/intel/LICENCE.iwlwifi_firmware`](firmware/intel/LICENCE.iwlwifi_firmware)) |

The build may also fetch and use [musl](https://musl.libc.org) (MIT) and
[SQLite](https://sqlite.org) (public domain) for the system-call checks.

## Trademarks and clean-room statement

Microsoft, Windows and MS-DOS are trademarks of Microsoft Corporation.
Mullion is an independent project and is not affiliated with, endorsed by or
sponsored by Microsoft. Where this project's own interface would have named
the system, it says *Mullion*.

Mullion reimplements a published programming interface, in the tradition of
projects such as Wine and ReactOS. It was written from public documentation
and from black-box observation of programs running on it. It contains no
Microsoft source code, and no binaries, fonts, icons, cursors or bitmaps
taken from Microsoft products. DOS games and Windows programs named above are
the property of their owners and are not distributed here.
