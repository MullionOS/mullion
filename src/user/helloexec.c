/*
 * helloexec.c - the acceptance check for milestone 12.20, from user mode.
 *
 * Every call goes through musl and the ordinary POSIX headers, so what
 * is tested is not "does exec.c work" but "does this kernel start a
 * program the way a program compiled for Linux expects". It would
 * compile and pass on Linux unchanged.
 *
 * WHAT IS ACTUALLY BEING CHECKED, because "it ran another program" is
 * the easy part and proves little:
 *
 *   - that fork produces a SECOND process rather than a thread: two
 *     process ids, two return values, and memory that stops being
 *     shared the moment either writes to it;
 *   - that execve carries argv and envp ACROSS the teardown of the
 *     address space they were stored in - the failure mode there is
 *     not a crash but a child that reads its own memory as its
 *     arguments and cannot tell;
 *   - that a failed execve leaves the caller ALIVE AND UNHARMED, which
 *     is the property the whole ordering of exec.c exists to provide;
 *   - that a descriptor crosses an exec unless it was marked not to;
 *   - and that the exit status comes back, both for an ordinary exit
 *     and for a death by signal, which are different encodings.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <spawn.h>

extern char **environ;

static int pass, fail;

static void ok(const char *what, int cond)
{
    if (cond) { pass++; return; }
    fprintf(stderr, "exec: %s, FAILED (errno %d)\n", what, errno);
    fail++;
}

#define CHILD "/mnt/c/bin/childprog.elf"

/* ------------------------------------------------------------------ */

static void forking(void)
{
    volatile int shared = 11;
    pid_t me = getpid();
    pid_t kid;
    int status = 0;

    kid = fork();
    ok("fork returns", kid >= 0);
    if (kid < 0) return;

    if (kid == 0) {
        /*
         * THE CHILD. It writes to a variable the parent can see the
         * address of, and exits with a value only it could produce. If
         * fork had made a thread rather than a process, the parent
         * would see 22 afterwards.
         */
        shared = 22;
        if (getpid() == me) _exit(60);   /* same pid: not a new process */
        _exit(23);
    }

    ok("and the child has a different process id", kid != me);
    ok("waiting for it returns that child", waitpid(kid, &status, 0) == kid);
    ok("it exited rather than dying", WIFEXITED(status));
    ok("with the status it chose", WEXITSTATUS(status) == 23);

    /*
     * AND THE PARENT'S MEMORY IS UNTOUCHED. This is the check that
     * separates fork from clone: the child wrote 22 into what looks
     * like the same variable, and the parent must still see 11.
     */
    ok("the child's writes did not reach the parent", shared == 11);

    /* A second wait has nothing to reap. */
    ok("waiting again says there are no children",
       waitpid(-1, &status, 0) < 0 && errno == ECHILD);
}

static void execing(void)
{
    int pipefd[2], marked;
    pid_t kid;
    int status = 0;

    ok("a pipe to hand to the child", pipe(pipefd) == 0);
    ok("something written into it", write(pipefd[1], "inherited", 9) == 9);

    /*
     * Descriptor 3 is given to the child; descriptor 4 is marked to be
     * closed by the exec. Both are set up here rather than in the child
     * because that is the only place they can be: after execve there is
     * no code of ours left to run.
     */
    ok("the read end can be put on descriptor 3",
       dup2(pipefd[0], 3) == 3);

    marked = dup(pipefd[0]);
    ok("and a second copy exists", marked >= 0);
    ok("it can be moved to descriptor 4", dup2(marked, 4) == 4);
    ok("and marked close-on-exec", fcntl(4, F_SETFD, FD_CLOEXEC) == 0);
    ok("which reads back", fcntl(4, F_GETFD) == FD_CLOEXEC);
    ok("where descriptor 3 is not marked", fcntl(3, F_GETFD) == 0);

    kid = fork();
    ok("fork for the exec", kid >= 0);
    if (kid < 0) return;

    if (kid == 0) {
        char *av[] = { (char *)CHILD, "second", "third", NULL };
        char *ev[] = { "WIN311_MARKER=handed over", "PATH=/bin", NULL };

        execve(CHILD, av, ev);

        /* Only reached if the exec failed, and then the status tells
           the parent which of the two things went wrong. */
        _exit(70);
    }

    ok("the child is waited for", waitpid(kid, &status, 0) == kid);
    ok("and it exited", WIFEXITED(status));
    ok("having run the program we asked for and agreed about everything",
       WEXITSTATUS(status) == 37);

    close(pipefd[0]);
    close(pipefd[1]);
    close(3);
    close(4);
    if (marked >= 0) close(marked);
}

/*
 * A FAILED execve MUST LEAVE THE CALLER INTACT, which is the property
 * the whole ordering of the kernel's exec path exists to provide: every
 * check happens while the old program is still there to return to. A
 * kernel that frees first and loads second passes every other test in
 * this file and fails this one by never printing again.
 */
