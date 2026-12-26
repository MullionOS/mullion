/*
 * exec.c - a program that comes from a filesystem, and a second process
 * to run it in.
 *
 * See exec.h for why execve is unlike every other system call. This
 * file is the order things happen in, and the order is the whole of it:
 * build everything, check everything, and only then destroy what cannot
 * be got back.
 */

#include "exec.h"
#include "elf.h"
#include "ustack.h"
#include "vma.h"
#include "fd.h"
#include "vfs.h"
#include "thread.h"
#include "addrspace.h"
#include "syscall.h"
#include "signal.h"
#include "kalloc.h"
#include "vm.h"
#include "timer.h"
#include "io.h"
#include "serial.h"

#define EXEC_ARGC_MAX   64
#define EXEC_STR_BYTES  4096
#define EXEC_IMAGE_MAX  (8u * 1024 * 1024)

#define USER_STACK_TOP  (USER_TOP - 0x1000ull)

/*
 * Everything execve needs that lives in the OLD address space, copied
 * somewhere the teardown cannot reach. This is the first thing execve
 * does and the reason it can be said to work at all: the path, the
 * arguments and the environment are all pointers into memory that is
 * about to stop existing.
 */
struct exec_args {
    char        path[VFS_MAX_PATH];
    char        strings[EXEC_STR_BYTES];
    const char *argv[EXEC_ARGC_MAX + 1];
    const char *envp[EXEC_ARGC_MAX + 1];
    uint32_t    used;
};

/* ------------------------------------------------------------------ */

static int user_ok(uint64_t addr, uint64_t len)
{
    uint64_t p;

    if (!addr || !len) return 0;
    if (addr + len < addr) return 0;
    if (addr < USER_BASE || addr + len > USER_TOP) return 0;

    for (p = addr & ~0xFFFull; p < addr + len; p += 0x1000)
        if (!vm_user_accessible(p)) return 0;

    return 1;
}

/*
 * A string out of user memory, checked a byte at a time as it is
 * copied. Its length is not known until its end is found, so a range
 * check up front is not possible - the same rule 12.16's path handling
 * had to follow.
 */
static int copy_string(struct exec_args *a, uint64_t uptr, const char **out)
{
    char *dst = a->strings + a->used;
    uint32_t room = EXEC_STR_BYTES - a->used;
    uint32_t i = 0;

    if (!room) return -7;                       /* E2BIG */

    for (;;) {
        char c;

        if (!user_ok(uptr + i, 1)) return -14;  /* EFAULT */
        c = *(const char *)(uptr + i);

        if (i + 1 >= room) return -7;
        dst[i] = c;
        if (!c) break;
        i++;
    }

    a->used += i + 1;
    *out = dst;
    return 0;
}

/* A NULL-terminated array of pointers to strings, all of it copied. */
static int copy_vector(struct exec_args *a, uint64_t uvec, const char **out)
{
    int n = 0;

    if (!uvec) { out[0] = NULL; return 0; }

    for (;;) {
        uint64_t p;
        int rc;

        if (n >= EXEC_ARGC_MAX) return -7;
        if (!user_ok(uvec + (uint64_t)n * 8, 8)) return -14;

        p = *(const uint64_t *)(uvec + (uint64_t)n * 8);
        if (!p) break;

        rc = copy_string(a, p, &out[n]);
        if (rc != 0) return rc;
        n++;
    }

    out[n] = NULL;
    return 0;
}

/* ------------------------------------------------------------------ */

/* The program itself, read whole out of the filesystem. */
static uint8_t *read_program(struct process *p, const char *path,
                             uint32_t *size_out)
{
    char native[VFS_MAX_PATH];
    struct vfs_dirent de;
    struct vfs_file *f;
    uint8_t *buf;
    int got;

    if (fd_resolve(p, -100, path, native, sizeof(native)) != 0) return NULL;
    if (vfs_stat(native, &de) != 0) return NULL;
    if (de.attr & VFS_ATTR_DIRECTORY) return NULL;
    if (!de.size || de.size > EXEC_IMAGE_MAX) return NULL;
    if (vfs_open(native, &f) != 0) return NULL;

    buf = (uint8_t *)kalloc(de.size);
    if (!buf) { vfs_close(f); return NULL; }

    got = vfs_read(f, buf, de.size);
    vfs_close(f);

    if (got != (int)de.size) { kfree(buf); return NULL; }

    *size_out = de.size;
    return buf;
}

