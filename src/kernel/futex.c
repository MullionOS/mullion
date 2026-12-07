/*
 * futex.c - sleep until a word in user memory changes.
 *
 * See futex.h for what a futex is for. What this file is really about is
 * one race, and every line that looks over-careful is there for it:
 *
 *   userspace decides the lock is contended
 *   ...the holder releases it and calls FUTEX_WAKE, finding nobody...
 *   the waiter calls FUTEX_WAIT and sleeps for ever
 *
 * The window is between deciding and sleeping. FUTEX_WAIT closes it by
 * taking the value the caller expected and checking it AFTER the waiter
 * is already on the queue - so a wake that arrives in between finds
 * somebody to wake, and a change that arrives in between is seen.
 *
 * Interrupts off for that check is enough here because this is
 * uniprocessor. On a second processor it would need the queue lock to be
 * a real one, and that is the line where this file changes.
 */

#include "futex.h"
#include "thread.h"
#include "addrspace.h"
#include "vm.h"
#include "mem.h"
#include "timer.h"
#include "io.h"
#include "serial.h"

#define EAGAIN  11
#define EFAULT  14
#define EINVAL  22
#define ETIMEDOUT 110

#define FUTEX_MAX_WAITERS  THREAD_MAX

struct waiter {
    int             in_use;
    uint64_t        key;            /* physical address of the word */
    struct thread  *thread;
    volatile int    woken;
};

static struct waiter g_waiters[FUTEX_MAX_WAITERS];

/* ------------------------------------------------------------------ */

/*
 * A futex's identity is the physical page plus the offset in it, which
 * is what makes two processes mapping the same memory agree about the
 * same futex. Resolving it also doubles as the check that the address
 * is really there.
 */
static uint64_t futex_key(uint64_t uaddr)
{
    if (uaddr & 3) return 0;                    /* must be aligned */
    if (uaddr < USER_BASE || uaddr >= USER_TOP) return 0;
    return vm_lookup_in(as_current(), uaddr);
}

void futex_init(void)
{
    int i;

    for (i = 0; i < FUTEX_MAX_WAITERS; i++) g_waiters[i].in_use = 0;
}

int futex_wait(uint64_t uaddr, uint32_t expect, uint32_t timeout_ms)
{
    uint64_t key = futex_key(uaddr);
    struct waiter *w = NULL;
    uint64_t flags;
    int i, rc = 0;

    if (!key) return -EFAULT;

    flags = irq_save();

    /*
     * On the queue BEFORE the value is read. The other order is the bug
     * this whole interface exists to prevent: a wake arriving between
     * the read and the enqueue would find no waiter and be lost.
     */
    for (i = 0; i < FUTEX_MAX_WAITERS; i++) {
        if (g_waiters[i].in_use) continue;
        w = &g_waiters[i];
        break;
    }

    if (!w) {
        irq_restore(flags);
        kprintf("futex: no free waiter slot\n");
        return -EINVAL;
    }

    w->in_use = 1;
    w->key    = key;
    w->thread = thread_current();
    w->woken  = 0;

    /*
     * Now look. If the word no longer holds what the caller expected,
     * the thing it was going to wait for has already happened, and
     * EAGAIN tells it to go round again rather than sleep.
     */
    if (*(volatile uint32_t *)uaddr != expect) {
        w->in_use = 0;
        irq_restore(flags);
        return -EAGAIN;
    }

    irq_restore(flags);

    /*
     * Sleep. A timeout is a sleep that also has a deadline, which is
     * what thread_sleep already does - so a timed wait wakes either
     * because somebody woke it or because the clock did, and the
     * difference is the `woken` flag rather than the return of sleep.
     */
    if (timeout_ms) {
        DWORD deadline = timer_ms() + timeout_ms;

        while (!w->woken && (int32_t)(timer_ms() - deadline) < 0)
            thread_sleep(1);

        if (!w->woken) rc = -ETIMEDOUT;
    } else {
        /*
         * thread_block_unless, not thread_block: the flag has to be
         * tested in the same breath as the thread is marked blocked.
         * Testing it here and blocking on the next line leaves a window
         * of a few instructions where a wake arrives, finds a thread
         * that is still running, does nothing, and is gone - and the
         * thread then sleeps for ever holding whatever it was waiting
         * to release.
         *
         * That is the same lost-wakeup race this entire interface
         * exists to protect its CALLERS from, reproduced one level
         * down. It appeared once in twenty-five boots.
         */
        while (!w->woken) thread_block_unless(&w->woken);
    }

    flags = irq_save();
    w->in_use = 0;
    irq_restore(flags);

    return rc;
}

int futex_wake(uint64_t uaddr, int count)
{
    uint64_t key = futex_key(uaddr);
    uint64_t flags;
    int i, woke = 0;

    if (!key) return -EFAULT;
    if (count <= 0) return 0;

    flags = irq_save();

    for (i = 0; i < FUTEX_MAX_WAITERS && woke < count; i++) {
        struct waiter *w = &g_waiters[i];

        if (!w->in_use || w->key != key || w->woken) continue;

        w->woken = 1;
        thread_unblock(w->thread);
        woke++;
    }

    irq_restore(flags);
    return woke;
}
