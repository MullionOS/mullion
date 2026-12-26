#ifndef WIN311_SMP_H
#define WIN311_SMP_H

#include "types.h"

/*
 * smp.h - the other processors, SMP stage 1. See smp.c.
 *
 * They are found in the MADT and started, each to the point of loading
 * the kernel's descriptor tables and the first processor's control
 * state. Since 37.2 each has its own TSS, stack and local APIC timer,
 * and halts between that timer's ticks. Nothing is scheduled on them
 * yet.
 */

/* `smp=off` on the boot line: smp_init lists the processors and starts
   none of them. */
void smp_disable(void);

/* Start every enabled processor the MADT lists. After acpi_init, and
   with interrupts on, because the waits are counted by the timer. */
void smp_init(void);

/* How many processors the MADT lists, and how many of those are
   running - the first one included in both. */
int  smp_listed(void);
int  smp_started(void);

/* For a self-test boot: every listed processor started, and each one
   its own - its timer, its task register, its stack. */
void smp_selftest(void);

/* Which processor is running this: nought for the first, then the order
   the others started in. Read from the task register (gdt.c). */
int  cpu_index(void);

/* Another processor's timer tick, from its stub or - when it arrived in
   a process at ring 3 - from isr_dispatch (37.2 step 3). */
void smp_ap_tick(void);

#endif
