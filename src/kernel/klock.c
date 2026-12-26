/*
 * klock.c - the kernel lock, SMP 37.2 step 2, December 2026.
 *
 * "37.2, measured first" found the kernel keeping itself apart by
 * turning interrupts off - 105 places - which on one processor excludes
 * everything and on two excludes nothing. Its answer is ONE lock round
 * the kernel, FreeBSD's Giant and Linux's big kernel lock: whatever runs
 * kernel code holds it, on whichever processor, so kernel code on any
 * processor interleaves exactly as it does on one and those 105 places
 * keep meaning what they mean. What runs in parallel is ring 3.
 *
 * **It is held by a processor, recursively, and each thread carries its
 * own depth.** A thread is created at depth one - it starts in kernel
 * code - and the scheduler hands the processor's depth to the incoming
 * thread at every switch (klock_switch). The idle thread gives its one
 * back before it halts, so an idle processor holds nothing; an interrupt
 * that wakes it takes the lock on the way in.
 *
 * **Who takes it on the way in, and who does not.**
 *
 *   - An interrupt or fault from ring 0 takes it, recursively: on the
 *     first processor that is the common case of kernel code being
 *     interrupted while it holds it already.
 *   - An entry from a 64-bit process - a system call, an interrupt or a
 *     fault at CS SEL_UCODE - takes it from nothing, and the way back
 *     out gives it back to nothing. That is what lets a process at ring
 *     3 run beside kernel code on another processor.
 *   - An entry from Win16, DOS or Win32 code does NOT, because the
 *     kernel thread that entered that code holds the lock all the while
 *     the code runs. Those boundaries unwind frames rather than return
 *     through them - isr49, a fault ending a task, the extender's leave
 *     - and a lock taken on the way in would never be given back. They
 *     are the first processor's for good anyway: their state is plain
 *     globals in isr.S.
 *
 * So the first processor's desktop serialises with a process's system
 * calls, and a Win16 program computing holds the lock while it does.
 * That is the measured cost of not touching the 16-bit boundary, and it
 * is where to look first if the lock is measured to be held too long.
 *
 * **Spinning, never sleeping.** A processor that wants the lock waits
 * for it with its interrupts as they were, so the first processor goes
 * on taking its devices' interrupts while it waits - each of which takes
 * the lock itself and waits behind the same holder.
 */

#include "klock.h"
#include "idt.h"
#include "io.h"
#include "seg.h"
#include "serial.h"
#include "smp.h"
#include "timer.h"
#include "thread.h"

#define KL_CPUS    256

static volatile int g_owner = -1;           /* cpu_index() of the holder */
static int          g_depth[KL_CPUS];       /* each processor's depth    */

/* What the report says: how often, and how often out of step. */
static volatile uint32_t g_user_entries;
static volatile uint32_t g_bad_user;        /* held on entry from user  */
static volatile uint32_t g_bad_give;        /* given when not held      */
static volatile uint32_t g_bad_touser;      /* first entry not at one   */
static volatile uint32_t g_contended;       /* takes that had to wait   */
static volatile uint32_t g_user_on[KL_CPUS];/* user entries per processor */

static int me(void)
{
    int c = cpu_index();
    return (c < 0 || c >= KL_CPUS) ? 0 : c;
}

/*
 * The one place the lock changes hands. Interrupts are off for the
 * compare-and-swap and the depth, and back as they were between tries,
 * so a processor waiting goes on taking interrupts.
 */
static void take_as(int c)
{
    uint64_t fl;
    int waited = 0;

    for (;;) {
        fl = irq_save();
        if (g_owner == c) { g_depth[c]++; irq_restore(fl); break; }
        if (__sync_bool_compare_and_swap(&g_owner, -1, c)) {
            g_depth[c] = 1;
            irq_restore(fl);
            break;
        }
        irq_restore(fl);
        waited = 1;
        tlb_service();
        __asm__ volatile ("pause" ::: "memory");
    }
    if (waited) g_contended++;
}

static void give_as(int c)
{
    uint64_t fl = irq_save();

    if (g_owner != c || g_depth[c] <= 0) {
        g_bad_give++;
    } else if (--g_depth[c] == 0) {
        __atomic_store_n(&g_owner, -1, __ATOMIC_RELEASE);
    }
    irq_restore(fl);
}

void klock_init(void)
{
    g_owner = me();
    g_depth[g_owner] = 1;
    kprintf("klock: the kernel lock, held by processor %d\n", g_owner);
}

void klock_take(void) { take_as(me()); }
void klock_give(void) { give_as(me()); }

int klock_switch(int next_depth)
{
    int c = me();
    int old = g_depth[c];

    if (next_depth <= 0) {
        if (g_owner == c) {
            g_depth[c] = 0;
            __atomic_store_n(&g_owner, -1, __ATOMIC_RELEASE);
        }
        return old;
    }
    if (g_owner != c) {
        while (!__sync_bool_compare_and_swap(&g_owner, -1, c)) {
            tlb_service();
            __asm__ volatile ("pause" ::: "memory");
        }
    }
    g_depth[c] = next_depth;
    return old;
}

