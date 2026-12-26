/*
 * vma.c - mmap, munmap, mprotect and brk.
 *
 * The rule this file exists to enforce is W^X: no mapping is ever both
 * writable and executable. It is cheap to enforce here and impossible to
 * retrofit, because by the time something depends on being able to write
 * its own code, saying no breaks it.
 *
 * That rule only means anything because the page tables can express it.
 * NX was enabled in 12.8 and never used; vm_map_in sets bit 63 on
 * anything without VM_EXEC, so a data page is genuinely not executable
 * rather than merely not intended to be.
 */

#include "vma.h"
#include "thread.h"
#include "addrspace.h"
#include "vm.h"
#include "mem.h"
#include "serial.h"
#include "fd.h"

#define EINVAL  22
#define ENOMEM  12
#define EPERM   1
#define EBADF   9
#define ENODEV  19

/*
 * Where an mmap with no address of its own goes. Below the stack and a
 * long way above the heap, growing DOWN, so that brk and mmap approach
 * each other from opposite ends and the gap between them is the process's
 * remaining room.
 */
#define MMAP_TOP    (USER_TOP - 0x10000000ull)

static uint64_t page_down(uint64_t v) { return v & ~(uint64_t)(PAGE_SIZE - 1); }
static uint64_t page_up(uint64_t v)
{
    return (v + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
}

/* PROT_* as the flags vm_map_in wants. Always user: these are a
   process's own pages and nothing else maps through here. */
static uint32_t vm_flags(uint32_t prot)
{
    uint32_t f = VM_USER;

    if (prot & PROT_WRITE) f |= VM_WRITE;
    if (prot & PROT_EXEC)  f |= VM_EXEC;
    return f;
}

/* ------------------------------------------------------------------ */

void vma_init(struct process *p, uint64_t image_end)
{
    int i;

    for (i = 0; i < VMA_MAX; i++) p->vmas[i].in_use = 0;

    p->brk_start = page_up(image_end);
    p->brk_end   = p->brk_start;
    p->mmap_next = MMAP_TOP;
}

static struct vma *vma_alloc(struct process *p)
{
    int i;

    for (i = 0; i < VMA_MAX; i++)
        if (!p->vmas[i].in_use) return &p->vmas[i];

    kprintf("vma: \"%s\" is out of mapping slots\n", p->name);
    return NULL;
}

/* Whether anything already claims any part of this range. */
static int range_taken(struct process *p, uint64_t start, uint64_t end)
{
    int i;

    for (i = 0; i < VMA_MAX; i++) {
        struct vma *v = &p->vmas[i];

        if (!v->in_use) continue;
        if (start < v->end && v->start < end) return 1;
    }

    /* The break and the program image are not VMAs but are just as
       taken. A fixed mapping landing on either is a caller doing
       something it will not enjoy the consequences of. */
    if (start < p->brk_end && p->brk_start < end) return 1;
    return 0;
}

static struct vma *vma_for(struct process *p, uint64_t addr)
{
    int i;

    for (i = 0; i < VMA_MAX; i++) {
        struct vma *v = &p->vmas[i];

        if (v->in_use && addr >= v->start && addr < v->end) return v;
    }
    return NULL;
}

/* Room for `len`, searching down from the last place we put something. */
static uint64_t find_gap(struct process *p, uint64_t len)
{
    uint64_t at = page_down(p->mmap_next - len);

    while (at > p->brk_end + PAGE_SIZE) {
        if (!range_taken(p, at, at + len)) return at;
        at -= PAGE_SIZE;
    }

    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * Back a range with real memory. Frames are taken one page at a time and
 * zeroed through the direct map, because they are about to belong to a
 * process and whatever the last owner left in them is not that process's
 * business.
 */
static int populate(struct process *p, uint64_t start, uint64_t end,
                    uint32_t prot)
{
    uint64_t v;
    int rc = 0;

    for (v = start; v < end; v += PAGE_SIZE) {
        uint64_t frame = phys_alloc(1, MEM_4GB);
        uint8_t *q;
        uint64_t i;

        if (!frame) { rc = -1; break; }

        q = (uint8_t *)phys_to_virt(frame);
        for (i = 0; i < PAGE_SIZE; i++) q[i] = 0;

        /*
         * No flush per page. vm_map_in flushes the whole TLB on every
         * call, which is right for one mapping and ruinous for a
         * thousand: a large mmap spent all of its time reloading CR3
         * and none of it mapping. One flush at the end is correct,
         * because nothing can have cached a translation for a page that
         * was not mapped a moment ago.
         */
        if (vm_map_nf(p->as, v, frame, PAGE_SIZE, vm_flags(prot)) != 0) {
            phys_free(frame, 1);
            rc = -1;
            break;
        }
    }

    vm_flush();
    return rc;
}

static void depopulate(struct process *p, uint64_t start, uint64_t end)
{
    uint64_t v;

    for (v = start; v < end; v += PAGE_SIZE) {
        uint64_t frame = vm_lookup_in(p->as, v);

        if (!frame) continue;
        vm_unmap_in(p->as, v, PAGE_SIZE);
        phys_free(frame, 1);
    }
}

/* ------------------------------------------------------------------ */

/*
 * One range of pages, copied frame by frame.
 *
 * Through the direct map at both ends, because neither address space
 * is necessarily the one loaded - the parent's is, the child's is not,
 * and switching back and forth per page would be absurd.
 */
static int copy_range(struct addrspace *dst, struct addrspace *src,
                      uint64_t start, uint64_t end, uint32_t prot)
{
    uint64_t v;

    for (v = page_down(start); v < end; v += PAGE_SIZE) {
        uint64_t from = vm_lookup_in(src, v) & ~0xFFFull;
        uint64_t to;
        const uint8_t *a;
        uint8_t *b;
        uint64_t i;

        /* A hole in the middle of a region is ordinary: a mapping is
           what was ASKED for, and nothing has to have touched every
           page of it. */
        if (!from) continue;

        to = phys_alloc(1, MEM_4GB);
        if (!to) {
            kprintf("vma: out of memory copying 0x%016lx\n", v);
            return -1;
        }

        a = (const uint8_t *)phys_to_virt(from);
        b = (uint8_t *)phys_to_virt(to);
        for (i = 0; i < PAGE_SIZE; i++) b[i] = a[i];

        if (vm_map_nf(dst, v, to, PAGE_SIZE, vm_flags(prot)) != 0)
            return -1;
    }

    return 0;
}

int vma_clone(struct process *dst, struct process *src)
{
    int i;

    dst->brk_start = src->brk_start;
    dst->brk_end   = src->brk_end;
    dst->mmap_next = src->mmap_next;

    for (i = 0; i < VMA_MAX; i++) dst->vmas[i] = src->vmas[i];

    for (i = 0; i < VMA_MAX; i++) {
        if (!src->vmas[i].in_use) continue;

        if (copy_range(dst->as, src->as, src->vmas[i].start,
                       src->vmas[i].end, src->vmas[i].prot) != 0)
            return -1;
    }

    /* The break is not a VMA - it is one region that only ever changes
       length - so it is copied by name rather than by the loop. */
    if (src->brk_end > src->brk_start &&
        copy_range(dst->as, src->as, src->brk_start, src->brk_end,
                   PROT_READ | PROT_WRITE) != 0)
        return -1;

    vm_flush();
    return 0;
}

int vma_adopt(struct process *p, uint64_t start, uint64_t end,
              uint32_t prot)
{
    struct vma *v;

    if (!p || end <= start) return -1;

    v = vma_alloc(p);
    if (!v) {
        kprintf("vma: no room to record 0x%016lx in \"%s\"\n",
                start, p->name);
        return -1;
    }

    v->in_use = 1;
    v->start  = start;
    v->end    = end;
    v->prot   = prot;

    /*
     * Not MAP_ANONYMOUS, because it is not one - it came from a file -
     * and not a file mapping either, because nothing here will ever
     * read it back. What matters is that the range is owned.
     */
    v->flags  = MAP_PRIVATE | MAP_FIXED;
    return 0;
}

uint64_t vma_mmap(struct process *p, uint64_t addr, uint64_t len,
                  uint32_t prot, uint32_t flags, int fd, int64_t offset)
{
    struct vma *v;
    uint64_t start, end;
    uint64_t want = len;                /* before rounding, for the file */

    if (!len) return (uint64_t)-EINVAL;

    /*
     * W^X. Refused rather than quietly downgraded, because a caller that
     * asked for both and got one will fail somewhere it cannot diagnose,
     * and a JIT that genuinely needs both should map twice and say so.
     */
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
        kprintf("vma: \"%s\" asked for writable and executable at once\n",
                p->name);
        return (uint64_t)-EPERM;
    }

    /*
     * A file mapping needs a file, and a shared one needs a page cache
     * that does not exist. Both refusals are load-bearing: the first
     * because an anonymous mapping with a descriptor means the caller
     * has confused itself, the second because a MAP_SHARED mapping
     * that never writes back would look like it worked.
     */
    if (!(flags & MAP_ANONYMOUS)) {
        if (fd < 0) return (uint64_t)-EBADF;
        if (flags & MAP_SHARED) {
            kprintf("vma: \"%s\" asked for a shared file mapping, which "
                    "needs a page cache\n", p->name);
            return (uint64_t)-ENODEV;
        }
        if (offset & 0xFFF) return (uint64_t)-EINVAL;
    } else if (fd >= 0) {
        return (uint64_t)-EINVAL;
    }

    len = page_up(len);

    /*
     * Refuse what the machine plainly cannot hold, before trying.
     * Without this a request for a terabyte is answered by allocating
     * and zeroing every free frame first and only then failing, which
     * from outside is indistinguishable from a hang - and a libc asking
     * for something absurd to see what happens is ordinary behaviour,
     * not a misuse. musl does exactly that.
     */
    if (len > mem_free()) {
        kprintf("vma: \"%s\" asked for %lu bytes with %lu free\n",
                p->name, len, mem_free());
        return (uint64_t)-ENOMEM;
    }

    if (flags & MAP_FIXED) {
        start = page_down(addr);
        if (start < USER_BASE || start + len > USER_TOP)
            return (uint64_t)-EINVAL;

        /*
         * MAP_FIXED REPLACES whatever is there. That is not a liberty,
         * it is the specified behaviour - "the overlapping part of the
         * existing mapping is discarded" - and it is how an allocator
         * carves a large reservation into pieces with different
         * permissions.
         *
         * This refused instead, which looked defensible and is simply
         * wrong, and a real libc found it on its first heap expansion.
         */
        vma_munmap(p, start, len);

        /* The break is not a VMA, so unmapping did not touch it. A
           fixed mapping that lands inside it takes that memory over. */
        if (start < p->brk_end && p->brk_start < start + len) {
            depopulate(p, start > p->brk_start ? start : p->brk_start,
                       p->brk_end < start + len ? p->brk_end : start + len);
            if (start <= p->brk_start) p->brk_end = p->brk_start;
            else if (start < p->brk_end) p->brk_end = start;
        }
    } else {
        start = find_gap(p, len);
        if (!start) {
            kprintf("vma: no gap for %lu bytes in \"%s\"\n",
                    len, p->name);
            return (uint64_t)-ENOMEM;
        }
    }

    end = start + len;

    v = vma_alloc(p);
    if (!v) return (uint64_t)-ENOMEM;

    if (populate(p, start, end, prot) != 0) {
        kprintf("vma: could not back 0x%016lx..0x%016lx\n",
                start, end);
        depopulate(p, start, end);
        return (uint64_t)-ENOMEM;
    }

    /*
     * And the contents, for a file mapping.
     *
     * READ EAGERLY, not on demand. A real system maps the page cache
     * and faults pages in as they are touched; this copies the whole
     * thing up front, which uses more memory for a library that is
     * barely used and is otherwise indistinguishable from outside.
     * Demand paging is a page cache and a fault handler that can do
     * I/O, and neither exists yet - so this is a deliberate simple
     * version rather than a half-built complicated one.
     *
     * The read is a PREAD: it must not move the descriptor's position,
     * because a dynamic linker maps several segments of one open file
     * and reads its headers between them.
     */
    if (!(flags & MAP_ANONYMOUS)) {
        /*
         * Into the frames, through the direct map, a page at a time -
         * not through `start`, which populate has just mapped with the
         * caller's protection: a library's code is read-only, and with
         * CR0.WP set the kernel may not write it either. Under a BIOS
         * the firmware left WP clear and the write went through; under
         * UEFI it was a kernel page fault in fat_read.
         */
        int64_t got = 0;
        uint64_t done = 0;

        while (done < want) {
            uint64_t va = start + done;
            uint64_t chunk = PAGE_SIZE - (va & (PAGE_SIZE - 1));
            uint64_t phys = vm_lookup_in(p->as, va);
            int64_t n;

            if (chunk > want - done) chunk = want - done;
            if (!phys) { got = -14; break; }            /* EFAULT */
            n = fd_pread(p, fd, phys_to_virt(phys), chunk,
                         offset + (int64_t)done);
            if (n < 0) { got = n; break; }
            got += n;
            done += (uint64_t)n;
            if ((uint64_t)n < chunk) break;             /* the file ended */
        }

        if (got < 0) {
            kprintf("vma: could not read the file behind 0x%016lx\n", start);
            depopulate(p, start, end);
            return (uint64_t)got;
        }

        /* A short read is not an error: the last segment of a library
           routinely runs past the end of the file, and what is beyond
           it has to be the zeroes populate already put there. */
    }

    v->in_use = 1;
    v->start  = start;
    v->end    = end;
    v->prot   = prot;
    v->flags  = flags;

    if (!(flags & MAP_FIXED)) p->mmap_next = start;

    return start;
}

/*
 * Unmapping the middle of a region splits it in two, which is why a VMA
 * is a range rather than a handle. Refusing that case would work for a
 * while and then break whichever allocator first trims a block.
 */
uint64_t vma_munmap(struct process *p, uint64_t addr, uint64_t len)
{
    uint64_t start = page_down(addr);
    uint64_t end;
    int i;

    if (!len) return (uint64_t)-EINVAL;
    end = page_up(addr + len);

    for (i = 0; i < VMA_MAX; i++) {
        struct vma *v = &p->vmas[i];
        uint64_t vs, ve;

        if (!v->in_use) continue;
        if (end <= v->start || v->end <= start) continue;

        vs = v->start;
        ve = v->end;

        depopulate(p, start > vs ? start : vs, end < ve ? end : ve);

        if (start <= vs && end >= ve) {
            v->in_use = 0;                      /* all of it */
        } else if (start > vs && end < ve) {
            struct vma *tail = vma_alloc(p);    /* a hole in the middle */

            if (!tail) return (uint64_t)-ENOMEM;
            tail->in_use = 1;
            tail->start  = end;
            tail->end    = ve;
            tail->prot   = v->prot;
            tail->flags  = v->flags;
            v->end = start;
        } else if (start <= vs) {
            v->start = end;                     /* off the front */
        } else {
            v->end = start;                     /* off the back */
        }
    }

    return 0;
}

uint64_t vma_mprotect(struct process *p, uint64_t addr, uint64_t len,
                      uint32_t prot)
{
    uint64_t start = page_down(addr);
    uint64_t end   = page_up(addr + len);
    uint64_t v;

    if (!len) return (uint64_t)-EINVAL;

    if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
        kprintf("vma: \"%s\" asked to make a mapping writable and "
                "executable\n", p->name);
        return (uint64_t)-EPERM;
    }

    /* Every page of the range has to be inside something this process
       actually owns; a partially valid range is a caller bug and is not
       half-applied. */
    for (v = start; v < end; v += PAGE_SIZE)
        if (!vma_for(p, v)) return (uint64_t)-ENOMEM;

    for (v = start; v < end; v += PAGE_SIZE) {
        uint64_t frame = vm_lookup_in(p->as, v);

        if (!frame) continue;
        if (vm_map_in(p->as, v, frame, PAGE_SIZE, vm_flags(prot)) != 0)
            return (uint64_t)-ENOMEM;
    }

    for (v = start; v < end; v += PAGE_SIZE) {
        struct vma *a = vma_for(p, v);
        if (a) a->prot = prot;
    }

    return 0;
}