/* ------------------------------------------------------------------ */

int64_t exec_execve(struct process *p, const char *upath,
                    uint64_t uargv, uint64_t uenvp,
                    struct syscall_frame *f)
{
    struct exec_args *a;
    struct loaded_program lp;
    struct addrspace *as = NULL, *old;
    uint8_t *image = NULL;
    uint32_t size = 0;
    uint64_t sp;
    int64_t rc;
    int i;

    if (!p) return -22;

    a = (struct exec_args *)kalloc(sizeof(*a));
    if (!a) return -12;
    a->used = 0;

    /*
     * STEP ONE, AND IT HAS TO BE FIRST. The path, the arguments and the
     * environment are pointers into the address space this call is
     * about to destroy. Reading any of them afterwards reads whatever
     * the new program happens to have put there.
     */
    {
        const char *tmp;

        rc = copy_string(a, (uint64_t)upath, &tmp);
        if (rc != 0) goto out;

        for (i = 0; i < (int)sizeof(a->path) - 1 && tmp[i]; i++)
            a->path[i] = tmp[i];
        a->path[i] = 0;

        rc = copy_vector(a, uargv, a->argv);
        if (rc != 0) goto out;
        rc = copy_vector(a, uenvp, a->envp);
        if (rc != 0) goto out;
    }

    /*
     * STEP TWO: build the whole new world, in a new address space,
     * while the old one is still there to fail back into. Every error
     * below this point still returns an errno to a caller that is
     * entirely intact.
     */
    image = read_program(p, a->path, &size);
    if (!image) { rc = -2; goto out; }           /* ENOENT */

    as = as_create();
    if (!as) { rc = -12; goto out; }

    if (uproc_load(p, as, image, size, &lp) != 0) { rc = -8; goto out; }
    if (uproc_map_stack(as) != 0) { rc = -12; goto out; }

    sp = ustack_build_args(as, USER_STACK_TOP, a->argv, a->envp, &lp.prog);
    if (!sp) { rc = -12; goto out; }

    /*
     * STEP THREE: the point of no return, and nothing below it can
     * fail. Other threads go first because they are running in the old
     * address space; then the process is pointed at the new one, the
     * processor is told, and only then is the old one freed.
     */
    proc_kill_others(p);

    /*
     * And wait for them to be gone (37.2 step 4): one running on another
     * processor is only told, and the old address space must not be
     * freed while it is still loaded there. Asleep, so the lock is let
     * go for them to take; each goes within a timer tick.
     */
    {
        int ms;

        for (ms = 0; ms < 5000 && proc_others_alive(p); ms++)
            thread_sleep(1);
        if (proc_others_alive(p))
            kprintf("exec: WRONG, \"%s\" has threads that did not end;"
                    " its old address space is kept\n", p->name);
    }

    old   = p->as;
    p->as = as;
    as_switch(as);

    /*
     * A BORROWED SPACE IS GIVEN BACK, NOT FREED. This is a vfork child
     * execing, which is the case the whole arrangement exists for: the
     * old space is its parent's and the parent is asleep inside it.
     */
    if (p->as_borrowed) {
        p->as_borrowed = 0;
        p->vfork_done  = 1;             /* the parent may run again */
        if (p->parent) {
            struct process *par = proc_at(p->parent);

            if (par) proc_interrupt(par);
        }
    } else {
        as_destroy(old);
    }

    as = NULL;                                  /* no longer ours to free */

    /* The record of what is mapped describes the new image now. */
    vma_init(p, lp.prog.high);
    uproc_adopt(p, &lp);

