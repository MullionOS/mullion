/*
 * hellopoll.c - the acceptance check for milestone 12.18, from user mode.
 *
 * Every call goes through musl and the ordinary POSIX headers, so what
 * is tested is not "does poll.c work" but "does this kernel present
 * waiting the way a program compiled for Linux expects". It would
 * compile and pass on Linux unchanged, which is the only standard
 * worth holding this to: a readiness layer that is correct and subtly
 * not Linux's passes a kernel-side test and fails every real program.
 *
 * WHAT IS ACTUALLY HARD TO GET RIGHT here is not "does it report
 * ready". It is the three things around that:
 *
 *   - a timeout that expires must return 0 and must have WAITED,
 *     because returning 0 immediately looks identical in every other
 *     respect and is what a broken deadline does;
 *   - an end of stream must be reported as READABLE, or a program
 *     waiting for input hangs for ever on a pipe nobody will write to
 *     again;
 *   - a descriptor nobody owns must be POLLNVAL in poll and EBADF in
 *     select, because those are different answers to the same mistake.
 *
 * So the checks below measure elapsed time where a wait is claimed,
 * and every blocking case is reached from a state where the answer
 * could not have been known in advance.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>

static int pass, fail;

static void ok(const char *what, int cond)
{
    if (cond) { pass++; return; }
    fprintf(stderr, "poll: %s, FAILED (errno %d)\n", what, errno);
    fail++;
}

/* Milliseconds since boot, from the monotonic clock rather than the
   wall clock - the point of measuring an interval. */
static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */

static void pipes(void)
{
    struct pollfd p[2];
    int fd[2];
    char buf[32];
    long t0, dt;

    ok("a pipe can be made", pipe(fd) == 0);

    /* Nothing written yet: the read end is not ready and the write end
       is. Both halves matter - a poll that says everything is always
       ready passes any test that only looks for readiness. */
    p[0].fd = fd[0]; p[0].events = POLLIN;  p[0].revents = 0;
    p[1].fd = fd[1]; p[1].events = POLLOUT; p[1].revents = 0;

    ok("an empty pipe has exactly one ready end", poll(p, 2, 0) == 1);
    ok("and it is the writable one",
       p[0].revents == 0 && (p[1].revents & POLLOUT));

    /* A timeout that expires must actually spend the time. */
    p[0].fd = fd[0]; p[0].events = POLLIN; p[0].revents = 0;
    t0 = now_ms();
    ok("a wait for nothing times out", poll(p, 1, 120) == 0);
    dt = now_ms() - t0;
    ok("and it waited to do it", dt >= 100 && dt < 2000);

    /* Now there is something. */
    ok("the pipe takes a write", write(fd[1], "ready", 5) == 5);
    p[0].fd = fd[0]; p[0].events = POLLIN; p[0].revents = 0;
    ok("the read end becomes readable", poll(p, 1, 0) == 1);
    ok("and says so", p[0].revents & POLLIN);
    ok("and the bytes are there",
       read(fd[0], buf, sizeof(buf)) == 5 && memcmp(buf, "ready", 5) == 0);

    /*
     * The writer goes away. THE READ END MUST BECOME READABLE, not
     * merely hung up: the read that reports end of file is still a
     * read the program has to make, and a poll that reports POLLHUP
     * alone leaves a program that only asked for POLLIN waiting for
     * ever.
     */
    close(fd[1]);
    p[0].fd = fd[0]; p[0].events = POLLIN; p[0].revents = 0;
    ok("a closed writer makes the read end ready", poll(p, 1, 0) == 1);
    ok("with POLLIN so an ordinary reader is woken", p[0].revents & POLLIN);
    ok("and POLLHUP so it knows why", p[0].revents & POLLHUP);
    ok("and the read is end of file", read(fd[0], buf, sizeof(buf)) == 0);

    close(fd[0]);
}

static void negatives(void)
{
    struct pollfd p[3];
    fd_set rd;
    struct timeval tv;
    int fd[2];

    /* A descriptor nobody has. poll reports it per-entry and succeeds;
       select fails the whole call. Two different answers to the same
       mistake, and programs depend on both. */
    p[0].fd = 400; p[0].events = POLLIN; p[0].revents = 0;
    ok("polling a descriptor nobody has still returns", poll(p, 1, 0) == 1);
    ok("and marks it invalid", p[0].revents & POLLNVAL);

    FD_ZERO(&rd);
    FD_SET(40, &rd);
    tv.tv_sec = 0; tv.tv_usec = 0;
    ok("selecting on one is an error instead",
       select(41, &rd, NULL, NULL, &tv) < 0 && errno == EBADF);

    /*
     * A NEGATIVE DESCRIPTOR IS NOT AN ERROR. It is how a program keeps
     * the shape of its array while ignoring an entry, and treating it
     * as invalid breaks every event loop that has ever closed a
     * connection.
     */
    ok("a pipe for the mixed poll", pipe(fd) == 0);
    p[0].fd = -1;    p[0].events = POLLIN;  p[0].revents = 0;
    p[1].fd = fd[1]; p[1].events = POLLOUT; p[1].revents = 0;
    p[2].fd = -7;    p[2].events = POLLIN;  p[2].revents = 0;

    ok("a negative descriptor is skipped rather than refused",
       poll(p, 3, 0) == 1);
    ok("and its revents is cleared", p[0].revents == 0 && p[2].revents == 0);

    close(fd[0]);
    close(fd[1]);
}

