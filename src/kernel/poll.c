/*
 * poll.c - waiting for one of several things.
 *
 * See poll.h for what this is and why it is a milestone rather than a
 * convenience. This file is the mechanism: the wait queue, the scan,
 * and the three interfaces that share both.
 */

#include "poll.h"
#include "fd.h"
#include "thread.h"
#include "io.h"
#include "timer.h"
#include "serial.h"
#include "signal.h"

/* ------------------------------------------------------------------ */
/* The wait queue.                                                     */

#define POLL_WAITERS 16

struct waiter {
    struct thread *t;
    volatile int   woken;
    int            in_use;
};

static struct waiter g_waiters[POLL_WAITERS];

void poll_boot(void)
{
    int i;

    for (i = 0; i < POLL_WAITERS; i++) g_waiters[i].in_use = 0;
}

/*
 * Wake every waiter. Most callers are interrupt handlers - a segment
 * arriving, a datagram delivered - so this runs with interrupts off
 * and does nothing that can sleep: it flips a flag and moves a thread
 * from blocked to ready, which is two stores.
 *
 * THE FLAG IS NOT REDUNDANT WITH THE UNBLOCK. It is what closes the
 * lost-wake race: a waiter that has chosen its slot but has not yet
 * blocked is not THREAD_BLOCKED, so thread_unblock would find nothing
 * to do and the wake would vanish. thread_block_unless checks the flag
 * and blocks in one critical section, so the wake is either seen
 * before the block or delivered to a thread that is already blocked.
 * That is the same race futex_wait is built around, one level down.
 */
void poll_wake(void)
{
    uint64_t flags = irq_save();
    int i;

    for (i = 0; i < POLL_WAITERS; i++)
        if (g_waiters[i].in_use) {
            g_waiters[i].woken = 1;
            thread_unblock(g_waiters[i].t);
        }

    irq_restore(flags);
}

/*
 * Wait until poll_wake, or until the deadline if there is one.
 *
 * `deadline` of zero means no deadline at all, and THAT IS A CLAIM
 * ABOUT THE WAKE SOURCES rather than optimism. They are: every TCP
 * segment received, every TCP tick - which is when a retransmission,
 * a window update or a timeout can change a connection - every
 * datagram delivered, every pipe write, every close of a pipe end, and
 * every eventfd write. Nothing else in this kernel can change whether
 * a descriptor is ready: a file and the console are always ready and
 * therefore never block. A missing wake would be a hang rather than a
 * delay, which is the direction that gets a bug found instead of
 * hidden.
 */
void poll_block(DWORD deadline)
{
    uint64_t flags = irq_save();
    int slot = -1, i;

    for (i = 0; i < POLL_WAITERS; i++)
        if (!g_waiters[i].in_use) { slot = i; break; }

    if (slot < 0) {
        /* More waiters than slots. Falling back to a short sleep is
           wrong in the same way 12.16's pipes were wrong, so say so. */
        irq_restore(flags);
        kprintf("poll: out of waiter slots\n");
        thread_sleep(1);
        return;
    }

    g_waiters[slot].t      = thread_current();
    g_waiters[slot].woken  = 0;
    g_waiters[slot].in_use = 1;
    irq_restore(flags);

    if (deadline) thread_block_until(&g_waiters[slot].woken, deadline);
    else          thread_block_unless(&g_waiters[slot].woken);

    flags = irq_save();
    g_waiters[slot].in_use = 0;
    irq_restore(flags);
}

/* ------------------------------------------------------------------ */
/* poll.                                                               */

static int timed_out(DWORD deadline)
{
    return (int32_t)(timer_ms() - deadline) >= 0;
}

