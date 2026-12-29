/*
 * smp.c - starting the other processors, SMP stage 1, December 2026.
 *
 * "The hardware this has to run on" says there are several cores and
 * that the scheduler should not acquire assumptions that make them
 * impossible; the hardware backlog puts SMP first. This is its first
 * stage, and it is deliberately only that: every processor the firmware
 * lists is brought from reset into long mode on the kernel's own page
 * tables, given the first processor's control state, and left halted.
 * What this one settles is the part that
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

/*
 * **AND SINCE 37.2's FIRST STEP, EACH IS ITS OWN.** A started processor
 * loads a TSS of its own (gdt_ap_tss), whose selector is how cpu_index()
 * tells it from the others; runs on a 64 KB stack of its own, which that
 * TSS names as RSP0; and runs its local APIC timer at 1000 Hz into a
 * tick count of its own, halting between ticks. Nothing is scheduled on
 * it yet - the kernel lock and a scheduler that hands it a process are
 * the next steps, see "37.2, measured first".
 */

#include "smp.h"
#include "addrspace.h"
#include "acpi.h"
#include "cpu.h"
#include "idt.h"
#include "kalloc.h"
#include "klock.h"
#include "thread.h"
#include "syscall.h"
#include "mem.h"
#include "seg.h"
#include "serial.h"
#include "timer.h"

#define SMP_MAX       256
#define AP_STACK      65536           /* the 64 KB every stack here has */
#define AP_TIMER_HZ   1000            /* the first processor's tick rate */

#define APIC_BASE_MSR 0x1B
#define APIC_GLOBAL   (1u << 11)
#define APIC_X2       (1u << 10)

#define LAPIC_ICR_LO  0x300
#define LAPIC_ICR_HI  0x310
#define X2APIC_ICR    0x830

#define LAPIC_TPR     0x080
#define LAPIC_EOI     0x0B0
#define LAPIC_SVR     0x0F0
#define LAPIC_LVT_TMR 0x320
#define LAPIC_TMR_INIT 0x380
#define LAPIC_TMR_CUR 0x390
#define LAPIC_TMR_DIV 0x3E0

#define SVR_ENABLE    (1u << 8)
#define LVT_MASKED    (1u << 16)
#define LVT_PERIODIC  (1u << 17)
#define TMR_DIV_16    0x3u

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
static volatile int      g_ap_index;

/*
 * SMP 37.2: what each processor has of its own, indexed by cpu_index() -
 * nought the first, then the order they started in. Nothing is
 * scheduled on them yet; each runs its own local APIC timer into its own
 * tick count and halts between ticks, which is what says the record,
 * the TSS and the stack are each its own.
 */
struct cpu {
    uint32_t          apic_id;
    uint16_t          tr;             /* its TSS selector               */
    int               seen_index;     /* what cpu_index() said there    */
    uint64_t          stack_top;      /* its ring 0 stack               */
    uint32_t          timer_per_ms;   /* local APIC counts, divide by 16 */
    volatile uint64_t ticks;
    volatile int      timer_running;  /* set once it is programmed      */
    int               joined;         /* in the scheduler (step 3)      */
};

static struct cpu g_cpu[SMP_MAX];

/* TSC counts in a millisecond, measured once on the first processor
   before any other is running. A Sandy Bridge's TSC is invariant, so the
   same rate holds on every core and in every power state. */
static uint64_t g_tsc_per_ms;

static uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/*
 * Fifty milliseconds of the PIT against the TSC, each read next to the
 * other so that a late look at either costs nothing; the window opens
 * at the edge of a tick so it is whole milliseconds long.
 */
static void measure_tsc(void)
{
    uint32_t t0, t1;
    uint64_t s0, s1;

    t0 = timer_ms();
    while (timer_ms() == t0) __asm__ volatile ("pause");
    t0 = timer_ms();
    s0 = rdtsc();
    while (timer_ms() - t0 < 50) __asm__ volatile ("pause");
    s1 = rdtsc();
    t1 = timer_ms();
    g_tsc_per_ms = (s1 - s0) / (t1 - t0);
}

