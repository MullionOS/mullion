/*
 * sched.c - round-robin scheduling over kernel threads.
 *
 * Dull on purpose. One priority, one run queue, and a slice that ends
 * when the timer says so. Nothing here is on a hot path and a scheduler
 * that is easy to reason about is worth more than a clever one.
 *
 * The rule that matters is not in this file's algorithm but in where it
 * is allowed to act: Win16 code is never preempted. See thread.h.
 */

#include "thread.h"
#include "klock.h"
#include "smp.h"
#include "signal.h"
#include "fd.h"
#include "addrspace.h"
#include "cpu.h"
#include "syscall.h"
#include "futex.h"
#include "seg.h"
#include "vm.h"
#include "mem.h"
#include "kalloc.h"
#include "timer.h"
#include "io.h"
#include "serial.h"

void context_switch(uint64_t *save_rsp, uint64_t load_rsp);
void thread_start(void);

static struct thread  g_threads[THREAD_MAX];

/*
 * Never reused, unlike a slot. A libc holds on to the number clone gave
 * it and compares it with what gettid returns later, so a recycled one
 * makes two different threads indistinguishable.
 */
static int            g_next_tid = 1;
static struct process g_procs[PROC_MAX];
/*
 * SMP 37.2 step 3: the current thread and the idle thread are each
 * processor's own, indexed by cpu_index(). Written as the names they had
 * so that every use reads the same; an assignment through them works,
 * being an array element. Everything else here is shared, and is
 * protected by the kernel lock that every caller of schedule holds.
 */
#define SCHED_CPUS 256
static struct thread *g_cur_of[SCHED_CPUS];
static struct thread *g_idle_of[SCHED_CPUS];

static int this_cpu(void)
{
    int c = cpu_index();
    return (c < 0 || c >= SCHED_CPUS) ? 0 : c;
}

#define g_current (g_cur_of[this_cpu()])
#define g_idle    (g_idle_of[this_cpu()])

/* Other processors that have taken an idle thread and so run processes
   - while there are any, the first processor does not. */
static volatile int   g_ap_running;
static int            g_need_resched;
static int            g_started;

struct mutex g_win16_lock;

/* ------------------------------------------------------------------ */

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (!src) { dst[0] = 0; return; }
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

struct thread *thread_current(void) { return g_current; }

/* ------------------------------------------------------------------ */

struct process *proc_kernel(void) { return &g_procs[0]; }

struct process *proc_current(void)
{
    return g_current ? g_current->proc : &g_procs[0];
}

struct process *proc_at(int i)
{
    if (i < 0 || i >= PROC_MAX) return NULL;
    return g_procs[i].in_use ? &g_procs[i] : NULL;
}

struct process *proc_create(const char *name)
{
    struct process *p = NULL;
    int i;

    for (i = 1; i < PROC_MAX; i++)
        if (!g_procs[i].in_use) { p = &g_procs[i]; break; }

    if (!p) {
        kprintf("sch: no free process slot for \"%s\"\n", name);
        return NULL;
    }

    p->as = as_create();
    if (!p->as) return NULL;

    p->in_use  = 1;
    fd_open_process(p);
    sig_process_init(p);
    p->id      = i;
    p->threads = 0;
    p->parent      = 0;
    p->exited      = 0;
    p->status      = 0;
    p->as_borrowed = 0;
    p->vfork_done  = 0;
    str_copy(p->name, name, THREAD_NAME_LEN);

    kprintf("sch: process %d \"%s\", address space %d\n",
            p->id, p->name, p->as->id);
    return p;
}

/*
 * Only safe once nothing is running in it. Tearing down an address space
 * with a live thread in it would leave that thread's next instruction
 * fetch pointing at a freed page table, and the fault would name the
 * thread rather than whoever destroyed the process.
 */
/*
 * Where a cloned thread starts life: in the kernel, on its own stack,
 * about to return from a system call it never made.
 *
 * That is what clone is, seen from here. The child does not begin at a
 * function - it begins at the instruction after its parent's SYSCALL,
 * with the same registers, a stack of its own and a return value of
 * zero. Every libc's thread entry is written around exactly that.
 */
static void clone_trampoline(void *arg)
{
    /*
     * From thread_current(), not from the argument. A thread cannot be
     * handed a pointer to itself at creation, because the pointer is
     * only known once it exists - and filling the argument in afterwards
     * is a race this already lost once.
     */
    struct thread *t = thread_current();
    uint64_t kstack;

    (void)arg;
    kstack = (uint64_t)(t->stack + t->stack_bytes) & ~15ull;

    tss_set_stack(kstack);
    syscall_set_stack(kstack);

    /* The thread pointer goes to user_resume rather than being set
       here: it has to be written AFTER the FS selector, and that write
       is the last thing before the return to ring 3. */
    klock_to_user();
    user_resume(&t->start, t->fs_base);
    /* does not return */
}

struct thread *thread_clone(struct process *p, const struct syscall_frame *f,
                            uint64_t stack, uint64_t tls, uint64_t ctid)
{
    /*
     * INTERRUPTS OFF for the whole of this. thread_create_in marks the
     * thread runnable, and everything that makes it a CLONE rather than
     * an empty thread is filled in afterwards - so a timer tick landing
     * in between schedules a thread whose registers, stack and thread
     * pointer are all still zero. That is not a rare window: it is one
     * that a program creating four threads in a loop will find.
     */
    uint64_t irq = irq_save();
    struct thread *t = thread_create_in(p, "thread", clone_trampoline,
                                        NULL, 16384);
    uint32_t i;

    if (!t) { irq_restore(irq); return NULL; }

    for (i = 0; i < sizeof(*f); i++)
        ((uint8_t *)&t->start)[i] = ((const uint8_t *)f)[i];

    /*
     * Two registers differ from the parent's and only two: the stack it
     * runs on, and the zero that tells it which side of the clone it
     * woke up on. Everything else is copied, because the caller's code
     * after the SYSCALL expects its own registers - musl's __clone keeps
     * the thread function in R9 across it.
     */
    t->start.user_rsp = stack;
    t->start.rax      = 0;

    t->fs_base   = tls;
    t->clear_tid = ctid;

    irq_restore(irq);
    return t;
}

