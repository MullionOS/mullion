/*
 * mem.c - the physical frame allocator.
 *
 * A bitmap over every 4KB frame the machine has, built from the
 * Multiboot2 memory map. One bit per frame, set meaning taken.
 *
 * The bitmap itself has a bootstrap problem: it has to live somewhere,
 * and the only thing that knows where there is room is the map it is
 * being built from. So the map is walked twice - once to find how much
 * memory there is and where the bitmap can go, and once to mark what is
 * actually free. Everything starts marked as taken, which is the safe
 * direction to be wrong in: a frame wrongly believed used is wasted,
 * where a frame wrongly believed free is somebody else's data.
 */

#include "mem.h"
#include "io.h"
#include "serial.h"

/* Multiboot2 tags this needs. */
#define MB2_TAG_END         0
#define MB2_TAG_MODULE      3
#define MB2_TAG_MMAP        6
#define MB2_TAG_FRAMEBUFFER 8

#define MMAP_AVAILABLE      1

/* Where the kernel image ends, from the linker script. */
extern char _kernel_end_phys[];

static uint8_t *g_bitmap;
static uint64_t g_frames;           /* how many the bitmap covers */
static uint64_t g_total;            /* usable bytes reported      */
static uint64_t g_used_frames;
static uint64_t g_low_page;          /* see mem_low_page */

/* ------------------------------------------------------------------ */

static uint32_t rd32(const void *p) { return *(const uint32_t *)p; }
static uint64_t rd64(const void *p) { return *(const uint64_t *)p; }

static void bit_set(uint64_t f)
{
    if (f < g_frames) g_bitmap[f >> 3] |= (uint8_t)(1u << (f & 7));
}

static void bit_clear(uint64_t f)
{
    if (f < g_frames) g_bitmap[f >> 3] &= (uint8_t)~(1u << (f & 7));
}

static int bit_test(uint64_t f)
{
    if (f >= g_frames) return 1;    /* out of range reads as taken */
    return (g_bitmap[f >> 3] >> (f & 7)) & 1;
}

static void mark_range(uint64_t base, uint64_t len, int used)
{
    uint64_t f = base / PAGE_SIZE;
    uint64_t e = (base + len + PAGE_SIZE - 1) / PAGE_SIZE;

    for (; f < e && f < g_frames; f++) {
        if (used) {
            if (!bit_test(f)) g_used_frames++;
            bit_set(f);
        } else {
            if (bit_test(f)) g_used_frames--;
            bit_clear(f);
        }
    }
}

/* ------------------------------------------------------------------ */

/* Walk the tag list, calling back for each one. */
static const uint8_t *next_tag(const uint8_t *tag)
{
    uint32_t size = rd32(tag + 4);
    return tag + ((size + 7) & ~7u);
}

/*
 * **WHAT GRUB PUT IN MEMORY IS NOT IN THE MAP, AND THE BITMAP WAS LAID
 * OVER IT.** The map says which RAM is usable and knows nothing of the
 * boot information structure or the modules GRUB loaded into that RAM -
 * and the bitmap went at the first usable address above the kernel,
 * then was filled with 0xFF. Its size follows the RAM: eight kilobytes
 * for QEMU's 256MB, a quarter of a megabyte for a notebook with
 * gigabytes. The sixth real boot stopped in the walk over the boot
 * information that runs right after this, one build after a build that
 * booted - the kernel had grown by a few kilobytes and moved what it
 * landed on. So the bitmap steps over everything GRUB placed, and the
 * same things are reserved from the frames afterwards: the boot
 * information is read again after the heap and the page tables have
 * been handed frames, and so are the modules.
 *
 * The end of the first boot-placed range overlapping [start, start+len),
 * or zero when nothing does.
 */
static uint64_t boot_busy_end(uint64_t mbi, uint64_t start, uint64_t len)
{
    const uint8_t *tag;
    uint64_t end = start + len;
    uint64_t ms = mbi, me = mbi + rd32((const void *)mbi);

    if (ms < end && start < me) return me;
    for (tag = (const uint8_t *)mbi + 8;
         rd32(tag) != MB2_TAG_END; tag = next_tag(tag)) {
        if (rd32(tag) == MB2_TAG_MODULE) {
            uint64_t s = rd32(tag + 8), e = rd32(tag + 12);
            if (e > s && s < end && start < e) return e;
        }
    }
    return 0;
}

