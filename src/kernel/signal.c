/*
 * signal.c - an asynchronous change of control flow.
 *
 * See signal.h for the mechanism and for why this is a subsystem
 * rather than a call. What is worth reading here is the order things
 * happen in, because almost every rule below exists to stop a window
 * in which a signal is half delivered.
 */

#include "signal.h"
#include "syscall.h"
#include "thread.h"
#include "addrspace.h"
#include "vm.h"
#include "idt.h"
#include "timer.h"
#include "serial.h"
#include "io.h"

#define BIT(n) (1ull << ((n) - 1))

/*
 * Signals that cannot be caught, blocked or ignored. That is not a
 * courtesy to the administrator, it is what makes it possible to end a
 * process that has decided not to be ended.
 */
#define UNMASKABLE (BIT(SIGKILL) | BIT(SIGSTOP))

void sig_boot(void)
{
}

void sig_process_init(struct process *p)
{
    int i;

    for (i = 0; i < SIG_MAX; i++) {
        p->sig[i].handler  = SIG_DFL;
        p->sig[i].flags    = 0;
        p->sig[i].restorer = 0;
        p->sig[i].mask     = 0;
    }

    p->sig_pending   = 0;
    p->itimer_at     = 0;
    p->itimer_every  = 0;
    p->itimer_armed  = 0;
}

/* ------------------------------------------------------------------ */

/*
 * What a signal does when nobody has said otherwise.
 *
 * The stopping signals are the one place this kernel knowingly differs
 * from Unix: there is no job control, no shell to continue a stopped
 * process and no stopped state for a thread to be in, so SIGSTOP and
 * its relatives are ignored rather than pretended. Terminating instead
 * would be worse - a program that gets SIGTSTP and dies is a program
 * that behaves differently here for no reason it can discover.
 */
static int default_is_ignore(int s)
{
    return s == SIGCHLD || s == SIGURG || s == SIGWINCH || s == SIGCONT
        || s == SIGSTOP || s == SIGTSTP || s == SIGTTIN || s == SIGTTOU;
}

static uint64_t user_ok(uint64_t addr, uint64_t len)
{
    uint64_t p;

    if (!addr || !len) return 0;
    if (addr + len < addr) return 0;
    if (addr < USER_BASE || addr + len > USER_TOP) return 0;

    for (p = addr & ~0xFFFull; p < addr + len; p += 0x1000)
        if (!vm_user_accessible(p)) return 0;

    return 1;
}

static void zero(void *p, uint64_t n)
{
    uint8_t *b = (uint8_t *)p;
    uint64_t i;

    for (i = 0; i < n; i++) b[i] = 0;
}

/* ------------------------------------------------------------------ */

/*
 * Post a signal, either to one thread or to the process.
 *
 * AN IGNORED SIGNAL IS DISCARDED HERE rather than queued and dropped
 * later, and that is not an optimisation. A pending signal is what ends
 * an interruptible wait, so a pending SIGCHLD that nobody wants would
 * wake a poll over and over for something that will never be delivered.
 * Linux does the same thing for the same reason.
 */
static void post(struct process *p, struct thread *t, int signum)
{
    uint64_t h;

    if (!p || signum < 1 || signum > SIG_MAX) return;

    h = p->sig[signum - 1].handler;

    if (!(BIT(signum) & UNMASKABLE)) {
        if (h == SIG_IGN) return;
        if (h == SIG_DFL && default_is_ignore(signum)) return;
    }

    if (t) t->sig_pending |= BIT(signum);
    else   p->sig_pending |= BIT(signum);

    /*
     * And end any wait it should end. A signal that is posted while the
     * target sits in poll and is only noticed when poll returns on its
     * own is not a signal, it is a note left on the table.
     */
    if (t) thread_interrupt(t);
    else   proc_interrupt(p);
}

/* The highest-priority signal this thread should take now, or 0. Low
   numbers first, which is the order Linux uses and which puts the
   fault signals ahead of the ordinary ones. */