struct thread *thread_fork(struct process *p, const struct syscall_frame *f)
{
    uint64_t irq = irq_save();
    struct thread *t = thread_create_in(p, p->name, clone_trampoline,
                                        NULL, 16384);
    uint32_t i;

    if (!t) { irq_restore(irq); return NULL; }

    for (i = 0; i < sizeof(*f); i++)
        ((uint8_t *)&t->start)[i] = ((const uint8_t *)f)[i];

    /*
     * ONE register differs from the parent's, where a clone changes
     * two: the stack pointer stays, because the child's copy of the
     * address space has the same stack at the same address. The zero in
     * RAX is how the program tells which side of the fork it is on.
     */
    t->start.rax = 0;

    /* Thread-local storage points into the copy, at the same address,
       so the base is the parent's unchanged. */
    t->fs_base     = g_current ? g_current->fs_base : 0;
    t->sig_blocked = g_current ? g_current->sig_blocked : 0;
    t->clear_tid   = 0;

    irq_restore(irq);
    return t;
}

/*
 * Everything except the caller. exit_group has to end the process, and
 * a process is its threads - so the ones that are not asking have to be
 * stopped before the one that is.
 */
void proc_kill_others(struct process *p)
{
    uint64_t flags = irq_save();
    int i;

    for (i = 0; i < THREAD_MAX; i++) {
        struct thread *t = &g_threads[i];

        if (t == g_current || t->proc != p) continue;
        if (t->state == THREAD_UNUSED || t->state == THREAD_DEAD) continue;

        t->clear_tid = 0;       /* nobody is left to be told */

        /*
         * Step 4: a thread running on another processor cannot be
         * marked dead here - it is executing, its slot would be handed
         * out under it. It is told instead, and dies on its next entry
         * to the kernel, which at ring 3 is that processor's next timer
         * tick; whoever needs it gone waits for proc_others_alive.
         */
        if (t->on_cpu >= 0 && t->on_cpu != this_cpu()) {
            t->kill_pending = 1;
            continue;
        }
        t->state = THREAD_DEAD;
        p->threads--;
    }

    irq_restore(flags);
}

/*
 * Give back everything a process was USING, and keep the process.
 *
 * The distinction is the whole of what a zombie is. Memory and
 * descriptors are of no further use to anybody the moment the last
 * thread stops, so they go at once; the slot and the exit status have
 * to stay until somebody asks for them, because a parent calling wait
 * after its child has finished must still be told what happened.
 */
void proc_release(struct process *p)
{
    if (!p || !p->in_use || p == &g_procs[0]) return;
    if (p->threads) return;

    if (p->as) {
        /* A borrowed address space is somebody else's and is given back
           by being forgotten rather than by being freed. */
        if (!p->as_borrowed) as_destroy(p->as);

        p->as = NULL;
        p->as_borrowed = 0;
        fd_exit_process(p);
    }
}

void proc_destroy(struct process *p)
{
    if (!p || !p->in_use || p == &g_procs[0]) return;

    if (p->threads) {
        kprintf("sch: \"%s\" still has %d threads, not destroying it\n",
                p->name, p->threads);
        return;
    }

    proc_release(p);

    /* Anything that called this its parent is now an orphan. Rather
       than leave a dangling id, they are given to process zero - which
       is what init is for on a real system and is the same idea. */
    {
        int i;

        for (i = 0; i < PROC_MAX; i++)
            if (g_procs[i].in_use && g_procs[i].parent == p->id)
                g_procs[i].parent = 0;
    }

    p->in_use = 0;
    p->exited = 0;
}

/*
 * The next thread that wants to run, starting after the current one so
 * that equal threads take turns. The idle thread is the fallback and is
 * never in the rotation: picking it while anything else is ready would
 * halt a machine with work to do.
 */
/*
 * SMP 37.2 step 3: who may run where. A 64-bit process's threads go to
 * the other processors while there are any, and to the first one
 * otherwise; everything else - kernel threads, every Win16, DOS and
 * Win32 context - is the first processor's, because its boundary state
 * is plain globals and its drivers keep themselves apart by turning
 * interrupts off there. And a process runs on one processor at a time:
 * no thread of an address space starts on one processor while another
 * of its threads runs on a different one, so no processor holds a
 * translation of an address space another is changing, and the TLB
 * needs no shootdown yet.
 */
static int is_process_thread(const struct thread *t)
{
    return t->proc && t->proc != &g_procs[0] && t->proc->as;
}

static int may_run_on(const struct thread *t, int cpu)
{
    if (t->is_idle) return 0;
    if (!is_process_thread(t)) return cpu == 0;
    if (cpu == 0 && g_ap_running) return 0;
    if (t->kill_pending) return 0;

    /* Step 3 ran a process on one processor at a time, so that none
       held a translation of an address space another was changing.
       Step 4's TLB shootdown is what makes that unnecessary: vm.c tells
       every processor with it loaded, and waits. */
    return 1;
}

static struct thread *pick_next(void)
{
    int cpu = this_cpu();
    int start = (g_current && !g_current->is_idle) ? g_current->id : 0;
    DWORD now = timer_ms();
    int i;

