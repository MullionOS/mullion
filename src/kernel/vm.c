/*
 * vm.c - page table management.
 *
 * boot.S identity maps the first four gigabytes with 2MB pages and that
 * map stays: everything a Win16 selector describes must live below 4GB
 * and be reachable by its physical address, so the bottom of the address
 * space is not ours to rearrange.
 *
 * What this adds is the ability to map anything else, to change what is
 * allowed on what is already mapped, and - since 12.5 - to do either in an
 * address space other than the kernel's.
 *
 * Mappings here are still identity: virtual equals physical. That keeps
 * every pointer in the kernel meaning one thing, and it is what lets a
 * page table be addressed by its own physical address. Private per-process
 * mappings above USER_BASE are the exception and are the point of 12.5.
 */

#include "vm.h"
#include "addrspace.h"
#include "cpu.h"
#include "smp.h"
#include "mem.h"
#include "serial.h"

#define PTE_PRESENT   0x001ull
#define PTE_WRITE     0x002ull
#define PTE_USER      0x004ull
#define PTE_HUGE      0x080ull
#define PTE_NX        0x8000000000000000ull
#define PTE_ADDR      0x000FFFFFFFFFF000ull

#define HUGE_SIZE     0x200000ull

static uint64_t g_mapped;       /* bytes mapped beyond the boot map */
static uint64_t g_splits;       /* 2MB pages broken into 4KB pages */

/* ------------------------------------------------------------------ */

static void zero_page(uint64_t *p)
{
    int i;
    for (i = 0; i < 512; i++) p[i] = 0;
}

/*
 * The next table down, made if this entry is empty. Page tables are
 * allocated from the frame allocator and addressed by their physical
 * address, which works because the bottom 4GB is identity mapped - and
 * is why a table must never be allocated above that line.
 */
static uint64_t *table_down(uint64_t *table, unsigned index, int create)
{
    uint64_t e = table[index];

    if (e & PTE_PRESENT) return (uint64_t *)phys_to_virt(e & PTE_ADDR);
    if (!create) return 0;

    {
        uint64_t frame = phys_alloc(1, MEM_4GB);
        uint64_t *next;

        if (!frame) return 0;
        next = (uint64_t *)phys_to_virt(frame);
        zero_page(next);

        /*
         * User and writable at the intermediate levels: the leaf decides
         * what is actually permitted, and a cleared bit anywhere up the
         * chain overrides everything below it. Since 12.5 that matters in
         * both directions - the leaves in the identity map are
         * supervisor-only, and vm_protect grants user one page at a time.
         */
        table[index] = frame | PTE_PRESENT | PTE_WRITE | PTE_USER;
        return next;
    }
}

static void flush_tlb(void)
{
    __asm__ volatile ("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");
}

static uint64_t *root_of(struct addrspace *as)
{
    return as ? as->pml4 : as_kernel()->pml4;
}

/* ------------------------------------------------------------------ */

void vm_flush(void) { flush_tlb(); }

int vm_map_nf(struct addrspace *as, uint64_t virt, uint64_t phys,
              uint64_t bytes, uint32_t flags)
{
    uint64_t *root = root_of(as);
    uint64_t v = virt & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t p = phys & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = virt + bytes;
    uint64_t pte = PTE_PRESENT;

    if (flags & VM_WRITE) pte |= PTE_WRITE;
    if (flags & VM_USER)  pte |= PTE_USER;

    /*
     * NX unless asked otherwise, and only where the processor has it -
     * setting bit 63 without EFER.NXE is a reserved-bit page fault
     * rather than a no-op, which would be a confusing way to find out.
     */
    if (!(flags & VM_EXEC) && cpu_has(CPU_NX)) pte |= PTE_NX;

    for (; v < end; v += PAGE_SIZE, p += PAGE_SIZE) {
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 1);
        uint64_t *pd, *pt;

        if (!pdpt) return -1;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 1);
        if (!pd) return -1;

        /*
         * A 2MB page from the boot map cannot have a 4KB table hung under
         * it. Refusing is right: the caller is trying to map something
         * that is already mapped, and silently splitting the huge page
         * would change the bottom of the address space underneath the
         * code that depends on it. vm_protect splits deliberately; this
         * does not.
         */
        if (pd[(v >> 21) & 511] & PTE_HUGE) {
            kprintf("vm: 0x%016lx is already a 2MB page, refusing\n", v);
            return -1;
        }

        pt = table_down(pd, (unsigned)((v >> 21) & 511), 1);
        if (!pt) return -1;

        pt[(v >> 12) & 511] = p | pte;
        g_mapped += PAGE_SIZE;
    }

    return 0;
}