extern void smp_timer_stub(void);
extern void smp_tlb_stub(void);
void smp_tlb_ipi(void);
extern void smp_spurious_stub(void);
void smp_ap_tick(const uint64_t *frame);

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

/* The local APIC's registers, at the memory window or as x2APIC MSRs. */
static uint32_t lapic_read(uint32_t off)
{
    if (g_x2) return (uint32_t)rdmsr(0x800 + (off >> 4));
    return g_lapic[off / 4];
}

static void lapic_write(uint32_t off, uint32_t v)
{
    if (g_x2) { wrmsr(0x800 + (off >> 4), v); return; }
    g_lapic[off / 4] = v;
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
    int me = g_ap_index;           /* read before reporting: the first
                                      processor moves on at the report */
    struct cpu *c = &g_cpu[me];
    uint64_t s0, s1, counted;
    uint32_t left;

    gdt_load_ap();
    gdt_load_tr(c->tr);
    idt_load_ap();
    cpu_init_ap();
    c->seen_index = cpu_index();
    c->apic_id = my_apic_id();
    g_ap_id = c->apic_id;
    __asm__ volatile ("" ::: "memory");
    g_ap_reported = 1;

    /*
     * The local APIC timer runs at a rate only the machine knows. It is
     * measured against this processor's own TSC - five milliseconds of
     * it, at the rate smp_init measured on the first processor - and
     * then runs periodic at that many counts a millisecond. Not against
     * the first processor's timer_ms, which was the first version:
     * under an emulator the first processor's PIT drops ticks while
     * the others keep it off the host's cores, so its millisecond ran
     * long and one processor's timer came out half again too fast. Both
     * clocks here are this processor's, and both keep running if its
     * host thread is paused.
     */
    lapic_write(LAPIC_SVR, SVR_ENABLE | VEC_AP_SPURIOUS);
    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_TMR_DIV, TMR_DIV_16);
    lapic_write(LAPIC_LVT_TMR, LVT_MASKED | VEC_AP_TIMER);
    c->timer_per_ms = 0;
    if (g_tsc_per_ms) {
        lapic_write(LAPIC_TMR_INIT, 0xFFFFFFFFu);
        s0 = rdtsc();
        while (rdtsc() - s0 < 5 * g_tsc_per_ms) __asm__ volatile ("pause");
        left = lapic_read(LAPIC_TMR_CUR);
        s1 = rdtsc();
        counted = 0xFFFFFFFFu - left;
        c->timer_per_ms = (uint32_t)(counted * g_tsc_per_ms / (s1 - s0)
                                     * 1000 / AP_TIMER_HZ);
    }
    if (c->timer_per_ms) {
        lapic_write(LAPIC_LVT_TMR, LVT_PERIODIC | VEC_AP_TIMER);
        lapic_write(LAPIC_TMR_INIT, c->timer_per_ms);
        c->timer_running = 1;
    } else {
        lapic_write(LAPIC_TMR_INIT, 0);
    }

    for (;;) {
        klock_ap_work();

        /*
         * 37.2 step 3: once the scheduler is running this processor
         * joins it, its own loop becoming its idle thread; after that,
         * whenever there is a process it could run, it takes the kernel
         * lock and yields to it. The lock is given back when the
         * scheduler comes back here - and while a process runs at ring 3
         * it is not held at all.
         */
        if (!c->joined && sched_ready()) {
            syscall_init_ap();
            klock_take();
            c->joined = sched_ap_enter(me, c->stack_top);
            klock_give();
        }
        if (c->joined && sched_ap_has_work(me)) {
            klock_take();
            thread_yield();
            klock_give();
        }
        __asm__ volatile ("sti; hlt" ::: "memory");
    }
}

/* Another processor's timer, from smp_timer_stub, which hands over the
   interrupt frame from its RIP. */
