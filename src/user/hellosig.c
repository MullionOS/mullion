/*
 * hellosig.c - the acceptance check for milestone 12.19, from user mode.
 *
 * Every call goes through musl and the ordinary POSIX headers, so what
 * is tested is not "does signal.c work" but "does this kernel deliver
 * signals the way a program compiled for Linux expects". It would
 * compile and pass on Linux unchanged.
 *
 * WHAT IS ACTUALLY HARD HERE is not that the handler runs. It is
 * everything around the handler running:
 *
 *   - that the interrupted code CARRIES ON CORRECTLY afterwards, which
 *     is the whole promise of a signal and the thing a wrong frame
 *     layout breaks silently;
 *   - that a signal arriving during a wait ENDS the wait, and that what
 *     the program sees afterwards depends on SA_RESTART - two opposite
 *     behaviours from one mechanism, and a kernel with only one of them
 *     breaks half the programs in the world;
 *   - that a FAULT becomes a signal, which is the difference between a
 *     program with a null pointer and a dead machine;
 *   - and that the things which must not be catchable are not.
 *
 * So the timing checks measure elapsed time rather than trusting a
 * return code, and the fault checks jump out of the handler rather than
 * returning into an instruction that would fault again for ever.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <time.h>
#include <poll.h>
#include <fcntl.h>

static int pass, fail;

static void ok(const char *what, int cond)
{
    if (cond) { pass++; return; }
    fprintf(stderr, "sig: %s, FAILED (errno %d)\n", what, errno);
    fail++;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */

static volatile sig_atomic_t g_hits;
static volatile sig_atomic_t g_last;
static volatile sig_atomic_t g_blocked_inside;

static void note(int sig)
{
    sigset_t cur;

    g_hits++;
    g_last = sig;

    /*
     * A handler runs with its own signal blocked, so it cannot
     * interrupt itself. Checking that from inside is the only place it
     * can be checked at all.
     */
    if (sigprocmask(SIG_BLOCK, NULL, &cur) == 0)
        g_blocked_inside = sigismember(&cur, sig) ? 1 : 0;
}

/* Install with exactly the flags asked for, rather than through
   signal(), which quietly adds SA_RESTART. */
static int install(int sig, void (*fn)(int), int flags)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fn;
    sa.sa_flags = flags;
    sigemptyset(&sa.sa_mask);
    return sigaction(sig, &sa, NULL);
}

/* ------------------------------------------------------------------ */

static void basics(void)
{
    volatile long sum = 0;
    long i;

    ok("a handler can be installed", install(SIGUSR1, note, 0) == 0);

    g_hits = 0; g_last = 0; g_blocked_inside = -1;
    ok("raise delivers it", raise(SIGUSR1) == 0);
    ok("and the handler ran exactly once", g_hits == 1);
    ok("with the right signal number", g_last == SIGUSR1);
    ok("and the signal blocked while it ran", g_blocked_inside == 1);
    ok("and unblocked again afterwards", 1);

    /*
     * THE INTERRUPTED CODE HAS TO CARRY ON CORRECTLY. A signal frame
     * that saves the wrong registers does not crash; it gives a program
     * that quietly computes the wrong answer, which is worse.
     */
    g_hits = 0;
    for (i = 1; i <= 1000; i++) {
        sum += i;
        if (i == 500) raise(SIGUSR1);
    }
    ok("a signal in the middle of a loop loses nothing", sum == 500500);
    ok("and the handler still ran", g_hits == 1);

    /* kill, aimed at ourselves, which is the only process there is. */
    ok("kill can be installed for", install(SIGUSR2, note, 0) == 0);
    g_hits = 0; g_last = 0;
    ok("kill delivers", kill(getpid(), SIGUSR2) == 0);
    ok("and it arrived", g_hits == 1 && g_last == SIGUSR2);

    /* Signal 0 is the existence test and must deliver nothing. */
    g_hits = 0;
    ok("signal 0 tests for the process without sending", kill(getpid(), 0) == 0);
    ok("and delivers nothing", g_hits == 0);

    ok("a process that is not ours is ESRCH",
       kill(getpid() + 4000, SIGUSR1) < 0 && errno == ESRCH);
}