static int next_signal(struct thread *t)
{
    uint64_t ready;
    int i;

    if (!t || !t->proc) return 0;

    ready = (t->sig_pending | t->proc->sig_pending) & ~t->sig_blocked;
    ready |= (t->sig_pending | t->proc->sig_pending) & UNMASKABLE;
    if (!ready) return 0;

    for (i = 1; i <= SIG_MAX; i++)
        if (ready & BIT(i)) return i;

    return 0;
}

static void take(struct thread *t, int signum)
{
    t->sig_pending       &= ~BIT(signum);
    t->proc->sig_pending &= ~BIT(signum);
}

int sig_interrupted(void)
{
    struct thread *t = thread_current();

    /* A kernel thread has no process and therefore no signals; the boot
       self-checks run on one and must never see an EINTR. */
    if (!t || !t->proc) return 0;
    return next_signal(t) != 0;
}

/* ------------------------------------------------------------------ */

/*
 * The end of a process that did not ask to end.
 *
 * 128 plus the signal number is the shell's convention for "killed by
 * this", and the boot checks read the same status a program's own exit
 * would have set - so a program that dies on a fault reports a number
 * rather than hanging the machine, which is what used to happen.
 */
static void terminate(struct thread *t, int signum)
{
    struct process *p = t->proc;

    kprintf("sig: \"%s\" killed by signal %d\n", p->name, signum);
    syscall_note_exit(p, 128 + signum);

    /* What a parent reads: the signal number itself in the low seven
       bits, which is how WIFSIGNALED tells this apart from an exit. */
    p->status = signum;

    proc_kill_others(p);
    thread_exit();
}

/* ------------------------------------------------------------------ */

/*
 * Which mask goes INTO the frame, which is not always the one in force.
 *
 * sigsuspend runs the program under a temporary mask and promises the
 * original back afterwards - and "afterwards" means after the handler,
 * which returns through sigreturn, which restores whatever is in the
 * frame. So the frame has to carry the mask from BEFORE sigsuspend
 * while the handler runs under the one sigsuspend installed. Storing
 * the live mask instead leaves a program blocked for ever in exactly
 * the case sigsuspend exists to get right.
 */
static uint64_t mask_to_save(struct thread *t)
{
    return t->sig_restore_mask ? t->sig_saved_mask : t->sig_blocked;
}

/*
 * Build the frame and point the process at the handler.
 *
 * `c` arrives holding the registers as the program left them and
 * leaves holding the registers the handler is to start with. Returns 1
 * if a handler was set up, 0 if the signal was handled some other way -
 * which for now means it was ignored, since terminate never returns.
 */
