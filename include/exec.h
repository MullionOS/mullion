#ifndef EXEC_H
#define EXEC_H

#include "types.h"

/*
 * execve, fork and wait - milestone 12.20, and the last of milestone 12.
 *
 * WHAT MAKES execve DIFFERENT FROM EVERY OTHER SYSTEM CALL is that it
 * does not return. Not "returns later", not "returns an error": on
 * success there is no caller left to return to, because the caller's
 * memory - its code, its stack, the very string it passed as the path -
 * has been replaced by a different program.
 *
 * Every rule below follows from that one fact:
 *
 *   - THE ARGUMENTS ARE COPIED OUT FIRST. argv and envp are arrays of
 *     pointers into memory that is about to cease to exist, and the
 *     path is too. Reading them after the teardown reads the new
 *     program.
 *   - NOTHING MAY FAIL AFTER THE TEARDOWN. A file that does not exist,
 *     an ELF that will not load, an interpreter that is missing - all
 *     of those have to be found out while the old program is still
 *     there to be returned to with an errno. So the new image is built
 *     COMPLETELY, in a new address space, and only then is the old one
 *     dropped. A kernel that frees first and loads second has a window
 *     where the only honest thing left to do is kill the process.
 *   - SIGNAL HANDLERS CANNOT SURVIVE. A handler is an address in an
 *     image that no longer exists. Dispositions reset to default;
 *     the MASK survives, because that is a property of the thread
 *     rather than of the program.
 *
 * AND fork IS A COPY, because there is no copy-on-write here. That is
 * a real cost and it is why posix_spawn exists: musl builds it from
 * clone(CLONE_VM|CLONE_VFORK), which shares the address space instead
 * of duplicating one that execve is about to discard. See "Measuring
 * the cost of a process" in CLAUDE.md.
 */

struct process;
struct syscall_frame;

/*
 * Replace the calling process's image. Returns a negative errno, or
 * does not return at all - on success `f` has been rewritten to enter
 * the new program and the old one is gone.
 */
int64_t exec_execve(struct process *p, const char *path,
                    uint64_t uargv, uint64_t uenvp,
                    struct syscall_frame *f);

/* A second process with a copy of this one's memory. Returns the child's
   process id to the parent and zero to the child. */
int64_t exec_fork(struct process *p, struct syscall_frame *f);

/*
 * A second process SHARING this one's memory, with the parent suspended
 * until the child execs or exits. That is what CLONE_VM|CLONE_VFORK
 * means and it is how posix_spawn avoids fork's copy.
 */
int64_t exec_vfork(struct process *p, struct syscall_frame *f,
                   uint64_t child_stack);

/* Reap a child. `pid` of -1 means any. Returns the child's process id,
   0 for WNOHANG with nothing ready, or a negative errno. */
int64_t exec_wait(struct process *p, int pid, uint64_t ustatus, int options);

#define WNOHANG 1

#endif
