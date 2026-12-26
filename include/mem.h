#ifndef MEM_H
#define MEM_H

#include "types.h"

/*
 * Physical memory: the frame allocator, built on the Multiboot2 memory
 * map rather than on a static array.
 *
 * The one constraint that shapes this is not size, it is the 4GB line.
 * A segment base is 32 bits in every processor mode, so anything a Win16
 * selector will describe - a loaded module's segments, a stack lent to
 * 16-bit code - has to be below 4GB. Everything else may live anywhere
 * the machine has memory. That is why there are two allocation paths and
 * why calling the wrong one fails loudly rather than quietly.
 */

#define PAGE_SIZE   4096u
#define MEM_4GB     0x100000000ull

/*
 * The direct map: every physical address the kernel can reach, at
 * DIRECT_BASE plus itself. PML4 slot 256, shared by every address space,
 * because the kernel needs to reach physical memory whatever CR3 holds -
 * a thread's kernel stack is the obvious case, and it is fatal.
 *
 * This is what replaces "physical equals virtual". The bottom four
 * gigabytes are still identity mapped in the KERNEL's address space, for
 * Win16's sake, and nowhere else; anything the kernel touches from
 * inside a process has to come through here instead.
 */
#define DIRECT_BASE 0xFFFF800000000000ull
#define DIRECT_SIZE MEM_4GB

static inline void *phys_to_virt(uint64_t phys)
{
    return (void *)(DIRECT_BASE + phys);
}

static inline uint64_t virt_to_phys(const void *p)
{
    return (uint64_t)p - DIRECT_BASE;
}

void     mem_init(uint64_t mbi);

/*
 * A run of contiguous frames, or 0. `below` is a ceiling the whole run
 * must sit under; pass 0 for anywhere and MEM_4GB for something a
 * segment descriptor will have to point at.
 */
uint64_t phys_alloc(uint32_t frames, uint64_t below);
void     phys_free(uint64_t addr, uint32_t frames);

uint64_t mem_total(void);       /* usable bytes the map reported */
uint64_t mem_free(void);        /* bytes still unallocated       */
uint64_t mem_low_page(void);    /* a usable page under 1 MB, or 0 */

void     mem_selftest(void);

#endif
