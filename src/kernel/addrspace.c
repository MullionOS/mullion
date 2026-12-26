/*
 * addrspace.c - more than one set of page tables.
 *
 * The kernel's address space is the one boot.S built. Every other one is
 * a fresh PML4 that shares its first entry and owns everything else.
 *
 * Sharing exactly one top-level entry is the whole trick. PML4 slot 0
 * covers the bottom 512GB, which is where the kernel, its heap, the
 * framebuffer and every Win16 selector's memory live; copying that one
 * eight-byte value means all of it is present in every address space,
 * automatically and for ever, including mappings the kernel makes later.
 * An interrupt can then land whatever CR3 holds and the handler's code,
 * stack and globals are all still where it left them.
 *
 * What that also means is that the shared region is shared. Isolation
 * starts at USER_BASE, and Win16 memory is not in it - a segment base is
 * 32 bits, so a Win16 task lives below 4GB whether anyone likes it or
 * not. See addrspace.h.
 */

#include "addrspace.h"
#include "smp.h"
#include "seg.h"
#include "vm.h"
#include "mem.h"
#include "serial.h"

#define PTE_PRESENT   0x001ull
#define PTE_WRITE     0x002ull
#define PTE_USER      0x004ull
#define PTE_ADDR      0x000FFFFFFFFFF000ull

/*
 * THE WHOLE UPPER HALF IS SHARED - slots 256 to 511 - and the rule is
 * simpler than enumerating them: everything at a negative canonical
 * address belongs to the kernel and is the same in every address space.
 *
 * Getting this wrong is not subtle but it is very confusing, because the
 * fault happens in code that has nothing to do with address spaces. Slot
 * 511 is the kernel image; without it the instruction after the CR3 load
 * is unmapped. Slot 256 is the direct map; without it every page table
 * walk and every kernel heap access faults the moment a process runs.
 *
 * Slot 0 is the identity map, and it is NOT shared. It is the kernel's
 * own, because Win16 needs a 32-bit segment base to describe something
 * and Win16 only runs there. A process owns its whole low half instead.
 */
#define KERNEL_FIRST_SLOT 256
#define IDENTITY_SLOT     0

extern uint64_t boot_pml4[];

static struct addrspace g_spaces[AS_MAX];
static struct addrspace g_kernel;
/* What each processor has loaded in CR3 (37.2), by cpu_index(). */
#define AS_CPUS 256
static struct addrspace *g_loaded[AS_CPUS];

static int as_cpu(void)
{
    int c = cpu_index();
    return (c < 0 || c >= AS_CPUS) ? 0 : c;
}

#define g_current (g_loaded[as_cpu()])

/* ------------------------------------------------------------------ */

void as_init(void)
{
    int i;

    for (i = 0; i < AS_MAX; i++) g_spaces[i].in_use = 0;

    g_kernel.in_use    = 1;
    g_kernel.id        = 0;
    g_kernel.pml4      = boot_pml4;
    g_kernel.pml4_phys = kimage_phys(boot_pml4);
    g_current          = &g_kernel;

    /*
     * CR3 takes a physical address, and the kernel's own PML4 lives in
     * .bss - inside the image, and therefore at a high virtual address
     * that is nothing like its physical one. Checking the translation
     * rather than assuming it is cheap, and getting it wrong is a triple
     * fault with nothing to read afterwards.
     */
    if (g_kernel.pml4_phys != vm_lookup((uint64_t)boot_pml4)) {
        kprintf("as: the kernel PML4 is at 0x%016lx, not 0x%016lx as "
                "expected; halting\n",
                vm_lookup((uint64_t)boot_pml4), g_kernel.pml4_phys);
        for (;;) __asm__ volatile ("cli; hlt");
    }

    kprintf("as: kernel address space at 0x%016lx\n", g_kernel.pml4_phys);
}

struct addrspace *as_kernel(void)  { return &g_kernel; }
struct addrspace *as_current(void) { return g_current; }

/* What another processor has loaded - read for a TLB shootdown, under
   the kernel lock, which every CR3 change here is made under too. */
struct addrspace *as_loaded_on(int cpu)
{
    return (cpu >= 0 && cpu < AS_CPUS) ? g_loaded[cpu] : 0;
}

struct addrspace *as_create(void)
{
    struct addrspace *as = NULL;
    uint64_t frame;
    int i;

    for (i = 0; i < AS_MAX; i++)
        if (!g_spaces[i].in_use) { as = &g_spaces[i]; break; }

    if (!as) {
        kprintf("as: no free address space slot\n");
        return NULL;
    }

    /* Below 4GB only because the direct map is four gigabytes wide; the
       table is reached through that, not through the identity map. */
    frame = phys_alloc(1, MEM_4GB);
    if (!frame) {
        kprintf("as: no frame for a new PML4\n");
        return NULL;
    }

    as->pml4      = (uint64_t *)phys_to_virt(frame);
    as->pml4_phys = frame;
    as->id        = i + 1;

