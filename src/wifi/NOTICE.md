# Third-party code in src/wifi

This directory is mostly OpenBSD's Wi-Fi code, taken from the
`openbsd/src` repository in November 2026. Each file keeps the
`$OpenBSD$` revision line and the copyright and licence text it was
published with. Those licences are ISC, BSD-2-Clause and BSD-3-Clause,
and the MIT-licensed tree around this directory may use them. That is
the decision recorded on 2026-11-19 in `docs/notes/wifi.md`.

| Here | Upstream | Licence | Changed |
|---|---|---|---|
| `net80211/*` except `ieee80211_nocrypto.c` | `sys/net80211` | BSD and ISC, per file | no |
| `dev/pci/if_iwn*` | `sys/dev/pci` | ISC | no |
| `dev/pci/if_iwm*` | `sys/dev/pci` | ISC | no |
| `dev/pci/if_iwx*` | `sys/dev/pci`, December 2026 (if_iwx.c 1.230, if_iwxreg.h 1.75, if_iwxvar.h 1.50) | ISC | no |
| `crypto/*` | `sys/crypto` | BSD, ISC and public domain, per file | no |
| `kern/subr_tree.c` | `sys/kern` | ISC | no |
| `compat/sys/queue.h`, `compat/sys/tree.h` | `sys/sys` | BSD and ISC | no |
| `compat/net/if_media.h`, `compat/net/if_llc.h` | `sys/net` | BSD | an include and forward declarations added at the top |
| `dev/pci/if_em*` | `sys/dev/pci` | BSD-3-Clause (Intel), and ISC for `if_em_soc.*` | no |
| `dev/pci/if_igc.c`, `dev/pci/if_igc.h` | `sys/dev/pci`, December 2026 (if_igc.c 1.34, if_igc.h 1.5) | BSD-2-Clause | no |
| `dev/pci/igc_*` | `sys/dev/pci`, December 2026 | BSD-3-Clause (Intel) | no |
| `dev/pci/gcu_reg.h`, `dev/pci/gcu_var.h` | `sys/dev/pci` | BSD-3-Clause (Intel) and ISC | no |
| `dev/ic/dwiic.c`, `dev/ic/dwiicvar.h`, `dev/ic/dwiicreg.h` | `sys/dev/ic` | ISC | no |
| `dev/pci/dwiic_pci.c`, `dev/pci/lpssreg.h` | `sys/dev/pci` | ISC | no |
| `dev/i2c/ihidev.c`, `dev/i2c/ihidev.h`, `dev/i2c/ims.c` | `sys/dev/i2c` | ISC | no |
| `dev/i2c/imt.c` | `sys/dev/i2c`, December 2026 (imt.c 1.7) | ISC | no |
| `dev/hid/hidmt.c`, `dev/hid/hidmtvar.h` | `sys/dev/hid`, December 2026 (hidmt.c 1.16, hidmtvar.h 1.10) | ISC | no |
| `dev/acpi/pchgpio.c` | `sys/dev/acpi`, December 2026 (pchgpio.c 1.19) | ISC | no |
| `dev/hid/hid.c`, `dev/hid/hid.h`, `dev/hid/hidms.c`, `dev/hid/hidmsvar.h` | `sys/dev/hid` | BSD-2-Clause | no |

The `if_em*` files are em(4), the wired Intel Ethernet driver, taken in
December 2026 - the directory holds more than Wi-Fi since then, and its
name is kept because moving it would change every path above. Its PCI
ids come from OpenBSD's `sys/dev/pci/pcidevs` through
`tools/mkemids.py` into `compat/dev/pci/pcidevs_em.h`, which is
generated. The Realtek PHY registers em includes from `dev/mii/rgephyreg.h`
are written here, in `compat/dev/mii/rgephyreg.h`, rather than taken:
OpenBSD's file carries a four-clause licence this tree has not taken on.

The `dwiic`, `ihidev`, `ims` and `hid` files are the I2C touchpad,
taken in December 2026 for milestone 40: the DesignWare I2C controller
inside Intel's LPSS, HID over I2C, and the mouse on it. Three headers
they include carry that same four-clause licence - `dev/i2c/i2cvar.h`,
`dev/i2c/i2c_io.h` and `dev/wscons/wsmousevar.h` - so they were not
taken, and `compat/dev/i2c/i2cvar.h`, `compat/dev/wscons/wsmousevar.h`
and `compat/dev/wscons/wsconsio.h` are written here from what the
ported files call. dwiic's PCI ids come from `pcidevs` through
`tools/mkemids.py` into `compat/dev/pci/pcidevs_dwiic.h`, generated.
`imt` and `hidmt`, the precision touchpad, followed the same month;
what wscons's wstpad does with their fingers is written here, in
`i2cglue.c`, rather than taken, wstpad being wscons's and not ported.
`pchgpio`, Intel's PCH GPIO controller, came with them for the
touchpad's interrupt; the ACPI structures it is handed are written here
in `compat/dev/acpi`, as dwiic's were.

The `igc` files are igc(4), Intel's I225 and I226, taken in December
2026; their ids are `compat/dev/pci/pcidevs_igc.h`, generated the same
way from pcidevs 1.2149. igc has only MSI-X interrupts, which the glue
hands to the kernel's `msi.c`; `compat/sys/intrmap.h` gives it one
queue and `compat/net/toeplitz.h` its hash key. **re(4), Realtek's
cards, was not taken**: `dev/ic/re.c`, `dev/ic/rtl81x9reg.h` and the
PHY driver `dev/mii/rgephy.c` carry the four-clause licence this tree
has not taken on.

"No" means byte-identical to the revision named in the file's own
`$OpenBSD$` line. So any change this project needs in those files is
made in the compat headers and in the glue, not in the files.

## Written here (MIT, the tree's licence)

- `bsdglue.c`
- `wifi.c`
- `iwndiag.c`, which wraps iwn's TX-done pointer from outside rather than
  editing `if_iwn.c`
- `iwnhook.h`, forced in front of `if_iwn.c` by the Makefile, which turns
  its five comparisons with `IEEE80211_CIPHER_CCMP` into a run-time
  choice between the card's CCMP and net80211's - `if_iwn.c` itself is
  still byte-identical
- `iwmhook.h`, forced in front of `if_iwm.c` the same way, which routes
  iwm's calls to `ieee80211_inputm` through the sniffer's logger in
  `wifi.c` - `if_iwm.c` itself is still byte-identical
- `net80211/ieee80211_nocrypto.c`
- `wired.c`, which finds, attaches and runs an em(4) or igc(4) card as `wifi.c` does a Wi-Fi one
- `i2cglue.c`, the I2C touchpad's autoconf, OpenBSD's ACPI calls over
  ACPICA, and the wscons stand-in that hands the mouse to ps2.c
- `compat/dev/acpi/*` and `compat/acpi.h`, the ACPI names dwiic includes,
  answered by `i2cglue.c`
- everything else under `compat/`, `sys/refcnt.h` among it

## Firmware

`firmware/intel/` holds the cards' microcode, unmodified, under Intel's
redistribution licence in `LICENCE.iwlwifi_firmware`. It ships with that
licence beside it, as the fonts do. The licence forbids reverse
engineering and modification, and this project does neither.

iwx's twenty-two files - firmware and PNVM for the 22000 series, AX200 to
AX211 and BE200 - are OpenBSD's iwx-firmware-20251021p0, whose licence
file is byte for byte the one already here. `firmware/intel/MAP.txt`
gives each file its 8.3 name on C: and in a slot.