void smp_ap_tick(const uint64_t *frame)
{
    int me = cpu_index();

    if (me > 0 && me < SMP_MAX) {
        g_cpu[me].ticks++;
        cpuload_tick(me, frame);
    }
    lapic_write(LAPIC_EOI, 0);
}

static volatile uint32_t g_load_total[SMP_MAX], g_load_idle[SMP_MAX];

void cpuload_tick(int cpu, const uint64_t *frame)
{
    int idle = 0;

    if (cpu < 0 || cpu >= SMP_MAX) return;
    /* only at ring 0, where the code is the kernel's and readable */
    if (frame && !(frame[1] & 3) && frame[0] >= KERNEL_VMA)
        idle = *(const volatile uint8_t *)(frame[0] - 1) == 0xF4;
    g_load_total[cpu]++;
    if (idle) g_load_idle[cpu]++;
}

int cpuload_read(int cpu, uint32_t *total, uint32_t *idle)
{
    if (cpu < 0 || cpu >= SMP_MAX || cpu >= (g_started ? g_started : 1))
        return 0;
    *total = g_load_total[cpu];
    *idle = g_load_idle[cpu];
    return 1;
}

/* ------------------------------------------------------------------ */

/*
 * SMP 37.2 step 4: the TLB shootdown. A request is a generation number;
 * a processor answers one by flushing its TLB - CR3 written back, which
 * drops every translation that is not global and the paging-structure
 * caches with them - and recording the generation it has seen. The
 * initiator holds the kernel lock, so there is one request at a time,
 * and it waits for every processor it asked, by IPI, at vector EEh.
 *
 * Who is asked: every other processor with that address space loaded,
 * read under the same lock every CR3 change is made under, so the set
 * cannot change while it waits. A processor that has it loaded and is
 * spinning for the lock with its interrupts off answers from the spin
 * (tlb_service in klock.c); one halted or at ring 3 answers the IPI.
 */
static volatile uint32_t g_tlb_gen;
static volatile uint32_t g_tlb_seen[SMP_MAX];
static uint32_t          g_tlb_rounds, g_tlb_asked, g_tlb_late;

void tlb_service(void)
{
    int me = cpu_index();
    uint32_t gen = g_tlb_gen;
    uint64_t cr3;

    if (me < 0 || me >= SMP_MAX || g_tlb_seen[me] == gen) return;
    __asm__ volatile ("mov %%cr3, %0; mov %0, %%cr3" : "=r"(cr3) :: "memory");
    __asm__ volatile ("" ::: "memory");
    g_tlb_seen[me] = gen;
}

/*
 * MSI-X's half, December 2026 (msi.c): the first processor's APIC id, to
 * address a device's messages to, with its local APIC reachable and
 * software-enabled - which smp_init does only when there are other
 * processors to start and SMP is on, and a message has to arrive on a
 * one-core machine or under smp=off too. 0 on success, -1 when there is
 * no local APIC this can use: switched off, past the direct map, or an
 * id past the eight bits an MSI address carries.
 *
 * An APIC that was software-disabled has every LVT entry masked, and
 * enabling it leaves them so - so LINT0 is made ExtINT, the 8259's
 * route in virtual-wire mode, and LINT1 NMI, as a BIOS sets them.
 */
#define LAPIC_LINT0   0x350
#define LAPIC_LINT1   0x360

int smp_msi_target(uint32_t *apic_id)
{
    uint64_t base = rdmsr(APIC_BASE_MSR);
    uint32_t id, svr;

    if (!(base & APIC_GLOBAL)) return -1;
    if (!g_lapic && !g_x2) {
        uint64_t phys = base & ~0xFFFull;

        if (base & APIC_X2) g_x2 = 1;
        else if (phys >= MEM_4GB) return -1;
        else g_lapic = (volatile uint32_t *)phys_to_virt(phys);
    }
    id = my_apic_id();
    if (id > 0xFF) return -1;
    svr = lapic_read(LAPIC_SVR);
    if (!(svr & SVR_ENABLE)) {
        lapic_write(LAPIC_SVR, SVR_ENABLE | VEC_AP_SPURIOUS);
        lapic_write(LAPIC_LINT0, 0x700);
        lapic_write(LAPIC_LINT1, 0x400);
        kprintf("smp: the first processor's local APIC switched on for "
                "MSI-X, the 8259 kept on LINT0\n");
    }
    *apic_id = id;
    return 0;
}