static int deliver(struct thread *t, int signum, struct k_sigcontext *c)
{
    struct process *p = t->proc;
    struct k_sigaction *sa = &p->sig[signum - 1];
    struct sigframe *fr;
    uint64_t sp, old_mask;

    take(t, signum);

    if (sa->handler == SIG_IGN) return 0;

    if (sa->handler == SIG_DFL) {
        if (default_is_ignore(signum)) return 0;
        terminate(t, signum);           /* does not return */
        return 0;
    }

    /*
     * Where the frame goes. THE RED ZONE IS SKIPPED FIRST: the 128
     * bytes below RSP belong to the interrupted function, which may be
     * a leaf that never adjusted the stack, and writing a signal frame
     * over them corrupts a program that did nothing wrong.
     */
    sp = c->rsp;

    if ((sa->flags & SA_ONSTACK) && t->sig_stack.ss_size &&
        !(t->sig_stack.ss_flags & SS_DISABLE))
        sp = t->sig_stack.ss_sp + t->sig_stack.ss_size;
    else
        sp -= 128;

    sp -= sizeof(struct sigframe);

    /*
     * Aligned so that RSP is 8 past a sixteen-byte boundary when the
     * handler starts - which is exactly the state a function finds
     * itself in after an ordinary CALL pushed a return address. Get
     * this wrong and the handler works until the first instruction
     * that touches an XMM register, which is the same trap the initial
     * process stack had in 12.8.
     */
    sp = (sp & ~15ull) - 8;

    if (!user_ok(sp, sizeof(struct sigframe))) {
        /* Nowhere to put it - a stack overflow, usually, or a stack
           pointer the program had already destroyed. There is no way
           to tell it so; Linux kills the process here and so do we. */
        kprintf("sig: \"%s\" has no stack for signal %d\n", p->name, signum);
        terminate(t, SIGSEGV);
        return 0;
    }

    /*
     * A RESTORER IS REQUIRED and this is where that is enforced. On
     * x86-64 the kernel supplies no return path, so without the libc's
     * trampoline the handler would return to whatever happened to be
     * in this slot.
     */
    if (!(sa->flags & SA_RESTORER) || !sa->restorer) {
        kprintf("sig: \"%s\" gave signal %d no restorer\n", p->name, signum);
        terminate(t, SIGSEGV);
        return 0;
    }

    fr = (struct sigframe *)sp;
    zero(fr, sizeof(*fr));

    old_mask = mask_to_save(t);
    t->sig_restore_mask = 0;

    fr->pretcode         = sa->restorer;
    fr->uc.uc_mcontext   = *c;
    fr->uc.uc_sigmask    = old_mask;
    fr->uc.uc_stack      = t->sig_stack;

    fr->info.si_signo    = signum;

    /* A signal that came from a fault carries where it faulted; one
       that came from kill carries nothing, and si_code 0 is SI_USER,
       which is how a handler tells the two apart. */
    if (c->trapno) {
        fr->info.si_code = 1;
        fr->info.si_addr = c->cr2;
    }

    /*
     * The handler runs with this signal blocked, so it cannot interrupt
     * itself, plus whatever the caller asked for. SA_NODEFER is how a
     * program says it wants the recursion anyway.
     */
    t->sig_blocked |= sa->mask;
    if (!(sa->flags & SA_NODEFER)) t->sig_blocked |= BIT(signum);
    t->sig_blocked &= ~UNMASKABLE;

    if (sa->flags & SA_RESETHAND) {
        sa->handler = SIG_DFL;
        sa->flags  &= ~SA_RESETHAND;
    }

    /* And the registers the handler starts with. */
    c->rip = sa->handler;
    c->rsp = sp;
    c->rdi = (uint64_t)signum;
    c->rsi = (uint64_t)&fr->info;
    c->rdx = (uint64_t)&fr->uc;
    c->rax = 0;                 /* the variadic register count, which a
                                   handler compiled as variadic reads */

    return 1;
}

/* ------------------------------------------------------------------ */
/* The syscall return path.                                            */

static void ctx_from_syscall(struct k_sigcontext *c,
                             const struct syscall_frame *f)
{
    zero(c, sizeof(*c));

    c->rax = f->rax;  c->rdi = f->rdi;  c->rsi = f->rsi;  c->rdx = f->rdx;
    c->r10 = f->r10;  c->r8  = f->r8;   c->r9  = f->r9;
    c->rbx = f->rbx;  c->rbp = f->rbp;
    c->r12 = f->r12;  c->r13 = f->r13;  c->r14 = f->r14;  c->r15 = f->r15;

    /* SYSCALL put the return address in RCX and the flags in R11, which
       is why those two fields are not what they are named after. */
    c->rip    = f->rcx;
    c->eflags = f->r11;
    c->rsp    = f->user_rsp;
    c->r11    = f->r11;
    c->rcx    = f->rcx;
}

static void ctx_to_syscall(struct syscall_frame *f,
                           const struct k_sigcontext *c)
{
    f->rax = c->rax;  f->rdi = c->rdi;  f->rsi = c->rsi;  f->rdx = c->rdx;
    f->r10 = c->r10;  f->r8  = c->r8;   f->r9  = c->r9;
    f->rbx = c->rbx;  f->rbp = c->rbp;
    f->r12 = c->r12;  f->r13 = c->r13;  f->r14 = c->r14;  f->r15 = c->r15;

    f->rcx      = c->rip;
    f->r11      = c->eflags;
    f->user_rsp = c->rsp;
}

