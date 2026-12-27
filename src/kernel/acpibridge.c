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
#include "power.h"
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

static volatile uint64_t g_sci_count;
static int g_sci_chained;
static int g_sci_want_level = 1;

void acb_sci_trigger(int level) { g_sci_want_level = level; }

/* The SCI is level-triggered and may share its line with a PCI device,
   so this is one handler in the line's chain - ACPICA's answers whether
   the interrupt was its own, and clearing the status bits is what lowers
   the line. */
static void sci_entry(struct regs *r)
{
    (void)r;
    if (!g_sci_fn) return;
    g_sci_count++;
    g_sci_fn(g_sci_ctx);
}

int acb_irq_install(unsigned int irq, unsigned int (*fn)(void *), void *ctx)
{
    uint16_t elcr;

    if (irq > 15 || g_sci_fn) return -1;
    if (g_sci_chained && (int)irq != g_sci_irq) return -1;
    g_sci_fn = fn;
    g_sci_ctx = ctx;
    g_sci_irq = (int)irq;
    if (!g_sci_chained) irq_install((int)irq, sci_entry);
    g_sci_chained = 1;

    /* The SCI is level-triggered and shareable, and firmware need not
       have told the PIC so: QEMU's leaves irq 9 edge. On an edge line
       two events that overlap keep it high, there is no second edge,
       and no SCI ever comes again. The ELCR's two bytes are a bit per
       line; 0, 1, 2, 8 and 13 are the board's own and stay edge. */
    elcr = (uint16_t)(inb(0x4D0) | (inb(0x4D1) << 8));
    if (irq != 0 && irq != 1 && irq != 2 && irq != 8 && irq != 13) {
        if (g_sci_want_level) elcr |= (uint16_t)(1u << irq);
        else                  elcr &= (uint16_t)~(1u << irq);
        outb(0x4D0, (uint8_t)elcr);
        outb(0x4D1, (uint8_t)(elcr >> 8));
    }
    irq_unmask((int)irq);
    kprintf("acpica: SCI on irq %u, %s-triggered\n", irq,
            acb_sci_level() ? "level" : "edge");
    return 0;
}

int acb_sci_level(void)
{
    uint16_t elcr;

    if (g_sci_irq < 0) return 0;
    elcr = (uint16_t)(inb(0x4D0) | (inb(0x4D1) << 8));
    return (elcr >> g_sci_irq) & 1;
}

unsigned long long acb_sci_count(void) { return g_sci_count; }
int acb_sci_irq(void) { return g_sci_fn ? g_sci_irq : -1; }

/* Presses not yet asked for. Set from the SCI, taken by Program Manager's
   timer - the way errrep.c and update.c hand it a sentence - because a
   dialog cannot be put up from an interrupt. */
static volatile int g_power_presses;

void acb_power_button(void) { g_power_presses++; }

/* The battery, the AC adapter and the lid, as the ACPICA side last read
   them. The warning is an edge: down to critical on battery raises it,
   and only AC or a better level arms it again. */
static struct power_status g_power = { 0, -1, 0, -1, 0, POWER_HIGH, -1, 0, 0 };
static volatile int        g_power_warn;
static int                 g_power_armed = 1;

void power_get(struct power_status *st)
{
    uint64_t fl = irq_save();

    *st = g_power;
    irq_restore(fl);
}

void power_report(const struct power_status *st)
{
    uint64_t fl = irq_save();
    unsigned le = g_power.lid_events;      /* counted here, below */

    g_power = *st;
    g_power.lid_events = le;
    if (st->ac == 1 || st->level != POWER_CRITICAL) {
        g_power_armed = 1;
    } else if (st->batteries && g_power_armed) {
        g_power_armed = 0;
        g_power_warn = 1;
        kprintf("power: battery critical at %d per cent, on battery\n",
                st->percent);
    }
    irq_restore(fl);
}

void power_lid_event(int open)
{
    uint64_t fl = irq_save();

    g_power.lid = open;
    g_power.lid_events++;
    irq_restore(fl);
    kprintf("power: the lid %s\n", open ? "opened" : "closed");
}