    for (i = 1; i <= THREAD_MAX; i++) {
        struct thread *t = &g_threads[(start + i) % THREAD_MAX];

        if (t->is_idle) continue;

        if ((t->state == THREAD_SLEEPING ||
             (t->state == THREAD_BLOCKED && t->block_timed)) &&
            (int32_t)(now - t->wake_at) >= 0)
            t->state = THREAD_READY;

        if (t->state == THREAD_READY && may_run_on(t, cpu)) return t;
    }
    return g_idle;
}

/*
 * The switch itself. Interrupts are off for the whole of it: the run
 * queue is shared with the timer, and a tick landing between choosing a
 * thread and switching to it would leave two threads believing they are
 * current.
 */
static void schedule(void)
{
    uint64_t flags = irq_save();
    int cpu = this_cpu();
    struct thread *prev = g_current;
    struct thread *next = pick_next();

    if (cpu == 0) g_need_resched = 0;

    if (next == prev) { irq_restore(flags); return; }

    if (prev->state == THREAD_RUNNING) prev->state = THREAD_READY;
    next->state = THREAD_RUNNING;
    next->slices++;
    /* Safe to say prev is off this processor before it is: another one
       has to hold the kernel lock to pick it, and this one holds it
       through the switch below. */
    prev->on_cpu = -1;
    next->on_cpu = cpu;
    g_current = next;

    /*
     * The address space changes before the stack does, and that order is
     * not a preference. Every address space shares the kernel's top-level
     * entry, so the code running this function, the stack it is on and
     * the thread structures it has just touched are all still mapped on
     * the other side of the CR3 load - which is exactly why that sharing
     * is worth the isolation it costs.
     */
    /* A kernel thread's process is the kernel's, whose address space is
       the kernel's own - so a processor that goes from a process to its
       idle thread loads it, and no processor keeps a finished process's
       tables loaded while another frees them (37.2 step 3; as_destroy
       refuses, and says WRONG, if one ever does). */
    if (next->proc && next->proc->as) as_switch(next->proc->as);

    /*
     * The floating-point and vector registers are not in the context
     * switch's list, because that list is the ABI's callee-saved set and
     * XMM is not in it. Saving here instead is what makes SSE usable by
     * more than one thread at a time.
     */
    cpu_fpu_save(prev->fpu);

    /*
     * The FS base is thread state as much as any register is, and the
     * context switch does not touch MSRs. Without this, two threads in
     * one process share thread-local storage - which is the one thing
     * thread-local storage exists not to do.
     */
    if (prev->fs_base != next->fs_base) fs_base_set(next->fs_base);

    /*
     * Where a trap from ring 3 will land, for whichever thread is about
     * to run. An interrupt finds it in TSS.RSP0 because that is the only
     * place the processor looks; SYSCALL does not switch stacks at all
     * and the entry stub reads a variable instead. Both have to name the
     * same stack, and it has to be the incoming thread's.
     */
    /*
     * **RESTORE WHAT THE THREAD HAD, NOT WHERE ITS STACK ENDS.**
     *
     * This used to set the TSS to the incoming thread's stack TOP, which
     * is right for a thread that is not in the middle of anything and
     * wrong for one that is. A Win16 program running its message loop
     * calls GetMessage, GetMessage yields when the queue is empty, and
     * coming back reset the ring 0 stack pointer that `win16_enter` had
     * deliberately moved down - so the program's NEXT API call landed
     * its interrupt frame on top of the kernel's own call chain.
     *
     * The symptom was an invalid opcode at ring 0 at a wild low address,
     * because a `ret` eventually read a return address that had been
     * overwritten - nothing whatever pointing at the scheduler, or at
     * 16-bit code, or at the mouse event that triggered the yield.
     *
     * It could not happen before 16.7: every earlier Win16 program was
     * run with a quit already posted, so GetMessage returned on its
     * first look and never yielded.
     */
    /*
     * **UNCONDITIONAL, because leaving the TSS alone is not neutral.**
     * It holds whichever thread set it last, so a thread without an
     * allocated stack - thread 0 is the only one - used to inherit
     * somebody else's and put the next trap from ring 3 on it.
     */
    if (next->rsp0) tss_set_stack(next->rsp0);

    if (next->stack) {
        uint64_t kstack = (uint64_t)(next->stack + next->stack_bytes);

        if (!next->rsp0) tss_set_stack(kstack & ~15ull);
        syscall_set_stack(kstack);
    }

    /*
     * Where `win16_enter` records the ring 0 stack it has just moved
     * down to, so that a yield from inside 16-bit code comes back to the
     * same place. It writes the THREAD's slot rather than only the TSS
     * because the TSS is not per-thread state: `uproc_start` sets it for
     * a thread it is about to run, while running on a different one, so
     * reading the TSS back to find "what this thread had" copies
     * somebody else's stack - which is a page fault in the next program
     * to enter ring 3, and nowhere near the scheduler.
     */
    if (cpu == 0) g_rsp0_slot = &next->rsp0;   /* Win16's: the first processor's */

    /* The kernel lock's depth is the thread's, not the processor's: a
       thread switched away inside an interrupt is resumed inside it.
       See klock.c. */
    prev->klock_depth = klock_switch(next->klock_depth);

    context_switch(&prev->rsp, next->rsp);

    /*
     * Back again, some time later, on our own stack - and as whichever
     * thread is current NOW, which is not the one named by any local in
     * this frame. That is why the restore reads g_current rather than
     * next: next is whatever this thread's own earlier call chose.
     */
    cpu_fpu_restore(g_current->fpu);

    irq_restore(flags);
}

void thread_yield(void)
{
    if (g_started) schedule();
}

void thread_sleep(DWORD ms)
{
    uint64_t flags;

    if (!g_started) return;

    flags = irq_save();
    g_current->wake_at = timer_ms() + ms;
    g_current->state = THREAD_SLEEPING;
    irq_restore(flags);

    schedule();
}

/*
 * Block with no deadline. The caller must have arranged for somebody to
 * unblock it - futex_wait does that by being on the queue before it
 * looks at the word - because nothing else will.
 */