int vm_map_in(struct addrspace *as, uint64_t virt, uint64_t phys,
              uint64_t bytes, uint32_t flags)
{
    int r = vm_map_nf(as, virt, phys, bytes, flags);

    flush_tlb();
    /* A new mapping needs no other processor told - nothing caches a
       translation that was not there - but this also rewrites present
       ones, which is mprotect. The shootdown asks only processors that
       have `as` loaded, so a new address space being built costs a
       comparison per processor (37.2 step 4). */
    if (as && as != as_kernel()) tlb_shootdown(as);
    return r;
}

int vm_map(uint64_t virt, uint64_t phys, uint64_t bytes, uint32_t flags)
{
    return vm_map_in(as_kernel(), virt, phys, bytes, flags);
}

int vm_unmap_in(struct addrspace *as, uint64_t virt, uint64_t bytes)
{
    uint64_t *root = root_of(as);
    uint64_t v = virt & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = virt + bytes;

    for (; v < end; v += PAGE_SIZE) {
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 0);
        uint64_t *pd, *pt;

        if (!pdpt) continue;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 0);
        if (!pd) continue;
        if (pd[(v >> 21) & 511] & PTE_HUGE) continue;

        pt = table_down(pd, (unsigned)((v >> 21) & 511), 0);
        if (!pt) continue;

        if (pt[(v >> 12) & 511] & PTE_PRESENT) g_mapped -= PAGE_SIZE;
        pt[(v >> 12) & 511] = 0;
    }

    flush_tlb();
    if (as && as != as_kernel()) tlb_shootdown(as);
    return 0;
}

int vm_unmap(uint64_t virt, uint64_t bytes)
{
    return vm_unmap_in(as_kernel(), virt, bytes);
}

/*
 * A device's registers where the direct map would put them, whether or
 * not it reaches them - milestone 25, found by an installed disk that
 * booted under OVMF and mounted nothing. A 64-bit BAR may sit above 4 GB,
 * which OVMF does with every one and newer firmware may, and the direct
 * map stops there; six drivers refused such a device as having "no
 * usable BAR". Below 4 GB this is phys_to_virt. Above, the pages are
 * mapped at DIRECT_BASE + phys - slot 256, shared by every address
 * space, so the mapping is the same whatever CR3 holds - uncached, and
 * left mapped: a driver keeps its registers for the life of the machine.
 */
void *vm_mmio(uint64_t phys, uint64_t bytes)
{
    uint64_t *root = root_of(as_kernel());
    uint64_t p = phys & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = phys + bytes;

    /*
     * Past slot 256 is fine for the same reason - OVMF put QEMU's NVMe
     * registers at 768 GB, in slot 257 - as long as the mapping is made
     * before any process copies the upper half, which a driver's at boot
     * is. Slot 511 is the kernel image, so stop well short of it.
     */
    if (end <= DIRECT_SIZE) return phys_to_virt(phys);
    if (end > (254ull << 39)) {
        kprintf("vm: registers at 0x%lx are past where the direct map can reach\n", phys);
        return 0;
    }
    for (; p < end; p += PAGE_SIZE) {
        uint64_t v = DIRECT_BASE + p;
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 1);
        uint64_t *pd, *pt;

        if (!pdpt) return 0;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 1);
        if (!pd || (pd[(v >> 21) & 511] & PTE_HUGE)) return 0;
        pt = table_down(pd, (unsigned)((v >> 21) & 511), 1);
        if (!pt) return 0;
        if (!(pt[(v >> 12) & 511] & PTE_PRESENT)) g_mapped += PAGE_SIZE;
        pt[(v >> 12) & 511] = p | PTE_PRESENT | PTE_WRITE | 0x008ull | 0x010ull
                            | (cpu_has(CPU_NX) ? PTE_NX : 0);
    }
    flush_tlb();
    kprintf("vm: device registers at 0x%lx mapped above the 4 GB direct map\n", phys);
    return phys_to_virt(phys);
}