/*
 * brk, which is malloc's other way in and the older one. Kept because a
 * libc may use either and the machinery is already here: the break is
 * one anonymous region that only ever changes length.
 */
uint64_t vma_brk(struct process *p, uint64_t addr)
{
    uint64_t want;

    if (!addr) return p->brk_end;               /* asking, not setting */

    want = page_up(addr);
    if (want < p->brk_start) return p->brk_end;
    if (want > MMAP_TOP) return p->brk_end;

    if (want > p->brk_end) {
        if (range_taken(p, p->brk_end, want)) return p->brk_end;
        if (populate(p, p->brk_end, want, PROT_READ | PROT_WRITE) != 0)
            return p->brk_end;
    } else if (want < p->brk_end) {
        depopulate(p, want, p->brk_end);
    }

    p->brk_end = want;
    return p->brk_end;
}

void vma_release(struct process *p)
{
    int i;

    for (i = 0; i < VMA_MAX; i++) {
        struct vma *v = &p->vmas[i];

        if (!v->in_use) continue;
        depopulate(p, v->start, v->end);
        v->in_use = 0;
    }

    if (p->brk_end > p->brk_start) depopulate(p, p->brk_start, p->brk_end);
    p->brk_end = p->brk_start;
}

void vma_dump(struct process *p)
{
    int i;

    kprintf("vma: \"%s\" break 0x%016lx..0x%016lx\n",
            p->name, p->brk_start, p->brk_end);

    for (i = 0; i < VMA_MAX; i++) {
        struct vma *v = &p->vmas[i];

        if (!v->in_use) continue;
        kprintf("vma:   0x%016lx..0x%016lx %c%c%c\n",
                v->start, v->end,
                (v->prot & PROT_READ)  ? 'r' : '-',
                (v->prot & PROT_WRITE) ? 'w' : '-',
                (v->prot & PROT_EXEC)  ? 'x' : '-');
    }
}