/*
 * RFLAGS coming back from a signal frame is a value the program could
 * have edited. Only the bits a program is allowed to change are taken;
 * IF is forced on, IOPL stays zero, and the reserved bit 1 is set
 * because the processor requires it. Letting a restored RFLAGS through
 * unfiltered is how a process grants itself IOPL.
 */
#define RFLAGS_USER 0x00000CD5ull       /* CF PF AF ZF SF DF OF */

static uint64_t safe_rflags(uint64_t want)
{
    return (want & RFLAGS_USER) | 0x202ull;
}

void sig_check(struct syscall_frame *f)
{
    struct thread *t = thread_current();
    struct k_sigcontext c;
    int64_t rv = (int64_t)f->rax;
    int restarting = (rv == -(int64_t)ERESTARTSYS);
    int restartblock = (rv == -(int64_t)ERESTART_RESTARTBLOCK);
    int signum;
    uint32_t flags;

    if (!t || !t->proc) {
        if (restarting || restartblock) f->rax = (uint64_t)-4;
        return;
    }

    signum = next_signal(t);

    if (!signum) {
        /* Nothing was delivered, so nothing will restore the mask from
           a frame - sigsuspend gets it back here instead. */
        if (t->sig_restore_mask) {
            t->sig_blocked = t->sig_saved_mask;
            t->sig_restore_mask = 0;
        }

        /*
         * The wait was cut short and there is nothing to deliver after
         * all - the signal went to another thread, or was taken while
         * this one was on its way out. Re-enter the call, which is what
         * the program would have seen if it had never been disturbed.
         */
        if (restarting || restartblock) {
            f->rax  = restartblock ? SYS_RESTART_SYSCALL : t->sig_orig_rax;
            f->rcx -= 2;                /* back onto the SYSCALL */
        }
        return;
    }

    flags = t->proc->sig[signum - 1].flags;

    ctx_from_syscall(&c, f);

    if (restarting || restartblock) {
        if (flags & SA_RESTART) {
            /*
             * Re-enter the call when the handler returns. The
             * adjustment goes into the SAVED context rather than the
             * live one, because the live one is about to be pointed at
             * the handler and it is sigreturn that will use this.
             *
             * A sleep comes back as restart_syscall rather than as
             * itself, so that it resumes towards the deadline it
             * already had instead of starting the whole duration over.
             */
            c.rax = restartblock ? SYS_RESTART_SYSCALL : t->sig_orig_rax;
            c.rip -= 2;
        } else {
            c.rax = (uint64_t)-4;       /* EINTR */
        }
    }

    if (!deliver(t, signum, &c)) {
        /* Ignored after all: put back whatever the call was going to
           return, restart included. */
        if (t->sig_restore_mask) {
            t->sig_blocked = t->sig_saved_mask;
            t->sig_restore_mask = 0;
        }

        ctx_to_syscall(f, &c);
        f->rax = c.rax;
        return;
    }

    ctx_to_syscall(f, &c);
    f->rax = c.rax;
}

/* ------------------------------------------------------------------ */
/* The interrupt return path.                                          */

static void ctx_from_regs(struct k_sigcontext *c, const struct regs *r)
{
    zero(c, sizeof(*c));

    c->rax = r->rax;  c->rbx = r->rbx;  c->rcx = r->rcx;  c->rdx = r->rdx;
    c->rsi = r->rsi;  c->rdi = r->rdi;  c->rbp = r->rbp;
    c->r8  = r->r8;   c->r9  = r->r9;   c->r10 = r->r10;  c->r11 = r->r11;
    c->r12 = r->r12;  c->r13 = r->r13;  c->r14 = r->r14;  c->r15 = r->r15;

    c->rip    = r->rip;
    c->eflags = r->rflags;
    c->rsp    = r->rsp3;
    c->cs     = (uint16_t)r->cs;
    c->ss     = (uint16_t)r->ss3;
    c->err    = r->err_code;
    c->trapno = r->int_no;
}