static void selects(void)
{
    fd_set rd, wr;
    struct timeval tv;
    int fd[2];
    long t0, dt;

    ok("a pipe for select", pipe(fd) == 0);

    FD_ZERO(&rd); FD_ZERO(&wr);
    FD_SET(fd[0], &rd);
    FD_SET(fd[1], &wr);
    tv.tv_sec = 0; tv.tv_usec = 0;

    ok("select finds the writable end", select(fd[1] + 1, &rd, &wr, NULL,
                                               &tv) == 1);
    ok("and clears the bit it did not choose", !FD_ISSET(fd[0], &rd));
    ok("and sets the one it did", FD_ISSET(fd[1], &wr));

    /* A select that times out, measured. */
    FD_ZERO(&rd);
    FD_SET(fd[0], &rd);
    tv.tv_sec = 0; tv.tv_usec = 120000;
    t0 = now_ms();
    ok("select times out on an empty pipe",
       select(fd[0] + 1, &rd, NULL, NULL, &tv) == 0);
    dt = now_ms() - t0;
    ok("and waited for it", dt >= 100 && dt < 2000);

    write(fd[1], "x", 1);
    FD_ZERO(&rd);
    FD_SET(fd[0], &rd);
    tv.tv_sec = 0; tv.tv_usec = 0;
    ok("and finds the data once it is there",
       select(fd[0] + 1, &rd, NULL, NULL, &tv) == 1 && FD_ISSET(fd[0], &rd));

    close(fd[0]);
    close(fd[1]);
}

static void events(void)
{
    struct pollfd p;
    uint64_t v;
    int efd;
    long t0, dt;

    efd = eventfd(0, EFD_NONBLOCK);
    ok("an eventfd can be made", efd >= 0);
    if (efd < 0) return;

    /* Zero: not readable, but writable. */
    p.fd = efd; p.events = POLLIN | POLLOUT; p.revents = 0;
    ok("a zero eventfd is not readable", poll(&p, 1, 0) == 1
                                         && !(p.revents & POLLIN));
    ok("but is writable", p.revents & POLLOUT);
    ok("and reading it would block", read(efd, &v, 8) < 0
                                     && errno == EAGAIN);

    v = 6;
    ok("it takes a write", write(efd, &v, 8) == 8);
    v = 1;
    ok("and another", write(efd, &v, 8) == 8);

    p.fd = efd; p.events = POLLIN; p.revents = 0;
    ok("now it is readable", poll(&p, 1, 0) == 1 && (p.revents & POLLIN));

    /* The counter ACCUMULATES and a read takes all of it. That is the
       whole semantic and the reason an event loop can be woken twice
       and do one pass. */
    v = 0;
    ok("a read returns the sum", read(efd, &v, 8) == 8 && v == 7);
    ok("and leaves it empty", read(efd, &v, 8) < 0 && errno == EAGAIN);

    p.fd = efd; p.events = POLLIN; p.revents = 0;
    t0 = now_ms();
    ok("an emptied eventfd times out", poll(&p, 1, 120) == 0);
    dt = now_ms() - t0;
    ok("having waited", dt >= 100 && dt < 2000);

    ok("a short write is refused", write(efd, &v, 4) < 0);
    close(efd);
}

