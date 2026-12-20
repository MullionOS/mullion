/*
 * kalloc.c - the kernel heap.
 *
 * First fit over one static arena, with a free list and coalescing on both
 * sides. Deliberately dull: nothing here is on a hot path, and a heap that
 * is easy to reason about is worth more right now than a fast one.
 *
 * There are TWO arenas, and which one a caller wants is not a detail.
 * A segment base is 32 bits in every processor mode, so anything a Win16
 * selector will ever describe - a loaded module's segments above all -
 * has to live below 4GB. kalloc_low is that memory; kalloc is everything
 * else and may come from anywhere the machine has.
 *
 * Both are frames from the real memory map now rather than a .bss array,
 * which is what milestone 12.1 was for. What is still missing is growth:
 * each arena is taken once at init and never extended, so running out is
 * a refusal rather than a pause.
 */

#include "seg.h"
#include "kalloc.h"
#include "mem.h"
#include "vm.h"
#include "serial.h"
#include "io.h"

/*
 * How much to take at init. The low arena has to hold every NE module's
 * segments and anything else a selector points at; the main one holds
 * bitmaps and the scaled backbuffer, which is the largest single thing
 * the kernel allocates.
 *
 * **48MB SINCE 18.3**, where it was 16: a DOS extender's program is given
 * a 24MB region as its whole address space, and its flat selectors need
 * it below 4GB like any other segment. The floor machine has four
 * gigabytes, so this is not a trade worth agonising over.
 *
 * **80MB SINCE DECEMBER 2026**, when a Win32s program's region went from
 * 16MB to 32: the two may be running at once, and the NE modules beside
 * them took most of the 8MB that 48 left.
 */
#define LOW_ARENA    (80ull * 1024 * 1024)
#define MAIN_ARENA   (64ull * 1024 * 1024)
#define ALIGN        8u
#define MAGIC_USED   0xA110C8EDu
#define MAGIC_FREE   0xF4EEF4EEu

struct block {
    uint32_t      magic;
    size_t        size;         /* payload bytes, not counting the header */
    struct block *next;         /* next block in address order */
    struct block *prev;
};

/*
 * An arena is a run of frames with a free list over it. Two of them,
 * because the 4GB line is not a preference: memory a segment descriptor
 * must point at has to be below it, and memory nothing describes may be
 * anywhere.
 */
struct arena {
    const char   *name;
    struct block *head;
    uint64_t      base;
    uint64_t      size;
    size_t        used;
};

static struct arena g_low  = { "low",  0, 0, 0, 0 };
static struct arena g_main = { "main", 0, 0, 0, 0 };

static size_t align_up(size_t n)
{
    return (n + (ALIGN - 1)) & ~(size_t)(ALIGN - 1);
}

static void *payload(struct block *b)
{
    return (void *)((uint8_t *)b + sizeof(struct block));
}

static struct block *header(void *p)
{
    return (struct block *)((uint8_t *)p - sizeof(struct block));
}

/* Which arena a pointer came out of, so kfree can keep the totals. */
static struct arena *arena_of(void *p)
{
    uint64_t a = (uint64_t)p;

    if (g_low.base  && a >= g_low.base  && a < g_low.base  + g_low.size)
        return &g_low;
    if (g_main.base && a >= g_main.base && a < g_main.base + g_main.size)
        return &g_main;
    return NULL;
}

/*
 * `direct` is the difference between the two arenas and is not a detail.
 *
 * The LOW arena is addressed through the identity map, because a Win16
 * selector is going to describe it and a segment base is 32 bits. That
 * map exists only in the kernel's own address space, which is fine,
 * because Win16 code only ever runs there.
 *
 * The MAIN arena is addressed through the direct map, because the kernel
 * uses it from inside whatever process is current - a thread's kernel
 * stack comes from here, and a stack that vanishes on a CR3 load is not
 * a bug anyone gets to read about.
 */
