#ifndef VM_H
#define VM_H

#include "types.h"

/*
 * Virtual memory.
 *
 * The bottom four gigabytes are mapped by boot.S with 2MB pages, virtual
 * equal to physical, and that is not ours to rearrange: a segment base is
 * 32 bits, so everything a Win16 selector describes has to be reachable
 * there by its physical address. What this adds is everything else -
 * mappings above that line, protection changes below it, and since
 * milestone 12.5, more than one address space to put them in.
 *
 * The identity map is SUPERVISOR-ONLY. It was user-accessible at every
 * level until 12.5, which meant ring 3 code could read the entire bottom
 * four gigabytes: the kernel, its heap, and every other module's memory.
 * Access is now granted a page at a time, by ldt_alloc, to exactly the
 * memory a selector describes.
 */

#define VM_WRITE  0x01
#define VM_USER   0x02

/*
 * Executable. The odd one out, because the hardware bit means the
 * opposite: bit 63 of a page table entry is NX, "no execute". A mapping
 * made without VM_EXEC gets that bit set, so data pages are genuinely
 * not executable rather than merely not meant to be - which is what lets
 * vma.c enforce W^X instead of only promising it.
 *
 * It applies to mappings made through here. The boot tables are
 * executable throughout, because the kernel's own text is in them.
 */
#define VM_EXEC   0x04

struct addrspace;

int      vm_map(uint64_t virt, uint64_t phys, uint64_t bytes, uint32_t flags);
int      vm_unmap(uint64_t virt, uint64_t bytes);
/* A device's registers, at DIRECT_BASE + phys even above 4 GB, uncached;
   NULL if they cannot be mapped. See vm.c. */
void    *vm_mmio(uint64_t phys, uint64_t bytes);

/* The same, in a named address space rather than the kernel's. */
int      vm_map_in(struct addrspace *as, uint64_t virt, uint64_t phys,
                   uint64_t bytes, uint32_t flags);

/*
 * The same without the TLB flush, and vm_flush() to do it once
 * afterwards. Mapping a range one page at a time through vm_map_in
 * costs a full TLB flush per page, and a caller that maps thousands of
 * them spends all its time in CR3 rather than in the mapping.
 */
int      vm_map_nf(struct addrspace *as, uint64_t virt, uint64_t phys,
                   uint64_t bytes, uint32_t flags);
void     vm_flush(void);
int      vm_unmap_in(struct addrspace *as, uint64_t virt, uint64_t bytes);

/* The physical address a virtual one resolves to, or 0 if unmapped. */
uint64_t vm_lookup(uint64_t virt);
uint64_t vm_lookup_in(struct addrspace *as, uint64_t virt);

/*
 * Change the flags on an already-mapped range, splitting any 2MB page it
 * touches into 4KB pages first. This only ever ADDS permission: it is
 * how ring 3 is let at the memory its selectors cover, and there is no
 * caller for taking permission away.
 */
int      vm_protect(uint64_t virt, uint64_t bytes, uint32_t flags);
int      vm_revoke_user(uint64_t virt, uint64_t bytes);
int      vm_retarget(uint64_t virt, uint64_t phys);
int      vm_user_set(uint64_t virt, uint64_t bytes, int mode);  /* 0 none, 1 read, 2 rw */
int      vm_write_combine(uint64_t phys, uint64_t bytes);  /* 2MB pages it changed, or -1 */

/* Whether ring 3 may touch this address: every level has to permit it. */
int      vm_user_accessible(uint64_t virt);

/* Whether the leaf entry for this address permits execution, which is
   the NX bit read the right way round. */
int      vm_executable(struct addrspace *as, uint64_t virt);

uint64_t vm_mapped(void);
uint64_t vm_split_count(void);
void     vm_selftest(void);

#endif
