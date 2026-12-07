/*
 * elf.c - loading a 64-bit ELF executable into an address space.
 *
 * Deliberately strict. Every field that could be wrong is checked against
 * the image's own length before it is used, because this will eventually
 * be handed files that did not come from our own build - and a loader
 * that trusts a header is a loader that jumps wherever the header says.
 *
 * Where a program may be linked is now the ordinary answer: anywhere in
 * the process's own half, which starts at the 0x400000 a stock toolchain
 * uses. That is what the higher-half move bought - before it, the low
 * addresses belonged to the kernel and every binary needed a custom link
 * address and -mcmodel=large.
 */

#include "elf.h"
#include "addrspace.h"
#include "vm.h"
#include "mem.h"
#include "serial.h"

#define ET_EXEC     2
#define ET_DYN      3
#define PT_LOAD     1
#define PT_INTERP   3

#define PF_X        0x1
#define PF_W        0x2
#define PF_R        0x4

struct elf64_hdr {
    uint8_t  ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
} __attribute__((packed));

/* ------------------------------------------------------------------ */

static int header_ok(const struct elf64_hdr *h, uint32_t size)
{
    if (size < sizeof(*h)) {
        kprintf("elf: %u bytes is too short to be an ELF header\n", size);
        return 0;
    }
    if (h->ident[0] != 0x7F || h->ident[1] != 'E' ||
        h->ident[2] != 'L'  || h->ident[3] != 'F') {
        kprintf("elf: no ELF magic\n");
        return 0;
    }
    if (h->ident[4] != 2) {         /* ELFCLASS64 */
        kprintf("elf: not 64-bit\n");
        return 0;
    }
    if (h->ident[5] != 1) {         /* ELFDATA2LSB */
        kprintf("elf: not little-endian\n");
        return 0;
    }
    /*
     * ET_EXEC is linked at a fixed address; ET_DYN is not linked at an
     * address at all and every p_vaddr in it is an offset from wherever
     * the loader puts it. Both are loadable now - the second is what a
     * dynamic interpreter is, and what a position-independent
     * executable is too.
     */
    if (h->type != ET_EXEC && h->type != ET_DYN) {
        kprintf("elf: type %u is neither an executable nor a shared "
                "object\n", (uint32_t)h->type);
        return 0;
    }
    if (h->machine != 62) {         /* EM_X86_64 */
        kprintf("elf: machine %u is not x86-64\n", (uint32_t)h->machine);
        return 0;
    }
    if (h->phentsize != sizeof(struct elf64_phdr) || !h->phnum) {
        kprintf("elf: program header table is not the right shape\n");
        return 0;
    }
    if (h->phoff + (uint64_t)h->phnum * h->phentsize > size) {
        kprintf("elf: program headers run past the end of the image\n");
        return 0;
    }
    return 1;
}

/*
 * One PT_LOAD, page by page. A segment's memsz may exceed its filesz -
 * that is .bss - and the difference has to be zeroed rather than left
 * holding whatever the frame held before, which on a freshly booted
 * machine is somebody else's freed memory.
 */
static int load_segment(struct addrspace *as, const uint8_t *image,
                        uint32_t size, const struct elf64_phdr *ph,
                        uint64_t base)
{
    uint64_t vaddr = ph->vaddr + base;
    uint64_t start = vaddr & ~0xFFFull;
    uint64_t end   = (vaddr + ph->memsz + 0xFFF) & ~0xFFFull;
    uint64_t v;

    if (ph->filesz > ph->memsz) {
        kprintf("elf: segment has more file than memory\n");
        return -1;
    }
    if (ph->offset + ph->filesz > size) {
        kprintf("elf: segment runs past the end of the image\n");
        return -1;
    }
    if (vaddr < USER_BASE || vaddr + ph->memsz > USER_TOP) {
        kprintf("elf: segment at 0x%016lx is outside the process's own "
                "half of the address space\n", vaddr);
        return -1;
    }

    for (v = start; v < end; v += PAGE_SIZE) {
        /*
         * A page may already be here, and this is not an edge case: the
         * ELF header, the program headers and the first bytes of .text
         * routinely share one, because a linker only aligns segments to
         * a page in the FILE when asked to. Allocating a second frame
         * for a page that already has one silently discards whatever the
         * previous segment put there - and the headers going missing is
         * exactly the sort of damage that shows up much later, as a libc
         * that cannot find its own thread-local storage.
         */
        uint64_t frame = vm_lookup_in(as, v) & ~0xFFFull;
        int fresh = 0;
        uint32_t want;
        uint8_t *dst;
        uint64_t i;

        if (!frame) {
            /*
             * Below 4GB only because the direct map is that wide.
             * Nothing about a user page requires it, and this is the
             * first thing to relax when a machine with a lot of memory
             * runs a lot of processes.
             */
            frame = phys_alloc(1, MEM_4GB);
            if (!frame) {
                kprintf("elf: out of memory loading a segment\n");
                return -1;
            }
            fresh = 1;
        }

        /* Through the direct map. The frame is about to be mapped into
           somebody else's address space, and filling it there would mean
           switching to it first. */
        dst = (uint8_t *)phys_to_virt(frame);
        if (fresh) for (i = 0; i < PAGE_SIZE; i++) dst[i] = 0;

        /* Whatever part of this page the file actually covers. */
        for (i = 0; i < PAGE_SIZE; i++) {
            uint64_t at = v + i;                /* virtual */

            if (at < vaddr) continue;
            if (at >= vaddr + ph->filesz) break;
            dst[i] = image[ph->offset + (at - vaddr)];
        }

        /*
         * The segment's own permissions, now that NX means something.
         * Writable stays on for a non-executable segment rather than
         * honouring PF_W exactly: .rodata being writable is untidy and
         * harmless, whereas a read-only .data would break any program
         * the linker put initialised variables in.
         */
        want = (ph->flags & PF_X) ? VM_EXEC : VM_WRITE;

        /*
         * A shared page takes the union of what the segments need, and
         * where that would be both writable and executable, execute
         * wins. Code has to run; the alternative is refusing to load an
         * ordinary binary over a page boundary nobody chose. W^X still
         * holds for everything a process asks for afterwards.
         */
        if (!fresh) {
            if (vm_executable(as, v)) want = VM_EXEC;
            else if (want == VM_EXEC) want = VM_EXEC;
        }

        if (vm_map_in(as, v, frame, PAGE_SIZE, VM_USER | want) != 0) {
            kprintf("elf: could not map 0x%016lx\n", v);
            return -1;
        }
    }

    return 0;
}

