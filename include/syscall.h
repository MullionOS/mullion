#ifndef SYSCALL_H
#define SYSCALL_H

#include "types.h"

struct process;

/*
 * The system call interface for 64-bit user code.
 *
 * Win16 code does not come through here: it traps through INT 30h into
 * the thunks, which is the interface a 1993 binary expects and is not
 * negotiable. This is the other door, for code compiled this decade.
 *
 * The numbers and the register convention are Linux's. Not out of
 * deference - it is that 12.15 may end up running Linux binaries directly,
 * and an interface that is almost-but-not-quite Linux would be a
 * gratuitous incompatibility to have invented.
 */

#define SYS_READ        0
#define SYS_WRITE       1
#define SYS_CLOSE       3
#define SYS_FSTAT       5
#define SYS_IOCTL       16
#define SYS_WRITEV      20
#define SYS_MMAP        9
#define SYS_MPROTECT    10
#define SYS_MUNMAP      11
#define SYS_BRK         12
#define SYS_GETPID      39
#define SYS_GETCPU      309
#define SYS_EXIT        60
#define SYS_ARCH_PRCTL  158
#define SYS_CLONE       56

/* Processes that come from a filesystem - milestone 12.20. */
#define SYS_FORK        57
#define SYS_VFORK       58
#define SYS_EXECVE      59
#define SYS_WAIT4       61
#define SYS_SET_ROBUST_LIST 273
#define SYS_FUTEX       202
#define SYS_GETTID      186
#define SYS_TKILL       200
#define SYS_TGKILL      234
#define SYS_SCHED_YIELD 24

/* clone flags, the ones a thread uses. */
#define CLONE_VM             0x00000100
#define CLONE_THREAD         0x00010000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define SYS_SET_TID     218
#define SYS_EXIT_GROUP  231
#define SYS_RT_SIGPROCMASK 14

/* Signals - milestone 12.19. */
#define SYS_RT_SIGACTION   13
#define SYS_RT_SIGRETURN   15
#define SYS_RT_SIGPENDING  127
#define SYS_RT_SIGSUSPEND  130
#define SYS_SIGALTSTACK    131
#define SYS_PAUSE          34
#define SYS_ALARM          37
#define SYS_KILL           62
#define SYS_GETITIMER      36
#define SYS_SETITIMER      38

/*
 * What milestone 12.16 added, which is the list 12.15 measured rather than
 * a list anybody chose. See "Measuring the fork" in CLAUDE.md.
 */
#define SYS_OPEN        2
#define SYS_STAT        4
#define SYS_LSTAT       6
#define SYS_LSEEK       8
#define SYS_PREAD       17
#define SYS_PWRITE      18
#define SYS_READV       19
#define SYS_ACCESS      21
#define SYS_PIPE        22
#define SYS_MADVISE     28
#define SYS_DUP         32
#define SYS_DUP2        33
#define SYS_UNAME       63
#define SYS_FCNTL       72
#define SYS_GETCWD      79
#define SYS_CHDIR       80
#define SYS_MKDIR       83
#define SYS_UNLINK      87
#define SYS_READLINK    89
#define SYS_GETUID      102
#define SYS_GETGID      104
#define SYS_GETEUID     107
#define SYS_GETEGID     108
#define SYS_GETPPID     110
#define SYS_GETDENTS64  217
#define SYS_OPENAT      257
#define SYS_MKDIRAT     258
#define SYS_NEWFSTATAT  262
#define SYS_UNLINKAT    263
#define SYS_READLINKAT  267
#define SYS_DUP3        292
#define SYS_PIPE2       293

/*
 * Waiting for one of several things - milestone 12.18. Three interfaces
 * because programs use all three: poll is portable, select is what
 * every configure script probes for, and epoll is what libuv requires
 * before it will start at all.
 */
#define SYS_POLL          7
#define SYS_SELECT       23
#define SYS_PSELECT6    270
#define SYS_PPOLL       271
#define SYS_EPOLL_CREATE 213
#define SYS_EPOLL_CREATE1 291
#define SYS_EPOLL_CTL   233
#define SYS_EPOLL_WAIT  232
#define SYS_EPOLL_PWAIT 281
#define SYS_EVENTFD     284
#define SYS_EVENTFD2    290
#define SYS_PRLIMIT64   302
#define SYS_GETRANDOM   318
#define SYS_STATX       332
#define SYS_FACCESSAT2  439

