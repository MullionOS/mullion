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

/* MSI-X (msi.c): the first processor's APIC id with its local APIC up -
   0, or -1 when there is none to use; the acknowledgement; and a vector
   raised on this processor as a message would raise it. */
int  smp_msi_target(uint32_t *apic_id);
void smp_lapic_eoi(void);
void smp_self_ipi(uint32_t vec);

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
void smp_ap_tick(const uint64_t *frame);

/*
 * HOW BUSY EACH PROCESSOR IS, milestone 41, for the Task List. Every
 * timer tick on every processor is counted, and counted idle when it
 * interrupted a HLT - the byte before the interrupted RIP is F4 - which
 * is right whatever thread halted: the first processor's message loop
 * waits with sti; hlt in its own thread rather than in the idle one.
 * `frame` is the interrupt frame from its RIP. The counts only grow; a
 * reader takes the difference between two readings.
 */
void cpuload_tick(int cpu, const uint64_t *frame);
int  cpuload_read(int cpu, uint32_t *total, uint32_t *idle);

/*
 * SMP 37.2 step 4: the TLB shootdown. After a change that removes or
 * narrows a mapping of `as`, every OTHER processor with `as` loaded
 * flushes its TLB and says so before this returns. Called with the
 * kernel lock held, which is what makes one shootdown at a time.
 */
struct addrspace;
void tlb_shootdown(struct addrspace *as);

/* What a processor waiting for the kernel lock calls as it spins: a
   shootdown waits for every target, and a target spinning with its
   interrupts off would otherwise never answer. */
void tlb_service(void);

void smp_tlb_report(void);

#endif
