#ifndef PCI_H
#define PCI_H

#include "types.h"

/*
 * PCI configuration space, and the enumeration that finds everything.
 *
 * This should have existed before now. ata.c talks to fixed legacy port
 * numbers, which works because IDE is the one controller with an agreed
 * set - and nothing else has one. A sound card, a network card, AHCI,
 * NVMe and xHCI are all found by walking this and reading what each
 * device says it is. Milestone 14 needs it as much as 12.10 does.
 *
 * Mechanism 1 - an address port and a data port - rather than the
 * memory-mapped ECAM a modern machine also offers. ECAM's base address
 * comes from an ACPI table this kernel cannot yet read, and mechanism 1
 * reaches the first 256 bytes of every device's config space on every
 * x86 ever made, which is where everything here lives.
 */

#define PCI_VENDOR       0x00
#define PCI_DEVICE       0x02
#define PCI_COMMAND      0x04
#define PCI_STATUS       0x06
#define PCI_REVISION     0x08
#define PCI_PROG_IF      0x09
#define PCI_SUBCLASS     0x0A
#define PCI_CLASS        0x0B
#define PCI_HEADER_TYPE  0x0E
#define PCI_BAR0         0x10
#define PCI_INT_LINE     0x3C

/* Command register bits worth naming. */
#define PCI_CMD_IO       0x0001
#define PCI_CMD_MEMORY   0x0002
#define PCI_CMD_MASTER   0x0004      /* let the device do DMA */
#define PCI_CMD_INTX_OFF 0x0400      /* the device may not raise its line */

/* Status: the device is raising its interrupt line right now. */
#define PCI_STATUS_INTX  0x0008

#define PCI_CLASS_STORAGE    0x01
#define PCI_CLASS_NETWORK    0x02
#define PCI_CLASS_MULTIMEDIA 0x04
#define PCI_CLASS_BRIDGE     0x06
#define PCI_CLASS_SERIAL     0x0C    /* USB lives here */

#define PCI_MAX_DEVICES  32

struct pci_dev {
    uint8_t  bus, slot, func;
    uint16_t vendor, device;
    uint8_t  class_code, subclass, prog_if, revision;
    uint8_t  irq;
    uint8_t  irq_used;      /* a driver takes interrupts from it */

    /*
     * The six base address registers, decoded. An I/O BAR is a port
     * number and a memory BAR is a physical address; `bar_is_io` says
     * which, because using one as the other is a hang rather than an
     * error.
     */
    uint64_t bar[6];
    uint8_t  bar_is_io[6];
};

void            pci_init(void);
int             pci_count(void);
struct pci_dev *pci_at(int index);

/* The first device of a class, or null. Class and subclass, because
   "multimedia" alone is not specific enough to program. */
struct pci_dev *pci_find_class(uint8_t class_code, uint8_t subclass);
struct pci_dev *pci_find(uint16_t vendor, uint16_t device);

uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
uint16_t pci_read16(const struct pci_dev *d, uint8_t off);
uint8_t  pci_read8(const struct pci_dev *d, uint8_t off);
void     pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
void     pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v);

/*
 * The next capability of a given id after config offset `after` (0 to
 * start), or 0. A modern virtio device describes itself as several
 * capabilities of the SAME id, which is why this takes a place to
 * resume from rather than answering only the first.
 */
uint8_t  pci_find_cap(const struct pci_dev *d, uint8_t id, uint8_t after);

/* Turn on I/O, memory and bus mastering. A device that has not been
   made a bus master cannot do DMA, and the symptom is a driver that
   programs everything correctly and then waits for ever. */
void     pci_enable(struct pci_dev *d);

/*
 * **A SHARED LINE IS HELD UP BY WHOEVER RAISED IT LAST AND NOBODY
 * SERVICED.** The EliteBook's firmware leaves every line edge-triggered
 * at the PIC and puts eleven functions on IRQ 11, most of which nothing
 * here drives; one of them raising the line and keeping it up means no
 * edge ever again, for anybody. So a driver that takes interrupts from
 * its device says so, which lets the device raise its line, and every
 * function nobody claims has its interrupt output switched off.
 */
void     pci_irq_claim(struct pci_dev *d);
void     pci_quiet_unclaimed(void);

/* Which functions on a line are raising it now, and whether the PIC
   has it masked - the question a line that stopped delivering asks. */
void     pci_report_line(uint8_t irq);

#endif
