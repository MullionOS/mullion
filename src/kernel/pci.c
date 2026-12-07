/*
 * pci.c - finding out what is actually in the machine.
 *
 * Configuration mechanism 1: write a (bus, slot, function, offset) into
 * port 0xCF8 with the top bit set, then read or write port 0xCFC. The
 * offset has to be aligned to four bytes in the address, and the two low
 * bits select which part of the returned word a narrower access wants -
 * getting that wrong reads the right device and the wrong field.
 *
 * The enumeration is a brute-force sweep rather than a walk of the
 * bridges. There is no reason to be clever: 256 buses by 32 slots by 8
 * functions is 65536 config reads, which takes no measurable time once
 * at boot, and a sweep cannot miss a device behind a bridge that was not
 * described the way it should have been.
 */

#include "pci.h"
#include "io.h"
#include "serial.h"
#include "idt.h"

#define CONFIG_ADDR  0xCF8
#define CONFIG_DATA  0xCFC

static struct pci_dev g_devs[PCI_MAX_DEVICES];
static int            g_ndevs;

/* ------------------------------------------------------------------ */

static uint32_t cfg_read(uint8_t bus, uint8_t slot, uint8_t func,
                         uint8_t off)
{
    uint32_t addr = 0x80000000u
                  | ((uint32_t)bus  << 16)
                  | ((uint32_t)slot << 11)
                  | ((uint32_t)func << 8)
                  | (off & 0xFC);

    outl(CONFIG_ADDR, addr);
    return inl(CONFIG_DATA);
}

static void cfg_write(uint8_t bus, uint8_t slot, uint8_t func,
                      uint8_t off, uint32_t v)
{
    uint32_t addr = 0x80000000u
                  | ((uint32_t)bus  << 16)
                  | ((uint32_t)slot << 11)
                  | ((uint32_t)func << 8)
                  | (off & 0xFC);

    outl(CONFIG_ADDR, addr);
    outl(CONFIG_DATA, v);
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off)
{
    return cfg_read(d->bus, d->slot, d->func, off);
}

uint16_t pci_read16(const struct pci_dev *d, uint8_t off)
{
    /* The two low bits of the offset pick the half, because the read
       itself is always of an aligned word. */
    return (uint16_t)(pci_read32(d, off) >> ((off & 2) * 8));
}

uint8_t pci_read8(const struct pci_dev *d, uint8_t off)
{
    return (uint8_t)(pci_read32(d, off) >> ((off & 3) * 8));
}

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    cfg_write(d->bus, d->slot, d->func, off, v);
}

void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v)
{
    uint32_t shift = (off & 2) * 8;
    uint32_t word = pci_read32(d, off);

    word &= ~(0xFFFFu << shift);
    word |= (uint32_t)v << shift;
    pci_write32(d, off, word);
}

void pci_enable(struct pci_dev *d)
{
    uint16_t cmd = pci_read16(d, PCI_COMMAND);

    pci_write16(d, PCI_COMMAND,
                (uint16_t)(cmd | PCI_CMD_IO | PCI_CMD_MEMORY
                               | PCI_CMD_MASTER));
}

/* ------------------------------------------------------------------ */

static void read_bars(struct pci_dev *d)
{
    int i;

    for (i = 0; i < 6; i++) {
        uint32_t raw = pci_read32(d, (uint8_t)(PCI_BAR0 + i * 4));

        d->bar[i] = 0;
        d->bar_is_io[i] = 0;
        if (!raw) continue;

        if (raw & 1) {
            d->bar[i] = raw & ~3u;          /* an I/O port number */
            d->bar_is_io[i] = 1;
            continue;
        }

        /*
         * A 64-bit memory BAR is two consecutive registers, and the
         * second one is not a BAR of its own. Reading it as one gives a
         * device with an address somewhere impossible.
         */
        if (((raw >> 1) & 3) == 2) {
            uint32_t hi = pci_read32(d, (uint8_t)(PCI_BAR0 + (i + 1) * 4));

            d->bar[i] = ((uint64_t)hi << 32) | (raw & ~0xFu);
            i++;
        } else {
            d->bar[i] = raw & ~0xFu;
        }
    }
}