uint64_t vm_lookup_in(struct addrspace *as, uint64_t virt)
{
    uint64_t *root = root_of(as);
    uint64_t *pdpt = table_down(root, (unsigned)((virt >> 39) & 511), 0);
    uint64_t *pd, *pt;

    if (!pdpt) return 0;
    pd = table_down(pdpt, (unsigned)((virt >> 30) & 511), 0);
    if (!pd) return 0;

    if (pd[(virt >> 21) & 511] & PTE_HUGE)
        return (pd[(virt >> 21) & 511] & PTE_ADDR) + (virt & 0x1FFFFF);

    pt = table_down(pd, (unsigned)((virt >> 21) & 511), 0);
    if (!pt) return 0;
    if (!(pt[(virt >> 12) & 511] & PTE_PRESENT)) return 0;

    return (pt[(virt >> 12) & 511] & PTE_ADDR) + (virt & 0xFFF);
}

uint64_t vm_lookup(uint64_t virt)
{
    return vm_lookup_in(as_kernel(), virt);
}

/* ------------------------------------------------------------------ */

/*
 * Break one 2MB page into the 512 4KB pages that describe exactly the
 * same memory with exactly the same flags. Nothing about the mapping
 * changes; what changes is that its parts can now be talked about
 * separately, which is what a per-page permission needs.
 *
 * This is the operation vm_map refuses to do by accident, because doing
 * it by accident under code that assumes a flat identity map is how a
 * kernel develops a fault nobody can place.
 */
static int split_huge(uint64_t *pd, unsigned index)
{
    uint64_t huge = pd[index];
    uint64_t base = huge & PTE_ADDR;
    uint64_t flags = huge & ~(PTE_ADDR | PTE_HUGE);
    uint64_t frame = phys_alloc(1, MEM_4GB);
    uint64_t *pt;
    int i;

    if (!frame) {
        kprintf("vm: no frame to split a 2MB page with\n");
        return -1;
    }

    pt = (uint64_t *)phys_to_virt(frame);
    for (i = 0; i < 512; i++)
        pt[i] = (base + (uint64_t)i * PAGE_SIZE) | flags;

    /* The intermediate entry has to permit at least what any leaf under
       it permits, so it keeps the flags the huge page had plus user -
       the leaves are what deny now. */
    pd[index] = frame | PTE_PRESENT | PTE_WRITE | PTE_USER;
    g_splits++;
    return 0;
}

int vm_protect(uint64_t virt, uint64_t bytes, uint32_t flags)
{
    uint64_t *root = root_of(as_kernel());
    uint64_t v = virt & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = virt + bytes;
    uint64_t add = 0;

    if (flags & VM_WRITE) add |= PTE_WRITE;
    if (flags & VM_USER)  add |= PTE_USER;

    for (; v < end; v += PAGE_SIZE) {
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 0);
        uint64_t *pd, *pt;
        unsigned pdi;

        if (!pdpt) return -1;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 0);
        if (!pd) return -1;

        pdi = (unsigned)((v >> 21) & 511);
        if (pd[pdi] & PTE_HUGE && split_huge(pd, pdi) != 0) return -1;

        pt = table_down(pd, pdi, 0);
        if (!pt) return -1;
        if (!(pt[(v >> 12) & 511] & PTE_PRESENT)) return -1;

        pt[(v >> 12) & 511] |= add;

        /* Granting execute means CLEARING a bit, because the hardware
           flag is the negative one. */
        if (flags & VM_EXEC) pt[(v >> 12) & 511] &= ~PTE_NX;
    }

    flush_tlb();
    return 0;
}

