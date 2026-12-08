/*
 * winsock.c - WINSOCK: Windows Sockets 1.1 for 16-bit programs.
 *
 * The backlog put it second among the Win16 categories Office does not
 * cover: Netscape, Trumpet's tools, Eudora and every other 16-bit
 * Internet program of the era called WINSOCK.DLL, which a TCP/IP vendor
 * supplied. Here the vendor is the kernel - a module of this project's
 * own, on WLAN's terms, over the sockets sock.c already gives POSIX
 * programs - and the interface is the specification's, ordinal for
 * ordinal, read out of Open Watcom's winsock.lib.
 *
 * **A WIN16 TASK MAY NEVER WAIT IN THE KERNEL.** Tasks hand the
 * processor to each other at GetMessage and its relatives, so a task
 * asleep in a socket call freezes every other program on the screen.
 * Every kernel socket here is non-blocking, and a call a program made
 * blocking is a non-blocking attempt and a message pump round it - which
 * is exactly what Winsock 1.1's own default blocking hook was: a
 * PeekMessage loop. While it pumps, WSAIsBlocking is TRUE, another
 * blocking call is WSAEINPROGRESS, and WSACancelBlockingCall ends it
 * with WSAEINTR. A program's own blocking hook is accepted and handed
 * back, and the default one is what runs.
 *
 * **WSAAsyncSelect** is answered from the message loop (winsock_tick):
 * each registered socket is asked its state and a message posted once
 * per condition, re-armed by the call that consumes it - FD_READ by a
 * recv, FD_ACCEPT by an accept - which is the specification's rule.
 *
 * **The database** is small and honest: gethostbyname asks DNS (dns.c),
 * localhost and dotted quads are answered directly, gethostbyaddr does
 * no reverse lookup, the services and protocols are a short table of the
 * well-known ones, and an asynchronous lookup is done at once and posted.
 * What it hands back lives in a block of the task's own memory, as the
 * specification says - valid until the task's next call of the kind.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "winsock16.h"
#include "sock.h"
#include "net.h"
#include "poll.h"
#include "user.h"
#include "window.h"
#include "task.h"
#include "win16seg.h"
#include "ldt.h"
#include "win16kernel.h"
#include "serial.h"
#include "timer.h"
#include "thread.h"

#define WSK_MAX         64
#define INVALID_SOCKET  0xFFFF
#define SOCKET_ERROR    (-1)

#define WSAEINTR        10004
#define WSAEFAULT       10014
#define WSAEINVAL       10022
#define WSAEMFILE       10024
#define WSAEWOULDBLOCK  10035
#define WSAEINPROGRESS  10036
#define WSAEALREADY     10037
#define WSAENOTSOCK     10038
#define WSAEDESTADDRREQ 10039
#define WSAEMSGSIZE     10040
#define WSAEPROTONOSUPPORT 10043
#define WSAESOCKTNOSUPPORT 10044
#define WSAEOPNOTSUPP   10045
#define WSAEAFNOSUPPORT 10047
#define WSAEADDRINUSE   10048
#define WSAENETUNREACH  10051
#define WSAECONNRESET   10054
#define WSAENOBUFS      10055
#define WSAEISCONN      10056
#define WSAENOTCONN     10057
#define WSAETIMEDOUT    10060
#define WSAECONNREFUSED 10061
#define WSAVERNOTSUPPORTED 10092
#define WSANOTINITIALISED  10093
#define WSAHOST_NOT_FOUND  11001
#define WSANO_DATA      11004

#define FD_READ     0x01
#define FD_WRITE    0x02
#define FD_OOB      0x04
#define FD_ACCEPT   0x08
#define FD_CONNECT  0x10
#define FD_CLOSE    0x20

#define FIONREAD    0x4004667FUL
#define FIONBIO     0x8004667EUL
#define SIOCATMARK  0x40047307UL

#define W_SOL_SOCKET 0xFFFF
#define W_SO_ERROR   0x1007
#define W_SO_TYPE    0x1008

struct wsk {
    int      used;
    int      task;
    int      s;                 /* sock.c's */
    int      type;              /* SOCK_STREAM or SOCK_DGRAM */
    int      nonblock;          /* the program asked, FIONBIO or async */
    int      listening;
    int      connecting;        /* a connect not yet reported */
    WORD     hwnd, msg;         /* WSAAsyncSelect */
    int      events, armed;
};

struct wtask {
    int      started;
    int      err;
    int      blocking, cancel;
    DWORD    hook;
    WORD     scratch;           /* a block of the task's own, for answers */
};

static struct wsk   g_wsk[WSK_MAX + 1];     /* SOCKET n is g_wsk[n] */
static struct wtask g_wt[TASK_MAX];
static WORD         g_async_next = 1;

/* ------------------------------------------------------------------ */
/* Small things                                                        */

static struct wtask *me(void)
{
    int t = task_cur();

    return &g_wt[t >= 0 && t < TASK_MAX ? t : 0];
}

static int fail(int e)
{
    me()->err = e;
    return SOCKET_ERROR;
}

