/*
 * msi.c - MSI-X, December 2026. See include/msi.h.
 *
 * A device with MSI-X carries a table in one of its memory BARs: per
 * entry a 64-bit message address, a 32-bit data word and a vector
 * control word whose bit 0 masks it. The address 0xFEE00000 with an APIC
 * id at bits 12 to 19 is the local APIC's, and the data's low byte the
 * vector raised there - fixed delivery, edge, physical destination. The
 * capability's message control word switches the whole thing on (bit 15)
 * and masks every entry at once (bit 14); with it on, the device's
 * legacy line is never raised, and the command register's interrupt
 * disable keeps it so.
 *
 * Written from the PCI Local Bus Specification's MSI-X chapter and the
 * Intel SDM's description of a message's address and data.
 */

#include "msi.h"
#include "idt.h"
#include "smp.h"
#include "mem.h"
#include "vm.h"
#include "serial.h"

#define CAP_MSIX        0x11
#define MC_ENABLE       0x8000u
#define MC_FMASK        0x4000u
#define CMD_INTX_OFF    0x0400u

extern uint64_t msi_stubs[MSI_VECTORS];

static struct msi_vec {
    void (*fn)(void *);
    void *arg;
    const struct pci_dev *dev;
    uint32_t count;
} g_vec[MSI_VECTORS];

static int g_stubs;                 /* the gates installed */
static int g_off;                   /* msi=off */

void msi_disable(void)
{
    g_off = 1;
}

static uint8_t cap_of(const struct pci_dev *d)
{
    return pci_find_cap(d, CAP_MSIX, 0);
}

int msix_count(const struct pci_dev *d)
{
    uint8_t c = cap_of(d);

    return c ? (int)(pci_read16(d, (uint8_t)(c + 2)) & 0x7FF) + 1 : 0;
}

/* The table, mapped: NULL if its BAR is not one this can reach. */
static volatile uint32_t *table_of(const struct pci_dev *d, int entries)
{
    uint8_t c = cap_of(d);
    uint32_t t, bir, off;
    uint64_t phys;

    if (!c) return NULL;
    t = pci_read32(d, (uint8_t)(c + 4));
    bir = t & 7;
    off = t & ~7u;
    if (bir > 5 || d->bar_is_io[bir] || !d->bar[bir]) return NULL;
    phys = d->bar[bir] + off;
    if (phys + (uint64_t)entries * 16 <= MEM_4GB)
        return (volatile uint32_t *)phys_to_virt(phys);
    return (volatile uint32_t *)vm_mmio(phys, (uint64_t)entries * 16);
}

int msix_setup(struct pci_dev *d, int entry, void (*fn)(void *), void *arg)
{
    uint8_t c = cap_of(d);
    int n = msix_count(d), v, i;
    uint32_t apic;
    uint16_t mc, cmd;
    volatile uint32_t *tab, *e;

    if (g_off || !c || entry < 0 || entry >= n || !fn) return -1;
    if (smp_msi_target(&apic) != 0) {
        kprintf("msi: no local APIC to send messages to\n");
        return -1;
    }
    tab = table_of(d, n);
    if (!tab) {
        kprintf("msi: %02x:%02x.%u's MSI-X table is out of reach\n",
                d->bus, d->slot, d->func);
        return -1;
    }
    for (v = 0; v < MSI_VECTORS && g_vec[v].fn; v++) ;
    if (v == MSI_VECTORS) {
        kprintf("msi: all %d vectors are taken\n", MSI_VECTORS);
        return -1;
    }
    if (!g_stubs) {
        for (i = 0; i < MSI_VECTORS; i++)
            idt_set_handler(VEC_MSI_BASE + i, (void (*)(void))msi_stubs[i]);
        g_stubs = 1;
    }
    g_vec[v].fn = fn;
    g_vec[v].arg = arg;
    g_vec[v].dev = d;
    g_vec[v].count = 0;

    /* The entry masked while it is written, then opened. */
    e = tab + entry * 4;
    e[3] |= 1u;
    e[0] = 0xFEE00000u | (apic << 12);
    e[1] = 0;
    e[2] = (uint32_t)(VEC_MSI_BASE + v);
    __asm__ volatile ("" ::: "memory");
    e[3] &= ~1u;

    mc = pci_read16(d, (uint8_t)(c + 2));
    if (!(mc & MC_ENABLE) || (mc & MC_FMASK)) {
        /* The first entry: every other one masked, then MSI-X on. */
        for (i = 0; i < n; i++) if (i != entry) tab[i * 4 + 3] |= 1u;
        cmd = pci_read16(d, 0x04);
        pci_write16(d, 0x04, (uint16_t)(cmd | CMD_INTX_OFF));
        pci_write16(d, (uint8_t)(c + 2),
                    (uint16_t)((mc | MC_ENABLE) & ~MC_FMASK));
        kprintf("msi: %02x:%02x.%u on MSI-X, %d entries, to APIC %u\n",
                d->bus, d->slot, d->func, n, apic);
    }
    kprintf("msi: %02x:%02x.%u entry %d is vector 0x%x\n", d->bus, d->slot,
            d->func, entry, VEC_MSI_BASE + v);
    return v;
}