/*
 * Make the direct map's view of [phys, phys + bytes) write-combining:
 * PWT set and PCD clear selects PAT entry 1, which cpu_init made WC. The
 * panel is the only caller, because a frame that is uncached on real
 * hardware costs a bus transaction per store - and a DOS game's 320 by
 * 200 at three times over is 576,000 of them a frame.
 *
 * Only 2MB pages are changed, and only the direct map's: the panel is a
 * graphics card's aperture, whose base is aligned to its size, so the 2MB
 * pages that cover it hold nothing else. A page that is not a 2MB page is
 * left alone and said so, rather than split under somebody's feet.
 */
#define PTE_PWT       0x008ull
#define PTE_PCD       0x010ull
#define PTE_PAT_HUGE  0x1000ull

int vm_write_combine(uint64_t phys, uint64_t bytes)
{
    uint64_t *root = root_of(as_kernel());
    uint64_t v = DIRECT_BASE + (phys & ~(HUGE_SIZE - 1));
    uint64_t end = DIRECT_BASE + phys + bytes;
    int pages = 0;

    if (!cpu_has(CPU_PAT)) return -1;
    for (; v < end; v += HUGE_SIZE) {
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 0);
        uint64_t *pd;
        unsigned pdi;

        if (!pdpt || (pdpt[(v >> 30) & 511] & PTE_HUGE)) return -1;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 0);
        if (!pd) return -1;
        pdi = (unsigned)((v >> 21) & 511);
        if (!(pd[pdi] & PTE_HUGE)) {
            kprintf("vm: the panel at 0x%lx is not in 2MB pages; left "
                    "uncached\n", phys);
            return -1;
        }
        pd[pdi] = (pd[pdi] & ~(PTE_PCD | PTE_PAT_HUGE)) | PTE_PWT;
        __asm__ volatile ("invlpg (%0)" :: "r"(v) : "memory");
        pages++;
    }
    __asm__ volatile ("wbinvd" ::: "memory");
    return pages;
}

/*
 * Point one 4KB page of the kernel's map at a different frame, keeping its
 * flags. For a DOS program's VGA window (18.3): the 64K at its 0xA0000 is
 * retargeted onto whichever plane the sequencer's map mask selects, so its
 * writes land in that plane at full speed rather than trapping per byte.
 * The page must already be split, which a ring 3 grant does.
 */
int vm_retarget(uint64_t virt, uint64_t phys)
{
    uint64_t *root = root_of(as_kernel());
    uint64_t *pdpt, *pd, *pt;
    unsigned pdi;

    pdpt = table_down(root, (unsigned)((virt >> 39) & 511), 0);
    if (!pdpt) return -1;
    pd = table_down(pdpt, (unsigned)((virt >> 30) & 511), 0);
    if (!pd) return -1;
    pdi = (unsigned)((virt >> 21) & 511);
    if (pd[pdi] & PTE_HUGE) return -1;
    pt = table_down(pd, pdi, 0);
    if (!pt) return -1;
    pt[(virt >> 12) & 511] = (pt[(virt >> 12) & 511] & ~PTE_ADDR)
                           | (phys & PTE_ADDR);
    __asm__ volatile ("invlpg (%0)" :: "r"(virt) : "memory");
    return 0;
}

/*
 * What ring 3 may do with a range it was granted, set outright rather than
 * only added: 0 nothing, 1 read, 2 read and write. For a DOS program's VGA
 * window (18.9), which in the modes a page cannot express is taken away so
 * every access faults into the emulation, and while the program reads a
 * plane other than the one it writes is left readable and nothing more.
 * CR0.WP is clear, so the kernel's own writes are unaffected either way.
 * The pages must already be split, which the region's grant did.
 */
