/*
 * mdns.c - the printers on the network, found by asking for them.
 *
 * DNS-SD over multicast DNS: one question, "_ipp._tcp.local PTR", and
 * every IPP printer on the link answers with a PTR naming its instance,
 * an SRV saying where it listens, a TXT whose rp= is the resource path
 * and ty= the model, and usually the A record of the host the SRV names.
 * A host whose address did not come along is asked for in a second
 * question.
 *
 * LEGACY UNICAST, RFC 6762 6.7. A question sent FROM port 5353 is a full
 * mDNS querier's, and the answers are multicast; one sent from any other
 * port is a simple resolver's, and a responder sends its answers back to
 * that port, unicast, with the question repeated. So nothing here joins
 * a group or listens on 5353, the card's filter is untouched, and the
 * only new thing on the wire is net_route giving 224.0.0.251 its MAC.
 *
 * The cost is that this sees only responders that honour legacy queries.
 * Every Bonjour Conformance Test passer must, and IPP Everywhere asks for
 * Bonjour conformance, so the printers this is for do.
 *
 * mdns_parse has no network in it, so mdns_selftest hands it a
 * fabricated answer - with compression pointers, because a parser that
 * meets its first one on a real printer meets it on somebody's desk.
 */

#include "mdns.h"
#include "net.h"
#include "timer.h"
#include "thread.h"
#include "serial.h"

#define MDNS_PORT    5353
#define QUERY_PORT   53530          /* anything but 5353: see above */
#define MDNS_GROUP   IPV4(224, 0, 0, 251)

#define T_A    1
#define T_PTR  12
#define T_TXT  16
#define T_SRV  33

static const char IPP_SERVICE[] = "_ipp._tcp.local";

/* The service being browsed: printers, or since milestone 42 file
   servers - set under the lock by each browse, and printers otherwise. */
static const char *SERVICE = IPP_SERVICE;

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int same(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) a++, b++;
    return lower(*a) == lower(*b);
}

static void copy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/*
 * A name, dotted, out of `msg` at `at`, following compression pointers -
 * at most sixteen, because a pointer can point at itself. Returns the
 * offset after the name IN THE MESSAGE, which for a compressed name is
 * two bytes past the pointer, not wherever it led; 0 for a broken name.
 */
static uint32_t read_name(const uint8_t *msg, uint32_t len, uint32_t at,
                          char *out, int max)
{
    uint32_t next = 0;
    int n = 0, jumps = 0;

    for (;;) {
        uint8_t l;

        if (at >= len) return 0;
        l = msg[at];
        if (l == 0) { at++; break; }
        if ((l & 0xC0) == 0xC0) {
            if (at + 1 >= len || ++jumps > 16) return 0;
            if (!next) next = at + 2;
            at = (uint32_t)((l & 0x3F) << 8 | msg[at + 1]);
            continue;
        }
        if (l & 0xC0) return 0;
        if (at + 1 + l > len) return 0;
        if (n && n < max - 1) out[n++] = '.';
        for (uint32_t i = 0; i < l; i++)
            if (n < max - 1) out[n++] = (char)msg[at + 1 + i];
        at += 1 + l;
    }
    out[n < max ? n : max - 1] = 0;
    return next ? next : at;
}

void mdns_reset(struct mdns_state *s)
{
    s->nptr = s->nsrv = s->ntxt = s->na = 0;
}

/* TXT: length-prefixed strings; the two keys wanted, copied out. */
static void read_txt(const uint8_t *p, uint32_t n, char *rp, char *ty)
{
    uint32_t at = 0;

    while (at < n) {
        uint32_t l = p[at++], k;

        if (at + l > n) break;
        if (l > 3 && lower(p[at]) == 'r' && lower(p[at + 1]) == 'p' &&
            p[at + 2] == '=') {
            for (k = 0; k < l - 3 && k < 39; k++) rp[k] = (char)p[at + 3 + k];
            rp[k] = 0;
        } else if (l > 3 && lower(p[at]) == 't' && lower(p[at + 1]) == 'y'
                   && p[at + 2] == '=') {
            for (k = 0; k < l - 3 && k < 63; k++) ty[k] = (char)p[at + 3 + k];
            ty[k] = 0;
        }
        at += l;
    }
}