static void ctx_to_regs(struct regs *r, const struct k_sigcontext *c)
{
    r->rax = c->rax;  r->rbx = c->rbx;  r->rcx = c->rcx;  r->rdx = c->rdx;
    r->rsi = c->rsi;  r->rdi = c->rdi;  r->rbp = c->rbp;
    r->r8  = c->r8;   r->r9  = c->r9;   r->r10 = c->r10;  r->r11 = c->r11;
    r->r12 = c->r12;  r->r13 = c->r13;  r->r14 = c->r14;  r->r15 = c->r15;

    r->rip    = c->rip;
    r->rflags = safe_rflags(c->eflags);
    r->rsp3   = c->rsp;
}

void sig_check_regs(struct regs *r)
{
    struct thread *t = thread_current();
    struct k_sigcontext c;
    int signum;

    if (!t || !t->proc) return;
    if ((r->cs & 3) != 3) return;       /* only on the way back to ring 3 */

    signum = next_signal(t);
    if (!signum) return;

    ctx_from_regs(&c, r);
    if (deliver(t, signum, &c)) ctx_to_regs(r, &c);
}

/* ------------------------------------------------------------------ */

uint64_t sig_return(struct syscall_frame *f)
{
    struct thread *t = thread_current();
    const struct k_ucontext *uc;
    struct k_sigcontext c;

    if (!t || !t->proc) return (uint64_t)-14;

    /*
     * The trampoline was reached by the handler's RET, which popped
     * `pretcode` - so the user stack pointer now points at the
     * ucontext. That relationship is the whole reason the frame has a
     * fixed layout.
     */
    if (!user_ok(f->user_rsp, sizeof(*uc))) return (uint64_t)-14;

    uc = (const struct k_ucontext *)f->user_rsp;
    c  = uc->uc_mcontext;

    /*
     * EVERY FIELD HERE IS ATTACKER-CONTROLLED, because a program may
     * call rt_sigreturn with a frame it wrote itself - that is not even
     * unusual, it is how some userspace context switchers work. So the
     * two values the processor will fault on are checked rather than
     * trusted: a non-canonical RIP makes SYSRET raise a #GP at ring 0,
     * where the fault is the kernel's rather than the program's.
     */
    if (c.rip < USER_BASE || c.rip >= USER_TOP) return (uint64_t)-14;
    if (c.rsp < USER_BASE || c.rsp >= USER_TOP) return (uint64_t)-14;

    t->sig_blocked = uc->uc_sigmask & ~UNMASKABLE;
    t->sig_stack   = uc->uc_stack;

    ctx_to_syscall(f, &c);
    f->r11 = safe_rflags(c.eflags);

    /* Whatever the interrupted call was going to return, which for a
       restarted one is the call number and a RIP two bytes back. */
    return c.rax;
}

/* ------------------------------------------------------------------ */
/* Faults.                                                             */

static int exception_signal(uint64_t vec, int *code)
{
    *code = 1;

    switch (vec) {
    case 0:  return SIGFPE;             /* divide error */
    case 1:  return SIGTRAP;            /* debug */
    case 3:  return SIGTRAP;            /* breakpoint */
    case 4:  return SIGSEGV;            /* overflow */
    case 5:  return SIGSEGV;            /* bound range */
    case 6:  return SIGILL;             /* invalid opcode */
    case 7:  return SIGFPE;             /* device not available */
    case 12: return SIGSEGV;            /* stack fault */
    case 13: return SIGSEGV;            /* general protection */
    case 14: return SIGSEGV;            /* page fault */
    case 16: return SIGFPE;             /* x87 */
    case 17: return SIGBUS;             /* alignment check */
    case 19: return SIGFPE;             /* SIMD */
    default: return 0;
    }
}