int klock_isr_enter(const struct regs *r)
{
    if (r->cs == SEL_UCODE) {
        g_user_entries++;
        g_user_on[me()]++;
        if (g_owner == me()) g_bad_user++;
        take_as(me());
        sched_kill_check();
        return 1;
    }
    if ((r->cs & 3) == 0) { take_as(me()); return 1; }
    return 0;
}

void klock_isr_exit(int taken)
{
    if (taken) give_as(me());
}

void klock_syscall_enter(void)
{
    g_user_entries++;
    g_user_on[me()]++;
    if (g_owner == me()) g_bad_user++;
    take_as(me());
    sched_kill_check();
}

void klock_syscall_exit(void)
{
    give_as(me());
}

void klock_to_user(void)
{
    int c = me();

    if (g_owner != c || g_depth[c] != 1) g_bad_touser++;
    give_as(c);
}

/* ------------------------------------------------------------------ */

/*
 * The boot check's exclusion half: every processor increments one
 * counter a few thousand times with the lock and another without it,
 * each read and its write a window of pauses apart. With the lock the
 * count is exact; without it updates are lost, which is the control that
 * says the window was wide enough to matter - the test 12.3 wrote for
 * the scheduler's mutex, across processors.
 */
#define KT_ROUNDS 2000

static volatile int      g_kt_go;
static volatile int      g_kt_done[KL_CPUS];
static volatile uint32_t g_kt_guarded, g_kt_unguarded;

static void kt_window(void)
{
    int i;
    for (i = 0; i < 40; i++) __asm__ volatile ("pause" ::: "memory");
}

static void kt_rounds(void)
{
    int i;
    uint32_t v;

    for (i = 0; i < KT_ROUNDS; i++) {
        klock_take();
        v = g_kt_guarded;
        kt_window();
        g_kt_guarded = v + 1;
        klock_give();

        v = g_kt_unguarded;
        kt_window();
        g_kt_unguarded = v + 1;
    }
}

void klock_ap_work(void)
{
    int c = cpu_index();

    if (c <= 0 || c >= KL_CPUS || !g_kt_go || g_kt_done[c]) return;
    kt_rounds();
    g_kt_done[c] = 1;
}

void klock_selftest(void)
{
    int n = smp_started(), k, depth, all;
    uint32_t t0, want, contended0 = g_contended;

    if (n < 2) {
        kprintf("klock: exclusion check not run, one processor\n");
        return;
    }
    g_kt_guarded = g_kt_unguarded = 0;
    for (k = 0; k < n; k++) g_kt_done[k] = 0;

    /* This processor holds it at boot; it has to let go for the others
       to have it at all, and takes it again afterwards at the depth it
       had. */
    depth = klock_switch(0);
    __asm__ volatile ("" ::: "memory");
    g_kt_go = 1;
    kt_rounds();
    t0 = timer_ms();
    do {
        all = 1;
        for (k = 1; k < n; k++) if (!g_kt_done[k]) all = 0;
    } while (!all && timer_ms() - t0 < 5000);
    g_kt_go = 0;
    klock_switch(depth);

    want = (uint32_t)n * KT_ROUNDS;
    kprintf("klock: selftest %s, %u of %u with the lock and %u without,"
            " %u takes waited, %s\n",
            all && g_kt_guarded == want ? "OK" : "WRONG",
            g_kt_guarded, want, g_kt_unguarded, g_contended - contended0,
            !all ? "a processor never finished" :
            g_kt_unguarded == want ? "the control lost nothing" :
            "the control lost updates");
}

void klock_report(void)
{
    int ok = !g_bad_user && !g_bad_give && !g_bad_touser;
    int n = smp_started(), k;
    uint32_t others = 0;
    char line[160];
    int at = 0;

    /*
     * And since 37.2 step 3, where the processes ran: with other
     * processors started, every entry from user mode should have been on
     * one of them and none on the first.
     */
    for (k = 1; k < n && k < KL_CPUS; k++) others += g_user_on[k];
    for (k = 0; k < n && k < KL_CPUS && at < (int)sizeof line - 16; k++) {
        uint32_t v = g_user_on[k], d = 1000000000u;
        int lead = 0;

        if (k) line[at++] = ' ';
        line[at++] = (char)('0' + k % 10);
        line[at++] = ':';
        while (d) {
            int digit = (int)(v / d % 10);
            if (digit || lead || d == 1) { line[at++] = (char)('0' + digit); lead = 1; }
            d /= 10;
        }
    }
    line[at] = 0;
    if (n > 1) {
        int sched_ok = others > 0 && g_user_on[0] == 0;
        kprintf("klock: processes ran %s, user entries by processor %s\n",
                sched_ok ? "on the others only, OK" : "WRONG", line);
    }

    kprintf("klock: step check %s, %u entries from user mode; %u held on"
            " entry, %u given unheld, %u first entries not at one\n",
            ok ? "OK" : "WRONG", g_user_entries, g_bad_user,
            g_bad_give, g_bad_touser);
}
