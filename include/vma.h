#ifndef VMA_H
#define VMA_H

#include "types.h"

/*
 * A process's map of its own address space, from milestone 12.7.
 *
 * Until now a process got exactly what the ELF loader gave it and could
 * not ask for more. That is the thing standing between here and a libc:
 * every malloc in existence gets its memory from mmap, so a kernel
 * without one cannot run a single ordinary C program however much else
 * works.
 *
 * A VMA is a range with permissions. The page tables are the truth about
 * what is mapped; this is the record of what was ASKED FOR, which is a
 * different thing and the one needed to answer "where is there room",
 * "what did this region allow" and "what has to be freed".
 *
 * The array is fixed and small on purpose. A list that allocates needs
 * an allocator that cannot itself need a VMA, and nothing yet maps more
 * regions than this.
 */

#define VMA_MAX     32

/* PROT_*, the values every system uses, because a libc will pass them
   through unaltered. */
#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4

/* MAP_*, likewise. Only anonymous private mappings exist here: there
   are no files to map yet, and MAP_SHARED needs more than one process
   to share with. */
#define MAP_SHARED      0x01
#define MAP_PRIVATE     0x02
#define MAP_FIXED       0x10
#define MAP_ANONYMOUS   0x20

struct process;

struct vma {
    int      in_use;
    uint64_t start;         /* page aligned, inclusive */
    uint64_t end;           /* page aligned, exclusive */
    uint32_t prot;
    uint32_t flags;
};

/* Set a process up with an empty map and a break just past its image. */
void     vma_init(struct process *p, uint64_t image_end);

/*
 * The system calls, minus the argument shuffling. Each returns what the
 * call should return, negative errno included, so syscall.c stays a
 * dispatcher rather than an implementation.
 */
/*
 * `fd` of -1 is an anonymous mapping and everything this had until 12.21.
 * A real descriptor is a FILE mapping, which is how every dynamic
 * linker in the world loads a shared object: one MAP_PRIVATE mapping
 * per PT_LOAD, at a file offset, with the tail beyond the file's end
 * zeroed for .bss.
 *
 * MAP_PRIVATE only. A MAP_SHARED file mapping has to write back, which
 * needs a page cache this kernel does not have - and a shared mapping
 * that silently never reaches the disk is a worse answer than a
 * refusal.
 */
uint64_t vma_mmap(struct process *p, uint64_t addr, uint64_t len,
                  uint32_t prot, uint32_t flags, int fd, int64_t offset);
uint64_t vma_munmap(struct process *p, uint64_t addr, uint64_t len);

/*
 * Record a mapping that already exists, without making one.
 *
 * The ELF loader maps a program's segments itself - it has to, because
 * it is putting bytes in them - and until 12.21 nothing wrote them down.
 * A process's record of its own memory then did not include its own
 * program, so mprotect refused to touch it, which is what a dynamic
 * linker does to apply RELRO. Adopting them closes the gap without
 * moving the loading anywhere.
 */
int      vma_adopt(struct process *p, uint64_t start, uint64_t end,
                   uint32_t prot);
uint64_t vma_mprotect(struct process *p, uint64_t addr, uint64_t len,
                      uint32_t prot);
uint64_t vma_brk(struct process *p, uint64_t addr);

/* Everything a process owns, for when it exits. */
void     vma_release(struct process *p);

/*
 * Duplicate every region a process owns into another one - which is
 * fork, and which is a COPY because there is no copy-on-write here.
 *
 * That cost is real and is the reason posix_spawn exists: a program
 * that forks only in order to exec copies an address space and throws
 * it away a moment later. It is also why the list of mappings had to
 * become complete in 12.20 - the loaded image and the stack were mapped
 * and recorded nowhere, so a copy driven by this list would have
 * produced a child with no program in it.
 */
int      vma_clone(struct process *dst, struct process *src);

void     vma_dump(struct process *p);

#endif