static void probe(uint8_t bus, uint8_t slot, uint8_t func)
{
    uint32_t id = cfg_read(bus, slot, func, PCI_VENDOR);
    struct pci_dev *d;
    uint32_t cls;

    /* All ones is what an empty slot reads as, because nothing drives
       the bus. */
    if ((id & 0xFFFF) == 0xFFFF) return;

    if (g_ndevs >= PCI_MAX_DEVICES) {
        kprintf("pci: device table full, stopping\n");
        return;
    }

    d = &g_devs[g_ndevs];
    d->bus    = bus;
    d->slot   = slot;
    d->func   = func;
    d->vendor = (uint16_t)(id & 0xFFFF);
    d->device = (uint16_t)(id >> 16);

    cls = cfg_read(bus, slot, func, PCI_REVISION);
    d->revision   = (uint8_t)(cls & 0xFF);
    d->prog_if    = (uint8_t)((cls >> 8) & 0xFF);
    d->subclass   = (uint8_t)((cls >> 16) & 0xFF);
    d->class_code = (uint8_t)((cls >> 24) & 0xFF);
    d->irq        = (uint8_t)(cfg_read(bus, slot, func, PCI_INT_LINE) & 0xFF);

    read_bars(d);
    g_ndevs++;
}

void pci_init(void)
{
    uint32_t bus;
    uint8_t slot, func;

    g_ndevs = 0;

    for (bus = 0; bus < 256; bus++) {
        for (slot = 0; slot < 32; slot++) {
            uint32_t id = cfg_read((uint8_t)bus, slot, 0, PCI_VENDOR);
            uint8_t header;

            if ((id & 0xFFFF) == 0xFFFF) continue;

            probe((uint8_t)bus, slot, 0);

            /*
             * Only a multi-function device has functions past zero, and
             * probing them on a single-function one reads function zero
             * again - which is how a machine ends up with eight copies
             * of its host bridge.
             */
            header = (uint8_t)(cfg_read((uint8_t)bus, slot, 0,
                                        PCI_HEADER_TYPE) >> 16);
            if (!(header & 0x80)) continue;

            for (func = 1; func < 8; func++)
                probe((uint8_t)bus, slot, func);
        }
    }

    kprintf("pci: %d devices\n", g_ndevs);

    {
        int i;

        for (i = 0; i < g_ndevs; i++) {
            struct pci_dev *d = &g_devs[i];

            uint16_t cmd = pci_read16(d, PCI_COMMAND);
            uint16_t st = pci_read16(d, PCI_STATUS);

            kprintf("pci:   %02x:%02x.%u %04x:%04x class %02x.%02x irq %u%s%s\n",
                    (uint32_t)d->bus, (uint32_t)d->slot, (uint32_t)d->func,
                    (uint32_t)d->vendor, (uint32_t)d->device,
                    (uint32_t)d->class_code, (uint32_t)d->subclass,
                    (uint32_t)d->irq,
                    (cmd & PCI_CMD_INTX_OFF) ? ", interrupt off" : "",
                    (st & PCI_STATUS_INTX) ? ", RAISING ITS LINE" : "");
        }
    }
}

int pci_count(void) { return g_ndevs; }

struct pci_dev *pci_at(int index)
{
    if (index < 0 || index >= g_ndevs) return NULL;
    return &g_devs[index];
}

struct pci_dev *pci_find_class(uint8_t class_code, uint8_t subclass)
{
    int i;

    for (i = 0; i < g_ndevs; i++)
        if (g_devs[i].class_code == class_code &&
            g_devs[i].subclass == subclass)
            return &g_devs[i];
    return NULL;
}

