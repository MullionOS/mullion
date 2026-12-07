#ifndef WIN311_SIGNAL_H
#define WIN311_SIGNAL_H

#include "types.h"

/*
 * Signals - milestone 12.19.
 *
 * 12.7 called this "a subsystem rather than a call" and deferred it, and
 * that was the right description: nothing here is a function that reads
 * an argument and returns an answer. A signal is an ASYNCHRONOUS CHANGE
 * OF CONTROL FLOW in a program that is not expecting one, which means
 * the kernel has to build a call frame on a stack it does not own, in a
 * process it is not currently running, and arrange for a return it will
 * be asked to undo later.
 *
 * THE MECHANISM, because it is the whole milestone. A signal is posted
 * into a bitmask and nothing happens. Then, on the next return to ring
 * 3 - from a system call or from an interrupt - the kernel notices, and
 * instead of returning where the program was, it:
 *
 *   - pushes a frame onto the USER stack holding every register as it
 *     stood, plus the signal mask that was in force;
 *   - points RIP at the handler, RDI at the signal number, and RSP at
 *     that frame;
 *   - puts the address of the libc's trampoline where a return address
 *     would go, so that when the handler returns it lands on a two
 *     instruction stub that calls rt_sigreturn;
 *   - and rt_sigreturn reads the frame back and puts everything the way
 *     it was.
 *
 * So the handler runs on the program's own stack, as an ordinary
 * function, and the interrupted code never learns it happened. That is
 * what a signal IS, and every complication below follows from it.
 *
 * THE TRAMPOLINE IS THE LIBC'S, not ours. On x86-64 Linux the kernel
 * supplies no return path at all: sigaction must carry SA_RESTORER or
 * it is refused. musl always passes one. We do the same, because
 * inventing a trampoline means finding somewhere executable in the
 * process to put it, and a kernel page mapped executable into every
 * address space is a worse idea than a refusal.
 *
 * AND THE RESTART, which is the part that looks optional and is not.
 * A signal arriving while a program waits in poll or read has to end
 * the wait - otherwise a handler installed for exactly that purpose
 * never runs. What happens next depends on the handler: with SA_RESTART
 * the system call is re-entered as though nothing had happened, and
 * without it the call returns EINTR. Since `signal()` sets SA_RESTART
 * and `sigaction` usually does not, a kernel that implements only one
 * of the two breaks half the programs in the world. The mechanism is
 * Linux's: an interruptible wait returns -ERESTARTSYS, and the delivery
 * path turns that into either a restart - RIP back two bytes onto the
 * SYSCALL instruction, RAX back to the call number - or into EINTR.
 */

#define SIGHUP     1
#define SIGINT     2
#define SIGQUIT    3
#define SIGILL     4
#define SIGTRAP    5
#define SIGABRT    6
#define SIGBUS     7
#define SIGFPE     8
#define SIGKILL    9
#define SIGUSR1   10
#define SIGSEGV   11
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGTERM   15
#define SIGSTKFLT 16
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGTTIN   21
#define SIGTTOU   22
#define SIGURG    23
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 26
#define SIGPROF   27
#define SIGWINCH  28
#define SIGIO     29
#define SIGPWR    30
#define SIGSYS    31

#define SIG_MAX   64            /* 1..64; 32 and up are the realtime ones */

#define SIG_DFL   0ull
#define SIG_IGN   1ull

/* sigaction flags, Linux's numbering. */
#define SA_NOCLDSTOP 0x00000001u
#define SA_NOCLDWAIT 0x00000002u
#define SA_SIGINFO   0x00000004u
#define SA_ONSTACK   0x08000000u
#define SA_RESTART   0x10000000u
#define SA_NODEFER   0x40000000u
#define SA_RESETHAND 0x80000000u
#define SA_RESTORER  0x04000000u

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

#define SS_ONSTACK 1
#define SS_DISABLE 2

/*
 * What rt_sigaction is handed. This is the KERNEL's structure and not
 * the one in a libc header - musl's `struct sigaction` has the mask in
 * a different place and no restorer field, and it converts before it
 * makes the call. Getting this wrong means a handler address read out
 * of the flags.
 */
struct k_sigaction {
    uint64_t handler;
    uint32_t flags;
    uint32_t __pad;
    uint64_t restorer;
    uint64_t mask;
};

/* The 128 bytes a program reads when it asks for SA_SIGINFO. Only the
   first few fields are ever filled in here; the rest is zero, which is
   what a program that reads si_addr on a signal that has none gets on
   Linux too. */