void thread_block(void)
{
    thread_block_unless(NULL);
}

static void block_common(const volatile int *cancel, int timed, DWORD when)
{
    uint64_t flags;

    if (!g_started) return;

    flags = irq_save();

    /*
     * The check and the state change together. This is the whole point
     * of the call: with them apart, a wake landing between them finds a
     * thread that is not blocked yet, does nothing, and is then lost
     * when the thread blocks a moment later.
     */
    if (cancel && *cancel) {
        irq_restore(flags);
        return;
    }

    g_current->block_timed = timed;
    g_current->wake_at     = when;
    g_current->state       = THREAD_BLOCKED;
    irq_restore(flags);

    schedule();

    g_current->block_timed = 0;
}

void thread_block_unless(const volatile int *cancel)
{
    block_common(cancel, 0, 0);
}

void thread_block_until(const volatile int *cancel, DWORD deadline)
{
    block_common(cancel, 1, deadline);
}

void thread_unblock(struct thread *t)
{
    uint64_t flags = irq_save();

    if (t && t->state == THREAD_BLOCKED) t->state = THREAD_READY;
    irq_restore(flags);
}

void thread_interrupt(struct thread *t)
{
    uint64_t flags = irq_save();

    if (t) {
        t->sig_wake = 1;

        /* A sleeper too, which thread_unblock deliberately does not
           touch: a signal has to end a nanosleep, and a lock release
           must not. */
        if (t->state == THREAD_BLOCKED || t->state == THREAD_SLEEPING)
            t->state = THREAD_READY;
    }

    irq_restore(flags);
}

void proc_interrupt(struct process *p)
{
    uint64_t flags = irq_save();
    int i;

    for (i = 0; i < THREAD_MAX; i++)
        if (g_threads[i].proc == p &&
            g_threads[i].state != THREAD_UNUSED &&
            g_threads[i].state != THREAD_DEAD)
            thread_interrupt(&g_threads[i]);

    irq_restore(flags);
}

struct thread *thread_by_tid(int tid)
{
    int i;

    for (i = 0; i < THREAD_MAX; i++)
        if (g_threads[i].state != THREAD_UNUSED && g_threads[i].tid == tid)
            return &g_threads[i];
    return NULL;
}

void thread_exit(void)
{
    uint64_t flags = irq_save();

    /*
     * CLONE_CHILD_CLEARTID. Writing the zero and waking is how
     * pthread_join learns that this thread is gone, and it has to happen
     * here because in a moment there is no thread left to do it.
     *
     * The address is in the dying thread's own address space, which is
     * still loaded - this runs on its kernel stack, before the switch.
     */
    if (g_current->clear_tid) {
        uint64_t at = g_current->clear_tid;

        g_current->clear_tid = 0;
        irq_restore(flags);

        if (vm_lookup_in(g_current->proc->as, at)) {
            *(volatile uint32_t *)at = 0;
            futex_wake(at, 1);
        }

        flags = irq_save();
    }

    g_current->proc->threads--;

    /*
     * THE LAST THREAD OUT ENDS THE PROCESS. What that means here is
     * narrow and deliberate: the slot is marked finished and the parent
     * is told, and the MEMORY IS NOT FREED.
     *
     * Freeing it would have to happen from the thread that is running
     * in it, whose CR3 would then point at page tables that had just
     * been handed back - and the next interrupt, or the next switch,
     * reads them. So a zombie here keeps its address space until
     * somebody else reaps it, which is a real difference from Linux and
     * costs a few pages per unreaped child. Whoever calls wait gets the
     * memory back with the status.
     */
    if (g_current->proc->threads == 0 && g_current->proc != &g_procs[0]) {
        struct process *p = g_current->proc;

        p->exited = 1;

        /* A vfork parent is suspended until exactly here, or until the
           child execs. Either way it may run again now. */
        p->vfork_done = 1;

        if (p->parent) {
            struct process *par = proc_at(p->parent);

            if (par && par->in_use) {
                irq_restore(flags);
                sig_post_process(par, SIGCHLD);
                proc_interrupt(par);
                flags = irq_save();
            }
        }
    }

    g_current->state = THREAD_DEAD;
    irq_restore(flags);

    schedule();
    /* schedule never comes back to a dead thread. */
    for (;;) __asm__ volatile ("cli; hlt");
}

/* Where thread_start lands, with the thread in RDI. */
void thread_trampoline(struct thread *t)
{
    /* context_switch left interrupts as the creator had them; a new
       thread wants them on. */
    __asm__ volatile ("sti");

    t->entry(t->arg);
    thread_exit();
}

/* ------------------------------------------------------------------ */

struct thread *thread_create(const char *name, void (*entry)(void *),
                             void *arg, uint32_t stack_bytes)
{
    return thread_create_in(&g_procs[0], name, entry, arg, stack_bytes);
}

