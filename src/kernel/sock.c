/*
 * sock.c - BSD sockets over the protocols from 12.11.
 *
 * Mostly translation: a socket call arrives with addresses in network
 * order inside a sockaddr, and the stack underneath works in host order
 * with its own handles. The two interesting parts are that UDP needs a
 * receive queue the protocol layer does not provide, and that a
 * datagram socket is only bound to a port once somebody sends from it.
 */

#include "sock.h"
#include "poll.h"
#include "signal.h"
#include "net.h"
#include "thread.h"
#include "timer.h"
#include "serial.h"

#define SOCK_MAX      32
#define DGRAM_QUEUE    8
#define DGRAM_BYTES 1472        /* what fits in an ethernet frame */

struct dgram {
    uint32_t ip;
    uint16_t port;
    uint16_t len;
    uint8_t  data[DGRAM_BYTES];
};

struct sock {
    int      in_use;
    int      type;
    int      nonblock;

    int      tcp;                       /* a TCP handle, or -1 */
    int      listening;

    uint16_t local_port;
    int      bound;

    uint32_t peer_ip;
    uint16_t peer_port;
    int      connected;
    int      connecting;                /* a non-blocking connect */
    int      error;                     /* what SO_ERROR answers */

    /*
     * UDP has no per-socket buffering underneath: udp_bind hands a
     * datagram to a callback in interrupt context and that is all. So
     * the queue is here, and it drops the oldest rather than the newest
     * when it fills - which is what every stack does and is why UDP is
     * allowed to lose things.
     */
    struct dgram q[DGRAM_QUEUE];
    int      qhead, qtail;
};

static struct sock g_socks[SOCK_MAX];
static uint16_t    g_next_port = 32768;

void sock_boot(void)
{
    int i;

    for (i = 0; i < SOCK_MAX; i++) g_socks[i].in_use = 0;
}

/*
 * Fill in an address - ALL SIXTEEN BYTES OF IT.
 *
 * sin_zero is eight bytes of padding that nothing is supposed to read,
 * and programs read it anyway: they compare whole sockaddrs with
 * memcmp. musl's resolver is one of them - it checks that a reply came
 * from the server it asked and discards anything else - so leaving the
 * padding as whatever happened to be on the kernel stack makes every
 * DNS answer look like it came from a stranger. getaddrinfo then fails
 * with EAI_AGAIN having received a perfectly good reply.
 *
 * It is also an information leak in the other direction: those bytes
 * are kernel stack, and they were being copied into user memory.
 */
static void addr_fill(struct sockaddr_in *sa, uint32_t ip, uint16_t port)
{
    int i;

    for (i = 0; i < (int)sizeof(*sa); i++) ((uint8_t *)sa)[i] = 0;
    sa->sin_family = AF_INET;
    sa->sin_port   = hton16(port);
    sa->sin_addr   = hton32(ip);
}

static struct sock *get(int s)
{
    if (s < 0 || s >= SOCK_MAX || !g_socks[s].in_use) return NULL;
    return &g_socks[s];
}

static void queue_to(struct sock *k, uint32_t ip, uint16_t port,
                     const uint8_t *data, uint32_t len)
{
    struct dgram *d;
    int next = (k->qhead + 1) % DGRAM_QUEUE;
    uint32_t i;

    /* Full: drop the oldest. A datagram socket is allowed to lose
       things and a reader that has fallen behind wants the new ones. */
    if (next == k->qtail) k->qtail = (k->qtail + 1) % DGRAM_QUEUE;

    d = &k->q[k->qhead];
    d->ip = ip;
    d->port = port;
    d->len = (uint16_t)(len > DGRAM_BYTES ? DGRAM_BYTES : len);
    for (i = 0; i < d->len; i++) d->data[i] = data[i];

    k->qhead = next;
}

static void udp_handler(uint32_t src_ip, uint16_t src_port,
                        const uint8_t *data, uint32_t len)
{
    int i;

    /*
     * Which socket? The UDP layer dispatches by destination port and
     * does not pass it on, so every bound datagram socket is asked
     * whether this could be for it. With a handful of sockets that is
     * a loop; with thousands it would want the port in the callback.
     */
    for (i = 0; i < SOCK_MAX; i++) {
        struct sock *k = &g_socks[i];

        if (!k->in_use || k->type != SOCK_DGRAM || !k->bound) continue;

        /* A connected datagram socket only accepts its peer, which is
           what connect() on UDP means and what a resolver relies on. */
        if (k->connected &&
            (k->peer_ip != src_ip || k->peer_port != src_port)) continue;

        queue_to(k, src_ip, src_port, data, len);
        poll_wake();            /* somebody may be waiting for exactly
                                   this, and we are in an interrupt */
        return;
    }
}

