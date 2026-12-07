/*
 * dns.c - turning a name into an address.
 *
 * Small, and with one genuinely awkward corner: NAME COMPRESSION. A
 * name in a response may end in a two-byte pointer back to a name
 * earlier in the same message, because in 1987 saving eleven bytes
 * mattered. Any parser that walks names has to follow those pointers,
 * and a parser that follows them without a limit can be sent round a
 * loop by a malicious or broken server and never come back.
 *
 * So names are skipped rather than read here. This resolver wants one
 * thing - the address in the first A record - and the names on the way
 * to it are structure rather than information.
 */

#include "net.h"
#include "timer.h"
#include "thread.h"
#include "serial.h"

#define DNS_PORT     53
#define CLIENT_PORT  13110

#define TYPE_A       1
#define CLASS_IN     1

struct dns_hdr {
    uint16_t id;
    uint16_t flags;
    uint16_t qdcount, ancount, nscount, arcount;
} __attribute__((packed));

static volatile int      g_answered;
static volatile uint32_t g_answer;
static uint16_t          g_id;

/* ------------------------------------------------------------------ */

/*
 * Past a name, wherever it is. Returns the offset of whatever follows
 * it IN THE MESSAGE - which for a compressed name is two bytes on, not
 * wherever the pointer led. Confusing those two is how a parser ends up
 * reading a record that is not there.
 */
static uint32_t skip_name(const uint8_t *msg, uint32_t len, uint32_t at)
{
    int hops = 0;

    while (at < len) {
        uint8_t n = msg[at];

        if (!n) return at + 1;

        if ((n & 0xC0) == 0xC0) {
            /* A pointer, and the name ends here whatever it points at. */
            return at + 2;
        }

        if (++hops > 128) return len;           /* malformed, give up */
        at += 1 + n;
    }

    return len;
}

static void dns_rx(uint32_t src_ip, uint16_t src_port,
                   const uint8_t *data, uint32_t len)
{
    const struct dns_hdr *h = (const struct dns_hdr *)data;
    uint32_t at;
    int i, qd, an;

    (void)src_ip;
    (void)src_port;

    if (len < sizeof(*h)) return;
    if (ntoh16(h->id) != g_id) return;          /* not our question */

    /* Bit 15 is the response flag; the low four bits are the code, and
       anything but zero means the server declined to answer. */
    if (!(ntoh16(h->flags) & 0x8000)) return;
    if ((ntoh16(h->flags) & 0x000F) != 0) {
        g_answered = -1;
        return;
    }

    qd = (int)ntoh16(h->qdcount);
    an = (int)ntoh16(h->ancount);
    at = sizeof(*h);

    /* Past the questions, which are echoed back. */
    for (i = 0; i < qd; i++) {
        at = skip_name(data, len, at);
        at += 4;                                /* type and class */
    }

    for (i = 0; i < an && at + 10 <= len; i++) {
        uint16_t type, rdlen;

        at = skip_name(data, len, at);
        if (at + 10 > len) return;

        type  = (uint16_t)((data[at] << 8) | data[at + 1]);
        rdlen = (uint16_t)((data[at + 8] << 8) | data[at + 9]);
        at += 10;

        if (at + rdlen > len) return;

        if (type == TYPE_A && rdlen == 4) {
            g_answer = IPV4(data[at], data[at + 1], data[at + 2], data[at + 3]);
            g_answered = 1;
            return;
        }

        at += rdlen;                            /* a CNAME, or something
                                                   this does not want */
    }

    /* A response with no address in it is still an answer. */
    g_answered = -1;
}

/* ------------------------------------------------------------------ */

int dns_resolve(const char *name, uint32_t *out, uint32_t timeout_ms)
{
    uint8_t q[512];
    struct dns_hdr *h = (struct dns_hdr *)q;
    uint32_t at = sizeof(*h);
    uint32_t label;
    DWORD deadline;
    uint32_t server = net_dns();

    if (!net_up() || !server || !name || !out) return -1;

    g_id = (uint16_t)(0x1311 ^ timer_ms());
    g_answered = 0;

    h->id      = hton16(g_id);
    h->flags   = hton16(0x0100);        /* a query, recursion please */
    h->qdcount = hton16(1);
    h->ancount = 0;
    h->nscount = 0;
    h->arcount = 0;

    /*
     * The name, as length-prefixed labels rather than dots. "a.b" is
     * 1 'a' 1 'b' 0, and the trailing zero is the root - a name without
     * it is not a name.
     */
    label = at++;
    q[label] = 0;

    while (*name && at < sizeof(q) - 6) {
        if (*name == '.') {
            label = at++;
            q[label] = 0;
        } else {
            q[at++] = (uint8_t)*name;
            q[label]++;
        }
        name++;
    }

    q[at++] = 0;
    q[at++] = 0; q[at++] = TYPE_A;
    q[at++] = 0; q[at++] = CLASS_IN;

    if (udp_bind(CLIENT_PORT, dns_rx) != 0) return -1;
    if (udp_send(server, DNS_PORT, CLIENT_PORT, q, at) != 0) {
        udp_unbind(CLIENT_PORT);
        return -1;
    }

    deadline = timer_ms() + timeout_ms;
    while (!g_answered && (int32_t)(timer_ms() - deadline) < 0)
        thread_sleep(1);

    udp_unbind(CLIENT_PORT);

    if (g_answered != 1) return -1;
    *out = g_answer;
    return 0;
}
