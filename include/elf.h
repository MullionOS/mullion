#ifndef ELF_H
#define ELF_H

#include "types.h"

/*
 * ELF64, enough to load a static executable.
 *
 * The NE loader in neload.c is the other half of this project's answer to
 * "what is a program". They have almost nothing in common and both are
 * right: NE is 1993 and segmented and relocated at load time, ELF is flat
 * and linked at a fixed address and mostly just has to be copied.
 *
 * DYNAMIC LINKING IS HERE AS OF 12.21, and it is much less than it
 * sounds like. The kernel does not link anything: it loads a SECOND
 * ELF - the interpreter named by PT_INTERP - alongside the first,
 * points the entry at that one instead, and tells it through AT_BASE
 * where it was put. Everything after that is the interpreter's job and
 * happens entirely in user mode.
 *
 * That is why the measured cost of a dynamically linked program is one
 * extra system call. See "Measuring the dynamic linker" in CLAUDE.md.
 */

struct addrspace;

struct elf_image {
    uint64_t entry;
    uint64_t low;           /* lowest mapped address  */
    uint64_t high;          /* one past the highest   */
    int      segments;

    /*
     * Where the program headers ended up IN THE PROCESS. A libc reads
     * them through AT_PHDR to find its thread-local storage template,
     * so they have to be inside a PT_LOAD - which is why the user
     * linker script starts the first segment at the ELF headers rather
     * than at the first byte of code.
     */
    uint64_t phdr;
    uint64_t phent;
    uint64_t phnum;

    /*
     * Where this image was actually put. Zero for an ET_EXEC, which is
     * linked at a fixed address and has no say in the matter; a base
     * we chose for an ET_DYN, where every address in the file is an
     * offset rather than an address.
     */
    uint64_t base;

    /* PT_INTERP, empty for a static binary. The interpreter is a file
       name and the kernel has to go and find it. */
    char     interp[128];

    /* Where that interpreter was put, which is what AT_BASE carries and
       the only thing it needs from us to find itself. */
    uint64_t interp_base;

    /*
     * What was actually mapped, so that the process's record of its own
     * memory can include the program itself.
     *
     * IT DID NOT USED TO, and the first dynamically linked program
     * found out: mprotect refuses an address that is not inside
     * something the process owns, the image was not in that list, and
     * musl's dynamic linker failed applying RELRO to a program it had
     * otherwise relocated perfectly. A loaded segment is a mapping like
     * any other and belongs in the same ledger.
     */
    struct {
        uint64_t start, end;
        uint32_t prot;
    } seg[8];
    int      nseg;
};

/*
 * Load every PT_LOAD into the given address space, user-accessible.
 * Returns 0 on success. The image is read out of memory - a boot module
 * or a file already in the heap - rather than from a file, because there
 * is no reason yet for this to know what a file is.
 */
int elf_load(struct addrspace *as, const uint8_t *image, uint32_t size,
             struct elf_image *out);

/*
 * The same, at a base of our choosing. An ET_DYN image - which is both
 * a shared object and a position-independent executable - has p_vaddr
 * values that are offsets from wherever it lands, so somebody has to
 * decide where, and that somebody is not the file.
 */
int elf_load_at(struct addrspace *as, const uint8_t *image, uint32_t size,
                uint64_t base, struct elf_image *out);

/*
 * A program as it stands once it is in an address space: the image, its
 * interpreter if it named one, and the address to enter.
 *
 * It exists because execve and the boot path do exactly the same thing
 * here and must not drift apart - the second caller is where a loader
 * acquires two subtly different behaviours.
 */
struct loaded_program {
    struct elf_image prog;
    struct elf_image interp;
    int              has_interp;
    uint64_t         entry;         /* the interpreter's, if there is one */
};

struct process;

/*
 * Load a program and, if PT_INTERP names one, its interpreter, into an
 * address space that is not necessarily the caller's own. `p` is used
 * only to resolve the interpreter's path against a working directory.
 */
int uproc_load(struct process *p, struct addrspace *as,
               const uint8_t *image, uint32_t size,
               struct loaded_program *out);

/* The user stack, mapped and zeroed. */
int uproc_map_stack(struct addrspace *as);

/* Record a loaded program's segments and stack in a process's own list
   of mappings, which is what mprotect and fork read. */
void uproc_adopt(struct process *p, const struct loaded_program *lp);

/* Load an ELF into a process of its own, run it, and wait for it to
   exit. In uproc.c, because it is the glue rather than the format. */
int uproc_run(const char *name, const uint8_t *image, uint32_t size);

/* The interpreter named by PT_INTERP, read whole. Shared with execve. */
uint8_t *uproc_read_interp(struct process *p, const char *path,
                           uint32_t *size_out);

/*
 * A boot module by name, or NULL. In main.c, which is where they land.
 *
 * The dynamic loader wants it: an interpreter named in PT_INTERP is
 * looked for on the filesystem first, because that is where a real
 * system keeps one - and then among the boot modules, so that the check
 * still works on a machine with no disk at all. Both routes are honest;
 * only the first is what a program would find elsewhere.
 */
const uint8_t *mod_image(const char *name, uint32_t *size);

#endif
