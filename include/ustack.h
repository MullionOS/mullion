#ifndef USTACK_H
#define USTACK_H

#include "types.h"
#include "elf.h"

struct addrspace;

/*
 * Build the System V initial process stack in `as`, with `top` as the
 * highest mapped address of it. Returns the stack pointer to enter the
 * program with, or 0.
 *
 * This is what makes a real libc possible. See ustack.c for the layout,
 * which is a convention nobody wrote down in one place and which every
 * x86-64 program depends on.
 */
uint64_t ustack_build(struct addrspace *as, uint64_t top,
                      const char *name, const struct elf_image *elf);

/*
 * The same with a real argv and envp, which is what execve has and the
 * boot path does not. Both arrays are NULL-terminated and their strings
 * live in KERNEL memory: execve has already copied them out of the
 * process it is about to demolish.
 */
uint64_t ustack_build_args(struct addrspace *as, uint64_t top,
                           const char *const *argv,
                           const char *const *envp,
                           const struct elf_image *elf);

#endif