int vm_user_set(uint64_t virt, uint64_t bytes, int mode)
{
    uint64_t *root = root_of(as_kernel());
    uint64_t v = virt & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = virt + bytes;

    for (; v < end; v += PAGE_SIZE) {
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 0);
        uint64_t *pd, *pt, *e;
        unsigned pdi;

        if (!pdpt) return -1;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 0);
        if (!pd) return -1;
        pdi = (unsigned)((v >> 21) & 511);
        if (pd[pdi] & PTE_HUGE) return -1;
        pt = table_down(pd, pdi, 0);
        if (!pt) return -1;
        e = &pt[(v >> 12) & 511];
        *e &= ~(PTE_USER | PTE_WRITE);
        if (mode >= 1) *e |= PTE_USER;
        if (mode != 1) *e |= PTE_WRITE;
        __asm__ volatile ("invlpg (%0)" :: "r"(v) : "memory");
    }
    return 0;
}

/*
 * The other direction: ring 3 loses a range it was granted. vm_protect
 * only ever adds, which suited selectors that live as long as the module
 * they describe; a DOS extender's program is given a whole region for as
 * long as it runs and the region goes back to the heap afterwards, so the
 * grant has to go with it or the next owner of that memory is readable
 * from ring 3 through any flat selector.
 */
int vm_revoke_user(uint64_t virt, uint64_t bytes)
{
    uint64_t *root = root_of(as_kernel());
    uint64_t v = virt & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = virt + bytes;

    for (; v < end; v += PAGE_SIZE) {
        uint64_t *pdpt = table_down(root, (unsigned)((v >> 39) & 511), 0);
        uint64_t *pd, *pt;
        unsigned pdi;

        if (!pdpt) return -1;
        pd = table_down(pdpt, (unsigned)((v >> 30) & 511), 0);
        if (!pd) return -1;
        pdi = (unsigned)((v >> 21) & 511);
        if (pd[pdi] & PTE_HUGE) continue;   /* never split, never granted */
        pt = table_down(pd, pdi, 0);
        if (!pt) return -1;
        pt[(v >> 12) & 511] &= ~PTE_USER;
    }

    flush_tlb();
    return 0;
}

/*
 * Whether ring 3 may touch this address, in the address space that is
 * loaded RIGHT NOW. Every level has to permit it, which is the rule that
 * makes deny-by-default work at all: the boot map permits at the
 * intermediate levels and denies at the leaf.
 *
 * Asking the kernel's address space instead is a real bug and was one:
 * a user buffer is mapped in its own process and nowhere else, so the
 * check said no to every valid pointer. It fails safe in that direction,
 * which is why it showed up as a system call that quietly did nothing
 * rather than as a hole.
 */
int vm_user_accessible(uint64_t virt)
{
    uint64_t *root = root_of(as_current());
    uint64_t *pdpt, *pd, *pt;
    uint64_t e;

    e = root[(virt >> 39) & 511];
    if (!(e & PTE_PRESENT) || !(e & PTE_USER)) return 0;
    pdpt = (uint64_t *)phys_to_virt(e & PTE_ADDR);

    e = pdpt[(virt >> 30) & 511];
    if (!(e & PTE_PRESENT) || !(e & PTE_USER)) return 0;
    pd = (uint64_t *)phys_to_virt(e & PTE_ADDR);

    e = pd[(virt >> 21) & 511];
    if (!(e & PTE_PRESENT) || !(e & PTE_USER)) return 0;
    if (e & PTE_HUGE) return 1;
    pt = (uint64_t *)phys_to_virt(e & PTE_ADDR);

    e = pt[(virt >> 12) & 511];
    return (e & PTE_PRESENT) && (e & PTE_USER) ? 1 : 0;
}