struct thread *thread_create_in(struct process *p, const char *name,
                                void (*entry)(void *), void *arg,
                                uint32_t stack_bytes)
{
    struct thread *t = NULL;
    uint64_t *sp;
    int i;

    /* The same 64KB thread 0 has, and for the measured reason in
       boot.S: sixteen was 81 per cent full at the deepest point of an
       ordinary boot, and a thread that ran that code would need the
       same room. */
    if (!stack_bytes) stack_bytes = 65536;

    for (i = 0; i < THREAD_MAX; i++)
        if (g_threads[i].state == THREAD_UNUSED ||
            g_threads[i].state == THREAD_DEAD) { t = &g_threads[i]; break; }

    if (!t) { kprintf("sch: no free thread slot for \"%s\"\n", name); return NULL; }

    /* A slot being reused belonged to a thread that has finished, and
       its stack and register-state area are still allocated. Taking the
       slot without giving those back leaks both, once per thread, for
       as long as the machine is up. */
    if (t->state == THREAD_DEAD) {
        if (t->stack) kfree(t->stack);
        if (t->fpu_raw) kfree(t->fpu_raw);
        t->stack = NULL;
        t->fpu_raw = NULL;
    }

    t->stack = (uint8_t *)kalloc(stack_bytes);
    if (!t->stack) {
        kprintf("sch: no stack for \"%s\"\n", name);
        return NULL;
    }

    /* Over-allocate and align by hand: the heap aligns to eight and
       XSAVE wants sixty-four. */
    t->fpu_raw = (uint8_t *)kalloc(cpu_fpu_size() + 64);
    if (!t->fpu_raw) {
        kfree(t->stack);
        kprintf("sch: no FPU state area for \"%s\"\n", name);
        return NULL;
    }
    t->fpu = (uint8_t *)(((uint64_t)t->fpu_raw + 63) & ~63ull);
    cpu_fpu_init(t->fpu);

    t->id          = i;
    t->tid         = g_next_tid++;
    t->fs_base     = 0;
    t->clear_tid   = 0;
    t->proc        = p ? p : &g_procs[0];
    t->proc->threads++;
    t->stack_bytes = stack_bytes;

    /*
     * **SET, BECAUSE THE SLOT MAY HAVE BELONGED TO SOMEBODY ELSE.** A
     * dead thread's slot is reused and its rsp0 would still be in it -
     * a pointer into a stack that has since been freed. Filling it in
     * lazily at the first switch meant a reused slot kept the old value
     * and the TSS pointed at released memory, which faults on the next
     * trap from ring 3 and nowhere near here.
     */
    t->rsp0        = ((uint64_t)(t->stack + stack_bytes)) & ~15ull;
    t->entry       = entry;
    t->arg         = arg;
    t->slices      = 0;
    t->wake_at     = 0;
    t->block_timed = 0;
    t->sig_wake    = 0;

    t->sig_blocked      = 0;
    t->sig_pending      = 0;
    t->sig_saved_mask   = 0;
    t->sig_restore_mask = 0;
    t->sig_orig_rax     = 0;
    t->restart_deadline = 0;
    t->klock_depth      = 1;            /* it starts in kernel code */
    t->on_cpu           = -1;
    t->is_idle          = 0;
    t->kill_pending     = 0;
    t->sig_stack.ss_sp    = 0;
    t->sig_stack.ss_size  = 0;
    t->sig_stack.ss_flags = 2;          /* SS_DISABLE */
    str_copy(t->name, name, THREAD_NAME_LEN);

    /*
     * Build a stack that looks exactly as though context_switch had just
     * been called on it: the return address first, then the six saved
     * registers, then the flags, with RSP pointing at the flags.
     *
     * R12 carries the thread pointer, because it is a register the switch
     * restores and there is no other way to hand an argument to code that
     * is about to be returned into rather than called.
     */
    sp = (uint64_t *)(t->stack + stack_bytes);
    sp = (uint64_t *)((uint64_t)sp & ~15ull);

    *--sp = (uint64_t)thread_start;     /* what ret jumps to */
    *--sp = 0;                          /* rbp */
    *--sp = 0;                          /* rbx */
    *--sp = (uint64_t)t;                /* r12 */
    *--sp = 0;                          /* r13 */
    *--sp = 0;                          /* r14 */
    *--sp = 0;                          /* r15 */
    *--sp = 0x002;                      /* rflags, interrupts off until sti */

    t->rsp   = (uint64_t)sp;
    t->state = THREAD_READY;

    kprintf("sch: thread %d \"%s\" in \"%s\", %u byte stack\n",
            t->id, t->name, t->proc->name, stack_bytes);
    return t;
}

/* ------------------------------------------------------------------ */

static void idle_entry(void *arg)
{
    (void)arg;

    /* An idle processor holds no kernel lock: an interrupt that wakes it
       takes it on the way in. */
    klock_give();

    /*
     * STI does not take effect until after the following instruction,
     * which is what makes this pair atomic: an interrupt arriving between
     * the two cannot be missed. The same reasoning the message loop used
     * before there were threads.
     */
    for (;;) __asm__ volatile ("sti; hlt");
}

