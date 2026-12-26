#ifndef ADDRSPACE_H
#define ADDRSPACE_H

#include "types.h"

/*
 * Address spaces, from milestone 12.5 and reshaped by the higher-half
 * move in 12.6.
 *
 * An address space is a PML4 and the tables under it. The kernel's is the
 * one boot.S built; every other one copies its UPPER HALF - slots 256 to
 * 511 - and owns everything below.
 *
 * The rule is simpler than the slot numbers: everything at a negative
 * canonical address is the kernel's and is identical in every address
 * space; everything else belongs to the process. Slot 511 is the kernel
 * image and slot 256 is the direct map, and missing either is fatal in a
 * way that points nowhere near address spaces - without the image, the
 * instruction after the CR3 load is gone; without the direct map, every
 * page table walk and every kernel heap access is.
 *
 * That sharing is what "the kernel is mapped in every address space"
 * means in practice: an interrupt can land whatever CR3 holds and the
 * handler's code, stack and globals are all still there.
 *
 * THE IDENTITY MAP IS NOT SHARED. Slot 0 maps the bottom four gigabytes
 * in the KERNEL's address space only, because a segment base is 32 bits
 * and Win16 needs one to describe something. Win16 code only ever runs
 * in the kernel's address space, so that costs nothing - and it is what
 * leaves a process the whole low half, starting at the 0x400000 a normal
 * toolchain expects.
 */

#define AS_MAX      8

/*
 * Where a process's own memory starts, and it is now the ordinary place:
 * 0x400000 is what a stock toolchain links a static executable at, which
 * is the entire reason the kernel moved to the higher half. Below it is
 * left unmapped so that a null pointer and a small integer mistaken for
 * one both fault instead of landing on something.
 *
 * A process owns everything from here to the top of the low canonical
 * half. The kernel is above that, in slots 256 to 511, and shared.
 */
#define USER_BASE   0x0000000000400000ull
#define USER_TOP    0x0000800000000000ull

struct addrspace {
    int       in_use;
    int       id;
    uint64_t  pml4_phys;        /* what goes into CR3 */
    uint64_t *pml4;             /* the same address, through the identity map */
};

void              as_init(void);
struct addrspace *as_kernel(void);
struct addrspace *as_loaded_on(int cpu);   /* SMP 37.2 step 4 */
struct addrspace *as_current(void);

/* A new space sharing the kernel's, or null when there is no room. */
struct addrspace *as_create(void);

/* Frees the private tables and the frames under them. The shared kernel
   entry is left alone, which is why this cannot be a blind tree walk. */
void              as_destroy(struct addrspace *as);

void              as_switch(struct addrspace *as);

void              as_selftest(void);

#endif