/* ------------------------------------------------------------------ */

static uint16_t pick_port(void)
{
    int tries;

    for (tries = 0; tries < 4096; tries++) {
        uint16_t port = g_next_port++;
        int i, taken = 0;

        if (g_next_port < 32768) g_next_port = 32768;

        for (i = 0; i < SOCK_MAX; i++)
            if (g_socks[i].in_use && g_socks[i].bound &&
                g_socks[i].local_port == port) taken = 1;

        if (!taken) return port;
    }

    return 0;
}

int64_t sock_create(int domain, int type, int protocol)
{
    int flags = type & (SOCK_NONBLOCK | SOCK_CLOEXEC);
    int i;

    type &= ~(SOCK_NONBLOCK | SOCK_CLOEXEC);

    if (domain != AF_INET) return -97;          /* EAFNOSUPPORT */
    if (type != SOCK_STREAM && type != SOCK_DGRAM) return -93;  /* EPROTO.. */
    if (protocol && protocol != IPPROTO_TCP && protocol != IPPROTO_UDP)
        return -93;

    for (i = 0; i < SOCK_MAX; i++)
        if (!g_socks[i].in_use) {
            struct sock *k = &g_socks[i];
            int j;

            for (j = 0; j < (int)sizeof(*k); j++) ((uint8_t *)k)[j] = 0;
            k->in_use = 1;
            k->type = type;
            k->tcp = -1;
            k->nonblock = (flags & SOCK_NONBLOCK) ? 1 : 0;
            return i;
        }

    return -23;                                 /* ENFILE */
}

void sock_destroy(int s)
{
    struct sock *k = get(s);

    if (!k) return;

    if (k->tcp >= 0) tcp_close(k->tcp);
    if (k->type == SOCK_DGRAM && k->bound) udp_unbind(k->local_port);

    k->in_use = 0;
}

int64_t sock_bind(int s, const struct sockaddr_in *sa)
{
    struct sock *k = get(s);
    uint16_t port;

    if (!k) return -9;
    if (sa->sin_family != AF_INET) return -97;
    if (k->bound) return -22;

    port = ntoh16(sa->sin_port);
    if (!port) port = pick_port();
    if (!port) return -98;                      /* EADDRINUSE */

    if (k->type == SOCK_DGRAM) {
        if (udp_bind(port, udp_handler) != 0) return -98;
    }

    k->local_port = port;
    k->bound = 1;
    return 0;
}

int64_t sock_listen(int s, int backlog)
{
    struct sock *k = get(s);
    int h;

    if (!k) return -9;
    if (k->type != SOCK_STREAM) return -95;     /* EOPNOTSUPP */
    if (!k->bound) return -22;                  /* bind first */
    if (k->listening) return 0;

    h = tcp_listen(k->local_port, backlog);
    if (h < 0) return -98;

    k->tcp = h;
    k->listening = 1;
    return 0;
}

int64_t sock_accept(int s, struct sockaddr_in *from)
{
    struct sock *k = get(s);
    uint32_t ip = 0;
    uint16_t port = 0;
    int h, ns, i;

    if (!k) return -9;
    if (!k->listening) return -22;

    h = tcp_accept(k->tcp, &ip, &port, k->nonblock ? 0 : 20000);
    if (h < 0) return k->nonblock ? -11 : -110; /* EAGAIN / ETIMEDOUT */

    ns = -1;
    for (i = 0; i < SOCK_MAX; i++)
        if (!g_socks[i].in_use) { ns = i; break; }

    if (ns < 0) { tcp_close(h); return -23; }

    {
        struct sock *c = &g_socks[ns];
        int j;

        for (j = 0; j < (int)sizeof(*c); j++) ((uint8_t *)c)[j] = 0;
        c->in_use = 1;
        c->type = SOCK_STREAM;
        c->tcp = h;
        c->local_port = k->local_port;
        c->bound = 1;
        c->peer_ip = ip;
        c->peer_port = port;
        c->connected = 1;
    }

    if (from) addr_fill(from, ip, port);

    return ns;
}