    /*
     * SIGNAL HANDLERS CANNOT SURVIVE, because a handler is an address
     * in an image that no longer exists. Dispositions go back to the
     * default; the MASK stays, because it belongs to the thread rather
     * than to the program. An ignored signal stays ignored, which is
     * also specified and is how a shell hands SIG_IGN to a child.
     */
    {
        struct thread *t = thread_current();
        uint64_t saved_mask = t ? t->sig_blocked : 0;
        uint64_t keep[SIG_MAX];

        for (i = 0; i < SIG_MAX; i++)
            keep[i] = p->sig[i].handler == SIG_IGN ? SIG_IGN : SIG_DFL;

        sig_process_init(p);

        for (i = 0; i < SIG_MAX; i++) p->sig[i].handler = keep[i];
        if (t) {
            t->sig_blocked      = saved_mask;
            t->sig_restore_mask = 0;
            t->sig_stack.ss_sp    = 0;
            t->sig_stack.ss_size  = 0;
            t->sig_stack.ss_flags = SS_DISABLE;
        }
    }

    /* And the descriptors marked to go. This is what FD_CLOEXEC is for
       and it could not be implemented before there was an exec. */
    fd_close_on_exec(p);

    /*
     * STEP FOUR: return somewhere else. The frame this call arrived on
     * is rewritten so that the "return" from execve enters the new
     * program's entry point on its new stack - which is the same trick
     * signal delivery uses, and the only way a system call can not come
     * back.
     *
     * Every register is cleared. A program's entry expects nothing in
     * them, and leaving the old program's values there would be a way
     * for one image to whisper to the next.
     */
    f->rax = 0; f->rdi = 0; f->rsi = 0; f->rdx = 0;
    f->r10 = 0; f->r8  = 0; f->r9  = 0;
    f->rbx = 0; f->rbp = 0;
    f->r12 = 0; f->r13 = 0; f->r14 = 0; f->r15 = 0;

    f->rcx      = lp.entry;                     /* SYSRET's RIP */
    f->r11      = 0x202;                        /* RFLAGS, IF set */
    f->user_rsp = sp;

    /* And the process answers to its new name, which is what every
       log line after this will carry. */
    {
        const char *base = a->path, *s;
        int k;

        for (s = a->path; *s; s++) if (*s == '/') base = s + 1;
        for (k = 0; k < THREAD_NAME_LEN - 1 && base[k]; k++)
            p->name[k] = base[k];
        p->name[k] = 0;
    }

    kfree(image);
    kfree(a);
    return 0;

out:
    if (as) as_destroy(as);
    if (image) kfree(image);
    kfree(a);
    return rc;
}

/* ------------------------------------------------------------------ */

int64_t exec_fork(struct process *p, struct syscall_frame *f)
{
    struct process *c;
    struct thread *t;

    if (!p) return -22;

    c = proc_create(p->name);
    if (!c) return -11;                         /* EAGAIN */

    c->parent = p->id;

    /* Everything the parent has, copied. See vma_clone for why this is
       a copy and what that costs. */
    if (vma_clone(c, p) != 0) {
        proc_destroy(c);
        return -12;
    }

    fd_clone_process(c, p);

    /*
     * The child is its parent with two changes: a zero in RAX, so that
     * it can tell which one it is, and a thread of its own. Everything
     * else - including the stack pointer, which points into the copy -
     * is identical, because the copy is at the same addresses.
     */
    t = thread_fork(c, f);
    if (!t) {
        proc_destroy(c);
        return -11;
    }

    return c->id;
}

/*
 * CLONE_VM|CLONE_VFORK, which is what posix_spawn is built from and
 * therefore what system() and popen() are built from.
 *
 * A second process SHARING this one's memory, with the parent suspended
 * until the child execs or exits. Sharing an address space between two
 * processes sounds like it needs reference counting and does not, and
 * the reason is the suspension: while the space is shared there is
 * exactly ONE runnable thread in it. The child borrows, the parent is
 * frozen, and the borrower's only job is to give it back untouched.
 *
 * It exists because fork here is a copy. A program that forks in order
 * to exec copies an address space and discards it a moment later, and
 * on a kernel with no copy-on-write that is the whole cost of starting
 * a program. This route has no copy at all.
 */