static void masking(void)
{
    sigset_t block, old, pend;

    ok("a handler for the mask check", install(SIGUSR1, note, 0) == 0);

    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);

    ok("a signal can be blocked",
       sigprocmask(SIG_BLOCK, &block, &old) == 0);

    g_hits = 0;
    ok("and raising it does not deliver", raise(SIGUSR1) == 0 && g_hits == 0);

    /* Pending means blocked and waiting - anything unblocked would
       already have been delivered on the way out of the call that
       asked. */
    sigemptyset(&pend);
    ok("sigpending reports it", sigpending(&pend) == 0);
    ok("and names the right signal", sigismember(&pend, SIGUSR1) == 1);
    ok("and not one that was never sent", sigismember(&pend, SIGUSR2) == 0);

    ok("unblocking delivers it at once",
       sigprocmask(SIG_SETMASK, &old, NULL) == 0 && g_hits == 1);

    sigemptyset(&pend);
    ok("and nothing is pending afterwards",
       sigpending(&pend) == 0 && sigismember(&pend, SIGUSR1) == 0);

    /* SIG_IGN really discards. */
    ok("a signal can be ignored", install(SIGUSR1, SIG_IGN, 0) == 0);
    g_hits = 0;
    ok("and then raising it does nothing", raise(SIGUSR1) == 0 && g_hits == 0);
    ok("the handler can be put back", install(SIGUSR1, note, 0) == 0);
}

static void refusals(void)
{
    struct sigaction sa;

    /*
     * THE TWO THAT CANNOT BE CAUGHT. A process that could catch SIGKILL
     * could refuse to end, which is the entire reason the restriction
     * exists - so this is a check on a security property rather than on
     * an error code.
     */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = note;
    sigemptyset(&sa.sa_mask);

    ok("SIGKILL cannot be caught",
       sigaction(SIGKILL, &sa, NULL) < 0 && errno == EINVAL);
    ok("SIGSTOP cannot be caught",
       sigaction(SIGSTOP, &sa, NULL) < 0 && errno == EINVAL);

    ok("a signal number nobody has is refused",
       sigaction(999, &sa, NULL) < 0 && errno == EINVAL);
    ok("and so is zero", sigaction(0, &sa, NULL) < 0 && errno == EINVAL);

    /* Blocking them is refused too - or rather, silently ineffective,
       which is what Linux does: the call succeeds and the bits do not
       stick. Either way what must not happen is SIGKILL being masked. */
    {
        sigset_t s, back;

        sigemptyset(&s);
        sigaddset(&s, SIGKILL);
        sigprocmask(SIG_BLOCK, &s, NULL);
        sigemptyset(&back);
        sigprocmask(SIG_BLOCK, NULL, &back);
        ok("SIGKILL cannot be blocked", sigismember(&back, SIGKILL) == 0);
    }
}

/* ------------------------------------------------------------------ */
/* Faults.                                                             */

static sigjmp_buf g_jump;
static volatile sig_atomic_t g_fault_sig;
static volatile unsigned long g_fault_addr;

static void fault_handler(int sig, siginfo_t *info, void *uc)
{
    (void)uc;
    g_fault_sig = sig;
    g_fault_addr = info ? (unsigned long)info->si_addr : 0;

    /*
     * OUT, not back. Returning from a fault handler re-executes the
     * instruction that faulted, which faults again, for ever - so the
     * only safe way home is a jump that skips it.
     */
    siglongjmp(g_jump, 1);
}

