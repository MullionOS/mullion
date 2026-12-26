/*
 * acpibridge.c - the kernel's half of ACPICA's OS layer, milestone 40.
 *
 * ACPICA, Intel's ACPI reference implementation, lives in src/acpica,
 * byte-identical with its release (see src/acpica/NOTICE.md). What it
 * asks of an operating system is a hundred-odd AcpiOs functions, and
 * those are in src/acpica/glue/osl.c, which sees ACPICA's headers and
 * not the kernel's. This file is the other half: what those functions
 * need from the kernel, through include/acpibridge.h, in plain integer
 * types. See that header for why there are two halves.
 */

#include "acpibridge.h"
#include "acpi.h"
#include "idt.h"
#include "io.h"
#include "kalloc.h"
#include "mem.h"
#include "pci.h"
#include "seg.h"
#include "serial.h"
#include "thread.h"
#include "timer.h"
#include "vm.h"

unsigned long long acb_rsdp_phys(void) { return acpi_rsdp_phys(); }

void *acb_alloc(unsigned long long n) { return kalloc((size_t)n); }
void  acb_free(void *p)     { kfree(p); }

/* Physical memory: the direct map covers what this kernel mapped of RAM
   and everything below 4 GB; a table or register above that is mapped
   uncached by vm_mmio, as a device's BAR is. */
/* No ACPI table is near 16 MB - a DSDT is rarely a megabyte - so a
   longer map is a header read from the wrong place, and refused: ACPICA
   then fails with AE_NO_MEMORY, where checksumming four gigabytes of
   whatever was there hung the boot. */
#define ACB_MAP_MAX (16ull << 20)

void *acb_map(unsigned long long phys, unsigned long long len)
{
    if (len > ACB_MAP_MAX || phys + len < phys) {
        kprintf("acpica: refused to map %lu bytes at 0x%lx\n",
                (unsigned long)len, (unsigned long)phys);
        return 0;
    }
    if (phys + len <= MEM_4GB) return phys_to_virt(phys);
    return vm_mmio(phys, len);
}

/* Three kinds of kernel pointer, three translations - see seg.h. */
unsigned long long acb_virt_to_phys(const void *p)
{
    uint64_t v = (uint64_t)p;

    if (v >= KERNEL_VMA)  return kimage_phys(p);
    if (v >= DIRECT_BASE) return virt_to_phys(p);
    return v;                                   /* the identity map */
}

unsigned long long acb_irq_save(void)              { return irq_save(); }
void     acb_irq_restore(unsigned long long flags) { irq_restore(flags); }

unsigned int acb_port_read(unsigned short port, int bits)
{
    if (bits == 8)  return inb(port);
    if (bits == 16) return inw(port);
    return inl(port);
}

void acb_port_write(unsigned short port, unsigned int v, int bits)
{
    if (bits == 8)       outb(port, (uint8_t)v);
    else if (bits == 16) outw(port, (uint16_t)v);
    else                 outl(port, v);
}

/*
 * Configuration space through the 0xCF8 mechanism pci.c uses, so the
 * first 256 bytes of a function and nothing beyond: a register past that
 * is answered with an error rather than a wrong number. A narrow write is
 * a read of the dword round it, changed and written back.
 */
int acb_pci_read(int bus, int dev, int fn, int reg, int bits, unsigned long long *v)
{
    struct pci_dev d = { 0 };
    uint32_t dw;

    if (reg < 0 || reg + bits / 8 > 256) return -1;
    d.bus = (uint8_t)bus; d.slot = (uint8_t)dev; d.func = (uint8_t)fn;
    dw = pci_read32(&d, (uint8_t)(reg & ~3));
    if (bits == 64) {
        *v = dw | (uint64_t)pci_read32(&d, (uint8_t)((reg & ~3) + 4)) << 32;
        return 0;
    }
    dw >>= (reg & 3) * 8;
    *v = bits == 8 ? (dw & 0xFF) : bits == 16 ? (dw & 0xFFFF) : dw;
    return 0;
}

int acb_pci_write(int bus, int dev, int fn, int reg, int bits, unsigned long long v)
{
    struct pci_dev d = { 0 };
    uint32_t dw, mask;
    int shift = (reg & 3) * 8;

    if (reg < 0 || reg + bits / 8 > 256) return -1;
    d.bus = (uint8_t)bus; d.slot = (uint8_t)dev; d.func = (uint8_t)fn;
    if (bits >= 32) {
        pci_write32(&d, (uint8_t)(reg & ~3), (uint32_t)v);
        if (bits == 64)
            pci_write32(&d, (uint8_t)((reg & ~3) + 4), (uint32_t)(v >> 32));
        return 0;
    }
    mask = (bits == 8 ? 0xFFu : 0xFFFFu) << shift;
    dw = pci_read32(&d, (uint8_t)(reg & ~3));
    dw = (dw & ~mask) | (((uint32_t)v << shift) & mask);
    pci_write32(&d, (uint8_t)(reg & ~3), dw);
    return 0;
}

unsigned long long acb_ms(void) { return timer_ms(); }

/*
 * A busy wait in microseconds - AML's Stall, which the specification
 * caps at a hundred. Against the TSC, whose rate is measured here once
 * against the PIT; until it is, a millisecond's whole ticks.
 */
static uint64_t g_tsc_per_us;

static uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

void acb_stall_us(unsigned int us)
{
    uint64_t t0;

    if (!g_tsc_per_us) {
        uint32_t m0 = timer_ms(), m1;
        uint64_t s0, s1;

        while (timer_ms() == m0) __asm__ volatile ("pause");
        m0 = timer_ms();
        s0 = rdtsc();
        while (timer_ms() - m0 < 10) __asm__ volatile ("pause");
        s1 = rdtsc();
        m1 = timer_ms();
        g_tsc_per_us = (s1 - s0) / ((uint64_t)(m1 - m0) * 1000);
        if (!g_tsc_per_us) g_tsc_per_us = 1;
    }
    t0 = rdtsc();
    while (rdtsc() - t0 < (uint64_t)us * g_tsc_per_us)
        __asm__ volatile ("pause");
}

void acb_sleep_ms(unsigned long long ms)
{
    uint32_t t0;

    if (sched_ready()) { thread_sleep((DWORD)ms); return; }
    t0 = timer_ms();
    while (timer_ms() - t0 < ms) __asm__ volatile ("pause");
}

void acb_yield(void) { if (sched_ready()) thread_yield(); }

unsigned long long acb_thread_id(void)
{
    struct thread *t = thread_current();
    return t ? (uint64_t)t : 1;
}

void acb_print(const char *s) { kprintf("%s", s); }

/* One handler for the SCI, the only interrupt ACPICA installs. */
static unsigned int (*g_sci_fn)(void *);
static void      *g_sci_ctx;
static int        g_sci_irq = -1;

static void sci_entry(struct regs *r)
{
    (void)r;
    if (g_sci_fn) g_sci_fn(g_sci_ctx);
}

int acb_irq_install(unsigned int irq, unsigned int (*fn)(void *), void *ctx)
{
    if (irq > 15 || g_sci_fn) return -1;
    g_sci_fn = fn;
    g_sci_ctx = ctx;
    g_sci_irq = (int)irq;
    irq_install((int)irq, sci_entry);
    irq_unmask((int)irq);
    return 0;
}

void acb_irq_remove(unsigned int irq)
{
    if ((int)irq != g_sci_irq) return;
    irq_mask((int)irq);
    g_sci_fn = 0;
    g_sci_irq = -1;
}