int64_t poll_do(struct process *p, struct pollfd *fds, uint32_t n,
                int64_t timeout_ms)
{
    DWORD deadline = timer_ms() + (DWORD)(timeout_ms > 0 ? timeout_ms : 0);
    uint32_t i;

    for (;;) {
        int ready = 0;

        for (i = 0; i < n; i++) {
            short r;

            /*
             * A NEGATIVE fd IS NOT AN ERROR, it is how a program keeps
             * the shape of its array while ignoring one entry. Its
             * revents is zeroed and it counts towards nothing.
             */
            if (fds[i].fd < 0) { fds[i].revents = 0; continue; }

            r = (short)fd_poll(p, fds[i].fd, fds[i].events);
            fds[i].revents = r;
            if (r) ready++;
        }

        if (ready) return ready;
        if (timeout_ms == 0) return 0;
        if (timeout_ms > 0 && timed_out(deadline)) return 0;

        /*
         * A SIGNAL ENDS THE WAIT. Not as a courtesy: a handler
         * installed to be woken by is useless if the call it was
         * supposed to interrupt goes back to sleep. What the program
         * sees afterwards - a restart or EINTR - is decided at
         * delivery, which is why this is ERESTARTSYS rather than
         * either.
         */
        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;

        poll_block(timeout_ms > 0 ? deadline : 0);

        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
    }
}

/* ------------------------------------------------------------------ */
/* select, which is poll with the arguments turned inside out.         */

static int bit_get(const uint8_t *set, int fd)
{
    return set ? (set[fd / 8] >> (fd % 8)) & 1 : 0;
}

static void bit_set(uint8_t *set, int fd)
{
    if (set) set[fd / 8] |= (uint8_t)(1u << (fd % 8));
}

int64_t poll_select(struct process *p, int nfds, uint8_t *rd, uint8_t *wr,
                    uint8_t *ex, int64_t timeout_ms)
{
    DWORD deadline = timer_ms() + (DWORD)(timeout_ms > 0 ? timeout_ms : 0);
    uint8_t out_rd[FD_MAX / 8], out_wr[FD_MAX / 8], out_ex[FD_MAX / 8];
    int i;

    if (nfds < 0) return -22;                   /* EINVAL */
    if (nfds > FD_MAX) nfds = FD_MAX;

    for (;;) {
        int ready = 0;

        for (i = 0; i < FD_MAX / 8; i++) out_rd[i] = out_wr[i] = out_ex[i] = 0;

        for (i = 0; i < nfds; i++) {
            short want = 0, r;

            if (bit_get(rd, i)) want |= POLLIN;
            if (bit_get(wr, i)) want |= POLLOUT;
            if (bit_get(ex, i)) want |= POLLPRI;
            if (!want) continue;

            r = (short)fd_poll(p, i, want);

            /*
             * select has no way to say POLLNVAL, so a bad descriptor is
             * an error for the whole call rather than a bit in a mask.
             * That is the documented behaviour and programs rely on it
             * to notice a descriptor they closed.
             */
            if (r & POLLNVAL) return -9;        /* EBADF */

            /* An error or a hangup makes a descriptor READABLE as far
               as select is concerned - it has no other way to report
               one, and a reader must be woken so it can see the end. */
            if (r & (POLLIN | POLLHUP | POLLERR)) {
                if (bit_get(rd, i)) { bit_set(out_rd, i); ready++; }
            }
            if (r & (POLLOUT | POLLERR)) {
                if (bit_get(wr, i)) { bit_set(out_wr, i); ready++; }
            }
            if (r & POLLPRI) {
                if (bit_get(ex, i)) { bit_set(out_ex, i); ready++; }
            }
        }

        if (ready || timeout_ms == 0 ||
            (timeout_ms > 0 && timed_out(deadline))) {
            for (i = 0; i < FD_MAX / 8; i++) {
                if (rd) rd[i] = out_rd[i];
                if (wr) wr[i] = out_wr[i];
                if (ex) ex[i] = out_ex[i];
            }
            return ready;
        }

        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
        poll_block(timeout_ms > 0 ? deadline : 0);
        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
    }
}

/* ------------------------------------------------------------------ */
/* epoll.                                                              */

#define EP_MAX      8           /* epoll sets in the machine */
#define EP_WATCHED 32           /* descriptors in one set */

struct epitem {
    int      fd;
    uint32_t events;
    uint64_t data;
    int      in_use;
};

struct epset {
    int           in_use;
    struct epitem item[EP_WATCHED];
};

static struct epset g_eps[EP_MAX];