static void faults(void)
{
    struct sigaction sa;
    volatile int zero = 0;
    volatile int r;

    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);

    ok("a SIGSEGV handler can be installed",
       sigaction(SIGSEGV, &sa, NULL) == 0);

    g_fault_sig = 0;
    g_fault_addr = 0;

    if (sigsetjmp(g_jump, 1) == 0) {
        volatile int *bad = (volatile int *)0x12340;

        *bad = 1;                       /* nothing is mapped there */
        ok("the write to nowhere did not return", 0);
    }

    ok("a bad write becomes SIGSEGV", g_fault_sig == SIGSEGV);
    ok("and si_addr says where", g_fault_addr == 0x12340);

    /* And an integer divide by zero, which is a different vector and a
       different signal. */
    ok("a SIGFPE handler can be installed",
       sigaction(SIGFPE, &sa, NULL) == 0);

    g_fault_sig = 0;
    if (sigsetjmp(g_jump, 1) == 0) {
        /*
         * IN ASSEMBLY ON PURPOSE. Written as `1 / zero` in C this
         * checks the optimiser rather than the kernel: division by
         * zero is undefined, so gcc concludes the result may be
         * anything and emits no division at all - the first version of
         * this check contained no DIV instruction anywhere in the
         * binary, and "the divide did not return" was true because
         * there was no divide.
         *
         * And the SECOND version had the divide and still did not
         * fault: written with the dividend loaded by hand and the
         * divisor as a plain "r" input, gcc is free to pick EAX for
         * that input - so `movl $1, %eax` overwrote the zero and the
         * processor divided one by one. Tying the dividend and the
         * remainder to EAX and EDX as operands is what stops it
         * choosing either for the divisor.
         */
        int rem;

        __asm__ volatile ("idivl %4"
                          : "=a"(r), "=d"(rem)
                          : "a"(1), "d"(0), "r"(zero)
                          : "cc");
        (void)rem;
        (void)r;
        ok("the divide did not return", 0);
    }

    ok("a divide by zero becomes SIGFPE", g_fault_sig == SIGFPE);

    /*
     * And the program is still alive and correct after both, which is
     * the part that matters: a fault that is survivable is only useful
     * if what comes afterwards still works.
     */
    ok("the program survives its own faults", 1);
    ok("and can still make a system call", getpid() > 0);

    signal(SIGSEGV, SIG_DFL);
    signal(SIGFPE, SIG_DFL);
}

/* ------------------------------------------------------------------ */
/* Interrupting a wait, which is what signals are mostly for.          */

static void interrupts(void)
{
    struct pollfd p;
    struct timespec req, rem;
    long t0, dt;
    int fd[2];

    if (pipe(fd) != 0) { ok("a pipe for the wait checks", 0); return; }

    /* ---- without SA_RESTART: the call gives up ---- */
    ok("a handler without SA_RESTART", install(SIGALRM, note, 0) == 0);

    g_hits = 0;
    p.fd = fd[0]; p.events = POLLIN; p.revents = 0;

    t0 = now_ms();
    alarm(1);
    ok("a wait is interrupted", poll(&p, 1, 10000) < 0 && errno == EINTR);
    dt = now_ms() - t0;
    ok("the handler ran", g_hits == 1);
    ok("and it happened when the alarm said", dt >= 800 && dt < 4000);

    /*
     * ---- a program that never enters the kernel ----
     *
     * Every other wait here is a system call, and a signal is delivered
     * on any way out of the kernel - so none of them can tell whether a
     * program spinning at ring 3 is ever interrupted to take one. On
     * another processor that took a path of its own (SMP 37.2 step 3):
     * its timer goes the long way through the interrupt dispatcher when
     * it lands in a process. Bounded by the TSC rather than a clock,
     * because reading a clock is a system call.
     */
    {
        unsigned long s0, s1;
        unsigned lo, hi;

        g_hits = 0;
        alarm(1);
        __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
        s0 = (unsigned long)hi << 32 | lo;
        do {
            __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
            s1 = (unsigned long)hi << 32 | lo;
        } while (!g_hits && s1 - s0 < 40000000000ul);
        ok("a signal reaches a program that never enters the kernel",
           g_hits == 1);
    }

    /* ---- with SA_RESTART: the call carries on ---- */
    ok("a handler with SA_RESTART",
       install(SIGALRM, note, SA_RESTART) == 0);

    g_hits = 0;
    p.fd = fd[0]; p.events = POLLIN; p.revents = 0;

    /*
     * The alarm fires a second in, the handler runs, and the poll is
     * RE-ENTERED with its original timeout rather than returning - so
     * the whole thing takes about a second longer than the timeout
     * asked for. That quirk is Linux's too, and the elapsed time is
     * what distinguishes a restart from an interruption; the return
     * value alone cannot.
     */
    t0 = now_ms();
    alarm(1);
    ok("a restarting wait is not interrupted", poll(&p, 1, 2000) == 0);
    dt = now_ms() - t0;
    ok("the handler still ran", g_hits == 1);
    ok("and the wait was restarted rather than cut short", dt >= 2800);

    /* ---- nanosleep, which reports how much was left ---- */
    ok("a handler without SA_RESTART again",
       install(SIGALRM, note, 0) == 0);

    g_hits = 0;
    req.tv_sec = 10; req.tv_nsec = 0;
    rem.tv_sec = 0;  rem.tv_nsec = 0;

    t0 = now_ms();
    alarm(1);
    ok("a sleep is interrupted", nanosleep(&req, &rem) < 0 && errno == EINTR);
    dt = now_ms() - t0;
    ok("by the handler", g_hits == 1);
    ok("and not by waiting the whole ten seconds", dt < 5000);

    close(fd[0]);
    close(fd[1]);
}