static int wsa_of(int64_t neg)
{
    switch ((int)-neg) {
    case 11:  return WSAEWOULDBLOCK;
    case 115: return WSAEWOULDBLOCK;    /* Winsock 1.1's for a connect */
    case 114: return WSAEALREADY;
    case 9:   return WSAENOTSOCK;
    case 22:  return WSAEINVAL;
    case 98:  return WSAEADDRINUSE;
    case 111: return WSAECONNREFUSED;
    case 107: return WSAENOTCONN;
    case 106: return WSAEISCONN;
    case 110: return WSAETIMEDOUT;
    case 90:  return WSAEMSGSIZE;
    case 101: return WSAENETUNREACH;
    case 97:  return WSAEAFNOSUPPORT;
    case 93:  return WSAEPROTONOSUPPORT;
    case 95:  return WSAEOPNOTSUPP;
    case 89:  return WSAEDESTADDRREQ;
    case 23:  return WSAEMFILE;
    case 104: return WSAECONNRESET;
    default:  return WSAEINVAL;
    }
}

/* A flat pointer to `need` bytes behind a far pointer, or 0. */
static uint8_t *far_at(DWORD fp, uint32_t need)
{
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t lim;

    if (!fp) return 0;
    lim = ldt_limit(sel);
    if (off > lim || lim - off + 1 < need) return 0;
    return (uint8_t *)w16_ptr(fp);
}

