#ifndef THREAD_H
#define THREAD_H

#include "types.h"
#include "vma.h"
#include "signal.h"
#include "fd.h"
#include "syscall.h"

/*
 * Threads and the scheduler.
 *
 * Two kinds of scheduling live here, and confusing them would break every
 * Win16 program ever written.
 *
 * KERNEL THREADS are preemptive. The timer takes the processor away from
 * one and gives it to another, which is what a network stack and a codec
 * need and what the kernel's own work wants.
 *
 * WIN16 CODE IS NOT PREEMPTED. Windows 3.x was cooperatively scheduled and
 * applications depend on it: a Win16 program assumes nothing else runs
 * between its instructions, holds no locks because it never needed any,
 * and is not reentrant. 3.x yielded at GetMessage, PeekMessage and Yield
 * and nowhere else, and so does this.
 *
 * That distinction is enforced rather than documented: the timer only
 * marks a reschedule when it interrupted ring 0, so 16-bit code at ring 3
 * runs to its next trap whatever else wants the processor.
 */

#define THREAD_NAME_LEN  16
#define THREAD_MAX       16
#define PROC_MAX          8

struct addrspace;

/*
 * A process is an address space and the threads that run in it. That is
 * all it is yet: no file descriptors, no credentials, no parent. What it
 * buys today is the thing 12.5 was for - two threads can hold the same
 * pointer and mean different memory.
 *
 * Kernel threads belong to process 0, whose address space is the one
 * boot.S built, so nothing that existed before 12.5 has to know this type
 * exists.
 */
struct process {
    int               in_use;
    int               id;
    char              name[THREAD_NAME_LEN];
    struct addrspace *as;
    int               threads;

    /*
     * The descriptor table. A small integer per process pointing into
     * the system-wide table of open files - which is the level of
     * indirection that lets dup2 make two descriptors share one
     * position. See fd.h.
     */
    int               fd[FD_MAX];

    /*
     * Per-DESCRIPTOR flags, which is a different place from the open
     * file description's flags and has exactly one inhabitant:
     * FD_CLOEXEC. It has to be here rather than beside the file,
     * because dup'ing a descriptor gives a second one that does NOT
     * inherit it - that is the whole reason dup exists in a shell.
     */
    uint8_t           fd_cloexec[FD_MAX];
    char              cwd[FD_CWD_MAX];

    /* What the process has asked for, as opposed to what the page
       tables happen to hold. See vma.h. */
    struct vma        vmas[VMA_MAX];
    uint64_t          brk_start;
    uint64_t          brk_end;
    uint64_t          mmap_next;

    /*
     * Signals. The DISPOSITIONS belong to the process - every thread in
     * it shares them, because a handler is a property of the program -
     * where the mask and most of what is pending belong to the thread.
     * Splitting them the other way round is a common mistake and gives
     * a program whose threads disagree about what SIGSEGV does.
     */
    struct k_sigaction sig[SIG_MAX];
    uint64_t          sig_pending;      /* posted to the process at large */

    /*
     * ITIMER_REAL, which is what alarm() is these days: musl stopped
     * using the alarm system call and builds it out of setitimer, so a
     * kernel with alarm and not setitimer has no alarm.
     */
    DWORD             itimer_at;
    DWORD             itimer_every;     /* 0 for a one-shot */
    int               itimer_armed;

    /*
     * The family, from 12.20.
     *
     * A PROCESS OUTLIVES ITS MEMORY. When the last thread goes the
     * address space and the descriptors are freed at once - there is
     * nothing useful left in them - but the slot stays taken, holding
     * the exit status until a parent asks for it. That is what a
     * zombie is, and it is not a leak: the alternative is a parent
     * that calls wait() and is told its child never existed.
     */
    int               parent;           /* a process id, or 0 */
    int               exited;           /* finished, not yet reaped */
    int               status;           /* encoded the way wait wants it */

    /*
     * A vfork child BORROWS its parent's address space and must never
     * free it. That one flag is the whole of what makes CLONE_VM
     * between two processes safe here: the parent is suspended for the
     * entire time the space is shared, so there is exactly one thread
     * running in it, and the borrower's job is simply to give it back
     * untouched.
     */
    int               as_borrowed;

    /* And the handshake that ends the parent's suspension: set when the
       child execs or exits, which are the only two things it may do. */
    volatile int      vfork_done;
};

enum thread_state {
    THREAD_UNUSED = 0,
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_SLEEPING,
    THREAD_BLOCKED,
    THREAD_DEAD
};

