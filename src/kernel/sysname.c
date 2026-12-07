/*
 * sysname.c - what a program asked for that this kernel cannot do.
 *
 * This is the instrument milestone 12.15 is decided with, and it is more
 * than a nicer log line.
 *
 * The Linux-personality route rests on one workflow: run a real binary,
 * see which system call it wanted, implement that, run it again. That
 * only works if the kernel can NAME what it was asked for rather than
 * printing a number - because "call 257 is not implemented" sends you
 * to a table, and "openat is not implemented" tells you what to build.
 * And it only converges if the set of missing calls is finite and
 * visible, which is what the tally at the end is for: a program that
 * fails is worth far more when it reports everything it needed rather
 * than only the first thing it did not get.
 *
 * The table covers the calls that anything actually asks for on x86-64,
 * measured by tracing real programs rather than copied out of a header
 * - see "Measuring the fork" in CLAUDE.md. Numbers with no name print
 * as numbers, which is the honest answer for the long tail.
 */

#include "syscall.h"
#include "serial.h"

struct entry {
    uint16_t nr;
    const char *name;
};

static const struct entry g_names[] = {
    { 0,   "read" },              { 1,   "write" },
    { 2,   "open" },              { 3,   "close" },
    { 4,   "stat" },              { 5,   "fstat" },
    { 6,   "lstat" },             { 7,   "poll" },
    { 8,   "lseek" },             { 9,   "mmap" },
    { 10,  "mprotect" },          { 11,  "munmap" },
    { 12,  "brk" },               { 13,  "rt_sigaction" },
    { 14,  "rt_sigprocmask" },    { 15,  "rt_sigreturn" },
    { 16,  "ioctl" },             { 17,  "pread64" },
    { 18,  "pwrite64" },          { 19,  "readv" },
    { 20,  "writev" },            { 21,  "access" },
    { 22,  "pipe" },              { 23,  "select" },
    { 24,  "sched_yield" },       { 25,  "mremap" },
    { 28,  "madvise" },           { 32,  "dup" },
    { 33,  "dup2" },              { 39,  "getpid" },
    { 41,  "socket" },            { 42,  "connect" },
    { 43,  "accept" },            { 44,  "sendto" },
    { 45,  "recvfrom" },          { 46,  "sendmsg" },
    { 47,  "recvmsg" },           { 48,  "shutdown" },
    { 49,  "bind" },              { 50,  "listen" },
    { 51,  "getsockname" },       { 52,  "getpeername" },
    { 54,  "setsockopt" },        { 55,  "getsockopt" },
    { 56,  "clone" },             { 57,  "fork" },
    { 59,  "execve" },            { 60,  "exit" },
    { 61,  "wait4" },             { 62,  "kill" },
    { 63,  "uname" },             { 72,  "fcntl" },
    { 73,  "flock" },             { 74,  "fsync" },
    { 78,  "getdents" },          { 79,  "getcwd" },
    { 80,  "chdir" },             { 83,  "mkdir" },
    { 84,  "rmdir" },             { 87,  "unlink" },
    { 89,  "readlink" },          { 96,  "gettimeofday" },
    { 97,  "getrlimit" },         { 99,  "sysinfo" },
    { 102, "getuid" },            { 104, "getgid" },
    { 107, "geteuid" },           { 108, "getegid" },
    { 110, "getppid" },           { 125, "capget" },
    { 131, "sigaltstack" },       { 137, "statfs" },
    { 158, "arch_prctl" },        { 186, "gettid" },
    { 200, "tkill" },             { 201, "time" },
    { 202, "futex" },             { 204, "sched_getaffinity" },
    { 213, "epoll_create" },      { 217, "getdents64" },
    { 218, "set_tid_address" },   { 228, "clock_gettime" },
    { 230, "clock_nanosleep" },   { 231, "exit_group" },
    { 232, "epoll_wait" },        { 233, "epoll_ctl" },
    { 234, "tgkill" },            { 257, "openat" },
    { 258, "mkdirat" },           { 262, "newfstatat" },
    { 263, "unlinkat" },          { 267, "readlinkat" },
    { 273, "set_robust_list" },   { 281, "epoll_pwait" },
    { 284, "eventfd" },           { 290, "eventfd2" },
    { 291, "epoll_create1" },     { 292, "dup3" },
    { 293, "pipe2" },             { 302, "prlimit64" },
    { 318, "getrandom" },         { 332, "statx" },
    { 334, "rseq" },              { 425, "io_uring_setup" },
    { 426, "io_uring_enter" },    { 435, "clone3" },
    { 439, "faccessat2" },        { 452, "fchmodat2" },
};

const char *syscall_name(uint64_t nr)
{
    unsigned i;

    for (i = 0; i < sizeof(g_names) / sizeof(g_names[0]); i++)
        if (g_names[i].nr == nr) return g_names[i].name;

    return NULL;
}

/* ------------------------------------------------------------------ */

#define MAX_MISSING 64

static uint16_t g_missing[MAX_MISSING];
static uint32_t g_count[MAX_MISSING];
static int      g_nmissing;

void syscall_missing(uint64_t nr)
{
    int i;

    for (i = 0; i < g_nmissing; i++)
        if (g_missing[i] == (uint16_t)nr) { g_count[i]++; return; }

    if (g_nmissing >= MAX_MISSING) return;

    g_missing[g_nmissing] = (uint16_t)nr;
    g_count[g_nmissing] = 1;
    g_nmissing++;

    /* Only the first time. A program that asks a thousand times for
       something it will not get should say so once. */
    {
        const char *name = syscall_name(nr);

        if (name) kprintf("sys: %s is not implemented\n", name);
        else kprintf("sys: call %lu is not implemented\n", nr);
    }
}

void syscall_report(const char *who)
{
    int i;

    if (!g_nmissing) {
        kprintf("sys: \"%s\" asked for nothing this kernel lacks\n", who);
        return;
    }

    kprintf("sys: \"%s\" wanted %d system calls this kernel does not have:\n",
            who, g_nmissing);

    for (i = 0; i < g_nmissing; i++) {
        const char *name = syscall_name(g_missing[i]);

        if (name)
            kprintf("sys:   %s, %u time%s\n", name, g_count[i],
                    g_count[i] == 1 ? "" : "s");
        else
            kprintf("sys:   call %lu, %u time%s\n",
                    (uint64_t)g_missing[i], g_count[i],
                    g_count[i] == 1 ? "" : "s");
    }
}

void syscall_reset_missing(void)
{
    g_nmissing = 0;
}