int64_t sock_connect(int s, const struct sockaddr_in *sa)
{
    struct sock *k = get(s);
    uint32_t ip;
    uint16_t port;

    if (!k) return -9;
    if (sa->sin_family != AF_INET) return -97;

    ip = ntoh32(sa->sin_addr);
    port = ntoh16(sa->sin_port);

    if (k->type == SOCK_DGRAM) {
        /*
         * Connecting a datagram socket does not send anything. It only
         * records where sends go and which sender receives are accepted
         * from - which is exactly what a resolver wants and why musl
         * uses it.
         */
        if (!k->bound) {
            struct sockaddr_in any;
            int i;

            for (i = 0; i < (int)sizeof(any); i++) ((uint8_t *)&any)[i] = 0;
            any.sin_family = AF_INET;
            if (sock_bind(s, &any) != 0) return -98;
        }
        k->peer_ip = ip;
        k->peer_port = port;
        k->connected = 1;
        return 0;
    }

    if (k->connected) return -106;              /* EISCONN */
    if (k->connecting) return -114;             /* EALREADY */

    /*
     * **A NON-BLOCKING CONNECT RETURNS AT ONCE**, which it did not until
     * December 2026: it waited a millisecond and gave up, so one to any
     * machine but this one always failed. The SYN goes, EINPROGRESS comes
     * back, and sock_poll finishes it - POLLOUT when it is made, and
     * SO_ERROR says whether it was.
     */
    if (k->nonblock) {
        k->tcp = tcp_connect_begin(ip, port);
        if (k->tcp < 0) return -111;
        k->peer_ip = ip;
        k->peer_port = port;
        k->connecting = 1;
        k->error = 0;
        k->local_port = (uint16_t)tcp_local_port(k->tcp);
        k->bound = 1;
        return -115;                            /* EINPROGRESS */
    }

    k->tcp = tcp_connect(ip, port, 15000);
    if (k->tcp < 0) return -111;                /* ECONNREFUSED */

    k->peer_ip = ip;
    k->peer_port = port;
    k->connected = 1;
    k->local_port = (uint16_t)tcp_local_port(k->tcp);
    k->bound = 1;
    return 0;
}

int64_t sock_send(int s, const void *buf, uint64_t len, int flags,
                  const struct sockaddr_in *to)
{
    struct sock *k = get(s);

    (void)flags;
    if (!k) return -9;

    if (k->type == SOCK_STREAM) {
        if (k->connecting) sock_poll(s);
        if (k->connecting) return -11;          /* EAGAIN, still connecting */
        if (!k->connected || k->tcp < 0) return -107;   /* ENOTCONN */
        return tcp_send(k->tcp, buf, (uint32_t)len, 10000);
    }

    {
        uint32_t ip;
        uint16_t port;

        if (to && to->sin_family == AF_INET) {
            ip = ntoh32(to->sin_addr);
            port = ntoh16(to->sin_port);
        } else if (k->connected) {
            ip = k->peer_ip;
            port = k->peer_port;
        } else {
            return -89;                         /* EDESTADDRREQ */
        }

        /* A datagram socket gets a port the first time it sends, which
           is what makes a reply able to find it. */
        if (!k->bound) {
            struct sockaddr_in any;
            int i;

            for (i = 0; i < (int)sizeof(any); i++) ((uint8_t *)&any)[i] = 0;
            any.sin_family = AF_INET;
            if (sock_bind(s, &any) != 0) return -98;
        }

        if (len > DGRAM_BYTES) return -90;      /* EMSGSIZE */
        if (udp_send(ip, port, k->local_port, buf, (uint32_t)len) != 0)
            return -101;                        /* ENETUNREACH */

        return (int64_t)len;
    }
}

int64_t sock_recv(int s, void *buf, uint64_t len, int flags,
                  struct sockaddr_in *from)
{
    struct sock *k = get(s);
    uint8_t *out = (uint8_t *)buf;

    (void)flags;
    if (!k) return -9;

    if (k->type == SOCK_STREAM) {
        int r;

        if (k->connecting) sock_poll(s);
        if (k->connecting) return -11;          /* EAGAIN, still connecting */
        if (!k->connected || k->tcp < 0) return -107;
        r = tcp_recv(k->tcp, buf, (uint32_t)len, k->nonblock ? 0 : 15000);
        /* tcp.c's own codes are not errnos: -3 is "nothing yet" and -2 a
           connection that has gone */
        return r >= 0 ? r : r == -3 ? -11 : r == -2 ? -104 : -9;
    }