static void refusals(void)
{
    char *av[] = { "x", NULL };
    char *ev[] = { NULL };
    volatile int alive = 0x5A5A;

    ok("execing a path that does not exist is refused",
       execve("/mnt/c/no/such/program", av, ev) < 0);
    ok("and we are still here to say so", alive == 0x5A5A);

    ok("execing a directory is refused",
       execve("/mnt/c", av, ev) < 0);
    ok("and still here", alive == 0x5A5A);

    /* A file that exists and is not an ELF. The kernel has to get as
       far as reading it before it can tell, which is the case most
       likely to have destroyed something already. */
    ok("execing something that is not a program is refused",
       execve("/mnt/c/HELLO.TXT", av, ev) < 0);
    ok("and still here after that too", alive == 0x5A5A);

    ok("a null path is refused", execve(NULL, av, ev) < 0);
    ok("and still here", alive == 0x5A5A);

    /* And the process is not merely alive but working. */
    ok("and a system call still works", getpid() > 0);
    {
        char *p = malloc(32);

        ok("and so does the heap", p != NULL);
        free(p);
    }
}

static void signalled(void)
{
    pid_t kid;
    int status = 0;

    kid = fork();
    ok("fork for the signal check", kid >= 0);
    if (kid < 0) return;

    if (kid == 0) {
        /* Nothing catches SIGSEGV here, so the default action ends the
           process - and the status the parent reads is a different
           encoding from an ordinary exit. */
        volatile int *bad = (volatile int *)0x12340;

        *bad = 1;
        _exit(0);                       /* not reached */
    }

    ok("the child is reaped", waitpid(kid, &status, 0) == kid);
    ok("it did not exit normally", !WIFEXITED(status));
    ok("it was killed by a signal", WIFSIGNALED(status));
    ok("and the signal was SIGSEGV", WTERMSIG(status) == SIGSEGV);
}

static void waiting(void)
{
    pid_t kid;
    int status = 0;

    /* WNOHANG on a child that has not finished returns 0 rather than
       blocking - which is what an event loop uses to reap without
       stopping. */
    kid = fork();
    if (kid == 0) { usleep(300000); _exit(5); }
    ok("fork for the nohang check", kid >= 0);
    if (kid < 0) return;

    ok("WNOHANG returns nothing while the child runs",
       waitpid(kid, &status, WNOHANG) == 0);

    ok("and blocking gets it in the end",
       waitpid(kid, &status, 0) == kid && WEXITSTATUS(status) == 5);

    ok("waiting with no children at all is ECHILD",
       wait(&status) < 0 && errno == ECHILD);
}

/*
 * posix_spawn, which is the route that does not copy an address space
 * only to throw it away. musl builds it out of
 * clone(CLONE_VM|CLONE_VFORK), so this is the check that the kernel
 * can lend a process's memory to a second process and get it back.
 *
 * It matters beyond tidiness: system() and popen() are built on the
 * same call, so a kernel without it cannot run a program that shells
 * out - which is most build tooling and a good deal else.
 */
static void spawning(void)
{
    char *av[] = { (char *)CHILD, "second", "third", NULL };
    char *ev[] = { "WIN311_MARKER=handed over", NULL };
    volatile int mine = 0x1234;
    posix_spawn_file_actions_t fa;
    int pipefd[2];
    pid_t kid = 0;
    int status = 0;

    ok("a pipe for the spawned child", pipe(pipefd) == 0);
    ok("with something in it", write(pipefd[1], "inherited", 9) == 9);

    /*
     * The child's descriptors are arranged by the SPAWNER, in the
     * child, between the clone and the exec - which is precisely the
     * window in which it is running inside its parent's memory.
     */
    ok("file actions can be made",
       posix_spawn_file_actions_init(&fa) == 0);
    ok("descriptor 3 can be asked for",
       posix_spawn_file_actions_adddup2(&fa, pipefd[0], 3) == 0);

    ok("posix_spawn starts it",
       posix_spawn(&kid, CHILD, &fa, NULL, av, ev) == 0);
    ok("and gives back a process id", kid > 0);

    ok("it is waited for", waitpid(kid, &status, 0) == kid);
    ok("it exited", WIFEXITED(status));
    ok("with the status only that program produces",
       WEXITSTATUS(status) == 37);

    /*
     * AND THE PARENT'S MEMORY SURVIVED. The child ran inside it and
     * then replaced its own view of it with a different program; if
     * the kernel had freed the shared space at either moment, this
     * variable - and everything else here - would be gone.
     */
    ok("the parent's memory came back untouched", mine == 0x1234);
    ok("and the parent still works", getpid() > 0);

    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[0]);
    close(pipefd[1]);
}

int main(void)
{
    fprintf(stderr, "exec: checking processes from user mode\n");

    forking();
    execing();
    refusals();
    signalled();
    waiting();
    spawning();

    fprintf(stderr, "exec: %d of %d checks passed\n", pass, pass + fail);
    return fail ? 1 : 42;
}