void sched_init(void)
{
    int i;

    for (i = 0; i < PROC_MAX; i++) g_procs[i].in_use = 0;

    /*
     * Process 0 is the kernel, and its address space is the one boot.S
     * built rather than a new one. Everything that existed before 12.5
     * lands here without knowing processes exist.
     */
    g_procs[0].in_use  = 1;
    g_procs[0].id      = 0;
    g_procs[0].as      = as_kernel();
    g_procs[0].threads = 0;
    str_copy(g_procs[0].name, "kernel", THREAD_NAME_LEN);

    for (i = 0; i < THREAD_MAX; i++) g_threads[i].state = THREAD_UNUSED;
    mutex_init(&g_win16_lock);

    /*
     * Whatever is already running becomes thread 0. It has a stack
     * already - boot.S gave it one - so it needs no allocation, only a
     * slot to be saved into when it first gives the processor up.
     */
    g_current = &g_threads[0];
    g_current->id = 0;
    g_current->state = THREAD_RUNNING;
    g_current->stack = NULL;
    g_current->stack_bytes = 0;

    /*
     * **AND A RING 0 STACK POINTER, WHICH IT HAD BEEN GOING WITHOUT.**
     *
     * Thread 0 has no allocated stack, so every place that derived the
     * TSS value from `stack + stack_bytes` skipped it - and skipping it
     * does not leave the TSS alone, it leaves it holding WHOEVER RAN
     * LAST. That was harmless for as long as thread 0 never had anything
     * enter ring 3 on its behalf.
     *
     * The message loop runs on thread 0. So a Win16 program started from
     * the shell, whose GetMessage yields to the idle thread and comes
     * back, made its next API call land on the IDLE THREAD'S STACK - and
     * the corruption surfaced later as an invalid opcode at ring 0 with
     * a stack full of the program's data selector.
     *
     * The boot stack from boot.S is where it is running now, so the
     * value is taken from here: this function is called once, early,
     * from that stack.
     */
    {
        uint64_t rsp;

        __asm__ volatile ("movq %%rsp, %0" : "=r"(rsp));

        /*
         * Well clear of this frame, because what goes here is where an
         * interrupt from ring 3 will START writing - it must not land on
         * anything sched_init's caller still needs. boot.S's stack has
         * room above this point and nothing between here and the top is
         * live once the shell is running.
         */
        g_current->rsp0 = (rsp - 256) & ~15ull;
        tss_set_stack(g_current->rsp0);
    }
    g_current->slices = 1;
    g_current->on_cpu = 0;
    g_current->is_idle = 0;
    str_copy(g_current->name, "shell", THREAD_NAME_LEN);

    /*
     * It belongs to the kernel process like every other kernel thread,
     * and saying so is not bookkeeping. schedule only reloads CR3 when
     * the incoming thread HAS a process, so a thread 0 without one is a
     * thread that runs in whatever address space happened to be loaded
     * last - which was harmless while every space shared the identity
     * map and is a page fault on the first low address now that they do
     * not.
     */
    g_current->proc = &g_procs[0];
    g_current->tid = g_next_tid++;
    g_current->clear_tid = 0;
    g_procs[0].threads++;

    /* And its own FPU state, for the same reason every other thread has
       one: without it a switch away from thread 0 saves nothing. */
    g_current->fpu_raw = (uint8_t *)kalloc(cpu_fpu_size() + 64);
    if (g_current->fpu_raw) {
        g_current->fpu = (uint8_t *)(((uint64_t)g_current->fpu_raw + 63)
                                     & ~63ull);
        cpu_fpu_init(g_current->fpu);
    }

    g_idle = thread_create("idle", idle_entry, NULL, 4096);
    if (g_idle) g_idle->is_idle = 1;
    g_started = 1;

    kprintf("sch: scheduler ready, %d slots, preemptive for ring 0 only\n",
            THREAD_MAX);
}

/* ------------------------------------------------------------------ */

void sched_tick(DWORD now)
{
    int i;

    if (!g_started) return;

    /* Wake anything whose time has come, so that pick_next does not have
       to be the only place that looks. */
    for (i = 0; i < THREAD_MAX; i++)
        if ((g_threads[i].state == THREAD_SLEEPING ||
             (g_threads[i].state == THREAD_BLOCKED &&
              g_threads[i].block_timed)) &&
            (int32_t)(now - g_threads[i].wake_at) >= 0)
            g_threads[i].state = THREAD_READY;

    g_need_resched = 1;
}

/*
 * SMP 37.2 step 3: another processor joins the scheduler. What it is
 * running already - ap_main's loop, on the stack smp.c gave it - becomes
 * its idle thread, which is not in the thread table: it is never picked,
 * only fallen back to. Under the kernel lock.
 */
int sched_ap_enter(int cpu, uint64_t stack_top)
{
    struct thread *t;
    uint32_t i;

    if (!g_started || cpu <= 0 || cpu >= SCHED_CPUS) return 0;
    t = (struct thread *)kalloc(sizeof *t);
    if (!t) return 0;
    for (i = 0; i < sizeof *t; i++) ((uint8_t *)t)[i] = 0;

    t->id      = -1;
    t->state   = THREAD_RUNNING;
    t->proc    = &g_procs[0];
    t->rsp0    = stack_top & ~15ull;
    t->is_idle = 1;
    t->on_cpu  = cpu;
    t->slices  = 1;
    str_copy(t->name, "idle", THREAD_NAME_LEN);
    t->fpu_raw = (uint8_t *)kalloc(cpu_fpu_size() + 64);
    if (!t->fpu_raw) return 0;
    t->fpu = (uint8_t *)(((uint64_t)t->fpu_raw + 63) & ~63ull);
    cpu_fpu_init(t->fpu);

    g_cur_of[cpu]  = t;
    g_idle_of[cpu] = t;
    g_ap_running++;
    return 1;
}

/* Whether there is a thread this processor could run, read without the
   lock: a hint for the idle loop, which takes the lock and asks again
   before it acts. */
int sched_ap_has_work(int cpu)
{
    DWORD now = timer_ms();
    int i;

    if (!g_started) return 0;
    for (i = 0; i < THREAD_MAX; i++) {
        const struct thread *t = &g_threads[i];
        int ready = t->state == THREAD_READY ||
                    ((t->state == THREAD_SLEEPING ||
                      (t->state == THREAD_BLOCKED && t->block_timed)) &&
                     (int32_t)(now - t->wake_at) >= 0);

        if (ready && may_run_on(t, cpu)) return 1;
    }
    return 0;
}

int sched_ready(void) { return g_started; }

/* Step 4: on every way into the kernel from a process, once the lock is
   held - a thread another one ended while it ran elsewhere goes now. */
void sched_kill_check(void)
{
    struct thread *t = g_current;

    if (t && t->kill_pending) {
        t->kill_pending = 0;
        thread_exit();
    }
}

/* Whether a thread of `p` other than this one has not yet finished. */
int proc_others_alive(struct process *p)
{
    int i;

    for (i = 0; i < THREAD_MAX; i++) {
        const struct thread *t = &g_threads[i];

        if (t == g_current || t->proc != p) continue;
        if (t->state != THREAD_UNUSED && t->state != THREAD_DEAD) return 1;
    }
    return 0;
}