int sig_from_exception(struct regs *r)
{
    struct thread *t = thread_current();
    struct k_sigcontext c;
    int signum, code, signo;

    if (!t || !t->proc) return 0;
    if ((r->cs & 3) != 3) return 0;

    signum = exception_signal(r->int_no, &code);
    if (!signum) return 0;

    ctx_from_regs(&c, r);

    if (r->int_no == 14) {
        uint64_t cr2;

        __asm__ volatile ("movq %%cr2, %0" : "=r"(cr2));
        c.cr2 = cr2;
    }

    /*
     * A FAULT SIGNAL IS NOT BLOCKABLE IN PRACTICE. If the program has
     * this signal blocked, or has asked to ignore it, there is nothing
     * useful to do: the faulting instruction has not gone away and
     * returning to it faults again, for ever. Linux resets the handler
     * to the default and forces it through; so does this.
     */
    signo = signum;
    if ((t->sig_blocked & BIT(signo)) ||
        t->proc->sig[signo - 1].handler == SIG_IGN) {
        t->sig_blocked &= ~BIT(signo);
        t->proc->sig[signo - 1].handler = SIG_DFL;
    }

    t->sig_pending |= BIT(signo);

    if (deliver(t, signo, &c)) ctx_to_regs(r, &c);
    return 1;
}

/* ------------------------------------------------------------------ */
/* The calls.                                                          */

int64_t sig_action(int signum, const struct k_sigaction *act,
                   struct k_sigaction *old)
{
    struct thread *t = thread_current();
    struct process *p = t ? t->proc : NULL;

    if (!p) return -22;
    if (signum < 1 || signum > SIG_MAX) return -22;

    /* SIGKILL and SIGSTOP have no handler, and saying so is the point:
       a process that could catch them could refuse to end. */
    if (act && (BIT(signum) & UNMASKABLE)) return -22;

    if (old) *old = p->sig[signum - 1];

    if (act) {
        /*
         * A handler with no way back is refused rather than installed,
         * because the failure would be a return into whatever happened
         * to be on the stack - at the moment the signal arrived, which
         * could be days later.
         */
        if (act->handler != SIG_DFL && act->handler != SIG_IGN &&
            (!(act->flags & SA_RESTORER) || !act->restorer))
            return -22;

        p->sig[signum - 1] = *act;
        p->sig[signum - 1].mask &= ~UNMASKABLE;

        /* Changing the disposition to "ignore" throws away anything
           already pending, which is what stops a queued signal being
           delivered to a handler that has just been removed. */
        if (act->handler == SIG_IGN ||
            (act->handler == SIG_DFL && default_is_ignore(signum))) {
            uint64_t flags = irq_save();

            t->sig_pending &= ~BIT(signum);
            p->sig_pending &= ~BIT(signum);
            irq_restore(flags);
        }
    }

    return 0;
}

int64_t sig_procmask(int how, const uint64_t *set, uint64_t *old)
{
    struct thread *t = thread_current();

    if (!t || !t->proc) return -22;

    if (old) *old = t->sig_blocked;

    if (set) {
        switch (how) {
        case SIG_BLOCK:   t->sig_blocked |=  *set; break;
        case SIG_UNBLOCK: t->sig_blocked &= ~*set; break;
        case SIG_SETMASK: t->sig_blocked  =  *set; break;
        default: return -22;
        }

        t->sig_blocked &= ~UNMASKABLE;
    }

    return 0;
}

int64_t sig_pending_set(uint64_t *out)
{
    struct thread *t = thread_current();

    if (!t || !t->proc) return -22;

    /* What is pending AND blocked, which is the only interesting
       answer: anything pending and unblocked would already have been
       delivered on the way out of this very call. */
    *out = (t->sig_pending | t->proc->sig_pending) & t->sig_blocked;
    return 0;
}

