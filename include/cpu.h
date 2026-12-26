#ifndef CPU_H
#define CPU_H

#include "types.h"

/*
 * Turning on the parts of the processor the kernel does not itself use.
 *
 * The kernel is still built with -mno-sse and stays that way on purpose.
 * That is not the same question as whether SSE is ENABLED: the kernel not
 * touching the XMM registers is what makes them cheap, because an
 * interrupt handler that never uses them never has to save them. Every
 * serious kernel draws the line in the same place - no floating point in
 * kernel code, all of it available to everything else.
 *
 * What has to be true before anything third-party can run is that the
 * instructions are legal and that their state survives a context switch.
 * The x86-64 ABI passes floats and doubles in XMM registers, so this is
 * not an optimisation, it is a prerequisite.
 */

#define CPU_SSE      0x0001
#define CPU_SSE2     0x0002
#define CPU_XSAVE    0x0004
#define CPU_AVX      0x0008
#define CPU_AVX2     0x0010
#define CPU_NX       0x0020
#define CPU_SMEP     0x0040
#define CPU_SMAP     0x0080
#define CPU_LONG     0x0100
#define CPU_RDRAND   0x0200
#define CPU_RDSEED   0x0400
#define CPU_PAT      0x0800    /* and entry 1 is write-combining */
#define CPU_TSC_INV  0x1000    /* the TSC ticks at one rate always */
#define CPU_HYPERVISOR 0x2000  /* running under one; see fwcfg.c */

void     cpu_init(void);
void     cpu_ap_capture(void);  /* SMP: the first processor's state... */
void     cpu_init_ap(void);     /* ...given to another one */
uint32_t cpu_features(void);
int      cpu_has(uint32_t feature);

/*
 * Bytes of per-thread state, and how to move it. The size comes from the
 * processor rather than a constant: an FXSAVE area is 512 bytes, and an
 * XSAVE area with AVX-512 enabled is five times that.
 */
uint32_t cpu_fpu_size(void);
void     cpu_fpu_init(void *area);
void     cpu_fpu_save(void *area);
void     cpu_fpu_restore(const void *area);

/* The FS base MSR, which is where thread-local storage is anchored on
   x86-64. Thread state, swapped by the scheduler. */
void     fs_base_set(uint64_t base);

void     cpu_selftest(void);

#endif