void smp_lapic_eoi(void)
{
    lapic_write(LAPIC_EOI, 0);
}

/* Raise VEC on this processor, as a device's message would: msi.c's boot
   check, through the ICR's self shorthand. */
void smp_self_ipi(uint32_t vec)
{
    __asm__ volatile ("mfence" ::: "memory");
    if (g_x2) { wrmsr(0x83F, vec & 0xFF); return; }   /* SELF IPI */
    lapic_write(LAPIC_ICR_HI, 0);
    lapic_write(LAPIC_ICR_LO, (1u << 18) | (vec & 0xFF));
}

/* From smp_tlb_stub. */
void smp_tlb_ipi(void)
{
    tlb_service();
    lapic_write(LAPIC_EOI, 0);
}

void tlb_shootdown(struct addrspace *as)
{
    int me = cpu_index(), k, asked = 0;
    uint8_t want[SMP_MAX];
    uint32_t gen;
    uint64_t s0;

    if (g_started <= 1 || !as || me < 0) return;

    for (k = 0; k < g_started; k++) {
        want[k] = k != me && as_loaded_on(k) == as;
        asked += want[k];
    }
    if (!asked) return;

    gen = ++g_tlb_gen;
    __asm__ volatile ("mfence" ::: "memory");
    for (k = 0; k < g_started; k++)
        if (want[k]) icr_send(g_cpu[k].apic_id, 0x4000u | VEC_TLB);
    g_tlb_rounds++;
    g_tlb_asked += (uint32_t)asked;

    /* A hundred milliseconds of this processor's TSC, rather than
       timer_ms: the first processor's clock may be one of those
       waiting. A processor that has not answered by then is named, and
       the change goes on - a hang here would take the machine. */
    s0 = rdtsc();
    for (k = 0; k < g_started; k++) {
        if (!want[k]) continue;
        while (g_tlb_seen[k] != gen) {
            if (g_tsc_per_ms && rdtsc() - s0 > 100 * g_tsc_per_ms) {
                kprintf("tlb: WRONG, processor %d did not answer shootdown"
                        " %u\n", k, gen);
                g_tlb_late++;
                break;
            }
            __asm__ volatile ("pause" ::: "memory");
        }
    }
}