void msix_release(struct pci_dev *d)
{
    uint8_t c = cap_of(d);
    int n = msix_count(d), i;
    volatile uint32_t *tab;

    if (!c) return;
    tab = table_of(d, n);
    if (tab) for (i = 0; i < n; i++) tab[i * 4 + 3] |= 1u;
    pci_write16(d, (uint8_t)(c + 2),
                (uint16_t)(pci_read16(d, (uint8_t)(c + 2)) & ~MC_ENABLE));
    for (i = 0; i < MSI_VECTORS; i++)
        if (g_vec[i].dev == d) g_vec[i].fn = 0, g_vec[i].dev = 0;
}

int msi_dispatch(uint64_t vector)
{
    int v = (int)(vector - VEC_MSI_BASE);

    if (v < 0 || v >= MSI_VECTORS) return 0;
    g_vec[v].count++;
    if (g_vec[v].fn) g_vec[v].fn(g_vec[v].arg);
    smp_lapic_eoi();
    return 1;
}

/* ---- the boot check ------------------------------------------------- */

static volatile int g_hits;

static void count_hit(void *arg)
{
    g_hits += (int)(unsigned long)arg;
}

/*
 * A vector raised by the local APIC on itself goes the way a device's
 * message goes once it has arrived: the stub, isr_common, the dispatch
 * to its handler and the acknowledgement - which, if it were missing,
 * would leave the vector in service and the second raise undelivered.
 * Whether a device's table entry reaches the APIC is the device's half,
 * which virtio-net's traffic checks.
 */
void msi_selftest(void)
{
    uint32_t apic;
    int v, ok = 0, i;

    if (smp_msi_target(&apic) != 0) {
        kprintf("msi: selftest skipped, no local APIC to use\n");
        return;
    }
    for (v = 0; v < MSI_VECTORS && g_vec[v].fn; v++) ;
    if (v == MSI_VECTORS) {
        kprintf("msi: selftest skipped, no vector free\n");
        return;
    }
    if (!g_stubs) {
        for (i = 0; i < MSI_VECTORS; i++)
            idt_set_handler(VEC_MSI_BASE + i, (void (*)(void))msi_stubs[i]);
        g_stubs = 1;
    }
    g_vec[v].fn = count_hit;
    g_vec[v].arg = (void *)1;
    g_hits = 0;

    for (i = 0; i < 3; i++) {
        int spin;

        smp_self_ipi((uint32_t)(VEC_MSI_BASE + v));
        for (spin = 0; spin < 1000000 && g_hits <= i; spin++)
            __asm__ volatile ("pause");
    }
    if (g_hits >= 1) ok |= 1;              /* delivered and dispatched */
    if (g_hits == 3) ok |= 2;              /* acknowledged each time */
    if (g_vec[v].count == 3) ok |= 4;      /* counted by vector */
    g_vec[v].fn = 0;
    g_vec[v].count = 0;
    kprintf("msi: selftest %s, %d of 7 (%d of 3 delivered, vector 0x%x, "
            "APIC %u)\n", ok == 7 ? "OK" : "WRONG", ok, g_hits,
            VEC_MSI_BASE + v, apic);
}