int vm_executable(struct addrspace *as, uint64_t virt)
{
    uint64_t *root = root_of(as);
    uint64_t *pdpt, *pd, *pt;
    uint64_t e;

    e = root[(virt >> 39) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    pdpt = (uint64_t *)phys_to_virt(e & PTE_ADDR);

    e = pdpt[(virt >> 30) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    pd = (uint64_t *)phys_to_virt(e & PTE_ADDR);

    e = pd[(virt >> 21) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    if (e & PTE_HUGE) return !(e & PTE_NX);
    pt = (uint64_t *)phys_to_virt(e & PTE_ADDR);

    e = pt[(virt >> 12) & 511];
    if (!(e & PTE_PRESENT)) return 0;
    return !(e & PTE_NX);
}

uint64_t vm_mapped(void) { return g_mapped; }
uint64_t vm_split_count(void) { return g_splits; }

/* ------------------------------------------------------------------ */

void vm_selftest(void)
{
    uint64_t frame = phys_alloc(1, 0);
    /* A virtual address covered by no map the boot built, so the test
       cannot accidentally succeed through one of them. */
    const uint64_t at = 0x0000400000000000ull;
    volatile uint32_t *p;

    if (!frame) { kprintf("vm: no frame to test with, skipped\n"); return; }

    if (vm_map(at, frame, PAGE_SIZE, VM_WRITE) != 0) {
        kprintf("vm: map failed, FAILED\n");
        return;
    }

    if (vm_lookup(at) != frame) {
        kprintf("vm: lookup gave 0x%016lx, expected 0x%016lx, FAILED\n",
                vm_lookup(at), frame);
        return;
    }

    p = (volatile uint32_t *)at;
    *p = 0xC0FFEE42u;

    /* Read it back through the identity map, which is the only way to be
       sure the mapping points where it says rather than somewhere that
       merely also works. */
    if (*(volatile uint32_t *)phys_to_virt(frame) != 0xC0FFEE42u) {
        kprintf("vm: wrote through the mapping and the frame did not "
                "change, FAILED\n");
        return;
    }

    vm_unmap(at, PAGE_SIZE);
    if (vm_lookup(at) != 0) {
        kprintf("vm: still mapped after unmap, FAILED\n");
        return;
    }

    phys_free(frame, 1);

    /*
     * And the split, which is what per-page permission rests on. The
     * kernel's own text is a 2MB page at boot; after splitting it, the
     * same address must still resolve to the same physical memory, or
     * every pointer in the kernel has just moved.
     */
    {
        uint64_t probe = (uint64_t)&g_mapped;
        uint64_t before = vm_lookup(probe);

        if (vm_protect(probe & ~(PAGE_SIZE - 1), PAGE_SIZE, VM_WRITE) != 0) {
            kprintf("vm: protect failed, FAILED\n");
            return;
        }
        if (vm_lookup(probe) != before) {
            kprintf("vm: 0x%016lx moved from 0x%016lx to 0x%016lx across a "
                    "split, FAILED\n", probe, before, vm_lookup(probe));
            return;
        }
        if (g_mapped != vm_mapped()) {
            kprintf("vm: the split broke the page it was reading, FAILED\n");
            return;
        }
    }

    /*
     * And that NX is a bit in the page tables rather than a promise in a
     * comment. W^X in vma.c is policy; this is the hardware actually
     * refusing, and without it the policy is only advice.
     */
    if (cpu_has(CPU_NX)) {
        const uint64_t nxat = 0x0000400000001000ull;
        uint64_t f1 = phys_alloc(1, MEM_4GB);
        uint64_t f2 = phys_alloc(1, MEM_4GB);
        int data_nx, code_x;

        if (!f1 || !f2) {
            kprintf("vm: no frames for the NX check\n");
            return;
        }

        vm_map(nxat, f1, PAGE_SIZE, VM_WRITE);
        vm_map(nxat + PAGE_SIZE, f2, PAGE_SIZE, VM_EXEC);

        data_nx = !vm_executable(as_kernel(), nxat);
        code_x  =  vm_executable(as_kernel(), nxat + PAGE_SIZE);

        vm_unmap(nxat, PAGE_SIZE * 2);
        phys_free(f1, 1);
        phys_free(f2, 1);

        if (!data_nx || !code_x) {
            kprintf("vm: NX is wrong - data %s, code %s, FAILED\n",
                    data_nx ? "protected" : "EXECUTABLE",
                    code_x ? "executable" : "BLOCKED");
            return;
        }
    }

    kprintf("vm: selftest OK, %lu huge pages split, NX %s\n", g_splits,
            cpu_has(CPU_NX) ? "enforced" : "unavailable");
}