struct k_siginfo {
    int32_t  si_signo;
    int32_t  si_errno;
    int32_t  si_code;
    int32_t  __pad0;
    uint64_t si_addr;               /* SIGSEGV, SIGBUS, SIGILL, SIGFPE */
    uint64_t __rest[13];
};

/*
 * The register block a handler can see and modify, at the layout Linux
 * uses. It is an ABI: a program that includes <ucontext.h> and indexes
 * uc_mcontext.gregs is indexing THIS.
 */
struct k_sigcontext {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp;
    uint64_t rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate;
    uint64_t reserved[8];
};

struct k_stack {
    uint64_t ss_sp;
    int32_t  ss_flags;
    int32_t  __pad;
    uint64_t ss_size;
};

struct k_ucontext {
    uint64_t            uc_flags;
    uint64_t            uc_link;
    struct k_stack      uc_stack;
    struct k_sigcontext uc_mcontext;
    uint64_t            uc_sigmask;
    uint64_t            __pad[15];   /* a sigset_t is 128 bytes up here */
};

/*
 * The frame the handler actually runs on. The order is fixed by
 * rt_sigreturn, which is entered with RSP pointing just past
 * `pretcode` and finds the context at a known offset from there.
 */
struct sigframe {
    uint64_t            pretcode;   /* the libc's trampoline */
    struct k_ucontext   uc;
    struct k_siginfo    info;
};

/*
 * Not an errno a program ever sees. An interruptible wait returns this
 * and the delivery path turns it into a restart or into EINTR - see the
 * note at the top about why both are needed.
 */
#define ERESTARTSYS 512

/*
 * And its cousin, for a wait that cannot simply be re-entered.
 *
 * Restarting nanosleep by calling it again would sleep the WHOLE
 * duration a second time - a ten second sleep interrupted after one
 * would take eleven, or for ever if the signal repeats. So the restart
 * is redirected to restart_syscall, which resumes from the deadline the
 * thread already recorded. Linux calls this ERESTART_RESTARTBLOCK and
 * it exists for exactly this family of calls.
 */
#define ERESTART_RESTARTBLOCK 516

struct process;
struct thread;
struct syscall_frame;
struct regs;

void sig_boot(void);
void sig_process_init(struct process *p);

int64_t sig_action(int signum, const struct k_sigaction *act,
                   struct k_sigaction *old);
int64_t sig_procmask(int how, const uint64_t *set, uint64_t *old);
int64_t sig_pending_set(uint64_t *out);
int64_t sig_kill(int pid, int signum);
int64_t sig_tkill(int tid, int signum);
int64_t sig_altstack(const struct k_stack *ss, struct k_stack *old);
int64_t sig_suspend(uint64_t mask);
int64_t sig_alarm(uint32_t seconds);

/* ITIMER_REAL. Microseconds in, microseconds out, milliseconds inside -
   which is the clock this machine actually has. */
struct k_itimerval {
    int64_t interval_sec, interval_usec;
    int64_t value_sec, value_usec;
};

int64_t sig_setitimer(int which, const struct k_itimerval *new_val,
                      struct k_itimerval *old);
int64_t sig_getitimer(int which, struct k_itimerval *out);

/* Post a signal to the thread that is running now. What a fault does,
   and what a write to a pipe nobody is reading does. */
void sig_raise_self(int signum, uint64_t addr, int code);

/* And to somebody else, which is what a child's death does to its
   parent. The only caller outside this file is the end of a process. */
void sig_post_process(struct process *p, int signum);

/*
 * Is there a signal that this thread should stop waiting for? Every
 * interruptible wait asks, and answers -ERESTARTSYS when it is true.
 * A thread with no process - the kernel's own - is never interrupted.
 */
int  sig_interrupted(void);

/* The two returns to ring 3. Each may rewrite the frame it is given so
   that the program resumes in a handler instead of where it was. */
void sig_check(struct syscall_frame *f);
void sig_check_regs(struct regs *r);

/* rt_sigreturn: undo all of that. */
uint64_t sig_return(struct syscall_frame *f);

/*
 * A fault at ring 3 becomes a signal. Returns nonzero if the process
 * has been dealt with - either a handler will run or the process has
 * been killed - and zero if the caller should carry on and panic.
 */
int  sig_from_exception(struct regs *r);

/* The clock, for alarm(). Called from the timer with interrupts off. */
void sig_tick(DWORD now);

#endif