    /*
     * **THE PRIVATE SLOTS ARE CLEARED AND THE SHARED ONES ARE
     * ASSIGNED, AND THE DIFFERENCE IS NOT TIDINESS.** This used to zero
     * all 512 and then put the upper half back, which has the same end
     * state and a window in the middle where this page has no direct
     * map and no kernel image in it - and the header of this file says
     * what that means: "without it every page table walk and every
     * kernel heap access faults".
     *
     * The window matters because the page is REACHED through the direct
     * map, `as->pml4` being `phys_to_virt(frame)`, and because a freed
     * PML4's frame goes straight back to the allocator - so the page
     * being zeroed can be the one CR3 is pointing at. The write that
     * clears slot 256 would then remove the mapping the NEXT write in
     * the same loop travels through.
     *
     * **AND THAT IS NOT THE KVM FAULT 16.53 FOUND, WHICH IS WHY IT IS
     * WRITTEN DOWN HERE AS A NEGATIVE RESULT.** It was a good theory -
     * it explains an intermittent not-present write to exactly this
     * address - and closing the window changed nothing: the fault came
     * back twice in the next eighteen boots at the same instruction and
     * the same address. See "A page fault seen only under KVM, in
     * as_create" in CLAUDE.md, which records what is known and what is
     * not.
     *
     * The loop stays this way regardless, because never writing those
     * slots is strictly safer than writing them twice and costs
     * nothing: they are assigned the same values a moment later either
     * way.
     */
    for (i = 0; i < KERNEL_FIRST_SLOT; i++) as->pml4[i] = 0;

    /* Shared entries, not copies of the tables underneath them: the same
       tables, by pointer, which is what makes later kernel mappings
       appear here too. */
    for (i = KERNEL_FIRST_SLOT; i < 512; i++)
        as->pml4[i] = boot_pml4[i];

    as->in_use = 1;
    return as;
}

/*
 * Walk the private slots and free everything under them, tables and
 * mapped frames alike. The kernel slot is skipped by name rather than by
 * cleverness: a blind tree walk here would free the kernel's page tables
 * out from under every other address space at once, and the machine
 * would not survive long enough to report it.
 */
static void free_table(uint64_t *table, int level)
{
    int i;

    for (i = 0; i < 512; i++) {
        uint64_t e = table[i];

        if (!(e & PTE_PRESENT)) continue;
        if (level > 1)
            free_table((uint64_t *)phys_to_virt(e & PTE_ADDR), level - 1);
        phys_free(e & PTE_ADDR, 1);
    }
}

void as_destroy(struct addrspace *as)
{
    int i;

    if (!as || !as->in_use || as == &g_kernel) return;

    if (g_current == as) as_switch(&g_kernel);

    /* Nothing else may have it loaded either: a processor running a
       thread with no address space of its own loads the kernel's (37.2),
       so one still holding this is a bug to name, not to free under. */
    for (i = 0; i < AS_CPUS; i++)
        if (g_loaded[i] == as) {
            kprintf("as: WRONG, an address space still loaded on processor %d is"
                    " not freed\n", i);
            return;
        }

    for (i = 0; i < KERNEL_FIRST_SLOT; i++) {
        if (!(as->pml4[i] & PTE_PRESENT)) continue;

        free_table((uint64_t *)phys_to_virt(as->pml4[i] & PTE_ADDR), 3);
        phys_free(as->pml4[i] & PTE_ADDR, 1);
        as->pml4[i] = 0;
    }

    phys_free(as->pml4_phys, 1);
    as->in_use = 0;
}

void as_switch(struct addrspace *as)
{
    if (!as || !as->in_use) return;
    if (as == g_current) return;

    g_current = as;
    __asm__ volatile ("mov %0, %%cr3" :: "r"(as->pml4_phys) : "memory");
}

/* ------------------------------------------------------------------ */

/*
 * Two address spaces, the same virtual address, different memory behind
 * it. That is the whole claim, and the way to test it is to write
 * through one and find the other unchanged - reading back what you just
 * wrote proves only that memory works.
 */
void as_selftest(void)
{
    struct addrspace *a = as_create();
    struct addrspace *b = as_create();
    uint64_t fa = phys_alloc(1, 0);
    uint64_t fb = phys_alloc(1, 0);
    volatile uint32_t *p = (volatile uint32_t *)USER_BASE;
    uint32_t got_a, got_b;

    if (!a || !b || !fa || !fb) {
        kprintf("as: not enough to test with, skipped\n");
        return;
    }

    if (vm_map_in(a, USER_BASE, fa, PAGE_SIZE, VM_WRITE) != 0 ||
        vm_map_in(b, USER_BASE, fb, PAGE_SIZE, VM_WRITE) != 0) {
        kprintf("as: could not map the test page, FAILED\n");
        return;
    }

    as_switch(a);
    *p = 0xAAAA1111u;

    as_switch(b);
    *p = 0xBBBB2222u;
    got_b = *p;

    as_switch(a);
    got_a = *p;

    as_switch(as_kernel());

    if (got_a != 0xAAAA1111u || got_b != 0xBBBB2222u) {
        kprintf("as: 0x%016lx read 0x%08x in one space and 0x%08x in the "
                "other, FAILED\n", (uint64_t)USER_BASE, got_a, got_b);
        return;
    }

    /* And the kernel must still be there in both, which is the half that
       a shared entry buys and the half that is easy to forget to check. */
    if (vm_lookup_in(a, (uint64_t)&g_kernel) != kimage_phys(&g_kernel) ||
        vm_lookup_in(b, (uint64_t)&g_kernel) != kimage_phys(&g_kernel)) {
        kprintf("as: the kernel is not mapped in a new address space, "
                "FAILED\n");
        return;
    }

    as_destroy(a);
    as_destroy(b);
    phys_free(fa, 1);
    phys_free(fb, 1);

    kprintf("as: selftest OK\n");
}
