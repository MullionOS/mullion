#ifndef FUTEX_H
#define FUTEX_H

#include "types.h"

/*
 * Futexes: the primitive every userspace lock is built on.
 *
 * The idea is that the fast path never enters the kernel at all. A mutex
 * is a word in the process's own memory; locking it is an atomic
 * compare-and-swap, and only when that fails - when there is actually
 * contention - does anyone make a system call. So the kernel's whole job
 * is "sleep until this word changes", and the reason it has to be a
 * system call rather than a spin is that the waiter has nothing useful
 * to do and the holder may not run until it stops.
 *
 * The race this has to survive is the reason FUTEX_WAIT takes the value
 * the caller expects. Between userspace deciding to sleep and the kernel
 * putting it to sleep, the lock may be released - and a waiter that
 * missed the wake sleeps for ever. Checking the word inside the kernel,
 * with interrupts off, is what closes that window.
 *
 * Keyed on the PHYSICAL address, not the virtual one. Nothing shares
 * memory between processes yet, so it makes no difference today; it
 * makes all the difference the moment something does, and keying on a
 * virtual address is a decision that would have to be unpicked rather
 * than extended.
 */

#define FUTEX_WAIT          0
#define FUTEX_WAKE          1
#define FUTEX_PRIVATE_FLAG  128
#define FUTEX_CMD_MASK      (~(FUTEX_PRIVATE_FLAG | 256))

/* Returns 0, or a negative errno. `timeout_ms` of 0 means wait for
   ever, which is what an uncontended-until-now lock asks for. */
int  futex_wait(uint64_t uaddr, uint32_t expect, uint32_t timeout_ms);

/* Wakes at most `count` waiters; returns how many. */
int  futex_wake(uint64_t uaddr, int count);

void futex_init(void);
void futex_selftest(void);

#endif