void smp_tlb_report(void)
{
    if (g_started <= 1) return;
    kprintf("tlb: %u shootdowns, %u processors asked, %u late%s\n",
            g_tlb_rounds, g_tlb_asked, g_tlb_late,
            g_tlb_late ? " - WRONG" : "");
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

    measure_tsc();
    idt_set_handler(VEC_AP_TIMER, smp_timer_stub);
    idt_set_handler(VEC_AP_SPURIOUS, smp_spurious_stub);
    idt_set_handler(VEC_TLB, smp_tlb_stub);

    page = (uint8_t *)phys_to_virt(low);
    for (i = 0; i < len; i++) page[i] = smp_tramp_start[i];
#define FIELD(f) ((uint64_t *)(page + ((const uint8_t *)&(f) - smp_tramp_start)))
    *FIELD(smp_tramp_cr3)  = cr3 & ~0xFFFull;
    *FIELD(smp_tramp_efer) = (1u << 8) /* LME */ |
                             (rdmsr(0xC0000080u) & (1u << 11)) /* NXE */;
    cpu_ap_capture();

    me = my_apic_id();
    g_cpu[0].apic_id = me;
    kprintf("smp: %d processors in the MADT, local APIC %s, this one is %u,"
            " starting from 0x%lx; the TSC counts %lu a millisecond\n", n,
            g_x2 ? "in x2APIC mode" : "at its memory window", me, low,
            g_tsc_per_ms);

    for (i = 0; i < (uint32_t)n; i++) {
        uint32_t id = g_ids[i];
        uint64_t phys;
        uint8_t *stack;
        int k = g_started;

        if (id == me) continue;
        if (!g_x2 && id > 0xFF) {
            kprintf("smp: processor %u needs x2APIC to be addressed\n", id);
            continue;
        }
        phys = phys_alloc(AP_STACK / PAGE_SIZE, MEM_4GB);
        if (!phys) { kprintf("smp: no stack for processor %u\n", id); break; }
        stack = (uint8_t *)phys_to_virt(phys);
        g_cpu[k].stack_top = (uint64_t)(stack + AP_STACK);
        g_cpu[k].seen_index = -1;
        g_cpu[k].tr = gdt_ap_tss(k, g_cpu[k].stack_top);
        if (!g_cpu[k].tr) {
            kprintf("smp: no TSS slot for processor %u\n", id);
            phys_free(phys, AP_STACK / PAGE_SIZE);
            break;
        }
        g_ap_index = k;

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
            /* Its stack and TSS slot are left to it: a processor that
               started late would otherwise be running on freed memory. */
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

/*
 * For a self-test boot: every listed processor started - and, as of
 * 37.2, every started one its own. Over a hundred milliseconds of the
 * first processor's clock each counts between 80 and 120 ticks of its
 * own timer - a hundred is right; a timer set against the first
 * processor's clock rather than its own TSC once counted 65 - its
 * task register named itself when it read it, and its TSS's ring 0
 * stack is the stack it was given. The first processor's cpu_index() is
 * nought.
 */
void smp_selftest(void)
{
    uint64_t before[SMP_MAX];
    uint64_t lo = ~0ull, hi = 0;
    int ok = smp_started() == smp_listed(), k, bad = 0;
    uint32_t t0;

    if (g_disabled) {
        kprintf("smp: selftest not run, the boot menu said smp=off\n");
        return;
    }
    if (cpu_index() != 0) {
        kprintf("smp: the first processor's task register names processor %d\n",
                cpu_index());
        bad++;
    }
    /* Each calibrates for twenty milliseconds after it reports, so the
       last one started may still be at it: wait for every timer to be
       running before counting, or the count measures the calibration. */
    t0 = timer_ms();
    for (k = 1; k < g_started; k++)
        while (!g_cpu[k].timer_running && timer_ms() - t0 < 200)
            __asm__ volatile ("pause");
    for (k = 1; k < g_started; k++) before[k] = g_cpu[k].ticks;
    t0 = timer_ms();
    while (timer_ms() - t0 < 100) __asm__ volatile ("pause");
    for (k = 1; k < g_started; k++) {
        struct cpu *c = &g_cpu[k];
        uint64_t d = c->ticks - before[k];

        if (d < lo) lo = d;
        if (d > hi) hi = d;
        if (d < 80 || d > 120 || c->seen_index != k ||
            gdt_tss_rsp0(k) != c->stack_top) {
            kprintf("smp: processor %d (APIC %u): %lu ticks in 100 ms at"
                    " %u counts a tick, task register says %d, TSS stack"
                    " %s\n", k, c->apic_id, d, c->timer_per_ms, c->seen_index,
                    gdt_tss_rsp0(k) == c->stack_top ? "its own" : "WRONG");
            bad++;
        }
    }
    if (bad) ok = 0;
    if (g_started > 1)
        kprintf("smp: selftest %s, %d of %d started, %s;"
                " %lu to %lu ticks in 100 ms\n", ok ? "OK" : "WRONG",
                smp_started(), smp_listed(),
                bad ? "not each its own" : "each its own", lo, hi);
    else
        kprintf("smp: selftest %s, %d of %d started\n",
                ok ? "OK" : "WRONG", smp_started(), smp_listed());
}