int mdns_parse(struct mdns_state *s, const uint8_t *msg, uint32_t len)
{
    uint32_t at = 12, i, nq, nr;
    char name[96], t[96];

    if (len < 12 || !(msg[2] & 0x80)) return -1;    /* not a response */
    nq = rd16(msg + 4);
    nr = (uint32_t)rd16(msg + 6) + rd16(msg + 8) + rd16(msg + 10);

    for (i = 0; i < nq; i++) {                      /* the echoed question */
        if (!(at = read_name(msg, len, at, name, sizeof name))) return -1;
        at += 4;
    }

    for (i = 0; i < nr; i++) {
        uint16_t type, rdlen;
        const uint8_t *rd;
        int k;

        if (!(at = read_name(msg, len, at, name, sizeof name))) return -1;
        if (at + 10 > len) return -1;
        type  = rd16(msg + at);
        rdlen = rd16(msg + at + 8);
        at += 10;
        if (at + rdlen > len) return -1;
        rd = msg + at;

        if (type == T_PTR && same(name, SERVICE) && s->nptr < MDNS_MAX) {
            if (read_name(msg, len, at, t, sizeof t)) {
                for (k = 0; k < s->nptr; k++)
                    if (same(s->ptr[k].inst, t)) break;
                if (k == s->nptr) copy(s->ptr[s->nptr++].inst, t, 96);
            }
        } else if (type == T_SRV && rdlen >= 7 && s->nsrv < MDNS_MAX) {
            if (read_name(msg, len, at + 6, t, sizeof t)) {
                for (k = 0; k < s->nsrv; k++)
                    if (same(s->srv[k].inst, name)) break;
                if (k == s->nsrv) s->nsrv++;
                copy(s->srv[k].inst, name, 96);
                copy(s->srv[k].target, t, 96);
                s->srv[k].port = rd16(rd + 4);
            }
        } else if (type == T_TXT && s->ntxt < MDNS_MAX) {
            for (k = 0; k < s->ntxt; k++)
                if (same(s->txt[k].inst, name)) break;
            if (k == s->ntxt) {
                s->ntxt++;
                s->txt[k].rp[0] = s->txt[k].ty[0] = 0;
            }
            copy(s->txt[k].inst, name, 96);
            read_txt(rd, rdlen, s->txt[k].rp, s->txt[k].ty);
        } else if (type == T_A && rdlen == 4 && s->na < MDNS_MAX) {
            for (k = 0; k < s->na; k++)
                if (same(s->a[k].host, name)) break;
            if (k == s->na) s->na++;
            copy(s->a[k].host, name, 96);
            s->a[k].ip = IPV4(rd[0], rd[1], rd[2], rd[3]);
        }
        at += rdlen;
    }
    return 0;
}

static int put(char *o, int n, int max, const char *s)
{
    while (*s && n < max - 1) o[n++] = *s++;
    o[n] = 0;
    return n;
}

static int put_num(char *o, int n, int max, uint32_t v)
{
    char d[12];
    int k = 0;

    do d[k++] = (char)('0' + v % 10); while ((v /= 10) && k < 11);
    while (k && n < max - 1) o[n++] = d[--k];
    o[n] = 0;
    return n;
}

