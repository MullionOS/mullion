/*
 * hellosmp.c - SMP 37.2 step 4, from user mode: one process's threads on
 * two processors at once.
 *
 * Step 3 ran a process on one processor at a time; step 4's TLB
 * shootdown is what lets it run on several, and this is the check that
 * the shootdown happens. A worker thread spins at ring 3 on one
 * processor - never entering the kernel, so nothing there flushes its
 * TLB of its own accord - reading a page, while the main thread unmaps
 * it from another. With the shootdown the worker faults at once;
 * without it the worker goes on reading the page out of a stale
 * translation, which is exactly the bug. Then the same for a page made
 * read-only under a worker writing it. And last, the process exits
 * while the worker still spins elsewhere, which is the other half of
 * step 4: a thread running on another processor has to be stopped
 * rather than marked dead under it.
 *
 * On one processor there is nothing to check: the worker gives way with
 * sched_yield until it is on a processor of its own, and if it never is
 * the program says so and stops.
 *
 * Standard POSIX and musl's sched_getcpu; it would run on Linux.
 */

#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int g_checked, g_failed;

static void ok(const char *what, int cond)
{
    g_checked++;
    if (cond) return;
    g_failed++;
    fprintf(stderr, "smp: %s, FAILED\n", what);
}

static volatile int g_phase;
static volatile int g_worker_cpu = -1;
static volatile int g_faulted;
static volatile unsigned long g_seen;
static volatile int *g_page, *g_page2, *g_page3;
static sigjmp_buf g_jmp;

static void on_segv(int sig)
{
    (void)sig;
    g_faulted = 1;
    siglongjmp(g_jmp, 1);
}

static void *worker(void *arg)
{
    (void)arg;

    /* Phase 0: say where it is, and give way, until the main thread is
       on another processor - or decides there is none. */
    while (g_phase == 0) {
        g_worker_cpu = sched_getcpu();
        sched_yield();
    }
    if (g_phase >= 99) return NULL;

    /* Phase 1: read the page, at ring 3 and nothing else, until it is
       taken away. */
    if (sigsetjmp(g_jmp, 1) == 0)
        for (;;) {
            if (*g_page != 0x1234) break;
            g_seen++;
        }

    /* Phase 3: write the other page until it is made read-only. */
    while (g_phase < 3) ;
    if (sigsetjmp(g_jmp, 1) == 0)
        for (;;) {
            *g_page2 = 1;
            g_seen++;
        }

    /* Phase 4: read a third page while its protection is changed under
       it over and over - readable either way, so nothing faults; what
       is being worked is the shootdown itself. */
    while (g_phase < 4) ;
    while (g_phase < 5) {
        if (*g_page3 == 0x5678) g_seen++;
    }

    /* Phase 5: spin until the process ends round it. */
    for (;;) ;
    return NULL;
}

static void nap(void)
{
    struct timespec ts = { 0, 1000000 };
    nanosleep(&ts, NULL);
}

/* Up to five seconds of naps until *flag says so. */
static int wait_for(volatile int *flag)
{
    int i;
    for (i = 0; i < 5000 && !*flag; i++) nap();
    return *flag;
}

static int wait_seen(unsigned long n)
{
    int i;
    for (i = 0; i < 5000 && g_seen < n; i++) nap();
    return g_seen >= n;
}

int main(void)
{
    struct sigaction sa;
    pthread_t th;
    int me = -1, i;

    g_page  = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_page2 = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_page3 = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ok("three pages", g_page != MAP_FAILED && g_page2 != MAP_FAILED &&
                      g_page3 != MAP_FAILED);
    if (g_page == MAP_FAILED || g_page2 == MAP_FAILED ||
        g_page3 == MAP_FAILED) return 1;
    *g_page = 0x1234;
    *g_page3 = 0x5678;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_segv;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);

    ok("a second thread", pthread_create(&th, NULL, worker, NULL) == 0);

    /* Until the two are on different processors. They land apart at
       once where there are several; with one, the worker's yields
       stretch every nap, so a thousand tries is a bound rather than a
       second. */
    for (i = 0; i < 1000; i++) {
        me = sched_getcpu();
        if (g_worker_cpu >= 0 && g_worker_cpu != me) break;
        nap();
    }
    if (g_worker_cpu < 0 || g_worker_cpu == me) {
        printf("smp: the two threads were never on two processors"
               " (%d and %d), so there is nothing to check\n",
               me, g_worker_cpu);
        g_phase = 99;
        pthread_join(th, NULL);
        return 42;
    }
    printf("smp: main on processor %d, worker on %d\n", me, g_worker_cpu);

    /* ---- unmapped under a reader ---- */
    g_phase = 1;
    ok("the worker reads the page", wait_seen(100000));
    munmap((void *)g_page, 4096);
    ok("a page unmapped on one processor is gone on the other",
       wait_for(&g_faulted));

    /* ---- made read-only under a writer ---- */
    g_faulted = 0;
    g_seen = 0;
    g_phase = 3;
    ok("the worker writes the other page", wait_seen(100000));
    mprotect((void *)g_page2, 4096, PROT_READ);
    ok("a page made read-only on one processor is read-only on the other",
       wait_for(&g_faulted));

    /*
     * ---- two thousand shootdowns at a processor running the worker ----
     *
     * Each holds the kernel lock while it waits, and the worker's own
     * timer takes the lock when it lands at ring 3 - with its
     * interrupts off. So some of these find the worker's processor
     * spinning for the lock unable to take the IPI, and it has to
     * answer from the spin (tlb_service in klock.c). The kernel says at
     * the end of the boot whether any shootdown went unanswered.
     */
    g_seen = 0;
    g_phase = 4;
    ok("the worker reads the third page", wait_seen(1000));
    for (i = 0; i < 2000; i++)
        mprotect((void *)g_page3, 4096,
                 (i & 1) ? PROT_READ | PROT_WRITE : PROT_READ);
    {
        unsigned long before = g_seen;
        ok("and goes on reading through two thousand changes",
           wait_seen(before + 1000));
    }

    /* ---- and the process ends with the worker still running ---- */
    g_phase = 5;
    printf("smp: %d of %d checks passed\n", g_checked - g_failed, g_checked);
    return g_failed ? g_failed : 42;
}
