#ifndef WIN311_MSI_H
#define WIN311_MSI_H

#include "types.h"
#include "pci.h"

/*
 * msi.c - MSI-X, December 2026: a device's interrupts as messages it
 * writes to the first processor's local APIC, one vector each, rather
 * than a shared line through the 8259. Wanted first by igc(4), whose
 * OpenBSD driver has no other kind; checked on virtio-net, which QEMU
 * gives MSI-X.
 *
 * Eight vectors, 0x50 to 0x57, dispatched through isr_common like the
 * legacy lines - the kernel lock, the reschedule and a signal or DOS
 * program's interrupt on the way back out all the same - and
 * acknowledged at the local APIC rather than the PIC. Every message goes
 * to the first processor, which is where the desktop, the network and
 * every driver's thread run.
 */

#define MSI_VECTORS   8
#define VEC_MSI_BASE  0x50

/* `msi=off` on the boot line: msix_setup refuses, so every driver
   takes its legacy line. */
void msi_disable(void);

/* How many entries the device's MSI-X table has, or 0 for none. */
int  msix_count(const struct pci_dev *d);

/*
 * Table entry ENTRY made to deliver a vector of ours that calls FN(ARG):
 * the vector's index (0 to MSI_VECTORS-1), or -1 when there is no
 * MSI-X, no vector left, or no local APIC to send it to. The first entry
 * made on a device switches MSI-X on and its legacy line off.
 */
int  msix_setup(struct pci_dev *d, int entry, void (*fn)(void *), void *arg);

/* Every entry on the device masked, MSI-X off and its vectors freed. */
void msix_release(struct pci_dev *d);

/* From isr_dispatch, for vectors VEC_MSI_BASE and up: 1 if it was one. */
int  msi_dispatch(uint64_t vector);

/* Its boot check: the stubs, the dispatch and the acknowledgement, with
   a vector raised by the local APIC itself rather than a device. */
void msi_selftest(void);

#endif