static int far_str(DWORD fp, char *out, int max)
{
    const char *s = (const char *)far_at(fp, 1);
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t room;
    int i;

    if (!s) return 0;
    room = ldt_limit(sel) - off + 1;
    for (i = 0; i < max - 1 && (uint32_t)i < room && s[i]; i++) out[i] = s[i];
    out[i] = 0;
    return 1;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static struct wsk *get(WORD s)
{
    if (s < 1 || s > WSK_MAX || !g_wsk[s].used) return 0;
    return &g_wsk[s];
}

static int bad_socket(void) { return fail(WSAENOTSOCK); }

/* A sockaddr of the caller's into the kernel's form, which is the same
   sixteen bytes. */
static int addr_in(DWORD fp, int len, struct sockaddr_in *sa)
{
    uint8_t *p = far_at(fp, 16);
    int i;

    if (!p || len < 16) return -1;
    for (i = 0; i < 16; i++) ((uint8_t *)sa)[i] = p[i];
    return 0;
}

static int addr_out(const struct sockaddr_in *sa, DWORD fp, DWORD lenfp)
{
    uint8_t *p, *l;
    int i;

    if (!fp) return 0;
    l = far_at(lenfp, 2);
    if (!l || (int16_t)get16(l) < 16 || !(p = far_at(fp, 16))) return -1;
    for (i = 0; i < 16; i++) p[i] = ((const uint8_t *)sa)[i];
    put16(l, 16);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Waiting, the way the default blocking hook waited                   */

/*
 * One turn of the default blocking hook: a message dispatched, or the
 * processor handed to whoever wants it. A WM_QUIT is put back for the
 * program's own loop - swallowing it would leave a program that can
 * never be closed - and from then on the wait only sleeps, because
 * PeekMessage would hand the same quit back every time. The call goes
 * on to finish: a program asked to quit still gets its answer.
 */
static int g_quit_seen;

static int pump(void)
{
    MSG m;

    if (!g_quit_seen && PeekMessage(&m, 0, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            g_quit_seen = 1;
            return 0;
        }
        TranslateMessage(&m);
        DispatchMessage(&m);
    } else {
        thread_sleep(2);
    }
    return 0;
}

/* Wait until sock_poll says one of `want`, for at most `ms` (0 for ever).
   1 ready, 0 timed out, -1 cancelled (the error is set). */
static int wait_for(struct wsk *w, int want, DWORD ms)
{
    struct wtask *t = me();
    DWORD deadline = timer_ms() + ms;
    int r = 1;

    t->blocking = 1;
    t->cancel = 0;
    g_quit_seen = 0;
    for (;;) {
        if (sock_poll(w->s) & want) break;
        if (ms && (int32_t)(timer_ms() - deadline) >= 0) { r = 0; break; }
        if (pump() < 0 || t->cancel || !w->used) {
            t->err = WSAEINTR;
            r = -1;
            break;
        }
    }
    t->blocking = 0;
    return r;
}

static int begin_blocking(void)
{
    if (me()->blocking) return fail(WSAEINPROGRESS);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Startup                                                             */

int W16WskStartup(WORD version, DWORD data)
{
    static const char desc[] = "Mullion Windows Sockets 1.1";
    static const char status[] = "Running";
    uint8_t *d = far_at(data, 398);
    WORD v = (version & 0xFF) == 0 ? 0 : (version & 0xFF) > 1 ? 0x0101
           : (version >> 8) >= 1 ? 0x0101 : version;
    int i;

    if (!v) return WSAVERNOTSUPPORTED;
    if (d) {
        for (i = 0; i < 398; i++) d[i] = 0;
        put16(d, v);
        put16(d + 2, 0x0101);
        for (i = 0; desc[i]; i++) d[4 + i] = (uint8_t)desc[i];
        for (i = 0; status[i]; i++) d[261 + i] = (uint8_t)status[i];
        put16(d + 390, WSK_MAX);
        put16(d + 392, 1472);
    }
    me()->started++;
    kprintf("winsock: WSAStartup(%x) by task %d\n", (unsigned)version, task_cur());
    return 0;
}

static void close_one(int i)
{
    sock_destroy(g_wsk[i].s);
    g_wsk[i].used = 0;
}

int W16WskCleanup(void)
{
    struct wtask *t = me();
    int i, task = task_cur();

    if (!t->started) return fail(WSANOTINITIALISED);
    if (--t->started) return 0;
    for (i = 1; i <= WSK_MAX; i++)
        if (g_wsk[i].used && g_wsk[i].task == task) close_one(i);
    return 0;
}

void winsock_task_ended(int task)
{
    int i, n = 0;

    for (i = 1; i <= WSK_MAX; i++)
        if (g_wsk[i].used && g_wsk[i].task == task) { close_one(i); n++; }
    if (task >= 0 && task < TASK_MAX) {
        struct wtask *t = &g_wt[task];
        int k;

        for (k = 0; k < (int)sizeof *t; k++) ((uint8_t *)t)[k] = 0;
    }
    if (n) kprintf("winsock: %d sockets closed, left open by a task that "
                   "ended\n", n);
}

int  W16WskGetLastError(void) { return me()->err; }
void W16WskSetLastError(int e) { me()->err = e; }
BOOL W16WskIsBlocking(void) { return me()->blocking ? TRUE : FALSE; }

int W16WskCancelBlockingCall(void)
{
    struct wtask *t = me();

    if (!t->blocking) return fail(WSAEINVAL);
    t->cancel = 1;
    return 0;
}

DWORD W16WskSetBlockingHook(DWORD proc)
{
    struct wtask *t = me();
    DWORD old = t->hook;

    t->hook = proc;
    return old;
}

int W16WskUnhookBlockingHook(void)
{
    me()->hook = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Sockets                                                             */

WORD W16WskSocket(int af, int type, int protocol)
{
    int i, s;

    if (!me()->started) { fail(WSANOTINITIALISED); return INVALID_SOCKET; }
    if (af != AF_INET) { fail(WSAEAFNOSUPPORT); return INVALID_SOCKET; }
    if (type != SOCK_STREAM && type != SOCK_DGRAM) {
        fail(WSAESOCKTNOSUPPORT);
        return INVALID_SOCKET;
    }
    for (i = 1; i <= WSK_MAX; i++) if (!g_wsk[i].used) break;
    if (i > WSK_MAX) { fail(WSAEMFILE); return INVALID_SOCKET; }
    s = (int)sock_create(AF_INET, type | SOCK_NONBLOCK, protocol);
    if (s < 0) { fail(wsa_of(s)); return INVALID_SOCKET; }
    {
        struct wsk *w = &g_wsk[i];
        int k;

        for (k = 0; k < (int)sizeof *w; k++) ((uint8_t *)w)[k] = 0;
        w->used = 1;
        w->task = task_cur();
        w->s = s;
        w->type = type;
    }
    return (WORD)i;
}

int W16WskCloseSocket(WORD s)
{
    if (!get(s)) return bad_socket();
    close_one(s);
    return 0;
}

int W16WskBind(WORD s, DWORD addr, int len)
{
    struct wsk *w = get(s);
    struct sockaddr_in sa;
    int64_t r;

    if (!w) return bad_socket();
    if (addr_in(addr, len, &sa) != 0) return fail(WSAEFAULT);
    r = sock_bind(w->s, &sa);
    return r < 0 ? fail(wsa_of(r)) : 0;
}

int W16WskListen(WORD s, int backlog)
{
    struct wsk *w = get(s);
    int64_t r;

    if (!w) return bad_socket();
    r = sock_listen(w->s, backlog > 0 ? backlog : 1);
    if (r < 0) return fail(wsa_of(r));
    w->listening = 1;
    w->armed |= FD_ACCEPT;
    return 0;
}

WORD W16WskAccept(WORD s, DWORD addr, DWORD addrlen)
{
    struct wsk *w = get(s), *n;
    struct sockaddr_in sa;
    int64_t r;
    int i, k;

    if (!w) { bad_socket(); return INVALID_SOCKET; }
    if (!w->listening) { fail(WSAEINVAL); return INVALID_SOCKET; }
    for (i = 1; i <= WSK_MAX; i++) if (!g_wsk[i].used) break;
    if (i > WSK_MAX) { fail(WSAEMFILE); return INVALID_SOCKET; }
    for (;;) {
        r = sock_accept(w->s, &sa);
        if (r != -11 || w->nonblock) break;
        if (begin_blocking() || wait_for(w, POLLIN, 0) <= 0)
            return INVALID_SOCKET;
    }
    w->armed |= FD_ACCEPT;
    if (r < 0) { fail(wsa_of(r)); return INVALID_SOCKET; }
    n = &g_wsk[i];
    for (k = 0; k < (int)sizeof *n; k++) ((uint8_t *)n)[k] = 0;
    n->used = 1;
    n->task = task_cur();
    n->s = (int)r;
    /* the kernel's half is never allowed to wait: see the top of the file */
    sock_set_nonblock(n->s, 1);
    n->type = SOCK_STREAM;
    /* the listening socket's properties, async selection included */
    n->nonblock = w->nonblock;
    n->hwnd = w->hwnd;
    n->msg = w->msg;
    n->events = w->events;
    n->armed = w->events & (FD_READ | FD_WRITE | FD_CLOSE);
    if (addr_out(&sa, addr, addrlen) != 0) {
        close_one(i);
        fail(WSAEFAULT);
        return INVALID_SOCKET;
    }
    return (WORD)i;
}

int W16WskConnect(WORD s, DWORD addr, int len)
{
    struct wsk *w = get(s);
    struct sockaddr_in sa;
    int64_t r;
    int e = 0;
    uint32_t elen = sizeof e;

    if (!w) return bad_socket();
    if (addr_in(addr, len, &sa) != 0) return fail(WSAEFAULT);
    r = sock_connect(w->s, &sa);
    if (r == 0) {
        w->armed |= FD_CONNECT | FD_WRITE | FD_READ | FD_CLOSE;
        w->connecting = w->type == SOCK_STREAM;
        return 0;
    }
    if (r != -115) return fail(wsa_of(r));
    w->connecting = 1;
    w->armed |= FD_CONNECT | FD_WRITE | FD_READ | FD_CLOSE;
    if (w->nonblock) return fail(WSAEWOULDBLOCK);
    if (begin_blocking() || wait_for(w, POLLOUT | POLLERR | POLLHUP, 0) <= 0)
        return SOCKET_ERROR;
    w->connecting = 0;
    sock_getopt(w->s, SOL_SOCKET, SO_ERROR, &e, &elen);
    return e ? fail(WSAECONNREFUSED) : 0;
}

static int do_send(struct wsk *w, DWORD buf, int len, const struct sockaddr_in *to)
{
    const uint8_t *p = far_at(buf, len > 0 ? (uint32_t)len : 1);
    int64_t r;

    if (len < 0 || (len && !p)) return fail(WSAEFAULT);
    for (;;) {
        r = sock_send(w->s, p, (uint64_t)len, 0, to);
        if (r != -11 || w->nonblock) break;
        if (begin_blocking() || wait_for(w, POLLOUT | POLLERR | POLLHUP, 0) <= 0)
            return SOCKET_ERROR;
    }
    if (r < 0) {
        if (r == -11) w->armed |= FD_WRITE;
        return fail(wsa_of(r));
    }
    return (int)r;
}

int W16WskSend(WORD s, DWORD buf, int len, int flags)
{
    struct wsk *w = get(s);

    (void)flags;
    if (!w) return bad_socket();
    return do_send(w, buf, len, 0);
}

int W16WskSendTo(WORD s, DWORD buf, int len, int flags, DWORD to, int tolen)
{
    struct wsk *w = get(s);
    struct sockaddr_in sa;

    (void)flags;
    if (!w) return bad_socket();
    if (w->type == SOCK_STREAM || !to) return do_send(w, buf, len, 0);
    if (addr_in(to, tolen, &sa) != 0) return fail(WSAEFAULT);
    return do_send(w, buf, len, &sa);
}

static int do_recv(struct wsk *w, DWORD buf, int len, DWORD from, DWORD fromlen)
{
    uint8_t *p = far_at(buf, len > 0 ? (uint32_t)len : 1);
    struct sockaddr_in sa;
    int64_t r;

    if (len < 0 || (len && !p)) return fail(WSAEFAULT);
    for (;;) {
        r = sock_recv(w->s, p, (uint64_t)len, 0, &sa);
        if (r != -11 || w->nonblock) break;
        if (begin_blocking() || wait_for(w, POLLIN | POLLHUP | POLLERR, 0) <= 0)
            return SOCKET_ERROR;
    }
    w->armed |= FD_READ;                /* re-armed by the read, per the spec */
    if (r < 0) return fail(wsa_of(r));
    if (from && w->type == SOCK_DGRAM && addr_out(&sa, from, fromlen) != 0)
        return fail(WSAEFAULT);
    return (int)r;
}

int W16WskRecv(WORD s, DWORD buf, int len, int flags)
{
    struct wsk *w = get(s);

    (void)flags;
    if (!w) return bad_socket();
    return do_recv(w, buf, len, 0, 0);
}

int W16WskRecvFrom(WORD s, DWORD buf, int len, int flags, DWORD from,
                   DWORD fromlen)
{
    struct wsk *w = get(s);

    (void)flags;
    if (!w) return bad_socket();
    return do_recv(w, buf, len, from, fromlen);
}

int W16WskShutdown(WORD s, int how)
{
    struct wsk *w = get(s);
    int64_t r;

    if (!w) return bad_socket();
    r = sock_shutdown(w->s, how);
    return r < 0 ? fail(wsa_of(r)) : 0;
}

static int name_of(WORD s, DWORD addr, DWORD addrlen, int peer)
{
    struct wsk *w = get(s);
    struct sockaddr_in sa;
    int64_t r;

    if (!w) return bad_socket();
    r = sock_name(w->s, &sa, peer);
    if (r < 0) return fail(peer ? WSAENOTCONN : wsa_of(r));
    return addr_out(&sa, addr, addrlen) ? fail(WSAEFAULT) : 0;
}

int W16WskGetPeerName(WORD s, DWORD a, DWORD l) { return name_of(s, a, l, 1); }
int W16WskGetSockName(WORD s, DWORD a, DWORD l) { return name_of(s, a, l, 0); }

int W16WskSetSockOpt(WORD s, int level, int opt, DWORD val, int len)
{
    (void)level; (void)opt; (void)val; (void)len;
    /* every option is accepted: none changes what a 1993 program can
       observe from this stack */
    return get(s) ? 0 : bad_socket();
}

int W16WskGetSockOpt(WORD s, int level, int opt, DWORD val, DWORD len)
{
    struct wsk *w = get(s);
    uint8_t *v, *l;
    int answer = 0, e = 0;
    uint32_t elen = sizeof e;

    if (!w) return bad_socket();
    l = far_at(len, 2);
    if (!l || (int16_t)get16(l) < 2 || !(v = far_at(val, 2))) return fail(WSAEFAULT);
    if ((WORD)level == W_SOL_SOCKET && (WORD)opt == W_SO_ERROR) {
        sock_getopt(w->s, SOL_SOCKET, SO_ERROR, &e, &elen);
        answer = e ? wsa_of(-e) : 0;
    } else if ((WORD)level == W_SOL_SOCKET && (WORD)opt == W_SO_TYPE) {
        answer = w->type;
    }
    put16(v, (uint16_t)answer);
    put16(l, 2);
    return 0;
}

int W16WskIoctlSocket(WORD s, LONG cmd, DWORD argp)
{
    struct wsk *w = get(s);
    uint8_t *a = far_at(argp, 4);
    int64_t n;

    if (!w) return bad_socket();
    if (!a) return fail(WSAEFAULT);
    if ((DWORD)cmd == FIONBIO) {
        if (!get32(a) && w->events) return fail(WSAEINVAL);
        w->nonblock = get32(a) != 0;
        return 0;
    }
    if ((DWORD)cmd == FIONREAD) {
        n = sock_pending(w->s);
        put32(a, n > 0 ? (uint32_t)n : 0);
        return 0;
    }
    if ((DWORD)cmd == SIOCATMARK) {            /* there is no urgent data here */
        put32(a, 1);
        return 0;
    }
    return fail(WSAEINVAL);
}

/* ------------------------------------------------------------------ */
/* select                                                              */

/* Which of the sockets in one fd_set are ready for `what` - 0 read, 1
   write, 2 exception - copied back with only those left. */
static int scan_set(DWORD fp, int what, int commit)
{
    uint8_t *p = far_at(fp, 2);
    WORD keep[64];
    int n, i, k = 0;

    if (!p) return 0;
    n = get16(p);
    if (n > 64 || !far_at(fp, 2 + 2 * (uint32_t)n)) return 0;
    for (i = 0; i < n; i++) {
        WORD s = get16(p + 2 + 2 * i);
        struct wsk *w = get(s);
        int64_t r;
        int ready = 0;

        if (!w) continue;
        r = sock_poll(w->s);
        if (what == 0)
            ready = (r & (POLLIN | POLLHUP)) != 0;
        else if (what == 1)
            ready = (r & POLLOUT) && !(r & POLLERR) && !w->listening;
        else
            ready = w->connecting && (r & POLLERR);
        if (ready) keep[k++] = s;
    }
    if (commit) {
        put16(p, (uint16_t)k);
        for (i = 0; i < k; i++) put16(p + 2 + 2 * i, keep[i]);
    }
    return k;
}

int W16WskSelect(int nfds, DWORD r, DWORD w, DWORD e, DWORD timeout)
{
    const uint8_t *tv = far_at(timeout, 8);
    DWORD ms = 0, deadline;
    int forever = !timeout, n;
    struct wtask *t = me();

    (void)nfds;
    if (tv) {
        ms = get32(tv) * 1000u + get32(tv + 4) / 1000u;
        forever = 0;
    }
    if (begin_blocking()) return SOCKET_ERROR;
    deadline = timer_ms() + ms;
    t->blocking = 1;
    t->cancel = 0;
    g_quit_seen = 0;
    for (;;) {
        n = scan_set(r, 0, 0) + scan_set(w, 1, 0) + scan_set(e, 2, 0);
        if (n || (!forever && (int32_t)(timer_ms() - deadline) >= 0)) break;
        if (pump() < 0 || t->cancel) {
            t->blocking = 0;
            return fail(WSAEINTR);
        }
    }
    t->blocking = 0;
    return scan_set(r, 0, 1) + scan_set(w, 1, 1) + scan_set(e, 2, 1);
}

int W16WskFDIsSet(WORD s, DWORD set)
{
    uint8_t *p = far_at(set, 2);
    int n, i;

    if (!p) return 0;
    n = get16(p);
    if (n > 64 || !far_at(set, 2 + 2 * (uint32_t)n)) return 0;
    for (i = 0; i < n; i++) if (get16(p + 2 + 2 * i) == s) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Byte order and addresses                                            */

DWORD W16WskHtonl(DWORD v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
DWORD W16WskNtohl(DWORD v) { return W16WskHtonl(v); }
WORD  W16WskHtons(WORD v) { return (WORD)((v >> 8) | (v << 8)); }
WORD  W16WskNtohs(WORD v) { return W16WskHtons(v); }

/* "a.b.c.d" as network order in memory, which read little-endian is the
   DWORD a program gets; 0xFFFFFFFF, INADDR_NONE, for anything else. */
static int dotted(const char *s, uint8_t out[4])
{
    int part = 0, v = -1;

    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            v = (v < 0 ? 0 : v) * 10 + (*s - '0');
            if (v > 255) return 0;
        } else if (*s == '.' || !*s) {
            if (v < 0 || part > 3) return 0;
            out[part++] = (uint8_t)v;
            v = -1;
            if (!*s) break;
        } else {
            return 0;
        }
    }
    return part == 4;
}

DWORD W16WskInetAddr(DWORD cp)
{
    char s[40];
    uint8_t a[4];

    if (!far_str(cp, s, sizeof s) || !dotted(s, a)) return 0xFFFFFFFFu;
    return get32(a);
}

/* ------------------------------------------------------------------ */
/* What the database hands back, in a block of the task's own          */

static uint8_t *scratch(DWORD *far_base)
{
    struct wtask *t = me();

    if (!t->scratch) t->scratch = W16GlobalAlloc(0x40, 512);
    if (!t->scratch) return 0;
    *far_base = (DWORD)t->scratch << 16;
    return (uint8_t *)w16_ptr(*far_base);
}

static int copy_str(uint8_t *b, int at, int size, const char *s)
{
    int i;

    for (i = 0; s[i]; i++) {
        if (at + i >= size - 1) return -1;
        b[at + i] = (uint8_t)s[i];
    }
    b[at + i] = 0;
    return at + i + 1;
}

/*
 * A hostent into `b`, whose far address is `fb`: the structure, an empty
 * alias list, a one-address list, the address and the name. The size
 * used, or -1 when it does not fit - an asynchronous lookup's caller
 * chose the buffer.
 */
static int make_hostent(uint8_t *b, DWORD fb, int size, const char *name,
                        const uint8_t ip[4])
{
    int end, i;

    if (size < 48) return -1;
    for (i = 0; i < 40; i++) b[i] = 0;
    put32(b + 0, fb + 40);              /* h_name */
    put32(b + 4, fb + 16);              /* h_aliases: an empty list */
    put16(b + 8, AF_INET);
    put16(b + 10, 4);
    put32(b + 12, fb + 20);             /* h_addr_list */
    put32(b + 16, 0);
    put32(b + 20, fb + 32);
    put32(b + 24, 0);
    for (i = 0; i < 4; i++) b[32 + i] = ip[i];
    end = copy_str(b, 40, size, name);
    return end;
}

struct service { const char *name; int port; };

static const struct service SERVICES[] = {
    { "echo", 7 }, { "discard", 9 }, { "daytime", 13 }, { "ftp-data", 20 },
    { "ftp", 21 }, { "telnet", 23 }, { "smtp", 25 }, { "time", 37 },
    { "whois", 43 }, { "domain", 53 }, { "gopher", 70 }, { "finger", 79 },
    { "http", 80 }, { "www", 80 }, { "pop2", 109 }, { "pop3", 110 },
    { "sunrpc", 111 }, { "auth", 113 }, { "nntp", 119 }, { "ntp", 123 },
    { "imap", 143 }, { "snmp", 161 }, { "irc", 194 }, { "https", 443 },
    { 0, 0 }
};

static const struct service PROTOCOLS[] = {
    { "ip", 0 }, { "icmp", 1 }, { "tcp", 6 }, { "udp", 17 }, { 0, 0 }
};

static int eq_ci(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
        char y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
    }
    return *a == *b;
}

static int make_servent(uint8_t *b, DWORD fb, int size, const char *name,
                        int port, const char *proto)
{
    int at, i;

    if (size < 24) return -1;
    for (i = 0; i < 18; i++) b[i] = 0;
    put32(b + 0, fb + 18);              /* s_name */
    put32(b + 4, fb + 14);              /* s_aliases: an empty list */
    put16(b + 8, W16WskHtons((WORD)port));
    put32(b + 14, 0);
    at = copy_str(b, 18, size, name);
    if (at < 0) return -1;
    put32(b + 10, fb + (DWORD)at);      /* s_proto */
    return copy_str(b, at, size, proto);
}

static int make_protoent(uint8_t *b, DWORD fb, int size, const char *name,
                         int number)
{
    if (size < 20) return -1;
    put32(b + 0, fb + 14);              /* p_name */
    put32(b + 4, fb + 10);              /* p_aliases: an empty list */
    put16(b + 8, (uint16_t)number);
    put32(b + 10, 0);
    return copy_str(b, 14, size, name);
}

/* A host by name: a dotted quad, localhost, this machine, or DNS. */
static int host_lookup(const char *name, uint8_t ip[4])
{
    uint32_t a;

    if (dotted(name, ip)) return 0;
    if (eq_ci(name, "localhost")) {
        ip[0] = 127; ip[1] = 0; ip[2] = 0; ip[3] = 1;
        return 0;
    }
    if (eq_ci(name, "mullion")) {
        a = net_ip() ? net_ip() : 0x7F000001u;
        ip[0] = (uint8_t)(a >> 24); ip[1] = (uint8_t)(a >> 16);
        ip[2] = (uint8_t)(a >> 8); ip[3] = (uint8_t)a;
        return 0;
    }
    if (dns_resolve(name, &a, 5000) != 0) return -1;
    ip[0] = (uint8_t)(a >> 24); ip[1] = (uint8_t)(a >> 16);
    ip[2] = (uint8_t)(a >> 8); ip[3] = (uint8_t)a;
    return 0;
}

static void quad(const uint8_t ip[4], char *out)
{
    int i, n = 0;

    for (i = 0; i < 4; i++) {
        int v = ip[i];
        if (v >= 100) out[n++] = (char)('0' + v / 100);
        if (v >= 10) out[n++] = (char)('0' + v / 10 % 10);
        out[n++] = (char)('0' + v % 10);
        if (i < 3) out[n++] = '.';
    }
    out[n] = 0;
}

DWORD W16WskInetNtoa(DWORD in)
{
    uint8_t ip[4], *b;
    DWORD fb;
    char s[16];

    put32(ip, in);
    if (!(b = scratch(&fb))) return 0;
    quad(ip, s);
    copy_str(b, 448, 512, s);
    return fb + 448;
}

DWORD W16WskGetHostByName(DWORD name)
{
    char n[200];
    uint8_t ip[4], *b;
    DWORD fb;

    if (!far_str(name, n, sizeof n)) { fail(WSAEFAULT); return 0; }
    if (host_lookup(n, ip) != 0) { fail(WSAHOST_NOT_FOUND); return 0; }
    if (!(b = scratch(&fb)) || make_hostent(b, fb, 256, n, ip) < 0) {
        fail(WSANO_DATA);
        return 0;
    }
    return fb;
}

DWORD W16WskGetHostByAddr(DWORD addr, int len, int type)
{
    uint8_t *a = far_at(addr, 4), ip[4], *b;
    char n[20];
    DWORD fb;
    int i;

    if (!a || len < 4 || type != AF_INET) { fail(WSAEFAULT); return 0; }
    for (i = 0; i < 4; i++) ip[i] = a[i];
    if (ip[0] == 127) {
        n[0] = 0;
        copy_str((uint8_t *)n, 0, sizeof n, "localhost");
    } else {
        quad(ip, n);                    /* no reverse lookup is made */
    }
    if (!(b = scratch(&fb)) || make_hostent(b, fb, 256, n, ip) < 0) {
        fail(WSANO_DATA);
        return 0;
    }
    return fb;
}

static const struct service *serv_by_name(const char *n)
{
    int i;

    for (i = 0; SERVICES[i].name; i++) if (eq_ci(SERVICES[i].name, n)) return &SERVICES[i];
    return 0;
}

static const struct service *serv_by_port(int port)
{
    int i;

    for (i = 0; SERVICES[i].name; i++) if (SERVICES[i].port == port) return &SERVICES[i];
    return 0;
}

static const char *proto_name(DWORD fp, char *buf)
{
    if (!fp || !far_str(fp, buf, 8) || !buf[0]) return "tcp";
    return buf;
}

DWORD W16WskGetServByName(DWORD name, DWORD proto)
{
    char n[40], p[8];
    const struct service *s;
    uint8_t *b;
    DWORD fb;

    if (!far_str(name, n, sizeof n) || !(s = serv_by_name(n))) {
        fail(WSANO_DATA);
        return 0;
    }
    if (!(b = scratch(&fb)) || make_servent(b + 256, fb + 256, 64, s->name,
                                            s->port, proto_name(proto, p)) < 0) {
        fail(WSANO_DATA);
        return 0;
    }
    return fb + 256;
}

DWORD W16WskGetServByPort(int port, DWORD proto)
{
    char p[8];
    const struct service *s = serv_by_port(W16WskNtohs((WORD)port));
    uint8_t *b;
    DWORD fb;

    if (!s) { fail(WSANO_DATA); return 0; }
    if (!(b = scratch(&fb)) || make_servent(b + 256, fb + 256, 64, s->name,
                                            s->port, proto_name(proto, p)) < 0) {
        fail(WSANO_DATA);
        return 0;
    }
    return fb + 256;
}

static DWORD proto_answer(const struct service *s)
{
    uint8_t *b;
    DWORD fb;

    if (!s) { fail(WSANO_DATA); return 0; }
    if (!(b = scratch(&fb)) || make_protoent(b + 384, fb + 384, 64, s->name,
                                             s->port) < 0) {
        fail(WSANO_DATA);
        return 0;
    }
    return fb + 384;
}

DWORD W16WskGetProtoByName(DWORD name)
{
    char n[16];
    int i;

    if (!far_str(name, n, sizeof n)) { fail(WSAEFAULT); return 0; }
    for (i = 0; PROTOCOLS[i].name; i++)
        if (eq_ci(PROTOCOLS[i].name, n)) return proto_answer(&PROTOCOLS[i]);
    return proto_answer(0);
}

DWORD W16WskGetProtoByNumber(int proto)
{
    int i;

    for (i = 0; PROTOCOLS[i].name; i++)
        if (PROTOCOLS[i].port == proto) return proto_answer(&PROTOCOLS[i]);
    return proto_answer(0);
}

int W16WskGetHostName(DWORD name, int len)
{
    uint8_t *b = far_at(name, len > 0 ? (uint32_t)len : 1);

    if (!b || len < 8) return fail(WSAEFAULT);
    copy_str(b, 0, len, "mullion");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Asynchronous lookups: done at once, and the answer posted            */

static WORD post_answer(WORD hwnd, WORD msg, int used, int buflen, int err)
{
    WORD h = g_async_next++;

    if (!g_async_next) g_async_next = 1;
    (void)buflen;
    if (!err && used < 0) err = WSAENOBUFS;   /* the caller's buffer is too small */
    PostMessage(hwnd, msg, h, MAKELONG(err ? 0 : (WORD)used, (WORD)err));
    return h;
}

WORD W16WskAsyncGetHostByName(WORD hwnd, WORD msg, DWORD name, DWORD buf,
                              int buflen)
{
    char n[200];
    uint8_t ip[4], *b = far_at(buf, buflen > 0 ? (uint32_t)buflen : 1);
    int used = -1, err = 0;

    if (!b || !far_str(name, n, sizeof n)) { fail(WSAEFAULT); return 0; }
    if (host_lookup(n, ip) != 0) err = WSAHOST_NOT_FOUND;
    else used = make_hostent(b, buf, buflen, n, ip);
    return post_answer(hwnd, msg, used, buflen, err);
}

WORD W16WskAsyncGetHostByAddr(WORD hwnd, WORD msg, DWORD addr, int len,
                              int type, DWORD buf, int buflen)
{
    uint8_t *a = far_at(addr, 4), ip[4];
    uint8_t *b = far_at(buf, buflen > 0 ? (uint32_t)buflen : 1);
    char n[20];
    int i;

    if (!a || !b || len < 4 || type != AF_INET) { fail(WSAEFAULT); return 0; }
    for (i = 0; i < 4; i++) ip[i] = a[i];
    quad(ip, n);
    return post_answer(hwnd, msg, make_hostent(b, buf, buflen, n, ip), buflen, 0);
}

WORD W16WskAsyncGetServByName(WORD hwnd, WORD msg, DWORD name, DWORD proto,
                              DWORD buf, int buflen)
{
    char n[40], p[8];
    uint8_t *b = far_at(buf, buflen > 0 ? (uint32_t)buflen : 1);
    const struct service *s;

    if (!b || !far_str(name, n, sizeof n)) { fail(WSAEFAULT); return 0; }
    s = serv_by_name(n);
    if (!s) return post_answer(hwnd, msg, -1, buflen, WSANO_DATA);
    return post_answer(hwnd, msg, make_servent(b, buf, buflen, s->name, s->port,
                                               proto_name(proto, p)), buflen, 0);
}

WORD W16WskAsyncGetServByPort(WORD hwnd, WORD msg, int port, DWORD proto,
                              DWORD buf, int buflen)
{
    char p[8];
    uint8_t *b = far_at(buf, buflen > 0 ? (uint32_t)buflen : 1);
    const struct service *s = serv_by_port(W16WskNtohs((WORD)port));

    if (!b) { fail(WSAEFAULT); return 0; }
    if (!s) return post_answer(hwnd, msg, -1, buflen, WSANO_DATA);
    return post_answer(hwnd, msg, make_servent(b, buf, buflen, s->name, s->port,
                                               proto_name(proto, p)), buflen, 0);
}

WORD W16WskAsyncGetProtoByName(WORD hwnd, WORD msg, DWORD name, DWORD buf,
                               int buflen)
{
    char n[16];
    uint8_t *b = far_at(buf, buflen > 0 ? (uint32_t)buflen : 1);
    int i;

    if (!b || !far_str(name, n, sizeof n)) { fail(WSAEFAULT); return 0; }
    for (i = 0; PROTOCOLS[i].name; i++)
        if (eq_ci(PROTOCOLS[i].name, n))
            return post_answer(hwnd, msg, make_protoent(b, buf, buflen,
                               PROTOCOLS[i].name, PROTOCOLS[i].port), buflen, 0);
    return post_answer(hwnd, msg, -1, buflen, WSANO_DATA);
}

WORD W16WskAsyncGetProtoByNumber(WORD hwnd, WORD msg, int proto, DWORD buf,
                                 int buflen)
{
    uint8_t *b = far_at(buf, buflen > 0 ? (uint32_t)buflen : 1);
    int i;

    if (!b) { fail(WSAEFAULT); return 0; }
    for (i = 0; PROTOCOLS[i].name; i++)
        if (PROTOCOLS[i].port == proto)
            return post_answer(hwnd, msg, make_protoent(b, buf, buflen,
                               PROTOCOLS[i].name, PROTOCOLS[i].port), buflen, 0);
    return post_answer(hwnd, msg, -1, buflen, WSANO_DATA);
}

/* Every lookup has already been answered, so there is nothing to stop. */
int W16WskCancelAsyncRequest(WORD h)
{
    (void)h;
    return fail(WSAEALREADY);
}

/* ------------------------------------------------------------------ */
/* WSAAsyncSelect                                                      */

int W16WskAsyncSelect(WORD s, WORD hwnd, WORD msg, LONG events)
{
    struct wsk *w = get(s);

    if (!w) return bad_socket();
    if (events && !IsWindow(hwnd)) return fail(WSAEINVAL);
    w->hwnd = hwnd;
    w->msg = msg;
    w->events = (int)(events & 0x3F);
    w->armed = w->events;
    if (w->events) w->nonblock = 1;     /* the specification's rule */
    return 0;
}

static void post_event(struct wsk *w, int s, int ev, int err)
{
    w->armed &= ~ev;
    PostMessage(w->hwnd, w->msg, (WPARAM)s, MAKELONG(ev, err));
}

/*
 * From the message loop, a few times a second: each socket a window asked
 * about, and the conditions it asked for that are true and not yet
 * reported. One message per condition until the call that consumes it
 * re-arms it.
 */
void winsock_tick(void)
{
    static DWORD last;
    DWORD now = timer_ms();
    int i;

    if (now - last < 20) return;
    last = now;
    for (i = 1; i <= WSK_MAX; i++) {
        struct wsk *w = &g_wsk[i];
        int64_t r, pend;
        int ev;

        if (!w->used || !w->events || !w->armed) continue;
        if (!IsWindow(w->hwnd)) { w->events = 0; continue; }
        r = sock_poll(w->s);
        ev = w->events & w->armed;
        if (w->connecting && (ev & FD_CONNECT) && (r & (POLLOUT | POLLERR | POLLHUP))) {
            w->connecting = 0;
            post_event(w, i, FD_CONNECT, (r & POLLERR) ? WSAECONNREFUSED : 0);
            continue;
        }
        if (w->connecting) continue;
        if (w->listening) {
            if ((ev & FD_ACCEPT) && (r & POLLIN)) post_event(w, i, FD_ACCEPT, 0);
            continue;
        }
        pend = sock_pending(w->s);
        if ((ev & FD_READ) && pend > 0) post_event(w, i, FD_READ, 0);
        if ((ev & FD_WRITE) && (r & POLLOUT) && !(r & POLLERR))
            post_event(w, i, FD_WRITE, 0);
        if ((ev & FD_CLOSE) && (r & POLLHUP) && pend <= 0)
            post_event(w, i, FD_CLOSE, 0);
    }
}