void sched_preempt_if_needed(int from_ring0)
{
    /*
     * The whole Win16 scheduling model, in one condition. An interrupt
     * that came from ring 3 interrupted 16-bit code, and 16-bit code is
     * never taken off the processor: it yields at GetMessage or it does
     * not yield at all. Preempting it would break every application
     * written for a system that promised it would not happen.
     */
    if (!g_started || !g_need_resched || !from_ring0) return;

    schedule();
}

/* ------------------------------------------------------------------ */

void mutex_init(struct mutex *m)
{
    m->owner = NULL;
    m->waiting = NULL;
}

int mutex_held(const struct mutex *m)
{
    return m->owner == g_current;
}

void mutex_lock(struct mutex *m)
{
    for (;;) {
        uint64_t flags = irq_save();

        if (!m->owner) {
            m->owner = g_current;
            irq_restore(flags);
            return;
        }

        if (m->owner == g_current) {
            kprintf("sch: \"%s\" locked a mutex it already holds\n",
                    g_current->name);
            irq_restore(flags);
            return;
        }

        /* Queue up and give the processor away. Re-checked on the way
           back round rather than trusted, because the owner may have
           handed it to somebody else in between. */
        g_current->state = THREAD_BLOCKED;
        g_current->next = m->waiting;
        m->waiting = g_current;
        irq_restore(flags);

        schedule();
    }
}

void mutex_unlock(struct mutex *m)
{
    uint64_t flags = irq_save();

    if (m->owner != g_current) {
        kprintf("sch: mutex unlocked by a thread that does not hold it\n");
        irq_restore(flags);
        return;
    }

    m->owner = NULL;

    /* Wake everything that was waiting and let them race for it. With one
       priority and a handful of threads, a queue that picks a winner here
       buys nothing. */
    while (m->waiting) {
        struct thread *t = m->waiting;
        m->waiting = t->next;
        t->next = NULL;
        if (t->state == THREAD_BLOCKED) t->state = THREAD_READY;
    }

    irq_restore(flags);
}

/* ------------------------------------------------------------------ */

static volatile int g_counter[3];
static struct mutex g_test_lock;
static volatile int g_shared;
static volatile int g_racy;
static volatile int g_done;

static void counter_entry(void *arg)
{
    int which = (int)(uint64_t)arg;
    int i;

    for (i = 0; i < 200; i++) {
        g_counter[which]++;
        thread_yield();
    }
    g_done++;
}

/*
 * The mutex test has to be able to fail. Each thread reads the shared
 * value, yields while holding the lock, and writes back what it read plus
 * one: without mutual exclusion the yield guarantees a lost update, so a
 * total below the expected one is proof the lock did nothing.
 */
static void locker_entry(void *arg)
{
    int i;

    (void)arg;
    for (i = 0; i < 50; i++) {
        int seen;

        mutex_lock(&g_test_lock);
        seen = g_shared;
        thread_yield();
        g_shared = seen + 1;
        mutex_unlock(&g_test_lock);

        /*
         * The same update without the lock, and with a wider window: two
         * yields rather than one, because with a single yield the racers
         * fell into step through the mutex above and never overlapped
         * here - which made the control pass and prove nothing.
         */
        seen = g_racy;
        thread_yield();
        thread_yield();
        g_racy = seen + 1;
    }
    g_done++;
}

/* ------------------------------------------------------------------ */

/*
 * Two threads, two processes, one address. Each writes its own value at
 * USER_BASE and reads it back only after the other has had the processor,
 * so what is being tested is that the second write did NOT land on the
 * first. A thread reading back what it just wrote proves only that memory
 * works.
 *
 * The yields in the middle are what make them interleave. Without those
 * the first would finish before the second started, and the test would
 * pass just as well on a kernel with no address spaces at all - which is
 * the same trap the mutex control fell into further down this file.
 */
static volatile uint32_t g_as_seen[2];
static volatile int      g_as_done;

static void space_entry(void *arg)
{
    int me = (int)(uint64_t)arg;
    volatile uint32_t *p = (volatile uint32_t *)USER_BASE;
    int i;

    *p = 0x1000u + (uint32_t)me;

    for (i = 0; i < 8; i++) thread_yield();

    g_as_seen[me] = *p;
    g_as_done++;
}

static void space_selftest(void)
{
    struct process *pa = proc_create("space-a");
    struct process *pb = proc_create("space-b");
    uint64_t fa = phys_alloc(1, 0);
    uint64_t fb = phys_alloc(1, 0);
    int spin;

    if (!pa || !pb || !fa || !fb) {
        kprintf("sch: not enough to check address spaces with, skipped\n");
        return;
    }

    if (vm_map_in(pa->as, USER_BASE, fa, PAGE_SIZE, VM_WRITE) != 0 ||
        vm_map_in(pb->as, USER_BASE, fb, PAGE_SIZE, VM_WRITE) != 0) {
        kprintf("sch: could not map the per-process page, FAILED\n");
        return;
    }

    g_as_seen[0] = g_as_seen[1] = 0;
    g_as_done = 0;

    thread_create_in(pa, "space-a", space_entry, (void *)(uint64_t)0, 8192);
    thread_create_in(pb, "space-b", space_entry, (void *)(uint64_t)1, 8192);

    for (spin = 0; spin < 200000 && g_as_done < 2; spin++) thread_yield();

    if (g_as_done < 2) {
        kprintf("sch: the address space threads did not finish, FAILED\n");
        return;
    }

    if (g_as_seen[0] == 0x1000u && g_as_seen[1] == 0x1001u)
        kprintf("sch: address spaces OK, two threads hold one address and "
                "mean different memory\n");
    else
        kprintf("sch: address spaces FAILED, saw 0x%08x and 0x%08x\n",
                g_as_seen[0], g_as_seen[1]);

    phys_free(fa, 1);
    phys_free(fb, 1);
}

/* ------------------------------------------------------------------ */