int mdns_result(const struct mdns_state *s, struct mdns_printer *out,
                int max)
{
    int i, j, n = 0;

    for (i = 0; i < s->nptr && n < max; i++) {
        const char *inst = s->ptr[i].inst, *rp = "ipp/print", *ty = "";
        const char *target = NULL;
        uint32_t ip = 0;
        uint16_t port = 0;
        struct mdns_printer *p = &out[n];
        int k;

        for (j = 0; j < s->nsrv; j++)
            if (same(s->srv[j].inst, inst)) {
                target = s->srv[j].target;
                port = s->srv[j].port;
            }
        if (!target) continue;
        for (j = 0; j < s->na; j++)
            if (same(s->a[j].host, target)) ip = s->a[j].ip;
        if (!ip) continue;
        for (j = 0; j < s->ntxt; j++)
            if (same(s->txt[j].inst, inst)) {
                if (s->txt[j].rp[0]) rp = s->txt[j].rp;
                ty = s->txt[j].ty;
            }

        /* The instance's own label is its name: everything before the
           service, "Brother DCP-L2530DW series._ipp._tcp.local". */
        for (k = 0; inst[k] && k < 63; k++) {
            if (inst[k] == '.' && same(inst + k + 1, SERVICE)) break;
            p->name[k] = inst[k];
        }
        p->name[k] = 0;
        copy(p->model, ty, sizeof p->model);

        k = put(p->uri, 0, sizeof p->uri, "ipp://");
        k = put_num(p->uri, k, sizeof p->uri, ip >> 24);
        k = put(p->uri, k, sizeof p->uri, ".");
        k = put_num(p->uri, k, sizeof p->uri, (ip >> 16) & 0xFF);
        k = put(p->uri, k, sizeof p->uri, ".");
        k = put_num(p->uri, k, sizeof p->uri, (ip >> 8) & 0xFF);
        k = put(p->uri, k, sizeof p->uri, ".");
        k = put_num(p->uri, k, sizeof p->uri, ip & 0xFF);
        if (port && port != 631) {
            k = put(p->uri, k, sizeof p->uri, ":");
            k = put_num(p->uri, k, sizeof p->uri, port);
        }
        k = put(p->uri, k, sizeof p->uri, "/");
        put(p->uri, k, sizeof p->uri, rp[0] == '/' ? rp + 1 : rp);

        k = put(p->host_uri, 0, sizeof p->host_uri, "ipp://");
        k = put(p->host_uri, k, sizeof p->host_uri, target);
        if (port && port != 631) {
            k = put(p->host_uri, k, sizeof p->host_uri, ":");
            k = put_num(p->host_uri, k, sizeof p->host_uri, port);
        }
        k = put(p->host_uri, k, sizeof p->host_uri, "/");
        put(p->host_uri, k, sizeof p->host_uri, rp[0] == '/' ? rp + 1 : rp);
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */

/* The answers as they arrive, from interrupt context; parsed afterwards. */
#define RX_MAX 8
static uint8_t           g_rx[RX_MAX][1500];
static uint32_t          g_rx_len[RX_MAX];
static volatile int      g_nrx;

static void mdns_rx(uint32_t src_ip, uint16_t src_port,
                    const uint8_t *data, uint32_t len)
{
    int i = g_nrx;
    uint32_t k;

    (void)src_ip;
    if (src_port != MDNS_PORT || i >= RX_MAX || len > sizeof g_rx[0]) return;
    for (k = 0; k < len; k++) g_rx[i][k] = data[k];
    g_rx_len[i] = len;
    g_nrx = i + 1;
}

/* A question, or several, of one type: the packet's length. */
static uint32_t build_query(uint8_t *q, uint32_t max, const char *names[],
                            int count, uint16_t type)
{
    uint32_t at = 12;
    int i;

    for (i = 0; i < 12; i++) q[i] = 0;
    q[5] = (uint8_t)count;
    for (i = 0; i < count; i++) {
        const char *s = names[i];
        uint32_t label = at++;

        q[label] = 0;
        while (*s && at < max - 6) {
            if (*s == '.') { label = at++; q[label] = 0; }
            else { q[at++] = (uint8_t)*s; q[label]++; }
            s++;
        }
        q[at++] = 0;
        q[at++] = 0; q[at++] = (uint8_t)type;
        q[at++] = 0; q[at++] = 1;                   /* IN */
    }
    return at;
}

/*
 * One question at a time: the dialog browses on the GUI thread and the
 * spooler resolves on its own, and both use one port and one buffer.
 */
static struct mutex g_mx;
static volatile int g_mx_state;         /* 0 none, 1 being made, 2 ready */

static void lock(void)
{
    if (__sync_bool_compare_and_swap(&g_mx_state, 0, 1)) {
        mutex_init(&g_mx);
        g_mx_state = 2;
    }
    while (g_mx_state != 2) thread_sleep(1);
    mutex_lock(&g_mx);
}

static void unlock(void) { mutex_unlock(&g_mx); }

/* Send a question and keep what comes back for `wait_ms`, or until
   `enough` says it has what it wanted. */
static void ask_until(const char *names[], int count, uint16_t type,
                      uint32_t wait_ms, struct mdns_state *s,
                      int (*enough)(const struct mdns_state *, const char *),
                      const char *want)
{
    static uint8_t q[512];
    uint32_t len = build_query(q, sizeof q, names, count, type);
    DWORD deadline;
    int i, done = 0;

    g_nrx = 0;
    if (udp_bind(QUERY_PORT, mdns_rx) != 0) return;
    if (udp_send(MDNS_GROUP, MDNS_PORT, QUERY_PORT, q, len) == 0) {
        deadline = timer_ms() + wait_ms;
        while ((int32_t)(timer_ms() - deadline) < 0 && g_nrx < RX_MAX) {
            thread_sleep(5);
            for (; done < g_nrx; done++)
                mdns_parse(s, g_rx[done], g_rx_len[done]);
            if (enough && enough(s, want)) break;
        }
    }
    udp_unbind(QUERY_PORT);
    for (i = done; i < g_nrx; i++) mdns_parse(s, g_rx[i], g_rx_len[i]);
}

static void ask(const char *names[], int count, uint16_t type,
                uint32_t wait_ms, struct mdns_state *s)
{
    ask_until(names, count, type, wait_ms, s, NULL, NULL);
}


int mdns_is_local(const char *host)
{
    int n = 0;

    while (host[n] && host[n] != ':' && host[n] != '/') n++;
    return n > 6 && host[n - 6] == '.' && lower(host[n - 5]) == 'l'
           && lower(host[n - 4]) == 'o' && lower(host[n - 3]) == 'c'
           && lower(host[n - 2]) == 'a' && lower(host[n - 1]) == 'l';
}

static int has_a(const struct mdns_state *s, const char *host)
{
    int j;

    for (j = 0; j < s->na; j++)
        if (same(s->a[j].host, host)) return 1;
    return 0;
}

#define CACHE 4
static struct { char host[96]; uint32_t ip; DWORD at; } g_cache[CACHE];

int mdns_resolve(const char *host, uint32_t *ip, uint32_t wait_ms)
{
    static struct mdns_state s;
    const char *names[1];
    int i, j, slot = 0, tries;

    for (i = 0; i < CACHE; i++)
        if (g_cache[i].ip && same(g_cache[i].host, host)
            && (int32_t)(timer_ms() - g_cache[i].at) < 60000) {
            *ip = g_cache[i].ip;
            return 0;
        }
    if (!net_up() || !net_ip()) return -1;
    lock();
    mdns_reset(&s);
    names[0] = host;
    /* Twice, because one datagram over Wi-Fi is one chance. */
    for (tries = 0; tries < 2 && !has_a(&s, host); tries++)
        ask_until(names, 1, T_A, wait_ms / 2, &s, has_a, host);
    unlock();
    for (j = 0; j < s.na; j++)
        if (same(s.a[j].host, host)) {
            for (i = 0; i < CACHE; i++)
                if (!g_cache[i].ip || same(g_cache[i].host, host)) {
                    slot = i;
                    break;
                }
            if (i == CACHE)
                for (i = 1; i < CACHE; i++)
                    if ((int32_t)(g_cache[i].at - g_cache[slot].at) < 0)
                        slot = i;
            copy(g_cache[slot].host, host, sizeof g_cache[slot].host);
            g_cache[slot].ip = s.a[j].ip;
            g_cache[slot].at = timer_ms();
            *ip = s.a[j].ip;
            kprintf("mdns: %s is %u.%u.%u.%u\n", host, *ip >> 24,
                    (*ip >> 16) & 0xFF, (*ip >> 8) & 0xFF, *ip & 0xFF);
            return 0;
        }
    kprintf("mdns: nothing answered for %s\n", host);
    return -1;
}

int mdns_browse_hosts(const char *service, struct mdns_host *out, int max,
                      uint32_t wait_ms)
{
    static struct mdns_state s;
    const char *names[4];
    int i, j, k = 0, n = 0;

    if (!net_up() || !net_ip()) return 0;
    lock();
    SERVICE = service;
    mdns_reset(&s);
    names[0] = service;
    ask(names, 1, T_PTR, wait_ms, &s);
    for (i = 0; i < s.nsrv && k < 4; i++) {
        for (j = 0; j < s.na; j++)
            if (same(s.a[j].host, s.srv[i].target)) break;
        if (j == s.na) names[k++] = s.srv[i].target;
    }
    if (k) ask(names, k, T_A, wait_ms / 2, &s);

    /* Each instance: its own label as the name, its SRV's target and
       that target's address. */
    for (i = 0; i < s.nptr && n < max; i++) {
        const char *inst = s.ptr[i].inst, *target = NULL;
        uint32_t ip = 0;

        for (j = 0; j < s.nsrv; j++)
            if (same(s.srv[j].inst, inst)) target = s.srv[j].target;
        if (!target) continue;
        for (j = 0; j < s.na; j++)
            if (same(s.a[j].host, target)) ip = s.a[j].ip;
        if (!ip) continue;
        for (k = 0; inst[k] && k < (int)sizeof out[n].name - 1; k++) {
            if (inst[k] == '.' && same(inst + k + 1, service)) break;
            out[n].name[k] = inst[k];
        }
        out[n].name[k] = 0;
        copy(out[n].host, target, sizeof out[n].host);
        out[n].ip = ip;
        n++;
    }
    SERVICE = IPP_SERVICE;
    unlock();
    kprintf("mdns: %d answer(s) for %s, %d host(s)\n", s.nptr, service, n);
    return n;
}

int mdns_browse(struct mdns_printer *out, int max, uint32_t wait_ms)
{
    static struct mdns_state s;
    const char *names[4];
    int i, j, k = 0, n;

    if (!net_up() || !net_ip()) return 0;
    lock();
    mdns_reset(&s);
    names[0] = SERVICE;
    ask(names, 1, T_PTR, wait_ms, &s);

    /* A host the answers named and did not give the address of. */
    for (i = 0; i < s.nsrv && k < 4; i++) {
        for (j = 0; j < s.na; j++)
            if (same(s.a[j].host, s.srv[i].target)) break;
        if (j == s.na) names[k++] = s.srv[i].target;
    }
    if (k) ask(names, k, T_A, wait_ms / 2, &s);
    unlock();

    n = mdns_result(&s, out, max);
    kprintf("mdns: %d answer(s), %d printer(s)\n", s.nptr, n);
    for (i = 0; i < n; i++)
        kprintf("mdns: \"%s\" at %s\n", out[i].name, out[i].uri);
    return n;
}

/* ------------------------------------------------------------------ */

/*
 * One answer as a Brother would send it: the PTR in the answers, SRV,
 * TXT and A in the additional records, and every name after the first
 * a compression pointer into an earlier one. A second packet brings the
 * A record of a host the first left out, which is the case the second
 * question is for.
 */
void mdns_selftest(void)
{
    static const uint8_t one[] = {
        0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 2,
        /* 12: _ipp._tcp.local PTR -> Laser._ipp._tcp.local */
        4, '_', 'i', 'p', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c',
        'a', 'l', 0,
        0, 12, 0, 1, 0, 0, 0x11, 0x94, 0, 8,
        5, 'L', 'a', 's', 'e', 'r', 0xC0, 12,
        /* 47: Laser... (at 39) SRV 0 0 8631 lp.local */
        0xC0, 39, 0, 33, 0x80, 1, 0, 0, 0, 120, 0, 11,
        0, 0, 0, 0, 0x21, 0xB7, 2, 'l', 'p', 0xC0, 22,
        /* TXT rp=ipp/print ty=Test Laser */
        0xC0, 39, 0, 16, 0x80, 1, 0, 0, 0, 120, 0, 27,
        12, 'r', 'p', '=', 'i', 'p', 'p', '/', 'p', 'r', 'i', 'n', 't',
        13, 't', 'y', '=', 'T', 'e', 's', 't', ' ', 'L', 'a', 's', 'e', 'r',
    };
    static const uint8_t two[] = {
        0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 0,
        2, 'L', 'P', 5, 'l', 'o', 'c', 'a', 'l', 0,
        0, 1, 0x80, 1, 0, 0, 0, 120, 0, 4, 192, 168, 7, 20,
    };
    static struct mdns_state s;
    struct mdns_printer p[2];
    int score = 0, n;

    mdns_reset(&s);
    if (mdns_parse(&s, one, sizeof one) == 0) score |= 1;
    if (mdns_result(&s, p, 2) == 0) score |= 2;     /* no address yet */
    if (mdns_parse(&s, two, sizeof two) == 0) score |= 4;
    n = mdns_result(&s, p, 2);
    if (n == 1) score |= 8;
    if (n == 1 && same(p[0].name, "Laser")) score |= 16;
    if (n == 1 && same(p[0].model, "Test Laser")) score |= 32;
    if (n == 1 && same(p[0].uri, "ipp://192.168.7.20:8631/ipp/print"))
        score |= 64;
    if (n == 1 && same(p[0].host_uri, "ipp://lp.local:8631/ipp/print"))
        score |= 128;
    if (mdns_is_local("lp.local") && mdns_is_local("LP.LOCAL:631")
        && !mdns_is_local("192.168.7.20") && !mdns_is_local("local"))
        score |= 256;

    kprintf("mdns: selftest %s, %d of 511\n", score == 511 ? "OK" : "WRONG",
            score);
}
