#ifndef WIN311_KLOCK_H
#define WIN311_KLOCK_H

#include "types.h"

struct regs;

/*
 * klock.h - the kernel lock, SMP 37.2 step 2. See klock.c.
 *
 * One lock round the kernel: whatever runs kernel code holds it, on
 * whichever processor. It is recursive per processor and each thread
 * carries its own depth across a switch.
 */

void klock_init(void);                  /* the first processor takes it */

void klock_take(void);
void klock_give(void);

/* The scheduler's half: hand the processor's depth to the incoming
   thread, answering the outgoing one's. Interrupts are off. */
int  klock_switch(int next_depth);

/* The interrupt dispatcher's half: taken for an entry from ring 0 or
   from a 64-bit process, and not for an entry from Win16, DOS or Win32
   code, whose thread holds it all the while it runs. Answers whether it
   was taken, which klock_isr_exit is handed back. */
int  klock_isr_enter(const struct regs *r);
void klock_isr_exit(int taken);

/* The system call's half, from syscall.S: a 64-bit process enters with
   none held and leaves with none held. */
void klock_syscall_enter(void);
void klock_syscall_exit(void);

/* Before a thread's first entry to user mode, which is not a return. */
void klock_to_user(void);

/* What another processor does between its timer's ticks: its share of
   the boot check, when there is one. */
void klock_ap_work(void);

/* For a self-test boot: exclusion across every processor, and later
   that nothing entered or left user mode out of step. */
void klock_selftest(void);
void klock_report(void);

#endif
