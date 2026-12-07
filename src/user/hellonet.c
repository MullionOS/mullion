/*
 * hellonet.c - the acceptance check for milestone 12.17, from user mode.
 *
 * Every call goes through musl and the ordinary POSIX headers, so what
 * is tested is not "does sock.c work" but "does this kernel present
 * sockets the way a program compiled for Linux expects". It would
 * compile and pass on Linux unchanged.
 *
 * MOST OF IT RUNS OVER LOOPBACK, which is the point of having added
 * loopback at all: a listening socket needs somebody to connect to it,
 * and needing another machine would make this a demonstration rather
 * than a check. Over 127.0.0.1 both ends are here, so accept() is
 * tested on a machine with no network card at all.
 *
 * The one part that does reach outside is marked, reports rather than
 * fails, and follows the rule the DNS check set in 12.11: a machine with
 * no route to anywhere is not a broken kernel.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static int pass, fail;

static void ok(const char *what, int cond)
{
    if (cond) { pass++; return; }
    fprintf(stderr, "net: %s, FAILED (errno %d)\n", what, errno);
    fail++;
}

#define PORT 9317

static void loopback_stream(void)
{
    struct sockaddr_in addr, peer;
    socklen_t plen;
    int srv, cli, acc;
    char buf[64];

    srv = socket(AF_INET, SOCK_STREAM, 0);
    ok("a stream socket can be made", srv >= 0);
    if (srv < 0) return;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    ok("it can be bound to a port", bind(srv, (struct sockaddr *)&addr,
                                         sizeof(addr)) == 0);
    ok("and listened on", listen(srv, 4) == 0);

    /*
     * Connect before accept, in one thread. That works because a looped
     * packet is delivered before the send returns, so the whole
     * three-way handshake finishes inside connect() and the connection
     * is already sitting in the backlog.
     */
    cli = socket(AF_INET, SOCK_STREAM, 0);
    ok("a second socket can be made", cli >= 0);
    ok("it connects to the listener",
       connect(cli, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    plen = sizeof(peer);
    acc = accept(srv, (struct sockaddr *)&peer, &plen);
    ok("and the listener accepts it", acc >= 0);
    if (acc < 0) { close(cli); close(srv); return; }

    ok("the accepted address is the loopback address",
       peer.sin_family == AF_INET
       && ntohl(peer.sin_addr.s_addr) == INADDR_LOOPBACK);

    /* Client to server. */
    ok("the client can write", write(cli, "ping", 4) == 4);
    memset(buf, 0, sizeof(buf));
    ok("the server reads what was written",
       read(acc, buf, sizeof(buf)) == 4 && memcmp(buf, "ping", 4) == 0);

    /* And back, which is what proves it is a connection rather than a
       pipe that happened to work in one direction. */
    ok("the server can write", write(acc, "pong!", 5) == 5);
    memset(buf, 0, sizeof(buf));
    ok("the client reads the reply",
       read(cli, buf, sizeof(buf)) == 5 && memcmp(buf, "pong!", 5) == 0);

    /* Names. */
    {
        struct sockaddr_in me;
        socklen_t l = sizeof(me);

        ok("getsockname answers", getsockname(cli, (struct sockaddr *)&me,
                                              &l) == 0);
        ok("and the client's port is not the server's",
           ntohs(me.sin_port) != PORT && ntohs(me.sin_port) != 0);

        l = sizeof(me);
        ok("getpeername answers", getpeername(cli, (struct sockaddr *)&me,
                                              &l) == 0);
        ok("and names the port we connected to", ntohs(me.sin_port) == PORT);
    }

    /* A clean close is seen by the other end as end of file. */
    close(cli);
    memset(buf, 0, sizeof(buf));
    ok("closing one end ends the stream at the other",
       read(acc, buf, sizeof(buf)) == 0);

    close(acc);
    close(srv);
}

static void loopback_datagram(void)
{
    struct sockaddr_in addr, from;
    socklen_t flen;
    int a, b;
    char buf[64];

    a = socket(AF_INET, SOCK_DGRAM, 0);
    b = socket(AF_INET, SOCK_DGRAM, 0);
    ok("two datagram sockets can be made", a >= 0 && b >= 0);
    if (a < 0 || b < 0) return;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT + 1);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    ok("one of them can be bound",
       bind(a, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    ok("the other can send to it",
       sendto(b, "datagram", 8, 0, (struct sockaddr *)&addr,
              sizeof(addr)) == 8);

    memset(buf, 0, sizeof(buf));
    flen = sizeof(from);
    ok("and it arrives whole",
       recvfrom(a, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen) == 8
       && memcmp(buf, "datagram", 8) == 0);
    ok("with the sender's address on it",
       from.sin_family == AF_INET
       && ntohl(from.sin_addr.s_addr) == INADDR_LOOPBACK
       && ntohs(from.sin_port) != 0);

    /* A datagram longer than the buffer is truncated, not an error -
       which is what makes UDP UDP. */
    ok("a second datagram can be sent",
       sendto(b, "0123456789", 10, 0, (struct sockaddr *)&addr,
              sizeof(addr)) == 10);
    memset(buf, 0, sizeof(buf));
    ok("and a short read truncates it",
       recvfrom(a, buf, 4, 0, NULL, NULL) == 4
       && memcmp(buf, "0123", 4) == 0);

    close(a);
    close(b);
}

static void refusals(void)
{
    struct sockaddr_in addr;
    int s;

    ok("an address family nobody has is refused",
       socket(99, SOCK_STREAM, 0) < 0);
    ok("a socket type nobody has is refused",
       socket(AF_INET, 99, 0) < 0);

    ok("an operation on a descriptor that is not a socket is refused",
       listen(0, 1) < 0);

    s = socket(AF_INET, SOCK_STREAM, 0);
    ok("a socket can be made for the refusals", s >= 0);

    ok("reading an unconnected stream socket is refused",
       read(s, &addr, 1) < 0);
    ok("listening without binding is refused", listen(s, 1) < 0);
    ok("accepting on something not listening is refused",
       accept(s, NULL, NULL) < 0);

    /* Nothing is listening on this port, so the connection is refused
       rather than hanging - which is the reset the other end sends. */
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT + 99);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok("connecting where nothing listens is refused",
       connect(s, (struct sockaddr *)&addr, sizeof(addr)) < 0);

    close(s);
}

/*
 * And one that leaves the machine. This follows the rule the resolver
 * check set in 12.11: a machine with no route to anywhere is not a broken
 * kernel, so this reports rather than failing. What it proves when it
 * works is that the whole path - a socket, a real connect, a real TCP
 * handshake to somebody else's server - is the one a program would use.
 */
static void the_outside_world(void)
{
    struct addrinfo hints, *res = NULL;
    struct sockaddr_in addr;
    int s, n, total = 0, rc;
    char req[160], buf[512];

    /*
     * Through the RESOLVER, deliberately. A literal address would test
     * one socket; getaddrinfo tests musl's own resolver running on this
     * kernel's UDP sockets and reading the /etc/resolv.conf this kernel
     * wrote from its DHCP lease. That is the whole path a real program
     * takes, and it is where a missing piece shows up.
     *
     * If it fails, the kernel's own report names the system call that
     * was wanted - and that is worth more than this check passing.
     */
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    rc = getaddrinfo("example.com", "80", &hints, &res);
    if (rc != 0 || !res) {
        fprintf(stderr, "net: getaddrinfo said %d, outside check skipped\n",
                rc);
        return;
    }

    memcpy(&addr, res->ai_addr, sizeof(addr));
    freeaddrinfo(res);

    fprintf(stderr, "net: the resolver found %u.%u.%u.%u\n",
            (ntohl(addr.sin_addr.s_addr) >> 24) & 0xFF,
            (ntohl(addr.sin_addr.s_addr) >> 16) & 0xFF,
            (ntohl(addr.sin_addr.s_addr) >> 8) & 0xFF,
            ntohl(addr.sin_addr.s_addr) & 0xFF);

    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return;

    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "net: no route off the machine, skipped\n");
        close(s);
        return;
    }

    n = snprintf(req, sizeof(req),
                 "GET / HTTP/1.0\r\nHost: example.com\r\n"
                 "Connection: close\r\n\r\n");
    if (write(s, req, n) != n) { close(s); return; }

    while ((n = read(s, buf, sizeof(buf))) > 0) total += n;
    close(s);

    ok("a page comes back over a socket from the internet", total > 0);
    fprintf(stderr, "net: %d bytes through the socket interface\n", total);
}

int main(void)
{
    fprintf(stderr, "net: checking sockets from user mode\n");

    loopback_stream();
    loopback_datagram();
    refusals();
    the_outside_world();

    fprintf(stderr, "net: %d of %d checks passed\n", pass, pass + fail);
    return fail ? 1 : 42;
}