int64_t sig_kill(int pid, int signum)
{
    struct process *p = proc_current();
    uint64_t flags;

    if (signum < 0 || signum > SIG_MAX) return -22;
    if (!p) return -3;

    /*
     * One process, so a pid that is not ours is ESRCH. pid 0 and -1
     * mean "the group" and "everybody", and with one process those are
     * the same thing.
     */
    if (pid > 0 && pid != p->id) return -3;

    if (!signum) return 0;              /* the existence test */

    flags = irq_save();
    post(p, NULL, signum);
    irq_restore(flags);
    return 0;
}

int64_t sig_tkill(int tid, int signum)
{
    struct thread *t = thread_by_tid(tid);
    uint64_t flags;

    if (signum < 0 || signum > SIG_MAX) return -22;
    if (!t || !t->proc) return -3;
    if (t->proc != proc_current()) return -1;
    if (!signum) return 0;

    flags = irq_save();
    post(t->proc, t, signum);
    irq_restore(flags);
    return 0;
}

void sig_raise_self(int signum, uint64_t addr, int code)
{
    struct thread *t = thread_current();
    uint64_t flags;

    (void)addr;
    (void)code;

    if (!t || !t->proc) return;

    flags = irq_save();
    post(t->proc, t, signum);
    irq_restore(flags);
}

void sig_post_process(struct process *p, int signum)
{
    uint64_t flags = irq_save();

    post(p, NULL, signum);
    irq_restore(flags);
}

int64_t sig_altstack(const struct k_stack *ss, struct k_stack *old)
{
    struct thread *t = thread_current();

    if (!t || !t->proc) return -22;

    if (old) *old = t->sig_stack;

    if (ss) {
        if (ss->ss_flags & SS_DISABLE) {
            t->sig_stack.ss_sp    = 0;
            t->sig_stack.ss_size  = 0;
            t->sig_stack.ss_flags = SS_DISABLE;
        } else {
            if (ss->ss_size < 2048) return -12;      /* ENOMEM */
            t->sig_stack = *ss;
        }
    }

    return 0;
}

/*
 * sigsuspend: swap in a mask, wait for a signal, and have the OLD mask
 * back by the time the handler runs.
 *
 * It exists because the obvious spelling - unblock, then wait - has a
 * window between the two in which the signal arrives and is handled,
 * and the wait that follows then waits for a signal that has already
 * been and gone. This is the call that closes that window, so
 * implementing it as unblock-then-wait would be implementing the bug.
 */
int64_t sig_suspend(uint64_t mask)
{
    struct thread *t = thread_current();

    if (!t || !t->proc) return -22;

    t->sig_saved_mask   = t->sig_blocked;
    t->sig_restore_mask = 1;
    t->sig_blocked      = mask & ~UNMASKABLE;

    for (;;) {
        uint64_t flags = irq_save();

        if (sig_interrupted()) { irq_restore(flags); break; }

        /*
         * The flag and the block, in that order and closed by
         * thread_block_unless checking it inside its own critical
         * section. Clearing it and then blocking as two separate steps
         * is the lost-wake race, and a signal that lands in the window
         * would leave this asleep for ever - which is the one failure
         * a program cannot work around.
         */
        t->sig_wake = 0;
        irq_restore(flags);

        thread_block_unless(&t->sig_wake);
    }

    /*
     * ALWAYS EINTR, NEVER A RESTART. Re-entering sigsuspend after the
     * handler has run would wait for the next signal rather than
     * returning - so a program using it to wait for one event would
     * wait for two. Linux spells this ERESTARTNOHAND; the effect is
     * that SA_RESTART does not apply to this one call.
     */
    return -4;
}

/* How long is left, in milliseconds, or zero if nothing is armed. */
static uint32_t itimer_left(struct process *p, DWORD now)
{
    int32_t remain;

    if (!p->itimer_armed) return 0;

    remain = (int32_t)(p->itimer_at - now);
    return remain > 0 ? (uint32_t)remain : 0;
}