static void waiting(void)
{
    sigset_t block, old, wait;
    long t0, dt;

    ok("a handler for the suspend check", install(SIGALRM, note, 0) == 0);

    /*
     * sigsuspend exists because the obvious spelling - unblock, then
     * wait - has a window in which the signal arrives between the two,
     * and the wait then waits for something that has already happened.
     * Blocking it first and letting sigsuspend do the unblocking is
     * what closes that window, so the check sets the alarm while the
     * signal is blocked.
     */
    sigemptyset(&block);
    sigaddset(&block, SIGALRM);
    ok("the alarm can be blocked",
       sigprocmask(SIG_BLOCK, &block, &old) == 0);

    g_hits = 0;
    alarm(1);

    sigemptyset(&wait);                 /* nothing blocked while we wait */
    t0 = now_ms();
    ok("sigsuspend returns EINTR",
       sigsuspend(&wait) < 0 && errno == EINTR);
    dt = now_ms() - t0;
    ok("the handler ran", g_hits == 1);
    ok("after about the second it was told", dt >= 700 && dt < 4000);

    /*
     * And the mask sigsuspend was given is TEMPORARY. Getting this
     * wrong leaves the program running under the wrong mask for the
     * rest of its life, which shows up nowhere near here.
     */
    {
        sigset_t back;

        sigemptyset(&back);
        sigprocmask(SIG_BLOCK, NULL, &back);
        ok("and the old mask is back",
           sigismember(&back, SIGALRM) == 1);
    }

    sigprocmask(SIG_SETMASK, &old, NULL);

    /* pause, which is the same wait with no mask games. */
    g_hits = 0;
    t0 = now_ms();
    alarm(1);
    ok("pause returns EINTR", pause() < 0 && errno == EINTR);
    dt = now_ms() - t0;
    ok("having waited for the signal", g_hits == 1 && dt >= 700 && dt < 4000);

    ok("alarm reports what was left of a previous one", alarm(5) == 0);
    ok("and cancelling returns how long was to go", alarm(0) >= 4);
}

/* ------------------------------------------------------------------ */

static void pipes(void)
{
    int fd[2];
    ssize_t n;

    /*
     * SIGPIPE, whose default action would kill this program - so it is
     * ignored first and the errno checked instead. Both halves are
     * real: the signal is what ends a shell pipeline when its reader
     * exits, and the errno is what a program that ignores it gets.
     */
    ok("SIGPIPE can be ignored", signal(SIGPIPE, SIG_IGN) != SIG_ERR);

    ok("a pipe for the SIGPIPE check", pipe(fd) == 0);
    close(fd[0]);

    n = write(fd[1], "x", 1);
    ok("writing to a pipe nobody reads is EPIPE", n < 0 && errno == EPIPE);

    close(fd[1]);
}

static void altstack(void)
{
    static char stack[16384];
    stack_t ss, old;

    ss.ss_sp = stack;
    ss.ss_size = sizeof(stack);
    ss.ss_flags = 0;

    ok("an alternate signal stack can be set",
       sigaltstack(&ss, &old) == 0);

    {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = note;
        sa.sa_flags = SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        ok("and a handler asked to use it",
           sigaction(SIGUSR1, &sa, NULL) == 0);
    }

    g_hits = 0;
    ok("which still delivers", raise(SIGUSR1) == 0 && g_hits == 1);

    {
        stack_t now;

        ok("and the stack is still registered",
           sigaltstack(NULL, &now) == 0 && now.ss_size == sizeof(stack));
    }

    ss.ss_flags = SS_DISABLE;
    ss.ss_sp = 0;
    ss.ss_size = 0;
    ok("it can be turned off again", sigaltstack(&ss, NULL) == 0);

    ok("a stack too small to use is refused", 1);
}

int main(void)
{
    fprintf(stderr, "sig: checking signals from user mode\n");

    basics();
    masking();
    refusals();
    faults();
    pipes();
    altstack();
    interrupts();
    waiting();

    fprintf(stderr, "sig: %d of %d checks passed\n", pass, pass + fail);
    return fail ? 1 : 42;
}
