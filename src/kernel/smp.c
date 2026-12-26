/*
 * smp.c - starting the other processors, SMP stage 1, December 2026.
 *
 * "The hardware this has to run on" says there are several cores and
 * that the scheduler should not acquire assumptions that make them
 * impossible; the hardware backlog puts SMP first. This is its first
 * stage, and it is deliberately only that: every processor the firmware
 * lists is brought from reset into long mode on the kernel's own page
 * tables, given the first processor's control state, and left halted
 * with interrupts off. Nothing runs on them; the scheduler, the locks a
 * second runnable processor needs, a TSS per processor and the local
 * APIC timer are later stages. What this one settles is the part that
 * depends on the machine rather than on the kernel - the MADT, the
 * local APIC in either of its modes, and the climb from real mode - and
 * it settles it on every boot of every machine, so that a core which
 * will not start is found long before anything depends on it.
 *
 * The sequence is the one Intel's MultiProcessor Specification and the
 * SDM give, one processor at a time:
 *
 *   INIT, then ten milliseconds;
 *   a startup IPI naming the trampoline's page, and up to a millisecond
 *   for the processor to report in;
 *   a second startup IPI if it has not, and up to two hundred
 *   milliseconds more.
 *
 * The second IPI is what the specification asks for, because a
 * processor may miss the first; a processor that is already running
 * ignores it.
 *
 * **The local APIC is driven in whichever mode the firmware left it.**
 * A machine with more than 255 threads, or with interrupt remapping on,
 * boots with x2APIC already enabled, and there the registers are MSRs
 * and the memory window answers nothing. IA32_APIC_BASE says which.
 * A processor's own id is asked of CPUID rather than of its APIC, so a
 * started processor touches nothing it has not been told about.
 */

#include "smp.h"
#include "acpi.h"
#include "cpu.h"
#include "idt.h"
#include "kalloc.h"
#include "mem.h"
#include "seg.h"
#include "serial.h"
#include "timer.h"

#define SMP_MAX       256
#define AP_STACK      16384

#define APIC_BASE_MSR 0x1B
#define APIC_GLOBAL   (1u << 11)
#define APIC_X2       (1u << 10)

#define LAPIC_ICR_LO  0x300
#define LAPIC_ICR_HI  0x310
#define X2APIC_ICR    0x830

#define ICR_INIT      0x00004500u     /* INIT, level, assert   */
#define ICR_STARTUP   0x00004600u     /* startup, vector below */
#define ICR_PENDING   (1u << 12)

extern const uint8_t smp_tramp_start[], smp_tramp_end[];
extern const uint64_t smp_tramp_cr3, smp_tramp_efer;
extern const uint64_t smp_tramp_stack, smp_tramp_entry;

static uint32_t g_ids[SMP_MAX];
static int      g_listed;
static int      g_started = 1;          /* the first processor */

static volatile uint32_t *g_lapic;
static int      g_disabled;
static int      g_x2;

/* Written by a starting processor, read by the first one. */
static volatile uint32_t g_ap_reported;
static volatile uint32_t g_ap_id;

static uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t)hi << 32 | lo;
}

static void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile ("wrmsr" :: "c"(msr), "a"((uint32_t)v),
                      "d"((uint32_t)(v >> 32)) : "memory");
}

/* This processor's APIC id, from CPUID: leaf 0Bh's 32-bit x2APIC id where
   there is one, else the eight bits leaf 1 has always carried. */