void mem_init(uint64_t mbi)
{
    const uint8_t *tag;
    uint64_t highest = 0;
    uint64_t bitmap_bytes, bitmap_at = 0;
    /* The PHYSICAL end. The kernel is linked high and loaded low, so
       its virtual end is nowhere near a frame number. */
    uint64_t kernel_end = (uint64_t)_kernel_end_phys;

    g_bitmap = 0;
    g_frames = 0;
    g_total  = 0;
    g_used_frames = 0;

    if (!mbi) { kprintf("mem: no boot information\n"); return; }

    /* Pass one: how far up does memory go, and how much is usable. */
    for (tag = (const uint8_t *)mbi + 8;
         rd32(tag) != MB2_TAG_END; tag = next_tag(tag)) {

        if (rd32(tag) != MB2_TAG_MMAP) continue;
        {
            uint32_t esize = rd32(tag + 8);
            uint32_t tsize = rd32(tag + 4);
            uint32_t off;

            for (off = 16; off + esize <= tsize; off += esize) {
                const uint8_t *e = tag + off;
                uint64_t base = rd64(e), len = rd64(e + 8);
                uint32_t type = rd32(e + 16);

                /*
                 * Only AVAILABLE regions set the ceiling. The map also
                 * describes reserved holes high in the address space -
                 * the local APIC, the PCI window - and sizing the bitmap
                 * to those covers a terabyte of nothing: on a 256MB
                 * machine it asked for 32MB of bitmap to describe memory
                 * that does not exist.
                 */
                if (type != MMAP_AVAILABLE) continue;
                if (base + len > highest) highest = base + len;
                g_total += len;
            }
        }
    }

    if (!highest) { kprintf("mem: memory map is empty\n"); return; }

    g_frames     = highest / PAGE_SIZE;
    bitmap_bytes = (g_frames + 7) / 8;

    /*
     * Somewhere to put the bitmap: the first available region big enough
     * that starts above the kernel image. Below the kernel is the BIOS
     * area and the real-mode memory nothing should be scribbling on.
     */
    for (tag = (const uint8_t *)mbi + 8;
         rd32(tag) != MB2_TAG_END && !bitmap_at; tag = next_tag(tag)) {

        if (rd32(tag) != MB2_TAG_MMAP) continue;
        {
            uint32_t esize = rd32(tag + 8);
            uint32_t tsize = rd32(tag + 4);
            uint32_t off;

            for (off = 16; off + esize <= tsize; off += esize) {
                const uint8_t *e = tag + off;
                uint64_t base = rd64(e), len = rd64(e + 8);
                uint64_t start;

                if (rd32(e + 16) != MMAP_AVAILABLE) continue;

                start = (base < kernel_end) ? kernel_end : base;
                start = (start + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);

                /* Step over the boot information and the modules. Each
                   step moves past one of them, and there are finitely
                   many, so this ends. */
                for (;;) {
                    uint64_t past = boot_busy_end(mbi, start, bitmap_bytes);
                    if (!past) break;
                    start = (past + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
                }

                /* The bitmap is addressed with a plain pointer, so it has
                   to be inside the identity map. */
                if (start + bitmap_bytes > base + len) continue;
                if (start + bitmap_bytes > MEM_4GB) continue;

                bitmap_at = start;
                break;
            }
        }
    }

    if (!bitmap_at) {
        kprintf("mem: nowhere to put a %lu byte frame bitmap\n", bitmap_bytes);
        g_frames = 0;
        return;
    }

    /* Through the direct map: the kernel reads this from inside any
       address space, and only the kernel's own has the identity map. */
    g_bitmap = (uint8_t *)phys_to_virt(bitmap_at);

    /* Everything taken, then give back only what the map calls usable. */
    {
        uint64_t i;
        for (i = 0; i < bitmap_bytes; i++) g_bitmap[i] = 0xFF;
        g_used_frames = g_frames;
    }

    for (tag = (const uint8_t *)mbi + 8;
         rd32(tag) != MB2_TAG_END; tag = next_tag(tag)) {

        if (rd32(tag) != MB2_TAG_MMAP) continue;
        {
            uint32_t esize = rd32(tag + 8);
            uint32_t tsize = rd32(tag + 4);
            uint32_t off;

            for (off = 16; off + esize <= tsize; off += esize) {
                const uint8_t *e = tag + off;
                if (rd32(e + 16) != MMAP_AVAILABLE) continue;
                mark_range(rd64(e), rd64(e + 8), 0);
            }
        }
    }

    /*
     * And take back everything that is usable but already spoken for.
     * The first megabyte is reserved on principle: it holds the BIOS
     * data area, the video memory window and the real-mode vectors, and
     * some of it is reported as available on machines where it is not.
     */
    {
        uint64_t f;
        /* One page under a megabyte that the map calls usable, kept for
           smp.c: a processor starts in real mode, at a page the SIPI
           names, which has to be below 1 MB. From 0x8000 up, clear of
           the vectors and the BIOS data area. */
        for (f = 8; f < 0x9F && !g_low_page; f++)
            if (!bit_test(f)) g_low_page = f * PAGE_SIZE;
    }
    mark_range(0, 0x100000, 1);
    mark_range(0x100000, kernel_end - 0x100000, 1);
    mark_range(bitmap_at, bitmap_bytes, 1);

    /* The boot information itself, which the kernel goes on reading -
       the tag walk in kmain comes after the heap is built. */
    mark_range(mbi, rd32((const void *)mbi), 1);

    /* The boot modules and the framebuffer, which the map does not know
       are in use because the firmware and GRUB placed them. */
    for (tag = (const uint8_t *)mbi + 8;
         rd32(tag) != MB2_TAG_END; tag = next_tag(tag)) {

        if (rd32(tag) == MB2_TAG_MODULE) {
            uint64_t s = rd32(tag + 8), e = rd32(tag + 12);
            if (e > s) mark_range(s, e - s, 1);
        } else if (rd32(tag) == MB2_TAG_FRAMEBUFFER) {
            uint64_t addr  = rd64(tag + 8);
            uint64_t pitch = rd32(tag + 16);
            uint64_t h     = rd32(tag + 24);
            mark_range(addr, pitch * h, 1);
        }
    }

    kprintf("mem: %lu MB usable, %lu MB free, %lu frames, bitmap at 0x%08lx "
            "(%lu bytes), boot information at 0x%08lx, kernel ends 0x%08lx\n",
            g_total / (1024 * 1024),
            mem_free() / (1024 * 1024),
            g_frames, bitmap_at, bitmap_bytes, mbi, kernel_end);
}

/* ------------------------------------------------------------------ */

uint64_t phys_alloc(uint32_t frames, uint64_t below)
{
    uint64_t limit = below ? below / PAGE_SIZE : g_frames;
    uint64_t f, run = 0, start = 0;

    uint64_t fl;

    if (!frames || !g_bitmap) return 0;
    if (limit > g_frames) limit = g_frames;

    /* The scan and the marking are one step. Kernel threads are
       preempted at ring 0, and the print spooler and a process's mmap
       both allocate: a switch between finding a run and marking it gave
       the same frames to two callers. */
    fl = irq_save();
    for (f = 0; f < limit; f++) {
        if (bit_test(f)) { run = 0; continue; }

        if (!run) start = f;
        if (++run == frames) {
            uint64_t i;
            for (i = 0; i < frames; i++) { bit_set(start + i); g_used_frames++; }
            irq_restore(fl);
            return start * PAGE_SIZE;
        }
    }
    irq_restore(fl);

    kprintf("mem: no run of %u frames%s\n", frames,
            below ? " below the limit" : "");
    return 0;
}

void phys_free(uint64_t addr, uint32_t frames)
{
    uint64_t f = addr / PAGE_SIZE;
    uint32_t i;
    uint64_t fl = irq_save();

    for (i = 0; i < frames; i++) {
        if (bit_test(f + i)) { bit_clear(f + i); g_used_frames--; }
    }
    irq_restore(fl);
}

uint64_t mem_total(void) { return g_total; }
uint64_t mem_low_page(void) { return g_low_page; }

uint64_t mem_free(void)
{
    if (!g_frames) return 0;
    return (g_frames - g_used_frames) * (uint64_t)PAGE_SIZE;
}

/* ------------------------------------------------------------------ */

void mem_selftest(void)
{
    uint64_t a, b, low;
    uint64_t before = mem_free();

    if (!g_bitmap) { kprintf("mem: no allocator, selftest skipped\n"); return; }

    a = phys_alloc(4, 0);
    b = phys_alloc(4, 0);

    if (!a || !b || a == b) {
        kprintf("mem: two allocations came back the same, FAILED\n");
        return;
    }

    /* The whole reason there are two paths: a segment base is 32 bits. */
    low = phys_alloc(1, MEM_4GB);
    if (!low || low >= MEM_4GB) {
        kprintf("mem: low allocation came back at 0x%016lx, FAILED\n", low);
        return;
    }

    phys_free(a, 4);
    phys_free(b, 4);
    phys_free(low, 1);

    if (mem_free() != before) {
        kprintf("mem: %lu bytes leaked over alloc and free, FAILED\n",
                before - mem_free());
        return;
    }

    kprintf("mem: selftest OK\n");
}
