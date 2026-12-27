# Wi-Fi, and the printing it leads to

Decided November 2026: Wi-Fi on both test laptops first, then printing to
the user's Brother DCP-L2530DW over IPP, with Print to PDF beside it.

## The chips

| Machine | Wi-Fi | OpenBSD driver | Firmware |
|---|---|---|---|
| HP ProBook (Sandy Bridge) | Intel Centrino Advanced-N 6205, 8086:0085 | iwn(4), as `iwn-6005` | iwlwifi-6000g2a-6.ucode, 18.168.6.1 |
| HP EliteBook 820 G3 | Intel Wireless 8260, 8086:24f3 | iwm(4), as `iwm-8000C-36` | iwm-8000C-36 from OpenBSD's iwm-firmware-20240410, build ca7b901d |
| none yet | Intel Wi-Fi 6, 6E and 7: 22000 series, AX200 to AX211, BE200 | iwx(4), December 2026 | OpenBSD's iwx-firmware-20251021p0, read when the driver asks |

Read off the PCI lines of each machine's boot log. Wired Ethernet is
82579V (8086:1503) and I219-V (8086:1570), both e1000e-class, and comes
later.

## Where the code comes from

Intel publishes no programming documentation for either chip. The user
decided, on 2026-11-19, that porting OpenBSD's ISC-licensed drivers and
its BSD-licensed net80211 is clean room for this project: the clean-room
rule exists to keep Microsoft's code out, and open-source code under a
licence the MIT tree can take is not that. Every ported file keeps its
copyright notice and licence text. GPL code (Linux iwlwifi) is still not
copied, because the tree is MIT.

The firmware ships in the image under Intel's redistribution licence,
`firmware/intel/LICENCE.iwlwifi_firmware`, unmodified, as the fonts ship
with theirs.

**The 8260's is OpenBSD's copy, not linux-firmware's.** The current
linux-firmware `iwlwifi-8000C-36.ucode` (build c8e8e144) ends with two
records, types 66 and 67, added after OpenBSD's iwm was written, and
iwm rejects any record type it does not know: the EliteBook's first
boot said "firmware parse error 22, section type 66". OpenBSD's
`iwm-firmware-20240410.tgz` carries build ca7b901d of the same firmware
without them, under the identical licence text. It came from
firmware.openbsd.org/firmware/snapshots, and its SHA-256, b3f33388...,
matched the signed checksum list there. Editing Intel's file to drop the
records was not an option: the licence allows redistribution
unmodified.

## The layers

1. **A BSD compatibility layer**: mbufs, bus_dma, timeouts, tasks,
   tsleep/wakeup, malloc and loadfirmware, over this kernel's own
   primitives. Ported code changes as little as possible; this layer
   absorbs the difference.
2. **net80211, station only.** OpenBSD builds it with
   `IEEE80211_STA_ONLY` for small kernels, which drops host AP, IBSS and
   mesh. It brings scanning, the join state machine, the WPA2-PSK key
   handshake, CCMP and rate adaptation.
3. **iwn (6205) and iwm (8260).**
4. **A `struct net_dev`** that turns 802.11 data frames into Ethernet
   frames for net.c, so DHCP, DNS, TCP and TLS run unchanged.
5. **A 3.1-style dialog** for choosing a network and typing its
   passphrase, remembered in the Windows directory.

## How it is tested

QEMU emulates no Intel Wi-Fi and WSL cannot pass a PCI card through, so
every driver step is checked on the laptops themselves. Each step
therefore logs heavily to the boot stick, and a failure must leave the
machine booting rather than hanging it. The steps are ordered so that
each hardware boot answers one question:

1. firmware loaded and alive, MAC address read;
2. a scan lists the networks around;
3. joined and keyed, with WPA2-PSK;
4. DHCP over Wi-Fi, then a ping and an HTTPS fetch.

Where each machine stands, from its boot logs:

- **ProBook, iwn**: steps 1 to 3 on the first boot, 22 November 2026.
  It scanned thirty networks and joined a 5 GHz WPA2 one, handshake and
  all. DHCP heard nothing, because net.c dropped a DHCP offer sent
  unicast to an address not yet ours. Fixed; step 4 is next.
- **EliteBook, iwm**: ported, not yet booted.

## What the glue had to learn for iwm

- **A sleep outside a callback runs the pending tasks.** iwm_init
  starts a scan and sleeps until its newstate task has moved the state
  to SCAN. OpenBSD runs that task on another thread; here the sleeping
  thread is the only one, so tsleep runs tasks and timeouts while it
  waits. It does not do so inside a callback, which would nest one task
  in another.
- **The handler is polled as well as interrupted.** The EliteBook
  shares IRQ 11 between the card, USB and HD Audio, edge-triggered, and
  an edge is lost whenever two devices overlap. A handler reads its own
  status first, so a poll with nothing pending is harmless. A card with
  no interrupt line at all now works on the poll alone.
- **The address arrives after the attach.** iwm reads its MAC out of
  the NVM after attaching, and sets it with `if_setlladdr`, which the
  network layer has to hear about.

## Printing, afterwards

A built-in printer driver module (be the driver rather than load one),
WIN.INI `device=`, printer DCs that render a page into a surface, and two
back ends: PDF to a file through a "Print To File" dialog, and PWG
Raster to the Brother over IPP on port 631.