int64_t exec_vfork(struct process *p, struct syscall_frame *f,
                   uint64_t child_stack)
{
    struct process *c;
    struct thread *t = thread_current();
    struct thread *ct;
    int id;

    if (!p || !t) return -22;
    if (!child_stack || child_stack < USER_BASE || child_stack >= USER_TOP)
        return -22;

    c = proc_create(p->name);
    if (!c) return -11;

    /* It was given an address space of its own on creation and does not
       want one: the whole point is to run in the parent's. */
    as_destroy(c->as);
    c->as          = p->as;
    c->as_borrowed = 1;
    c->parent      = p->id;
    c->vfork_done  = 0;

    /* The mappings are the parent's, described again so that the
       child's own execve has something coherent to replace. No page is
       copied and none is owned. */
    {
        int i;

        c->brk_start = p->brk_start;
        c->brk_end   = p->brk_end;
        c->mmap_next = p->mmap_next;
        for (i = 0; i < VMA_MAX; i++) c->vmas[i] = p->vmas[i];
    }

    /* Descriptors are COPIED, not shared - posix_spawn does not pass
       CLONE_FILES, and it relies on that: the child rearranges its own
       table before the exec and the parent's is untouched. */
    fd_clone_process(c, p);

    ct = thread_clone(c, f, child_stack, t->fs_base, 0);
    if (!ct) {
        c->as = NULL;                   /* never ours to free */
        c->as_borrowed = 0;
        proc_destroy(c);
        return -11;
    }

    id = c->id;

    /*
     * AND THE PARENT STOPS HERE. Not as politeness - it is what makes
     * the sharing safe, and it is what CLONE_VFORK means. The child
     * releases it by execing or by exiting, and nothing else it can do
     * gets it to this point.
     */
    while (!c->vfork_done) {
        uint64_t flags = irq_save();

        if (c->vfork_done) { irq_restore(flags); break; }
        t->sig_wake = 0;
        irq_restore(flags);

        thread_block_until(&t->sig_wake, timer_ms() + 50);
    }

    return id;
}

/* ------------------------------------------------------------------ */

/*
 * The status a parent reads, encoded the way wait has encoded it since
 * the seventies: an ordinary exit is the code shifted up a byte, and a
 * death by signal is the signal number in the bottom seven bits. A libc
 * unpacks it with WIFEXITED and friends, so the encoding is an ABI
 * rather than a choice.
 */
static int find_child(struct process *p, int pid, int *any_out)
{
    int i, any = 0;

    for (i = 0; i < PROC_MAX; i++) {
        struct process *c = proc_at(i);

        if (!c || c->parent != p->id) continue;
        any = 1;

        if (pid > 0 && c->id != pid) continue;
        if (c->exited) { *any_out = any; return i; }
    }

    *any_out = any;
    return -1;
}

int64_t exec_wait(struct process *p, int pid, uint64_t ustatus, int options)
{
    if (!p) return -22;

    for (;;) {
        struct thread *t = thread_current();
        uint64_t flags;
        int any = 0;
        int slot;

        flags = irq_save();
        slot = find_child(p, pid, &any);

        if (slot >= 0) {
            struct process *c = proc_at(slot);
            int id = c->id, status = c->status;

            irq_restore(flags);

            if (ustatus) {
                if (!user_ok(ustatus, 4)) return -14;
                *(int32_t *)ustatus = status;
            }

            /* Reaped: the slot goes back now, which is the only thing
               that was still being held. */
            proc_destroy(c);
            return id;
        }

        if (!any) { irq_restore(flags); return -10; }    /* ECHILD */

        if (options & WNOHANG) { irq_restore(flags); return 0; }

        if (sig_interrupted()) { irq_restore(flags); return -512; }

        /*
         * Wait for one to finish. The flag is cleared inside the same
         * critical section the check ran in, and thread_block_unless
         * tests it inside its own - so a child exiting in between
         * cannot be missed.
         */
        if (t) t->sig_wake = 0;
        irq_restore(flags);

        if (t) thread_block_until(&t->sig_wake, timer_ms() + 100);
        else   thread_yield();
    }
}