/* Sockets, milestone 12.17. */
#define SYS_SOCKET      41
#define SYS_CONNECT     42
#define SYS_ACCEPT      43
#define SYS_SENDTO      44
#define SYS_RECVFROM    45
#define SYS_SENDMSG     46
#define SYS_RECVMSG     47
#define SYS_SHUTDOWN    48
#define SYS_BIND        49
#define SYS_LISTEN      50
#define SYS_GETSOCKNAME 51
#define SYS_GETPEERNAME 52
#define SYS_SETSOCKOPT  54
#define SYS_GETSOCKOPT  55
#define SYS_ACCEPT4     288

/*
 * Time. Found by the tracer rather than chosen: musl's resolver asked
 * for all three of clock_gettime, gettimeofday and poll, and these are
 * the two that are not milestone 12.18.
 */
#define SYS_GETTIMEOFDAY 96
#define SYS_TIME         201
#define SYS_CLOCK_GETTIME 228
#define SYS_NANOSLEEP    35
#define SYS_CLOCK_NANOSLEEP 230
#define SYS_RESTART_SYSCALL 219

/*
 * Naming what was asked for, and keeping a tally of what could not be
 * answered. See sysname.c - this exists so that the "run it, see which
 * system call it wanted, implement that" workflow converges instead of
 * being one discovery per boot.
 */
const char *syscall_name(uint64_t nr);
void        syscall_missing(uint64_t nr);
void        syscall_report(const char *who);
void        syscall_reset_missing(void);

/* arch_prctl's own sub-codes. */
#define ARCH_SET_FS     0x1002
#define ARCH_GET_FS     0x1003

/*
 * What syscall.S pushes, in the order it pushes it. The first seven are
 * the syscall ABI's own registers; the last three are what SYSCALL and
 * the stack swap displaced and what SYSRETQ needs back.
 */
/*
 * Every register a system call can be asked to put back.
 *
 * The ABI-relevant half is obvious. The CALLEE-SAVED half - rbx, rbp
 * and r12 to r15 - was not saved at all until 12.19, and did not need to
 * be: C preserves them, so they were still in the registers when the
 * call returned. SIGNALS ARE WHY THEY ARE HERE. A handler runs on the
 * program's stack as an ordinary function and rt_sigreturn has to put
 * the whole machine back, including a set of registers that arrived
 * through a fault rather than through a call - and rt_sigreturn is
 * itself a system call, so this is the only frame it can write.
 *
 * The order is the push order in syscall.S read backwards, and
 * user_rsp is LAST on purpose: popping into RSP has to be the final
 * act, so nothing may sit above it.
 */
struct syscall_frame {
    uint64_t rax;       /* the call number, then the return value */
    uint64_t rdi;       /* argument 1 */
    uint64_t rsi;       /* argument 2 */
    uint64_t rdx;       /* argument 3 */
    uint64_t r10;       /* argument 4 - not RCX, which SYSCALL took */
    uint64_t r8;        /* argument 5 */
    uint64_t r9;        /* argument 6 */
    uint64_t r11;       /* user RFLAGS */
    uint64_t rcx;       /* user RIP    */
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t user_rsp;
};

void     syscall_init(void);
void     syscall_init_ap(void);   /* another processor's MSRs (37.2) */
uint64_t syscall_dispatch(struct syscall_frame *f);

/* Where SYSCALL should land its kernel stack. The scheduler keeps this
   pointing at the current thread's, because SYSCALL will not switch
   stacks on its own. */
void     syscall_set_stack(uint64_t rsp);

/* Ring 0 to ring 3, the first time. Defined in syscall.S. */
void     user_enter(uint64_t rip, uint64_t rsp);

/* Ring 0 to ring 3 with a whole register set: how a cloned thread
   returns from a system call it never made. Defined in syscall.S. */
void     user_resume(const struct syscall_frame *f, uint64_t fs_base);

/* How a process ended, for the boot checks that read it back. A signal
   death is 128 plus the signal, which is the shell's convention and
   means a program that dies on a fault reports a number rather than
   hanging the machine. */
void     syscall_note_exit(struct process *p, int status);

/* What the last process to call exit passed, and how many have. A boot
   self-check is the only caller. */
int      syscall_last_exit(void);
int      syscall_exit_count(void);

#endif
