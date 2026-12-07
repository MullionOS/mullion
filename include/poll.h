#ifndef POLL_H
#define POLL_H

#include "types.h"

/*
 * poll, select and epoll - milestone 12.18.
 *
 * WHAT THIS IS FOR, because "wait for one of several things" sounds
 * like a convenience and is not. Every event loop written since about
 * 1995 is built on exactly this call, and a program that cannot make
 * it does not degrade gracefully: musl's resolver asked this kernel
 * for `poll` 7,593,355 times in a single lookup, spinning on the
 * ENOSYS, because the loop it is written into has nowhere else to go.
 * That measurement is what sized this milestone.
 *
 * THREE INTERFACES, ONE MECHANISM. poll is the portable one, select is
 * the old one every configure script still probes for, and epoll is
 * the one libuv - and therefore node, and therefore a browser's
 * network process - will not start without. All three ask the same
 * question of the same descriptors, so all three are one scan and one
 * wait here, and only the argument shuffling differs.
 *
 * READINESS IS A QUESTION ASKED OF A DESCRIPTOR, not a state kept
 * beside it. `fd_poll` walks to whatever is behind the descriptor - a
 * pipe's byte count, a socket's receive buffer, a TCB's state - and
 * asks. The alternative is a readiness flag maintained at every site
 * that could change it, which is the same bug as the FSInfo free count
 * in 12.4: a cached answer that is wrong is worse than a computed one
 * that is slow.
 *
 * AND THE WAIT IS A WAIT, not a sleep. 12.16's pipes blocked by sleeping
 * a millisecond at a time and this replaces that: a waiter blocks with
 * no deadline and `poll_wake` unblocks it, from interrupt context if
 * that is where the packet arrived. See poll.c for why that is safe
 * and for the argument that the set of wake sources is complete.
 */

/* Linux's values, because a program casts its own header onto this. */
#define POLLIN      0x0001
#define POLLPRI     0x0002
#define POLLOUT     0x0004
#define POLLERR     0x0008
#define POLLHUP     0x0010
#define POLLNVAL    0x0020
#define POLLRDNORM  0x0040
#define POLLRDBAND  0x0080
#define POLLWRNORM  0x0100
#define POLLWRBAND  0x0200
#define POLLRDHUP   0x2000

struct pollfd {
    int   fd;
    short events;
    short revents;
};

/*
 * epoll's event flags are deliberately the same numbers as poll's for
 * everything the two share, which is not a coincidence in Linux either
 * - it is what lets one readiness mask serve both.
 */
#define EPOLLIN     0x0001
#define EPOLLPRI    0x0002
#define EPOLLOUT    0x0004
#define EPOLLERR    0x0008
#define EPOLLHUP    0x0010
#define EPOLLRDHUP  0x2000
#define EPOLLONESHOT 0x40000000u
#define EPOLLET     0x80000000u

#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

#define EPOLL_CLOEXEC 02000000

/* Packed, and that is an ABI rather than a preference: on x86-64 this
   structure is twelve bytes and a libc indexes an array of them. */
struct epoll_event {
    uint32_t events;
    uint64_t data;
} __attribute__((packed));

#define EFD_SEMAPHORE 1
#define EFD_NONBLOCK  04000
#define EFD_CLOEXEC   02000000

#define FD_SETSIZE 1024

struct process;

void poll_boot(void);

/*
 * Wake everything that is waiting for a descriptor to become ready.
 *
 * Deliberately not "wake the waiters for THIS descriptor": each waiter
 * re-asks its own set, which is a scan of a few entries, and keeping a
 * per-descriptor waiter list would mean registering and deregistering
 * on every poll of every fd. With a handful of threads the scan is
 * free and the bookkeeping is not.
 *
 * Safe from interrupt context, which is where most of its callers are.
 */
void poll_wake(void);

/*
 * Block until poll_wake, or until an absolute timer_ms() deadline; a
 * deadline of zero means none at all. Exposed because a blocking read
 * of a pipe is the same wait as a poll of one, and 12.16's pipes slept a
 * millisecond at a time for want of this.
 */
void poll_block(DWORD deadline);

/* The three calls, each returning a negative errno on failure. */
int64_t poll_do(struct process *p, struct pollfd *fds, uint32_t n,
                int64_t timeout_ms);
int64_t poll_select(struct process *p, int nfds, uint8_t *rd, uint8_t *wr,
                    uint8_t *ex, int64_t timeout_ms);

/* epoll sets, which are descriptors of their own - see fd.c's K_EPOLL. */
int  ep_alloc(void);
void ep_free(int ep);
int64_t ep_ctl(struct process *p, int ep, int op, int fd,
               const struct epoll_event *ev);
int64_t ep_wait(struct process *p, int ep, struct epoll_event *out,
                int maxevents, int64_t timeout_ms);
int64_t ep_ready(struct process *p, int ep);

#endif