struct thread {
    uint64_t          rsp;          /* saved stack pointer, first on purpose */
    int               id;
    char              name[THREAD_NAME_LEN];
    enum thread_state state;
    uint8_t          *stack;
    uint32_t          stack_bytes;

    /*
     * Where a trap from ring 3 lands for this thread RIGHT NOW, which
     * is not always the top of the stack above: a nested drop to ring 3
     * moves it down. Saved and restored across a context switch like
     * any other piece of thread state. See sched.c.
     */
    uint64_t          rsp0;
    DWORD             wake_at;      /* for THREAD_SLEEPING, in ms */

    /*
     * A blocked thread may also have a deadline. Sleeping and blocking
     * were separate states with separate wakers until 12.18 wanted both
     * at once: poll has to wait for an event OR a timeout, and waiting
     * for the event alone and then checking the clock afterwards is a
     * wait that never ends when the event does not come.
     */
    int               block_timed;

    /*
     * Set by anything that ends a wait early, and checked inside the
     * same critical section the block is taken in. Without it a signal
     * landing between "nothing to do" and "block" is lost and the
     * thread sleeps for ever - the same race as the futex and the poll
     * waiter, for the third time.
     */
    volatile int      sig_wake;
    struct thread    *next;         /* run queue */
    void            (*entry)(void *);
    void             *arg;
    uint32_t          slices;       /* how often it has been scheduled */
    struct process   *proc;         /* whose address space it runs in */

    /*
     * x87, SSE and AVX state, saved eagerly on every switch. Lazily is
     * the traditional way and is a class of bug that only appears under
     * load; the state is a kilobyte or two and the machines this targets
     * have gigabytes.
     *
     * The aligned pointer is what the instructions want - 16 bytes for
     * FXSAVE, 64 for XSAVE - and the raw one is what kfree needs back.
     */
    uint8_t          *fpu;
    uint8_t          *fpu_raw;

    /*
     * The FS base, which is where thread-local storage lives on x86-64.
     * It is a register in all but name - an MSR the process sets through
     * arch_prctl and the kernel has to swap on every switch, exactly
     * like the general registers. A libc sets it before main and every
     * TLS access afterwards depends on it.
     */
    uint64_t          fs_base;

    /*
     * Thread identity as userspace sees it. `id` is a slot in the table
     * and gets reused; `tid` never does, because a libc compares the
     * one it was given at clone with the one it reads back and a reused
     * number would make two different threads look like one.
     */
    int               tid;

    /*
     * CLONE_CHILD_CLEARTID: where to write a zero when this thread
     * ends, and then wake anyone waiting on it. That is the whole of
     * how pthread_join knows, and it has to happen in the kernel
     * because by then there is no thread left to do it.
     */
    uint64_t          clear_tid;

    /*
     * Signals, the per-thread half. The mask is the thread's because
     * that is what a libc manipulates around a critical section, and
     * pending is the thread's because tkill and a fault both name one.
     */
    uint64_t          sig_blocked;
    uint64_t          sig_pending;
    struct k_stack    sig_stack;

    /* sigsuspend's promise: the mask to hand back, and whether one is
       owed. See mask_to_save in signal.c. */
    uint64_t          sig_saved_mask;
    int               sig_restore_mask;

    /* The call number as it arrived, kept because the return value has
       overwritten RAX by the time a restart has to put it back. */
    uint64_t          sig_orig_rax;

    /* When an interrupted sleep was due to end, so that restarting it
       resumes rather than starts again. */
    DWORD             restart_deadline;

    /* The parent's register state at the clone, for a new thread that
       has to return from a system call it never made. */
    struct syscall_frame start;

    /* How deep in the kernel lock it is: one for a thread in kernel
       code, more inside interrupts, nought for a process at ring 3 or
       the idle thread halted. Carried across a switch. See klock.c. */
    int               klock_depth;

    /* SMP 37.2 step 3: the processor it is running on, -1 for none, and
       whether it is a processor's idle thread, which is never picked. */
    int               on_cpu;
    int               is_idle;

    /* Step 4: ended by another thread of its process while running on
       another processor. It dies the next time it enters the kernel -
       at ring 3 that is its processor's next timer tick. See
       proc_kill_others. */
    int               kill_pending;
};

/*
 * A mutex with a wait queue. No priority inheritance and no recursion:
 * there is one priority and nothing here takes a lock twice.
 */
struct mutex {
    struct thread *owner;
    struct thread *waiting;
};

void            sched_init(void);
struct thread  *thread_create(const char *name, void (*entry)(void *),
                              void *arg, uint32_t stack_bytes);