int ep_alloc(void)
{
    int i, k;

    for (i = 0; i < EP_MAX; i++)
        if (!g_eps[i].in_use) {
            for (k = 0; k < EP_WATCHED; k++) g_eps[i].item[k].in_use = 0;
            g_eps[i].in_use = 1;
            return i;
        }

    return -1;
}

void ep_free(int ep)
{
    if (ep >= 0 && ep < EP_MAX) g_eps[ep].in_use = 0;
}

static struct epset *ep_get(int ep)
{
    if (ep < 0 || ep >= EP_MAX || !g_eps[ep].in_use) return NULL;
    return &g_eps[ep];
}

static struct epitem *ep_find(struct epset *e, int fd)
{
    int i;

    for (i = 0; i < EP_WATCHED; i++)
        if (e->item[i].in_use && e->item[i].fd == fd) return &e->item[i];

    return NULL;
}

int64_t ep_ctl(struct process *p, int ep, int op, int fd,
               const struct epoll_event *ev)
{
    struct epset *e = ep_get(ep);
    struct epitem *it;
    int i;

    if (!e) return -9;                          /* EBADF */

    /* The descriptor being watched has to exist, which is a check
       worth doing here rather than discovering at the first wait. */
    if (fd_poll(p, fd, POLLIN) & POLLNVAL) return -9;

    it = ep_find(e, fd);

    switch (op) {
    case EPOLL_CTL_ADD:
        if (it) return -17;                     /* EEXIST */
        if (!ev) return -14;                    /* EFAULT */

        for (i = 0; i < EP_WATCHED; i++)
            if (!e->item[i].in_use) {
                e->item[i].fd     = fd;
                e->item[i].events = ev->events;
                e->item[i].data   = ev->data;
                e->item[i].in_use = 1;
                return 0;
            }

        return -28;                             /* ENOSPC */

    case EPOLL_CTL_MOD:
        if (!it) return -2;                     /* ENOENT */
        if (!ev) return -14;
        it->events = ev->events;
        it->data   = ev->data;
        return 0;

    case EPOLL_CTL_DEL:
        if (!it) return -2;
        it->in_use = 0;
        return 0;

    default:
        return -22;                             /* EINVAL */
    }
}

/*
 * How many of a set's descriptors are ready right now, which is what
 * makes an epoll descriptor pollable itself - a program nesting one
 * epoll inside another is doing something unusual but not wrong.
 */
int64_t ep_ready(struct process *p, int ep)
{
    struct epset *e = ep_get(ep);
    int i, n = 0;

    if (!e) return 0;

    for (i = 0; i < EP_WATCHED; i++)
        if (e->item[i].in_use &&
            fd_poll(p, e->item[i].fd, (short)e->item[i].events))
            n++;

    return n;
}

/*
 * EDGE TRIGGERING IS REPORTED AS LEVEL, and that is a stated
 * difference rather than an oversight. Every edge event is also a
 * level event at the instant it happens, so a program that drains a
 * descriptor until EAGAIN - which is what an edge-triggered consumer
 * must do anyway - behaves identically. What it sees that Linux would
 * not give it is EXTRA wakeups for a descriptor it has chosen not to
 * drain. EPOLLONESHOT is likewise accepted and not enforced.
 */
int64_t ep_wait(struct process *p, int ep, struct epoll_event *out,
                int maxevents, int64_t timeout_ms)
{
    DWORD deadline = timer_ms() + (DWORD)(timeout_ms > 0 ? timeout_ms : 0);
    struct epset *e = ep_get(ep);
    int i;

    if (!e) return -9;
    if (maxevents <= 0) return -22;

    for (;;) {
        int n = 0;

        for (i = 0; i < EP_WATCHED && n < maxevents; i++) {
            short r;

            if (!e->item[i].in_use) continue;

            r = (short)fd_poll(p, e->item[i].fd, (short)e->item[i].events);
            if (!r) continue;

            out[n].events = (uint32_t)(uint16_t)r;
            out[n].data   = e->item[i].data;
            n++;
        }

        if (n) return n;
        if (timeout_ms == 0) return 0;
        if (timeout_ms > 0 && timed_out(deadline)) return 0;

        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
        poll_block(timeout_ms > 0 ? deadline : 0);
        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
    }
}
