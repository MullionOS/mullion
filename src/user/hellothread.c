/*
 * hellothread.c - real threads, from musl's pthreads.
 *
 * Milestone 12.9's second half. Everything here goes through the kernel's
 * clone and futex: pthread_create is clone with a stack from mmap and a
 * thread pointer from CLONE_SETTLS, a mutex is a futex on a word in this
 * program's own memory, and pthread_join waits for the kernel to clear
 * the thread id and wake it - which is CLONE_CHILD_CLEARTID and is why
 * that flag is not optional.
 *
 * Written with nothing this kernel invented. It is the standard API, and
 * that is the test: a threading library written years before this
 * existed should not need to know it is running here.
 */

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define THREADS  4
#define ROUNDS   2000

static void say(const char *s)
{
    (void)!write(2, s, strlen(s));      /* unbuffered: see hellocpp.cc */
}

static void say_num(long v)
{
    char buf[24];
    int i = (int)sizeof(buf);

    buf[--i] = 0;
    if (!v) buf[--i] = '0';
    while (v > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    say(&buf[i]);
}

static int g_failed;
static int g_checked;

static void check(int ok, const char *what)
{
    g_checked++;
    if (ok) return;
    g_failed++;
    say("thr: ");
    say(what);
    say(" FAILED\n");
}

/* ------------------------------------------------------------------ */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static long g_guarded;
static long g_unguarded;

/*
 * Thread-local, which is the other half of what CLONE_SETTLS is for.
 * Each thread must see its own copy; one shared copy would mean the FS
 * base was not set per thread, and nothing else would look wrong.
 */
static __thread long t_local;
static long g_tls_seen[THREADS];
static int  g_tid_distinct[THREADS];

struct arg {
    int index;
};

static void *worker(void *p)
{
    struct arg *a = (struct arg *)p;
    int i;

    t_local = 1000 + a->index;
    g_tid_distinct[a->index] = 1;

    for (i = 0; i < ROUNDS; i++) {
        long seen;

        pthread_mutex_lock(&g_lock);
        seen = g_guarded;
        sched_yield();                  /* widen the window on purpose */
        g_guarded = seen + 1;
        pthread_mutex_unlock(&g_lock);

        /*
         * The same update without the lock. This is the control: if it
         * also comes out exact then the threads never overlapped and the
         * guarded result proves nothing about the mutex.
         */
        seen = g_unguarded;
        sched_yield();
        sched_yield();
        g_unguarded = seen + 1;
    }

    /* Read back after all that yielding: if the FS base were shared or
       restored wrongly by a context switch, this would have moved. */
    g_tls_seen[a->index] = t_local;
    return (void *)(long)(a->index + 1);
}

int main(void)
{
    pthread_t th[THREADS];
    struct arg args[THREADS];
    int i, ok;

    say("thr: hello from pthreads on Mullion\n");

    for (i = 0; i < THREADS; i++) {
        args[i].index = i;
        check(pthread_create(&th[i], NULL, worker, &args[i]) == 0,
              "pthread_create");
    }

    for (i = 0; i < THREADS; i++) {
        void *ret = NULL;

        check(pthread_join(th[i], &ret) == 0, "pthread_join");
        check((long)ret == i + 1, "thread return value");
    }

    /* Every increment under the lock must have landed. */
    check(g_guarded == (long)THREADS * ROUNDS, "mutex kept the count exact");

    /*
     * And the control must NOT have, or nothing was ever concurrent and
     * the guarded result proves nothing. Two yields rather than one,
     * because with a single yield the threads fell into step through the
     * mutex above and barely overlapped here - which is the same trap
     * the kernel's own mutex self-test fell into, for the same reason.
     */
    check(g_unguarded < (long)THREADS * ROUNDS,
          "threads actually interleaved");

    ok = 1;
    for (i = 0; i < THREADS; i++)
        if (g_tls_seen[i] != 1000 + i) ok = 0;
    check(ok, "each thread kept its own thread-local");

    say("thr: guarded ");
    say_num(g_guarded);
    say(" of ");
    say_num((long)THREADS * ROUNDS);
    say(", unguarded ");
    say_num(g_unguarded);
    say("\n");

    say("thr: ");
    say_num(g_checked - g_failed);
    say(" of ");
    say_num(g_checked);
    say(" checks passed\n");

    return g_failed ? g_failed : 42;
}