int elf_load(struct addrspace *as, const uint8_t *image, uint32_t size,
             struct elf_image *out)
{
    return elf_load_at(as, image, size, 0, out);
}

int elf_load_at(struct addrspace *as, const uint8_t *image, uint32_t size,
                uint64_t base, struct elf_image *out)
{
    const struct elf64_hdr *h = (const struct elf64_hdr *)image;
    uint64_t low = ~0ull, high = 0;
    int i, n = 0;

    if (!as || !image || !out) return -1;
    if (!header_ok(h, size)) return -1;

    /*
     * A fixed-address executable says where it goes and a base would
     * be a contradiction; a shared object says nothing and needs one.
     * Refusing the mismatch is better than adding a base to addresses
     * that were already absolute.
     */
    if (h->type == ET_EXEC && base) {
        kprintf("elf: a fixed-address executable cannot be rebased\n");
        return -1;
    }

    out->interp[0] = 0;
    out->nseg = 0;

    for (i = 0; i < (int)h->phnum; i++) {
        const struct elf64_phdr *ph = (const struct elf64_phdr *)
            (image + h->phoff + (uint64_t)i * h->phentsize);

        if (ph->type == PT_INTERP) {
            /*
             * The name of the program that will do the linking. The
             * kernel does none of it: it loads that file too, enters
             * it instead, and tells it through AT_BASE where it landed.
             */
            uint64_t len = ph->filesz;

            if (!len || ph->offset + len > size ||
                len > sizeof(out->interp)) {
                kprintf("elf: PT_INTERP is not a name this can read\n");
                return -1;
            }

            for (n = 0; n < (int)len; n++)
                out->interp[n] = (char)image[ph->offset + n];
            out->interp[len - 1] = 0;           /* it is NUL terminated */
            n = 0;
            continue;
        }

        if (ph->type != PT_LOAD || !ph->memsz) continue;

        if (load_segment(as, image, size, ph, base) != 0) return -1;

        if (out->nseg < (int)(sizeof(out->seg) / sizeof(out->seg[0]))) {
            uint32_t prot = 0;

            /* ELF spells them the other way round from mmap: PF_X is 1
               where PROT_EXEC is 4. */
            if (ph->flags & PF_R) prot |= 0x1;
            if (ph->flags & PF_W) prot |= 0x2;
            if (ph->flags & PF_X) prot |= 0x4;

            out->seg[out->nseg].start = (ph->vaddr + base) & ~0xFFFull;
            out->seg[out->nseg].end   =
                (ph->vaddr + base + ph->memsz + 0xFFF) & ~0xFFFull;
            out->seg[out->nseg].prot  = prot;
            out->nseg++;
        }

        if (ph->vaddr + base < low) low = ph->vaddr + base;
        if (ph->vaddr + base + ph->memsz > high)
            high = ph->vaddr + base + ph->memsz;
        n++;
    }

    if (!n) {
        kprintf("elf: nothing to load\n");
        return -1;
    }

    if (h->entry + base < low || h->entry + base >= high) {
        kprintf("elf: entry 0x%016lx is outside everything it loaded\n",
                h->entry + base);
        return -1;
    }

    out->entry    = h->entry + base;
    out->low      = low;
    out->high     = high;
    out->base     = base;
    out->segments = n;
    out->phent    = h->phentsize;
    out->phnum    = h->phnum;

    /*
     * The program headers are at a FILE offset; what a libc wants is
     * where they are in memory. Find the loaded segment whose file range
     * covers them and translate. A binary whose headers are in no
     * segment simply has no AT_PHDR, which is what a zero means here.
     */
    out->phdr = 0;
    for (i = 0; i < (int)h->phnum; i++) {
        const struct elf64_phdr *ph = (const struct elf64_phdr *)
            (image + h->phoff + (uint64_t)i * h->phentsize);

        if (ph->type != PT_LOAD) continue;
        if (h->phoff < ph->offset) continue;
        if (h->phoff + (uint64_t)h->phnum * h->phentsize
            > ph->offset + ph->filesz) continue;

        out->phdr = ph->vaddr + base + (h->phoff - ph->offset);
        break;
    }

    kprintf("elf: %d segments, 0x%016lx to 0x%016lx, entry 0x%016lx%s%s\n",
            n, low, high, out->entry,
            out->interp[0] ? ", interpreter " : "",
            out->interp[0] ? out->interp : "");
    return 0;
}