struct pci_dev *pci_find(uint16_t vendor, uint16_t device)
{
    int i;

    for (i = 0; i < g_ndevs; i++)
        if (g_devs[i].vendor == vendor && g_devs[i].device == device)
            return &g_devs[i];
    return NULL;
}

uint8_t pci_find_cap(const struct pci_dev *d, uint8_t id, uint8_t after)
{
    uint8_t off;
    int guard = 0;

    if (!(pci_read16(d, PCI_STATUS) & (1u << 4))) return 0;   /* no list */

    off = (uint8_t)((after ? pci_read8(d, (uint8_t)(after + 1))
                           : pci_read8(d, 0x34)) & 0xFC);
    while (off >= 0x40 && guard++ < 48) {
        if (pci_read8(d, off) == id) return off;
        off = (uint8_t)(pci_read8(d, (uint8_t)(off + 1)) & 0xFC);
    }
    return 0;
}

void pci_irq_claim(struct pci_dev *d)
{
    uint16_t cmd;

    if (!d) return;
    d->irq_used = 1;
    cmd = pci_read16(d, PCI_COMMAND);
    if (cmd & PCI_CMD_INTX_OFF)
        pci_write16(d, PCI_COMMAND, (uint16_t)(cmd & ~PCI_CMD_INTX_OFF));
}

/*
 * A bridge is left alone: its interrupt disable governs only its own
 * interrupts, and a bridge is the one kind of function a mistake here
 * could cost the whole bus behind. So is a function on no line, which
 * cannot be holding one up.
 */
void pci_quiet_unclaimed(void)
{
    int i, quieted = 0, raising = 0;

    for (i = 0; i < g_ndevs; i++) {
        struct pci_dev *d = &g_devs[i];
        uint16_t cmd;

        if (d->irq_used || d->class_code == PCI_CLASS_BRIDGE) continue;
        if (d->irq == 0 || d->irq > 15) continue;
        if (pci_read16(d, PCI_STATUS) & PCI_STATUS_INTX) {
            raising++;
            kprintf("pci: %02x:%02x.%u %04x:%04x was raising irq %u with "
                    "nobody to service it\n", (uint32_t)d->bus,
                    (uint32_t)d->slot, (uint32_t)d->func,
                    (uint32_t)d->vendor, (uint32_t)d->device,
                    (uint32_t)d->irq);
        }
        cmd = pci_read16(d, PCI_COMMAND);
        if (cmd & PCI_CMD_INTX_OFF) continue;
        pci_write16(d, PCI_COMMAND, (uint16_t)(cmd | PCI_CMD_INTX_OFF));
        quieted++;
    }
    kprintf("pci: interrupt output switched off on %d functions no driver "
            "takes interrupts from, %d of them raising their line\n",
            quieted, raising);
}

void pci_report_line(uint8_t irq)
{
    int i, n = 0;

    for (i = 0; i < g_ndevs; i++) {
        struct pci_dev *d = &g_devs[i];

        if (d->irq != irq) continue;
        if (!(pci_read16(d, PCI_STATUS) & PCI_STATUS_INTX)) continue;
        n++;
        kprintf("pci: %02x:%02x.%u %04x:%04x is raising irq %u%s%s\n",
                (uint32_t)d->bus, (uint32_t)d->slot, (uint32_t)d->func,
                (uint32_t)d->vendor, (uint32_t)d->device, (uint32_t)irq,
                d->irq_used ? "" : " and nothing here services it",
                (pci_read16(d, PCI_COMMAND) & PCI_CMD_INTX_OFF)
                    ? " (its output is off)" : "");
    }
    kprintf("pci: irq %u: %d functions raising it, %d handlers, %s at the "
            "PIC\n", (uint32_t)irq, n, irq_handlers(irq),
            irq_masked(irq) ? "MASKED" : "unmasked");
}