/*
 * Whether SSE state survives a context switch, which is the question
 * cpu_selftest cannot ask because it needs threads to switch between.
 *
 * Each thread puts a value it alone knows into xmm0, gives the processor
 * away many times, and reads xmm0 back. Without cpu_fpu_save around the
 * switch every thread reads whatever the last one left, so a wrong
 * answer here is not subtle - but it is also completely invisible until
 * something other than this kernel uses a floating point register.
 */
static volatile uint32_t g_fpu_seen[3];
static volatile int      g_fpu_done;

static void fpu_entry(void *arg)
{
    int me = (int)(uint64_t)arg;
    uint8_t in[16]  __attribute__((aligned(16)));
    uint8_t out[16] __attribute__((aligned(16)));
    int i;

    for (i = 0; i < 16; i++) { in[i] = (uint8_t)(0x10 * (me + 1) + i); out[i] = 0; }

    __asm__ volatile ("movdqa (%0), %%xmm0" :: "r"(in) : "memory");

    for (i = 0; i < 40; i++) thread_yield();

    __asm__ volatile ("movdqa %%xmm0, (%0)" :: "r"(out) : "memory");

    /* Fold the sixteen bytes into one number so a single comparison
       covers the whole register. */
    {
        uint32_t sum = 0;
        for (i = 0; i < 16; i++) sum = sum * 31u + out[i];
        g_fpu_seen[me] = sum;
    }
    g_fpu_done++;
}

static uint32_t fpu_expect(int me)
{
    uint32_t sum = 0;
    int i;

    for (i = 0; i < 16; i++)
        sum = sum * 31u + (uint8_t)(0x10 * (me + 1) + i);
    return sum;
}

static void fpu_selftest(void)
{
    int spin, i, ok = 1;

    if (!cpu_has(CPU_SSE2)) {
        kprintf("sch: SSE is off, FPU switch check skipped\n");
        return;
    }

    g_fpu_done = 0;
    for (i = 0; i < 3; i++) g_fpu_seen[i] = 0;

    thread_create("fpu0", fpu_entry, (void *)(uint64_t)0, 8192);
    thread_create("fpu1", fpu_entry, (void *)(uint64_t)1, 8192);
    thread_create("fpu2", fpu_entry, (void *)(uint64_t)2, 8192);

    for (spin = 0; spin < 200000 && g_fpu_done < 3; spin++) thread_yield();

    if (g_fpu_done < 3) {
        kprintf("sch: the FPU threads did not finish, FAILED\n");
        return;
    }

    for (i = 0; i < 3; i++)
        if (g_fpu_seen[i] != fpu_expect(i)) ok = 0;

    if (ok)
        kprintf("sch: FPU state OK, three threads kept their own xmm0\n");
    else
        kprintf("sch: FPU state FAILED, saw 0x%08x 0x%08x 0x%08x\n",
                g_fpu_seen[0], g_fpu_seen[1], g_fpu_seen[2]);
}

void sched_selftest(void)
{
    int i, total = 0;

    for (i = 0; i < 3; i++) g_counter[i] = 0;
    g_shared = 0;
    g_racy = 0;
    g_done = 0;
    mutex_init(&g_test_lock);

    thread_create("count0", counter_entry, (void *)(uint64_t)0, 8192);
    thread_create("count1", counter_entry, (void *)(uint64_t)1, 8192);
    thread_create("count2", counter_entry, (void *)(uint64_t)2, 8192);
    thread_create("lock0", locker_entry, NULL, 8192);
    thread_create("lock1", locker_entry, NULL, 8192);
    thread_create("lock2", locker_entry, NULL, 8192);

    /*
     * Wait for them rather than yielding a guessed number of times. A
     * fixed count was both slow and wrong: too few and the workers had
     * not finished, too many and the boot crawled - and under emulation
     * the difference was several seconds, which was long enough for the
     * input test to quit before the check had printed.
     *
     * The bound is what turns a broken scheduler into a failure rather
     * than a hang.
     */
    for (i = 0; i < 200000 && g_done < 6; i++) thread_yield();

    if (g_done < 6) {
        kprintf("sch: only %d of 6 workers finished, FAILED\n", g_done);
        return;
    }

    for (i = 0; i < 3; i++) total += g_counter[i];

    if (total != 600) {
        kprintf("sch: counters total %d, expected 600, FAILED\n", total);
        return;
    }
    if (g_shared != 150) {
        kprintf("sch: guarded count %d, expected 150, FAILED\n", g_shared);
        return;
    }

    /*
     * And the control: the unguarded counter should have lost updates.
     * If it did not, the threads never actually interleaved and the
     * guarded result proved nothing.
     */
    kprintf("sch: guarded %d of 150, unguarded %d of 150\n",
            g_shared, g_racy);
    if (g_racy >= 150) {
        kprintf("sch: nothing interleaved, so the lock was not tested, "
                "FAILED\n");
        return;
    }

    space_selftest();
    fpu_selftest();

    kprintf("sch: selftest OK\n");
}

/*
 * Where a trap from ring 3 lands for the running thread. `win16_enter`
 * moves it down before a nested drop to ring 3 and puts it back
 * afterwards; recording it on the thread is what makes it survive a
 * yield from inside 16-bit code.
 */
/*
 * The slot `win16_enter` writes from assembly. Kept as a pointer rather
 * than as a thread lookup because the write happens with every argument
 * register live, a few instructions before dropping to ring 3.
 */
uint64_t *g_rsp0_slot;

void thread_set_rsp0(uint64_t rsp0)
{
    struct thread *t = thread_current();

    if (t) t->rsp0 = rsp0;
    tss_set_stack(rsp0);
}

uint64_t thread_get_rsp0(void)
{
    struct thread *t = thread_current();

    return t ? t->rsp0 : tss_get_stack();
}