static void epolls(void)
{
    struct epoll_event ev, out[4];
    int ep, fd[2], efd, n;
    uint64_t v = 1;
    long t0, dt;

    ep = epoll_create1(0);
    ok("an epoll set can be made", ep >= 0);
    if (ep < 0) return;

    ok("a pipe for epoll", pipe(fd) == 0);
    efd = eventfd(0, EFD_NONBLOCK);

    ev.events = EPOLLIN;
    ev.data.u64 = 0x1234;
    ok("the read end can be added",
       epoll_ctl(ep, EPOLL_CTL_ADD, fd[0], &ev) == 0);
    ok("adding it twice is refused",
       epoll_ctl(ep, EPOLL_CTL_ADD, fd[0], &ev) < 0 && errno == EEXIST);

    ev.events = EPOLLIN;
    ev.data.u64 = 0x5678;
    ok("the eventfd can be added too",
       epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev) == 0);

    /* Nothing ready: a wait that expires, measured. */
    t0 = now_ms();
    ok("an idle set times out", epoll_wait(ep, out, 4, 120) == 0);
    dt = now_ms() - t0;
    ok("and waited", dt >= 100 && dt < 2000);

    /* One of the two becomes ready, and the RIGHT one has to come
       back - with the caller's own token, which is the only thing an
       event loop uses to know what happened. */
    write(efd, &v, 8);
    n = epoll_wait(ep, out, 4, 1000);
    ok("the ready one is reported", n == 1);
    ok("with the token that was registered", n == 1
                                             && out[0].data.u64 == 0x5678);
    ok("and the right event", n == 1 && (out[0].events & EPOLLIN));

    /* Both ready: two events, and the count is what says so. */
    write(fd[1], "z", 1);
    n = epoll_wait(ep, out, 4, 1000);
    ok("both ready descriptors come back at once", n == 2);

    ok("one can be removed",
       epoll_ctl(ep, EPOLL_CTL_DEL, efd, NULL) == 0);
    ok("removing it twice is refused",
       epoll_ctl(ep, EPOLL_CTL_DEL, efd, NULL) < 0 && errno == ENOENT);

    n = epoll_wait(ep, out, 4, 0);
    ok("and then only the other one is reported",
       n == 1 && out[0].data.u64 == 0x1234);

    ok("a descriptor nobody has cannot be added",
       epoll_ctl(ep, EPOLL_CTL_ADD, 400, &ev) < 0);
    ok("modifying one that was never added is refused",
       epoll_ctl(ep, EPOLL_CTL_MOD, efd, &ev) < 0 && errno == ENOENT);

    close(efd);
    close(fd[0]);
    close(fd[1]);
    close(ep);
}

/*
 * And the one that is the actual point of the milestone: a socket,
 * over loopback, where readiness is decided by a state machine and a
 * packet rather than by a counter in this kernel's own memory.
 */
static void sockets(void)
{
    struct sockaddr_in addr;
    struct pollfd p[2];
    int srv, cli, acc;
    char buf[32];
    long t0, dt;

    srv = socket(AF_INET, SOCK_STREAM, 0);
    cli = socket(AF_INET, SOCK_STREAM, 0);
    ok("two sockets for the poll check", srv >= 0 && cli >= 0);
    if (srv < 0 || cli < 0) return;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9411);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    ok("the listener binds", bind(srv, (struct sockaddr *)&addr,
                                 sizeof(addr)) == 0);
    ok("and listens", listen(srv, 4) == 0);

    /* Nothing has connected yet, so accept would block - and a
       listening socket that is not ready is what says so. */
    p[0].fd = srv; p[0].events = POLLIN; p[0].revents = 0;
    t0 = now_ms();
    ok("an idle listener is not readable", poll(p, 1, 120) == 0);
    dt = now_ms() - t0;
    ok("and waited to say so", dt >= 100 && dt < 2000);

    ok("a client connects", connect(cli, (struct sockaddr *)&addr,
                                    sizeof(addr)) == 0);

    /* A LISTENING SOCKET IS "READABLE" WHEN ACCEPT WOULD NOT BLOCK.
       There is nothing to read; it is the convention every program is
       written against. */
    p[0].fd = srv; p[0].events = POLLIN; p[0].revents = 0;
    ok("a pending connection makes the listener readable",
       poll(p, 1, 1000) == 1 && (p[0].revents & POLLIN));

    acc = accept(srv, NULL, NULL);
    ok("and accept does not block", acc >= 0);
    if (acc < 0) { close(cli); close(srv); return; }

    /* A connected socket with nothing on it: writable, not readable. */
    p[0].fd = acc; p[0].events = POLLIN;  p[0].revents = 0;
    p[1].fd = acc; p[1].events = POLLOUT; p[1].revents = 0;
    ok("a quiet connection is writable only", poll(p, 2, 0) == 1
                                              && (p[1].revents & POLLOUT));

    write(cli, "hello", 5);
    p[0].fd = acc; p[0].events = POLLIN; p[0].revents = 0;
    ok("data makes it readable", poll(p, 1, 2000) == 1
                                 && (p[0].revents & POLLIN));
    ok("and the data is right",
       read(acc, buf, sizeof(buf)) == 5 && memcmp(buf, "hello", 5) == 0);

    /* The peer closes: readable, and the read is end of file. */
    close(cli);
    p[0].fd = acc; p[0].events = POLLIN; p[0].revents = 0;
    ok("a closed peer makes it readable", poll(p, 1, 2000) == 1
                                          && (p[0].revents & POLLIN));
    ok("and the read is end of stream", read(acc, buf, sizeof(buf)) == 0);

    close(acc);
    close(srv);
}

int main(void)
{
    fprintf(stderr, "poll: checking the wait from user mode\n");

    pipes();
    negatives();
    selects();
    events();
    epolls();
    sockets();

    fprintf(stderr, "poll: %d of %d checks passed\n", pass, pass + fail);
    return fail ? 1 : 42;
}