static int arena_init(struct arena *ar, uint64_t bytes, uint64_t below,
                      int direct)
{
    uint32_t frames = (uint32_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    uint64_t base = phys_alloc(frames, below);

    if (!base) {
        kprintf("mem: no %llu MB for the %s arena\n",
                (unsigned long long)(bytes / (1024 * 1024)), ar->name);
        return -1;
    }

    /*
     * The direct map is four gigabytes wide, so physical memory beyond
     * it has to be mapped into it before it can be touched. Below that
     * line the boot tables already cover it and mapping it again would
     * collide with a 2MB page.
     */
    if (direct && base >= DIRECT_SIZE &&
        vm_map((uint64_t)phys_to_virt(base), base,
               (uint64_t)frames * PAGE_SIZE, VM_WRITE) != 0) {
        kprintf("mem: could not map the %s arena at 0x%016lx\n",
                ar->name, base);
        phys_free(base, frames);
        return -1;
    }

    ar->base = direct ? (uint64_t)phys_to_virt(base) : base;
    ar->size = (uint64_t)frames * PAGE_SIZE;
    ar->used = 0;

    /* From ar->base, not from the physical address it was derived from.
       Building the free list at the wrong one hands every caller a
       pointer that is only valid in the kernel's own address space, and
       a thread stack like that vanishes on the first CR3 load. */
    ar->head = (struct block *)ar->base;
    ar->head->magic = MAGIC_FREE;
    ar->head->size  = (size_t)(ar->size - sizeof(struct block));
    ar->head->next  = NULL;
    ar->head->prev  = NULL;
    return 0;
}

void kalloc_init(void)
{
    /*
     * The low arena first. It is the one with a constraint, so if memory
     * is tight it should win the argument rather than lose it to a
     * backbuffer that could have lived anywhere.
     */
    arena_init(&g_low, LOW_ARENA, MEM_4GB, 0);
    arena_init(&g_main, MAIN_ARENA, 0, 1);

    kprintf("mem: heap low %lu MB at 0x%08lx, main %lu MB at 0x%016lx\n",
            g_low.size / (1024 * 1024), g_low.base,
            g_main.size / (1024 * 1024), g_main.base);
}

/*
 * **WHICH CALL BROKE THE LOW ARENA**, as an instrument rather than a
 * check: nothing calls it. A corrupted heap faults in kalloc long after
 * the write that did it, so the way to name the writer is to walk the
 * arena after every Win16 call - one line in win16_dispatch - and let
 * the first broken walk say whose call it followed. That found
 * PowerPoint's GetDIBits overrun in one run. Nonzero when broken, and
 * the first break is reported once.
 */
int kalloc_check(const char *where)
{
    struct block *b, *prev = 0;
    static int said;

    for (b = g_low.head; b; prev = b, b = b->next) {
        if ((b->magic != MAGIC_USED && b->magic != MAGIC_FREE)
            || b->prev != prev
            || (b->next && (uint8_t *)b->next != (uint8_t *)payload(b) + b->size)) {
            if (!said++)
                kprintf("mem: the low arena is broken after %s at block %lx magic %x size %lx next %lx prev %lx (want prev %lx)\n",
                        where, (unsigned long)b, b->magic, (unsigned long)b->size,
                        (unsigned long)b->next, (unsigned long)b->prev, (unsigned long)prev);
            return 1;
        }
    }
    return 0;
}

/*
 * **THE LISTS ARE WALKED WITH INTERRUPTS OFF**, because kernel threads
 * are preemptive and the Wi-Fi stack allocates from its interrupt
 * handler: a thread preempted half way through relinking a block, and a
 * second caller arriving in between, is a heap that faults somewhere
 * else much later. A few instructions of masking is the whole price.
 */
static void *alloc_from_locked(struct arena *ar, size_t n);

static void *alloc_from(struct arena *ar, size_t n)
{
    uint64_t fl = irq_save();
    void *p = alloc_from_locked(ar, n);

    irq_restore(fl);
    return p;
}

static void *alloc_from_locked(struct arena *ar, size_t n)
{
    struct block *b;

    if (!ar->head) return NULL;

    for (b = ar->head; b; b = b->next) {
        if (b->magic != MAGIC_FREE || b->size < n) continue;

        /* Split only when the tail can hold a header and something use. */
        if (b->size >= n + sizeof(struct block) + ALIGN) {
            struct block *tail =
                (struct block *)((uint8_t *)payload(b) + n);

            tail->magic = MAGIC_FREE;
            tail->size  = b->size - n - sizeof(struct block);
            tail->next  = b->next;
            tail->prev  = b;
            if (tail->next) tail->next->prev = tail;

            b->next = tail;
            b->size = n;
        }

        b->magic = MAGIC_USED;
        ar->used += b->size;
        return payload(b);
    }
    return NULL;
}

void *kalloc(size_t n)
{
    void *p;

    if (n == 0) return NULL;
    n = align_up(n);

    /* Main first, then low: an unconstrained caller should not eat the
       memory the constrained ones have no alternative to. */
    p = alloc_from(&g_main, n);
    if (!p) p = alloc_from(&g_low, n);

    if (!p)
        kprintf("mem: out of heap asking for %u bytes\n", (uint32_t)n);
    return p;
}

/*
 * Memory a segment descriptor will point at. Everything the NE loader
 * allocates comes through here, because a module segment that lands above
 * 4GB cannot be described at all and seg_linear would halt rather than
 * truncate it.
 */
void *kalloc_low(size_t n)
{
    void *p;

    if (n == 0) return NULL;
    n = align_up(n);

    p = alloc_from(&g_low, n);
    if (!p)
        kprintf("mem: out of low heap asking for %u bytes, which must be "
                "below 4GB\n", (uint32_t)n);
    return p;
}

static void kfree_locked(void *p);

void kfree(void *p)
{
    uint64_t fl;

    if (!p) return;
    fl = irq_save();
    kfree_locked(p);
    irq_restore(fl);
}

static void kfree_locked(void *p)
{
    struct arena *ar;
    struct block *b;

    ar = arena_of(p);
    b = header(p);

    if (!ar || b->magic != MAGIC_USED) {
        /* A double free or a wild pointer. Say so and do nothing: taking
           the kernel down over it helps nobody at this stage. */
        kprintf("mem: kfree of 0x%016lx with magic 0x%08x, ignored\n",
                (uint64_t)p, b->magic);
        return;
    }

    b->magic = MAGIC_FREE;
    ar->used -= b->size;

    /* Coalesce forward, then backward. Blocks are kept in address order,
       so an adjacent free neighbour is always the immediate next or prev. */
    if (b->next && b->next->magic == MAGIC_FREE) {
        struct block *n = b->next;
        b->size += sizeof(struct block) + n->size;
        b->next = n->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->magic == MAGIC_FREE) {
        struct block *pv = b->prev;
        pv->size += sizeof(struct block) + b->size;
        pv->next = b->next;
        if (pv->next) pv->next->prev = pv;
    }
}

size_t kalloc_used(void)  { return g_low.used + g_main.used; }
size_t kalloc_total(void) { return (size_t)(g_low.size + g_main.size); }

/*
 * What is left of the LOW arena, which is the one a Win16 program could
 * ever be given: a segment base is 32 bits, so anything a selector
 * describes lives below four gigabytes. `GetFreeSpace` answers out of
 * this, and it is the low one rather than the total because the total
 * would be a number the caller could never spend.
 */
size_t kalloc_low_free(void)
{
    return (size_t)(g_low.size - g_low.used);
}
