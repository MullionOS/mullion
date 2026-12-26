#ifndef WIN311_SMP_H
#define WIN311_SMP_H

#include "types.h"

/*
 * smp.h - the other processors, SMP stage 1. See smp.c.
 *
 * They are found in the MADT and started, each to the point of loading
 * the kernel's descriptor tables and the first processor's control
 * state, and then they halt with interrupts off. Nothing is scheduled on
 * them yet: what this stage settles is that every core of a machine can
 * be brought into long mode on the kernel's own page tables.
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

/* For a self-test boot: every listed processor started. */
void smp_selftest(void);

#endif
