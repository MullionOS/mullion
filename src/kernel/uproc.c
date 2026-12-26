/*
 * uproc.c - starting a 64-bit user process.
 *
 * Everything below this has existed separately for a while: an address
 * space since 12.5, a thread since 12.3, ring 3 since milestone 6, and an
 * ELF loader and a syscall path as of 12.6. This is the twenty lines that
 * put them in the right order, and the order is the whole of it.
 *
 * The thread runs in the kernel first, sets up the two stack pointers
 * that a trap from ring 3 will need, and only then leaves for user mode.
 * It never comes back: the way out is exit, and the way in is SYSCALL.
 */

#include "elf.h"
#include "vma.h"
#include "ustack.h"
#include "syscall.h"
#include "addrspace.h"
#include "thread.h"
#include "klock.h"
#include "vm.h"
#include "mem.h"
#include "seg.h"
#include "fd.h"
#include "vfs.h"
#include "kalloc.h"
#include "serial.h"

/*
 * The stack goes at the top of the process's own half, growing down,
 * which is where every other system puts it and as far from the program
 * as the address space allows. A guard page either side is free here,
 * because unmapped is the default and mapping is the exception - the
 * opposite of how it works in a flat address space.
 */
#define USER_STACK_TOP   (USER_TOP - 0x1000ull)
#define USER_STACK_PAGES 16

/*
 * Where an image that does not say where it goes is put.
 *
 * Both are far above the fixed-address executables at USER_BASE and far
 * below where mmap starts handing out addresses, which grows DOWN from
 * near the top. The gap in the middle is enormous and nothing else
 * wants it. Real systems randomise these; there is nothing to randomise
 * against here, and a fixed address is very much easier to debug.
 */
#define PIE_BASE     0x0000000100000000ull      /* 4GB  */
#define INTERP_BASE  0x0000000200000000ull      /* 8GB  */

#define INTERP_MAX   (4u * 1024 * 1024)