    {
        DWORD deadline = timer_ms() + (k->nonblock ? 0 : 5000);

        while (k->qhead == k->qtail) {
            if (k->nonblock) return -11;
            if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
            if ((int32_t)(timer_ms() - deadline) >= 0) return -11;

            /* A wait rather than a sleep, now that 12.18 has one: a
               datagram arriving wakes this, and so does a signal. */
            poll_block(timer_ms() + 50);
        }

        {
            struct dgram *d = &k->q[k->qtail];
            uint32_t n = d->len, i;

            if (n > len) n = (uint32_t)len;     /* the rest is discarded,
                                                   which is what a
                                                   datagram does */
            for (i = 0; i < n; i++) out[i] = d->data[i];

            if (from) addr_fill(from, d->ip, d->port);

            k->qtail = (k->qtail + 1) % DGRAM_QUEUE;
            return (int64_t)n;
        }
    }
}

/*
 * Readiness. A stream socket defers to the state machine underneath;
 * a datagram socket is its own queue and nothing else, because UDP has
 * no state to be in.
 */
int64_t sock_poll(int s)
{
    struct sock *k = get(s);

    if (!k) return POLLNVAL;

    if (k->type == SOCK_STREAM) {
        /*
         * A stream socket with no TCB has not been connected or has
         * been shut down. Neither is an error and neither will ever
         * become ready, so say so rather than leave a poller waiting:
         * an unconnected socket reports nothing, a closed one reports
         * the hangup.
         */
        if (k->connecting) {
            int r = tcp_connect_state(k->tcp);

            if (r == 0) return 0;
            k->connecting = 0;
            if (r < 0) {
                k->tcp = -1;
                k->error = 111;                 /* ECONNREFUSED */
                return POLLOUT | POLLERR | POLLHUP;
            }
            k->connected = 1;
        }
        if (k->tcp < 0) return k->connected ? (POLLIN | POLLHUP) : 0;
        return tcp_poll(k->tcp);
    }

    {
        int r = POLLOUT;        /* a datagram socket is always writable:
                                   there is no queue to fill up */

        if (k->qhead != k->qtail) r |= POLLIN;
        return r;
    }
}

void sock_set_nonblock(int s, int on)
{
    struct sock *k = get(s);

    if (k) k->nonblock = on ? 1 : 0;
}

int64_t sock_pending(int s)
{
    struct sock *k = get(s);

    if (!k) return -9;
    if (k->type == SOCK_STREAM) return k->tcp >= 0 ? tcp_pending(k->tcp) : 0;
    return k->qhead != k->qtail ? k->q[k->qtail].len : 0;
}

int64_t sock_shutdown(int s, int how)
{
    struct sock *k = get(s);

    if (!k) return -9;
    if (k->type != SOCK_STREAM || k->tcp < 0) return -107;

    /*
     * Only the whole thing, and only in the direction that matters: our
     * TCP sends a FIN and stops. A half-close that keeps reading is
     * what SHUT_WR means and is what this does for every `how`, which
     * is more than SHUT_RD asked for and less than nothing.
     */
    (void)how;
    tcp_close(k->tcp);
    k->tcp = -1;
    k->connected = 0;
    return 0;
}

int64_t sock_name(int s, struct sockaddr_in *out, int peer)
{
    struct sock *k = get(s);

    if (!k) return -9;

    if (peer) {
        if (!k->connected) return -107;
        addr_fill(out, k->peer_ip, k->peer_port);
    } else {
        addr_fill(out, net_ip(), k->local_port);
    }

    return 0;
}

int64_t sock_setopt(int s, int level, int opt, const void *val, uint32_t len)
{
    struct sock *k = get(s);

    (void)level; (void)opt; (void)val; (void)len;

    /*
     * Accepted and ignored, which is the right answer for almost all of
     * them: SO_REUSEADDR, buffer sizes and the Nagle switch are hints
     * about behaviour this stack does not have to offer. Refusing would
     * stop programs that only set them out of habit.
     */
    return k ? 0 : -9;
}

int64_t sock_getopt(int s, int level, int opt, void *val, uint32_t *len)
{
    struct sock *k = get(s);

    if (!k) return -9;
    if (!val || !len || *len < 4) return -22;

    /* SO_ERROR is the one that has to be answered truthfully, because a
       non-blocking connect is finished by asking it. */
    if (level == SOL_SOCKET && opt == SO_ERROR) {
        sock_poll(s);                           /* a connect finishes here */
        *(int *)val = k->error;
        k->error = 0;
    } else {
        *(int *)val = 0;
    }
    *len = 4;
    return 0;
}