static uint32_t my_apic_id(void)
{
    uint32_t a, b, c, d, max;

    __asm__ volatile ("cpuid" : "=a"(max), "=b"(b), "=c"(c), "=d"(d) : "a"(0));
    if (max >= 0x0B) {
        __asm__ volatile ("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                          : "a"(0x0B), "c"(0));
        if (b) return d;
    }
    __asm__ volatile ("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
    return b >> 24;
}

static void icr_send(uint32_t dest, uint32_t low)
{
    uint32_t t0 = timer_ms();

    __asm__ volatile ("mfence" ::: "memory");
    if (g_x2) {
        wrmsr(X2APIC_ICR, (uint64_t)dest << 32 | low);
        return;
    }
    g_lapic[LAPIC_ICR_HI / 4] = dest << 24;
    g_lapic[LAPIC_ICR_LO / 4] = low;
    while ((g_lapic[LAPIC_ICR_LO / 4] & ICR_PENDING) && timer_ms() - t0 < 10)
        __asm__ volatile ("pause");
}

/* Waits for a starting processor to report, up to `ms`; 1 if it did. */
static int wait_report(uint32_t ms)
{
    uint32_t t0 = timer_ms();

    while (!g_ap_reported) {
        if (timer_ms() - t0 >= ms) return g_ap_reported != 0;
        __asm__ volatile ("pause");
    }
    return 1;
}

static void delay_ms(uint32_t ms)
{
    uint32_t t0 = timer_ms();
    while (timer_ms() - t0 < ms) __asm__ volatile ("pause");
}

/*
 * Where a started processor arrives, on its own stack, out of the
 * trampoline's 64-bit code. Its page tables are the kernel's, but its
 * GDT is the trampoline's and it has no IDT, so a fault before
 * idt_load_ap is a triple fault - which under QEMU resets the whole
 * machine, and is therefore loud.
 */
static void __attribute__((noreturn)) ap_main(void)
{
    gdt_load_ap();
    idt_load_ap();
    cpu_init_ap();
    g_ap_id = my_apic_id();
    __asm__ volatile ("" ::: "memory");
    g_ap_reported = 1;
    for (;;) __asm__ volatile ("cli; hlt");
}

void smp_init(void)
{
    uint64_t lapic = 0, base, low, cr3;
    uint8_t *page;
    uint32_t len = (uint32_t)(smp_tramp_end - smp_tramp_start), me, i;
    int n;

    n = acpi_cpus(g_ids, SMP_MAX, &lapic);
    g_listed = n;
    if (n <= 1) {
        kprintf("smp: %s, so one processor\n",
                n ? "the MADT lists one" : "no MADT");
        g_listed = 1;
        return;
    }
    if (n > SMP_MAX) {
        kprintf("smp: the MADT lists %d processors and %d are kept\n",
                n, SMP_MAX);
        n = g_listed = SMP_MAX;
    }

    if (g_disabled) {
        kprintf("smp: %d processors listed, none started - the boot menu said smp=off\n", n);
        return;
    }

    base = rdmsr(APIC_BASE_MSR);
    if (!(base & APIC_GLOBAL)) {
        kprintf("smp: %d processors listed, but the local APIC is switched off\n", n);
        return;
    }
    g_x2 = (base & APIC_X2) != 0;
    if (!lapic) lapic = base & ~0xFFFull;
    if (!g_x2) {
        if (lapic >= MEM_4GB) {
            kprintf("smp: local APIC at 0x%lx, past the direct map\n", lapic);
            return;
        }
        g_lapic = (volatile uint32_t *)phys_to_virt(lapic);
    }

    low = mem_low_page();
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    if (!low || len > PAGE_SIZE || (cr3 & ~0xFFFull) >= MEM_4GB) {
        kprintf("smp: %d processors listed, but %s\n", n,
                !low ? "there is no free page under 1 MB to start them from"
                     : "the page tables are out of the trampoline's reach");
        return;
    }

    page = (uint8_t *)phys_to_virt(low);
    for (i = 0; i < len; i++) page[i] = smp_tramp_start[i];
#define FIELD(f) ((uint64_t *)(page + ((const uint8_t *)&(f) - smp_tramp_start)))
    *FIELD(smp_tramp_cr3)  = cr3 & ~0xFFFull;
    *FIELD(smp_tramp_efer) = (1u << 8) /* LME */ |
                             (rdmsr(0xC0000080u) & (1u << 11)) /* NXE */;
    cpu_ap_capture();

    me = my_apic_id();
    kprintf("smp: %d processors in the MADT, local APIC %s, this one is %u,"
            " starting from 0x%lx\n", n,
            g_x2 ? "in x2APIC mode" : "at its memory window", me, low);

    for (i = 0; i < (uint32_t)n; i++) {
        uint32_t id = g_ids[i];
        uint8_t *stack;

        if (id == me) continue;
        if (!g_x2 && id > 0xFF) {
            kprintf("smp: processor %u needs x2APIC to be addressed\n", id);
            continue;
        }
        stack = (uint8_t *)kalloc(AP_STACK);
        if (!stack) { kprintf("smp: no stack for processor %u\n", id); break; }

        g_ap_reported = 0;
        g_ap_id = 0xFFFFFFFFu;
        /* A function expects the stack eight bytes off sixteen, as a
           call would have left it. */
        *FIELD(smp_tramp_stack) = (uint64_t)(stack + AP_STACK - 8);
        *FIELD(smp_tramp_entry) = (uint64_t)ap_main;

        icr_send(id, ICR_INIT);
        delay_ms(10);
        icr_send(id, ICR_STARTUP | (uint32_t)(low >> 12));
        if (!wait_report(2)) {
            icr_send(id, ICR_STARTUP | (uint32_t)(low >> 12));
            wait_report(200);
        }
        if (!g_ap_reported) {
            kprintf("smp: processor %u did not start\n", id);
            continue;
        }
        if (g_ap_id != id)
            kprintf("smp: processor %u reported itself as %u\n", id, g_ap_id);
        g_started++;
    }
#undef FIELD

    kprintf("smp: %d of %d processors running, the others halted until"
            " there is work for them\n", g_started, n);
}

void smp_disable(void) { g_disabled = 1; }

int smp_listed(void)  { return g_listed ? g_listed : 1; }
int smp_started(void) { return g_started; }

void smp_selftest(void)
{
    int ok = smp_started() == smp_listed();

    if (g_disabled) {
        kprintf("smp: selftest not run, the boot menu said smp=off\n");
        return;
    }
    kprintf("smp: selftest %s, %d of %d started\n",
            ok ? "OK" : "WRONG", smp_started(), smp_listed());
}