int uproc_map_stack(struct addrspace *as)
{
    uint64_t top = USER_STACK_TOP;
    int i;

    for (i = 1; i <= USER_STACK_PAGES; i++) {
        uint64_t frame = phys_alloc(1, MEM_4GB);
        uint64_t at = top - (uint64_t)i * PAGE_SIZE;
        uint8_t *p;
        uint64_t j;

        if (!frame) {
            kprintf("uproc: out of memory for a user stack\n");
            return -1;
        }

        /* Zero it, through the direct map: this frame belongs to an
           address space that is not the one currently loaded. A fresh
           process reading its own stack should find nothing, not
           whatever the last owner of the frame left. */
        p = (uint8_t *)phys_to_virt(frame);
        for (j = 0; j < PAGE_SIZE; j++) p[j] = 0;

        if (vm_map_in(as, at, frame, PAGE_SIZE, VM_WRITE | VM_USER) != 0)
            return -1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */

struct start_info {
    uint64_t entry;
    uint64_t rsp;
};

static void user_thread(void *arg)
{
    struct start_info *si = (struct start_info *)arg;
    struct thread *t = thread_current();
    uint64_t kstack = (uint64_t)(t->stack + t->stack_bytes) & ~15ull;

    /*
     * Two different mechanisms need to know where this thread's kernel
     * stack is, and neither can work it out for itself.
     *
     * An INTERRUPT taken at ring 3 switches stacks through TSS.RSP0,
     * because that is the only place the processor will look. A SYSCALL
     * does not switch stacks at all, so the entry stub has to do it by
     * hand out of a variable. Setting one and not the other gives a
     * kernel that survives system calls and dies on the first timer
     * tick, or the reverse.
     */
    tss_set_stack(kstack);
    syscall_set_stack(kstack);

    /* A process at ring 3 holds no kernel lock. */
    klock_to_user();
    user_enter(si->entry, si->rsp);
    /* user_enter does not return. */
}

/*
 * Load an ELF into a process of its own and run it to completion. The
 * wait is a yield loop rather than anything cleverer because there is
 * nothing to wait ON yet - no wait queues on a thread, no parent, no
 * status. That arrives with whatever needs it.
 */
/*
 * The interpreter, read whole into the kernel heap.
 *
 * THE FILESYSTEM FIRST, because that is where a real system keeps one
 * and because "a filesystem laid out the way a dynamic linker expects"
 * was named as part of this milestone's cost. The boot modules second,
 * so that the check still runs on a machine with no disk - which is
 * every machine this has booted on so far.
 */
uint8_t *uproc_read_interp(struct process *p, const char *path,
                           uint32_t *size_out)
{
    char native[VFS_MAX_PATH];
    struct vfs_file *f;
    struct vfs_dirent de;
    uint8_t *buf;
    const uint8_t *mod;
    uint32_t want;
    int got;

    if (fd_resolve(p, -100, path, native, sizeof(native)) == 0 &&
        vfs_stat(native, &de) == 0 && de.size && de.size <= INTERP_MAX &&
        vfs_open(native, &f) == 0) {

        want = de.size;
        buf = (uint8_t *)kalloc(want);

        if (buf) {
            got = vfs_read(f, buf, want);
            vfs_close(f);

            if (got == (int)want) {
                kprintf("elf: interpreter %s from %s, %u bytes\n",
                        path, native, want);
                *size_out = want;
                return buf;
            }

            kfree(buf);
        } else {
            vfs_close(f);
        }
    }

    /* The basename, because a module is named by its file rather than
       by the path a program asks for. */
    {
        const char *base = path;
        const char *s;

        for (s = path; *s; s++) if (*s == '/') base = s + 1;

        mod = mod_image(base, &want);
        if (mod) {
            kprintf("elf: interpreter %s from the boot module, %u bytes\n",
                    base, want);
            *size_out = want;
            return (uint8_t *)mod;
        }
    }

    kprintf("elf: no interpreter called %s anywhere\n", path);
    return NULL;
}

/*
 * The whole of loading a program: the image at a base it may or may not
 * choose, and the interpreter beside it if it asked for one.
 *
 * Deliberately does NOT touch the process's list of mappings. execve
 * builds a new image while the old one is still live and must be able
 * to give up without having disturbed anything, so recording what was
 * loaded is a separate step the caller takes when it commits.
 */
int uproc_load(struct process *p, struct addrspace *as,
               const uint8_t *image, uint32_t size,
               struct loaded_program *out)
{
    const struct elf64_hdr_peek { uint8_t pad[16]; uint16_t type; } *peek;
    uint64_t base = 0;

    out->has_interp = 0;

    /*
     * A position-independent executable is an ET_DYN and has to be told
     * where it is going, exactly like the interpreter. Peeking at the
     * type before loading keeps that choice in one place.
     */
    peek = (const void *)image;
    if (size >= 18 && peek->type == 3) base = PIE_BASE;

    if (elf_load_at(as, image, size, base, &out->prog) != 0) return -1;

    out->entry = out->prog.entry;

    if (out->prog.interp[0]) {
        uint32_t isize = 0;
        uint8_t *iimage = uproc_read_interp(p, out->prog.interp, &isize);

        if (!iimage) return -1;
        if (elf_load_at(as, iimage, isize, INTERP_BASE, &out->interp) != 0)
            return -1;

        out->prog.interp_base = out->interp.base;
        out->has_interp = 1;
        out->entry = out->interp.entry;
    }

    return 0;
}

void uproc_adopt(struct process *p, const struct loaded_program *lp)
{
    int k;

    for (k = 0; k < lp->prog.nseg; k++)
        vma_adopt(p, lp->prog.seg[k].start, lp->prog.seg[k].end,
                  lp->prog.seg[k].prot);

    if (lp->has_interp)
        for (k = 0; k < lp->interp.nseg; k++)
            vma_adopt(p, lp->interp.seg[k].start, lp->interp.seg[k].end,
                      lp->interp.seg[k].prot);

    /*
     * And the stack, which nothing recorded until 12.20 and which fork
     * has to copy. With it, the list of mappings is a COMPLETE
     * description of a process's user memory - which is what makes
     * copying one a loop over that list rather than a walk of the page
     * tables.
     */
    vma_adopt(p, USER_STACK_TOP - (uint64_t)USER_STACK_PAGES * PAGE_SIZE,
              USER_STACK_TOP, PROT_READ | PROT_WRITE);
}

int uproc_run(const char *name, const uint8_t *image, uint32_t size)
{
    static struct start_info si;        /* the thread outlives this frame */
    struct loaded_program lp;
    struct process *p;
    struct thread *t;
    int spin;

    p = proc_create(name);
    if (!p) return -1;

    if (uproc_load(p, p->as, image, size, &lp) != 0) {
        proc_destroy(p);
        return -1;
    }

    /* The break starts just past the image, which is where every other
       system puts it and what a libc will assume. */
    vma_init(p, lp.prog.high);

    if (uproc_map_stack(p->as) != 0) {
        proc_destroy(p);
        return -1;
    }

    /* And the record of what is mapped, which mprotect and fork read. */
    uproc_adopt(p, &lp);

    si.entry = lp.entry;

    si.rsp = ustack_build(p->as, USER_STACK_TOP, name, &lp.prog);
    if (!si.rsp) {
        proc_destroy(p);
        return -1;
    }

    t = thread_create_in(p, name, user_thread, &si, 16384);
    if (!t) {
        proc_destroy(p);
        return -1;
    }

    /*
     * Asleep a millisecond at a time rather than yielding in a loop
     * (37.2 step 3): a yield keeps the kernel lock, and the processor
     * that runs the program needs it - the program may be on another
     * one. Two minutes, which no check here comes near.
     */
    for (spin = 0; spin < 120000 && t->state != THREAD_DEAD; spin++)
        thread_sleep(1);

    /*
     * And its other threads, which since 37.2 step 4 may still be
     * running on another processor when the first one ends the process:
     * each is told, and goes at its next timer tick. Five seconds is
     * far more than that, and one still there is named rather than
     * waited for, and the process is not destroyed under it.
     */
    if (t->state == THREAD_DEAD) {
        for (spin = 0; spin < 5000 && p->threads > 0; spin++)
            thread_sleep(1);
        if (p->threads > 0) {
            kprintf("uproc: WRONG, \"%s\" ended with %d threads still"
                    " running\n", name, p->threads);
            return -1;
        }
    }

    if (t->state != THREAD_DEAD) {
        kprintf("uproc: \"%s\" did not finish\n", name);
        return -1;
    }

    /*
     * And give the process back. Without this a kernel can run exactly
     * PROC_MAX programs in its whole life and then refuses, which is
     * the kind of limit that looks like a mysterious failure rather
     * than a resource one - the ninth program was what found it.
     *
     * The thread has already decremented the count on its way out, so
     * proc_destroy will not refuse; what it frees is the address space
     * and, through fd_exit_process, every descriptor still open.
     */
    proc_destroy(p);

    return 0;
}