DWORD W16PowerStatus(void)
{
    struct power_status st;
    DWORD hi = 0;

    power_get(&st);
    if (st.acpi)          hi |= 1u << 0;
    if (st.ac >= 0)       hi |= 1u << 1;
    if (st.ac == 1)       hi |= 1u << 2;
    if (st.batteries)     hi |= 1u << 3;
    if (st.charging)      hi |= 1u << 4;
    hi |= (DWORD)(st.level & 3) << 5;
    if (st.lid >= 0)      hi |= 1u << 7;
    if (st.lid == 1)      hi |= 1u << 8;
    return (hi << 16) | (st.percent < 0 ? 0xFFFFu : (DWORD)st.percent);
}

int power_take_warning(void)
{
    uint64_t fl = irq_save();
    int w = g_power_warn;

    g_power_warn = 0;
    irq_restore(fl);
    return w;
}

int acpi_power_button_take(void)
{
    uint64_t fl = irq_save();
    int n = g_power_presses;

    g_power_presses = 0;
    irq_restore(fl);
    return n;
}

/* The worker: a ring of calls, filled from the SCI as well as from
   threads, and one kernel thread emptying it. The wake flag is cleared
   and the thread blocked in one critical section - thread_block_unless -
   so a call queued between "the ring is empty" and "block" is not lost. */
#define DEFER_MAX 64

static struct { void (*fn)(void *); void *ctx; } g_defer[DEFER_MAX];
static unsigned          g_defer_head, g_defer_tail;
static volatile int      g_defer_wake, g_defer_busy;
static struct thread    *g_worker;
static void            (*g_every_fn)(void *);
static uint32_t          g_every_ms, g_every_next;

void acb_worker_every(void (*fn)(void *), unsigned int ms)
{
    g_every_ms = ms;
    g_every_next = timer_ms() + ms;
    g_every_fn = fn;
}

static void worker_main(void *arg)
{
    (void)arg;
    for (;;) {
        if (g_every_fn && (int32_t)(timer_ms() - g_every_next) >= 0) {
            g_every_next = timer_ms() + g_every_ms;
            g_defer_busy = 1;
            g_every_fn(0);
            g_defer_busy = 0;
        }
        void (*fn)(void *) = 0;
        void *ctx = 0;
        uint64_t fl = irq_save();

        if (g_defer_head != g_defer_tail) {
            fn  = g_defer[g_defer_tail % DEFER_MAX].fn;
            ctx = g_defer[g_defer_tail % DEFER_MAX].ctx;
            g_defer_tail++;
            g_defer_busy = 1;
        } else {
            g_defer_busy = 0;
            g_defer_wake = 0;
        }
        irq_restore(fl);
        if (fn) fn(ctx);
        else if (g_every_fn) thread_block_until(&g_defer_wake, g_every_next);
        else    thread_block_unless(&g_defer_wake);
    }
}

int acb_worker_start(void)
{
    if (g_worker) return 0;
    if (!sched_ready()) return -1;
    g_worker = thread_create("acpi", worker_main, NULL, 65536);
    return g_worker ? 0 : -1;
}

int acb_defer(void (*fn)(void *), void *ctx)
{
    uint64_t fl;

    if (!g_worker) { fn(ctx); return 0; }      /* before the scheduler */
    fl = irq_save();
    if (g_defer_head - g_defer_tail >= DEFER_MAX) {
        irq_restore(fl);
        return -1;
    }
    g_defer[g_defer_head % DEFER_MAX].fn  = fn;
    g_defer[g_defer_head % DEFER_MAX].ctx = ctx;
    g_defer_head++;
    g_defer_wake = 1;
    irq_restore(fl);
    thread_unblock(g_worker);
    return 0;
}

/* Bounded: deferred work that never finishes - AML in a loop, a worker
   that was never woken - says so and lets the caller go on, rather than
   hanging whatever was waiting for it. */
void acb_defer_wait(void)
{
    uint32_t t0 = timer_ms();

    while (g_worker && (g_defer_head != g_defer_tail || g_defer_busy)) {
        if (thread_current() == g_worker) return;   /* never wait on self */
        if (timer_ms() - t0 > 5000) {
            kprintf("acpica: deferred work WRONG, still not done after"
                    " 5 s, %u queued\n", g_defer_head - g_defer_tail);
            return;
        }
        thread_sleep(1);
    }
}

unsigned long long acb_worker_id(void) { return (uint64_t)g_worker; }

void acb_irq_remove(unsigned int irq)
{
    if ((int)irq != g_sci_irq) return;
    irq_mask((int)irq);
    g_sci_fn = 0;
    g_sci_irq = -1;
}