int64_t sig_setitimer(int which, const struct k_itimerval *nv,
                      struct k_itimerval *old)
{
    struct process *p = proc_current();
    uint64_t flags;
    uint32_t left;
    DWORD now;

    if (!p) return -22;

    /*
     * ITIMER_REAL only, and the other two are refused rather than
     * approximated. VIRTUAL and PROF measure CPU time consumed by the
     * process, which this kernel does not account for at all - a timer
     * that fires on wall-clock time while claiming to measure CPU time
     * would be worse than one that says it cannot.
     */
    if (which != 0) return -22;

    flags = irq_save();
    now = timer_ms();
    left = itimer_left(p, now);

    if (old) {
        old->value_sec     = left / 1000;
        old->value_usec    = (left % 1000) * 1000;
        old->interval_sec  = p->itimer_every / 1000;
        old->interval_usec = (p->itimer_every % 1000) * 1000;
    }

    if (nv) {
        uint64_t ms = (uint64_t)nv->value_sec * 1000
                    + (uint64_t)nv->value_usec / 1000;

        p->itimer_every = (DWORD)((uint64_t)nv->interval_sec * 1000
                                  + (uint64_t)nv->interval_usec / 1000);

        if (ms) {
            /*
             * Round up rather than down. A request for less than a
             * millisecond is not a request for nothing, and a timer
             * that is armed and fires immediately is a timer that
             * never arrives.
             */
            if (!ms && (nv->value_usec || nv->value_sec)) ms = 1;
            p->itimer_at = now + (DWORD)ms;
            p->itimer_armed = 1;
        } else if (nv->value_usec) {
            p->itimer_at = now + 1;
            p->itimer_armed = 1;
        } else {
            p->itimer_armed = 0;
        }
    }

    irq_restore(flags);
    return 0;
}

int64_t sig_getitimer(int which, struct k_itimerval *out)
{
    struct process *p = proc_current();
    uint64_t flags;
    uint32_t left;

    if (!p || !out) return -22;
    if (which != 0) return -22;

    flags = irq_save();
    left = itimer_left(p, timer_ms());

    out->value_sec     = left / 1000;
    out->value_usec    = (left % 1000) * 1000;
    out->interval_sec  = p->itimer_every / 1000;
    out->interval_usec = (p->itimer_every % 1000) * 1000;
    irq_restore(flags);

    return 0;
}

/* The old spelling, kept because it costs four lines and because a
   program built against an older libc still uses it. */
int64_t sig_alarm(uint32_t seconds)
{
    struct k_itimerval nv, old;

    nv.interval_sec = nv.interval_usec = 0;
    nv.value_sec = seconds;
    nv.value_usec = 0;

    if (sig_setitimer(0, &nv, &old) != 0) return 0;
    return old.value_sec + (old.value_usec ? 1 : 0);
}

/*
 * Called from the timer, with interrupts already off. This is the one
 * signal source that is not a consequence of something the program
 * just did, which makes it the only one that tests asynchronous
 * delivery properly - everything else arrives on the way out of a call
 * the program made itself.
 */
/*
 * EVERY PROCESS, NOT THE CURRENT ONE.
 *
 * The first version asked proc_current() and never fired, which is
 * obvious in hindsight and was not at the time: a process waiting for
 * its own alarm is blocked, so the thread running when the clock ticks
 * is the idle one and the process being asked about is nobody's. The
 * timer is the only signal source that is not a consequence of
 * something the target just did, which is exactly why it cannot assume
 * the target is running.
 */
void sig_tick(DWORD now)
{
    int i;

    for (i = 0; i < PROC_MAX; i++) {
        struct process *p = proc_at(i);

        if (!p || !p->itimer_armed) continue;
        if ((int32_t)(now - p->itimer_at) < 0) continue;

        /* A repeating timer re-arms from when it FIRED, not from now,
           so a late tick does not make every later one late too. */
        if (p->itimer_every) p->itimer_at += p->itimer_every;
        else                 p->itimer_armed = 0;

        post(p, NULL, SIGALRM);
    }
}