/* The same, in a process other than the kernel's. */
struct thread  *thread_create_in(struct process *p, const char *name,
                                 void (*entry)(void *), void *arg,
                                 uint32_t stack_bytes);

struct process *proc_kernel(void);
struct process *proc_current(void);

/* Every process slot in turn, NULL for the empty ones. The timer needs
   it: a process waiting for its own alarm is by definition not the one
   running when the clock ticks. */
struct process *proc_at(int i);
struct process *proc_create(const char *name);
void            proc_destroy(struct process *p);

/* Free a finished process's memory and descriptors but keep the slot,
   so that its exit status survives until somebody asks. */
void            proc_release(struct process *p);
void            thread_yield(void);

/*
 * Where a trap from ring 3 lands for THIS thread right now.
 *
 * Normally the top of its kernel stack, and NOT normally while 16-bit
 * code is running: a drop to ring 3 taken from inside a ring 3 call has
 * to move it down past everything already on the stack, or the interrupt
 * that comes back lands on top of the frames the outer call will return
 * through. See win16_enter.
 *
 * It is thread state for the same reason the FPU registers and the FS
 * base are: the scheduler has to put back whatever this thread had
 * rather than what its stack top happens to be.
 */
extern uint64_t *g_rsp0_slot;

void            thread_set_rsp0(uint64_t rsp0);
uint64_t        thread_get_rsp0(void);
void            thread_sleep(DWORD ms);
void            thread_exit(void);
struct thread  *thread_current(void);

/*
 * Block until somebody unblocks this thread. Unlike sleeping there is no
 * deadline, so a thread that is never woken never runs again - which is
 * correct for a lock and is why the caller must be sure a wake is
 * coming.
 *
 * `cancel` is what makes that safe. It is checked and the thread is
 * marked blocked in ONE critical section, so a wake that arrives in
 * between cannot be lost: either it sets the flag before the check and
 * this returns immediately, or it finds the thread already blocked and
 * unblocks it. Splitting those two - checking, then blocking - leaves a
 * window of a few instructions in which a wake goes nowhere and the
 * thread sleeps for ever.
 */
void            thread_block(void);
void            thread_block_unless(const volatile int *cancel);

/* The same, but the clock is also allowed to end it. `deadline` is an
   absolute timer_ms() value; the caller learns which happened by
   looking at what it was waiting for, not at a return code. */
void            thread_block_until(const volatile int *cancel,
                                   DWORD deadline);

/*
 * End a thread's wait, whatever kind it is - blocked, blocked with a
 * deadline, or sleeping. thread_unblock only knows about the first,
 * which is right for a lock and not enough for a signal: a thread in
 * nanosleep has to come out of it too.
 */
void            thread_interrupt(struct thread *t);
void            proc_interrupt(struct process *p);
void            thread_unblock(struct thread *t);

/* A new thread in an existing process, returning from the same system
   call its parent is in, with its own stack. This is clone. */
struct thread  *thread_clone(struct process *p, const struct syscall_frame *f,
                             uint64_t stack, uint64_t tls, uint64_t ctid);

/*
 * The first thread of a FORKED process: the same registers on the same
 * stack, in a different address space that happens to hold a copy of
 * it, with a zero in RAX so the program can tell which one it is.
 *
 * Different from thread_clone, which makes another thread in the SAME
 * process on a stack the caller supplies.
 */
struct thread  *thread_fork(struct process *p, const struct syscall_frame *f);

struct thread  *thread_by_tid(int tid);
void            proc_kill_others(struct process *p);

/* Called from the timer, with interrupts already off. */
void            sched_tick(DWORD now);

/* Called at the end of interrupt dispatch, after the EOI. Does nothing
   unless the tick asked for it and the interrupt came from ring 0. */
void            sched_preempt_if_needed(int from_ring0);

/* SMP 37.2 step 3: another processor joining the scheduler, and its
   idle loop's question. See sched.c. */
int             sched_ap_enter(int cpu, uint64_t stack_top);
int             sched_ap_has_work(int cpu);
int             sched_ready(void);
void            sched_kill_check(void);       /* step 4 */
int             proc_others_alive(struct process *p);

void            mutex_init(struct mutex *m);
void            mutex_lock(struct mutex *m);
void            mutex_unlock(struct mutex *m);
int             mutex_held(const struct mutex *m);

/*
 * The lock that keeps USER and GDI single-threaded. 3.x had one too, in
 * effect, because only one task ran at a time; here it is explicit so
 * that a background thread cannot paint underneath the shell.
 */
extern struct mutex g_win16_lock;

void            sched_selftest(void);

#endif
