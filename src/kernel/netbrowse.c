/*
 * netbrowse.c - which computers on the network share folders, and where
 * they are, milestone 42.
 *
 * WfW's Connect Network Drive listed the machines of its workgroup, which
 * it learned from NetBIOS browse announcements. A network now says it
 * three other ways, and this asks all three:
 *
 *   - WS-DISCOVERY, the OASIS protocol a Windows machine announces itself
 *     with: a SOAP Probe to 239.255.255.250:3702 answered by a ProbeMatch
 *     naming a metadata address, and a WS-Transfer Get to that address
 *     answered with the machine's name - the Computer element of the
 *     publication data Microsoft documents as MS-PBSD;
 *   - MULTICAST DNS, `_smb._tcp.local`, which a Macintosh and a Linux
 *     machine running Samba with Avahi announce (mdns.c);
 *   - and for a name typed rather than chosen, LLMNR (RFC 4795), which a
 *     Windows machine answers for its own name when DNS knows nothing.
 *
 * The questions go out from an ordinary port and the answers come back
 * to it unicast, which is what both protocols do for a querier - so, as
 * with mdns.c, nothing here listens on a well-known port.
 */

#include "netbrowse.h"
#include "net.h"
#include "mdns.h"
#include "timer.h"
#include "thread.h"
#include "crypto.h"
#include "serial.h"

#define WSD_GROUP    IPV4(239, 255, 255, 250)
#define WSD_PORT     3702
#define WSD_SRC      53702
#define LLMNR_GROUP  IPV4(224, 0, 0, 252)
#define LLMNR_PORT   5355
#define LLMNR_SRC    53555

#define RX_MAX       12
#define RX_LEN       4096
#define KEEP         16

static uint8_t  g_rx[RX_MAX][RX_LEN];
static uint32_t g_rx_len[RX_MAX], g_rx_ip[RX_MAX];
static volatile int g_nrx;

static struct net_computer g_known[KEEP];
static int g_nknown;

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static int same_ci(const char *a, const char *b)
{
    while (*a && *b && up(*a) == up(*b)) { a++; b++; }
    return *a == *b;
}

static int put(char *d, int at, int max, const char *s)
{
    while (*s && at < max - 1) d[at++] = *s++;
    d[at] = 0;
    return at;
}

static void rx(uint32_t ip, uint16_t port, const uint8_t *d, uint32_t len)
{
    int i = g_nrx;
    uint32_t k;

    (void)port;
    if (i >= RX_MAX) return;
    if (len > RX_LEN - 1) len = RX_LEN - 1;
    for (k = 0; k < len; k++) g_rx[i][k] = d[k];
    g_rx[i][len] = 0;
    g_rx_len[i] = len;
    g_rx_ip[i] = ip;
    g_nrx = i + 1;
}

/* A dotted quad, nothing after it; 0 when S is not one. */
static int dotted(const char *s, uint32_t *ip, const char **end)
{
    uint32_t a = 0, v = 0;
    int dots = 0, digits = 0;

    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') {
            v = v * 10 + (uint32_t)(*s - '0');
            if (v > 255 || ++digits > 3) return 0;
        } else if (*s == '.' && digits && dots < 3) {
            a = a << 8 | v; v = 0; digits = 0; dots++;
        } else {
            break;
        }
    }
    if (dots != 3 || !digits) return 0;
    *ip = a << 8 | v;
    if (end) *end = s;
    return 1;
}

static void uuid(char *out)
{
    static const char hx[] = "0123456789abcdef";
    uint8_t r[16];
    int i, k = 0;

    crypto_random(r, 16);
    r[6] = (uint8_t)((r[6] & 0x0F) | 0x40);
    r[8] = (uint8_t)((r[8] & 0x3F) | 0x80);
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[k++] = '-';
        out[k++] = hx[r[i] >> 4];
        out[k++] = hx[r[i] & 15];
    }
    out[k] = 0;
}

/* ---- Reading the answers, which the boot check feeds fabricated -------- */

/* The text of the first element named TAG, whatever its prefix, into OUT. */
static int element(const char *x, const char *tag, char *out, int max)
{
    int tl = slen(tag), k;
    const char *p;

    for (p = x; *p; p++) {
        if (*p != '<' || p[1] == '/') continue;
        {
            const char *n = p + 1, *c = n;

            while (*c && *c != '>' && *c != ' ' && *c != ':') c++;
            if (*c == ':') n = c + 1;
            for (k = 0; k < tl && n[k] == tag[k]; k++) ;
            if (k < tl || (n[k] != '>' && n[k] != ' ')) continue;
            while (*n && *n != '>') n++;
            if (!*n) return 0;
            n++;
            for (k = 0; n[k] && n[k] != '<' && k < max - 1; k++) out[k] = n[k];
            out[k] = 0;
            return 1;
        }
    }
    return 0;
}

/* A ProbeMatch: its endpoint and the first http address of its metadata,
   as an address, a port and a path. */
static int probe_match(const char *x, char *endpoint, int emax,
                       uint32_t *ip, uint16_t *port, char *path, int pmax)
{
    char addrs[256];
    const char *p, *e;
    uint32_t v;

    if (!element(x, "ProbeMatch", addrs, 2)) return 0;
    if (!element(x, "Address", endpoint, emax)) endpoint[0] = 0;
    if (!element(x, "XAddrs", addrs, sizeof addrs)) return 0;
    for (p = addrs; *p; p++) {
        if (p[0] != 'h' || p[1] != 't' || p[2] != 't' || p[3] != 'p'
            || p[4] != ':' || p[5] != '/' || p[6] != '/')
            continue;
        if (!dotted(p + 7, ip, &e)) continue;
        *port = 80;
        if (*e == ':') {
            for (v = 0, e++; *e >= '0' && *e <= '9'; e++)
                v = v * 10 + (uint32_t)(*e - '0');
            *port = (uint16_t)v;
        }
        {
            int k = 0;

            while (*e && *e != ' ' && k < pmax - 1) path[k++] = *e++;
            if (!k) path[k++] = '/';
            path[k] = 0;
        }
        return 1;
    }
    return 0;
}

/* The name out of a WS-Transfer Get's answer: "NAME/Workgroup:WORKGROUP"
   in a Computer element, whose first part is the name. */
static int computer_name(const char *x, char *out, int max)
{
    char v[128];
    int k;

    if (!element(x, "Computer", v, sizeof v)) return 0;
    for (k = 0; v[k] && v[k] != '/' && k < max - 1; k++) out[k] = v[k];
    out[k] = 0;
    return k > 0;
}

/* An LLMNR answer's first A record, after a question of one name. */
static int llmnr_answer(const uint8_t *m, uint32_t len, uint32_t *ip)
{
    uint32_t at = 12, an, rdlen;

    if (len < 12 || !(m[2] & 0x80) || (m[3] & 0x0F)) return 0;
    an = (uint32_t)m[6] << 8 | m[7];
    if (!an) return 0;
    while (at < len && m[at]) at += 1u + m[at];
    at += 5;                            /* the zero, type, class */
    while (an-- && at + 12 <= len) {
        if ((m[at] & 0xC0) == 0xC0) at += 2;
        else { while (at < len && m[at]) at += 1u + m[at]; at++; }
        if (at + 10 > len) return 0;
        rdlen = (uint32_t)m[at + 8] << 8 | m[at + 9];
        if (m[at] == 0 && m[at + 1] == 1 && rdlen == 4 && at + 14 <= len) {
            *ip = (uint32_t)m[at + 10] << 24 | (uint32_t)m[at + 11] << 16
                  | (uint32_t)m[at + 12] << 8 | m[at + 13];
            return 1;
        }
        at += 10 + rdlen;
    }
    return 0;
}

/* ---- Asking ---------------------------------------------------------------- */

static void collect(uint32_t wait_ms, int enough)
{
    uint32_t deadline = timer_ms() + wait_ms;

    while ((int32_t)(timer_ms() - deadline) < 0 && g_nrx < RX_MAX) {
        thread_sleep(5);
        if (enough && g_nrx) break;
    }
}

/* What the machine at IP:PORT calls itself, by a Get to its metadata. */
static int wsd_get(uint32_t ip, uint16_t port, const char *path,
                   const char *endpoint, char *name, int max)
{
    static char req[1600], ans[8192];
    char id[40], host[24], len_s[12];
    int h, n = 0, got = 0, r, body;

    uuid(id);
    body = put(req, 0, sizeof req,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\""
        " xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\">"
        "<soap:Header><wsa:To>");
    body = put(req, body, sizeof req, endpoint);
    body = put(req, body, sizeof req,
        "</wsa:To><wsa:Action>http://schemas.xmlsoap.org/ws/2004/09/transfer"
        "/Get</wsa:Action><wsa:MessageID>urn:uuid:");
    body = put(req, body, sizeof req, id);
    body = put(req, body, sizeof req,
        "</wsa:MessageID><wsa:ReplyTo><wsa:Address>http://schemas.xmlsoap.org"
        "/ws/2004/08/addressing/role/anonymous</wsa:Address></wsa:ReplyTo>"
        "</soap:Header><soap:Body/></soap:Envelope>");
    {
        static char hd[400];
        int k = 0, v = body, d = 0;
        char t[12];

        do { t[d++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (d) len_s[k++] = t[--d];
        len_s[k] = 0;
        k = 0;
        host[0] = 0;
        {
            int q = 0, part;

            for (part = 24; part >= 0; part -= 8) {
                v = (int)((ip >> part) & 0xFF);
                d = 0;
                do { t[d++] = (char)('0' + v % 10); v /= 10; } while (v);
                while (d) host[q++] = t[--d];
                if (part) host[q++] = '.';
            }
            host[q] = 0;
        }
        k = put(hd, 0, sizeof hd, "POST ");
        k = put(hd, k, sizeof hd, path);
        k = put(hd, k, sizeof hd, " HTTP/1.1\r\nHost: ");
        k = put(hd, k, sizeof hd, host);
        k = put(hd, k, sizeof hd, "\r\nContent-Type: application/soap+xml;"
                " charset=utf-8\r\nContent-Length: ");
        k = put(hd, k, sizeof hd, len_s);
        k = put(hd, k, sizeof hd, "\r\nConnection: close\r\n\r\n");
        h = tcp_connect(ip, port, 3000);
        if (h < 0) return 0;
        if (tcp_send(h, hd, (uint32_t)k, 3000) != k
            || tcp_send(h, req, (uint32_t)body, 3000) != body) {
            tcp_close(h);
            return 0;
        }
    }
    while (got < (int)sizeof ans - 1
           && (r = tcp_recv(h, ans + got, sizeof ans - 1 - (uint32_t)got,
                            3000)) > 0)
        got += r;
    tcp_close(h);
    ans[got] = 0;
    (void)n;
    return computer_name(ans, name, max);
}

static void keep(const char *name, uint32_t ip)
{
    int i;

    for (i = 0; i < g_nknown; i++)
        if (same_ci(g_known[i].name, name)) { g_known[i].ip = ip; return; }
    if (g_nknown < KEEP) i = g_nknown++;
    else i = KEEP - 1;
    scopy(g_known[i].name, name, sizeof g_known[i].name);
    g_known[i].ip = ip;
}

static int add(struct net_computer *out, int n, int max, const char *name,
               uint32_t ip)
{
    int i;

    for (i = 0; i < n; i++)
        if (out[i].ip == ip || same_ci(out[i].name, name)) return n;
    if (n >= max) return n;
    scopy(out[n].name, name, sizeof out[n].name);
    out[n].ip = ip;
    keep(name, ip);
    return n + 1;
}

int netbrowse(struct net_computer *out, int max, uint32_t wait_ms)
{
    static char probe[900];
    static struct mdns_host hosts[8];
    struct { uint32_t ip; uint16_t port; char path[96]; char ep[96]; } m[8];
    char id[40];
    int len, i, nm = 0, n = 0, k;

    if (!net_up() || !net_ip()) return 0;

    /* WS-Discovery: a Probe for devices, and what answers. */
    uuid(id);
    len = put(probe, 0, sizeof probe,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\""
        " xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\""
        " xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\""
        " xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\">"
        "<soap:Header><wsa:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery"
        "</wsa:To><wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery"
        "/Probe</wsa:Action><wsa:MessageID>urn:uuid:");
    len = put(probe, len, sizeof probe, id);
    len = put(probe, len, sizeof probe,
        "</wsa:MessageID></soap:Header><soap:Body><wsd:Probe><wsd:Types>"
        "wsdp:Device</wsd:Types></wsd:Probe></soap:Body></soap:Envelope>");
    g_nrx = 0;
    if (udp_bind(WSD_SRC, rx) == 0) {
        udp_send(WSD_GROUP, WSD_PORT, WSD_SRC, probe, (uint32_t)len);
        collect(wait_ms, 0);
        udp_unbind(WSD_SRC);
    }
    for (i = 0; i < g_nrx && nm < 8; i++)
        if (probe_match((const char *)g_rx[i], m[nm].ep, sizeof m[nm].ep,
                        &m[nm].ip, &m[nm].port, m[nm].path,
                        sizeof m[nm].path)) {
            for (k = 0; k < nm && m[k].ip != m[nm].ip; k++) ;
            if (k == nm) nm++;
        }
    for (i = 0; i < nm; i++) {
        char name[64];

        if (wsd_get(m[i].ip, m[i].port, m[i].path, m[i].ep, name,
                    sizeof name))
            n = add(out, n, max, name, m[i].ip);
    }

    /* Multicast DNS, for Samba and the Macintosh. */
    k = mdns_browse_hosts("_smb._tcp.local", hosts, 8, wait_ms / 2);
    for (i = 0; i < k; i++) n = add(out, n, max, hosts[i].name, hosts[i].ip);

    kprintf("netbrowse: %d computer(s), %d by WS-Discovery\n", n, nm);
    return n;
}

/* An LLMNR question for NAME's address. */
static int llmnr(const char *name, uint32_t *ip, uint32_t wait_ms)
{
    uint8_t q[300];
    uint32_t at = 12, i;
    int tries;

    for (i = 0; i < 12; i++) q[i] = 0;
    crypto_random(q, 2);
    q[5] = 1;
    {
        uint32_t label = at++;
        const char *s = name;

        q[label] = 0;
        for (; *s && at < sizeof q - 6; s++) {
            if (*s == '.') { label = at++; q[label] = 0; }
            else { q[at++] = (uint8_t)*s; q[label]++; }
        }
        q[at++] = 0;
    }
    q[at++] = 0; q[at++] = 1;           /* A */
    q[at++] = 0; q[at++] = 1;           /* IN */
    for (tries = 0; tries < 2; tries++) {
        g_nrx = 0;
        if (udp_bind(LLMNR_SRC, rx) != 0) return -1;
        udp_send(LLMNR_GROUP, LLMNR_PORT, LLMNR_SRC, q, at);
        collect(wait_ms / 2, 1);
        udp_unbind(LLMNR_SRC);
        for (i = 0; i < (uint32_t)g_nrx; i++)
            if (g_rx_len[i] >= 12 && g_rx[i][0] == q[0] && g_rx[i][1] == q[1]
                && llmnr_answer(g_rx[i], g_rx_len[i], ip))
                return 0;
    }
    return -1;
}

int netname_resolve(const char *name, uint32_t *ip)
{
    int i;

    if (dotted(name, ip, NULL)) {
        const char *e;

        dotted(name, ip, &e);
        if (!*e) return 0;
    }
    if (mdns_is_local(name)) return mdns_resolve(name, ip, 2000);
    if (dns_resolve(name, ip, 3000) == 0) return 0;
    for (i = 0; i < g_nknown; i++)
        if (same_ci(g_known[i].name, name)) { *ip = g_known[i].ip; return 0; }
    if (llmnr(name, ip, 1500) == 0) {
        kprintf("netbrowse: %s answered LLMNR\n", name);
        return 0;
    }
    return -1;
}

/* ---------------------------------------------------------------------- */

/*
 * The readers against answers written out here in the shape the
 * documents give them: a ProbeMatch with two addresses, the first IPv6,
 * the metadata of a machine in a workgroup, and an LLMNR answer whose
 * name is a compression pointer. Nothing goes on the network.
 */
void netbrowse_selftest(void)
{
    static const char pm[] =
        "<?xml version=\"1.0\"?><soap:Envelope><soap:Body><wsd:ProbeMatches>"
        "<wsd:ProbeMatch><wsa:EndpointReference><wsa:Address>urn:uuid:"
        "11112222-3333-4444-5555-666677778888</wsa:Address>"
        "</wsa:EndpointReference><wsd:Types>wsdp:Device pub:Computer"
        "</wsd:Types><wsd:XAddrs>http://[fe80::1]:5357/x/ "
        "http://192.168.7.31:5357/11112222-3333/</wsd:XAddrs>"
        "</wsd:ProbeMatch></wsd:ProbeMatches></soap:Body></soap:Envelope>";
    static const char md[] =
        "<soap:Body><wsx:Metadata><wsx:MetadataSection><pub:Computer>"
        "STUDY-PC/Workgroup:WORKGROUP</pub:Computer></wsx:MetadataSection>"
        "</wsx:Metadata></soap:Body>";
    static const uint8_t ll[] = {
        0x12, 0x34, 0x80, 0x00, 0, 1, 0, 1, 0, 0, 0, 0,
        8, 'S', 'T', 'U', 'D', 'Y', '-', 'P', 'C', 0, 0, 1, 0, 1,
        0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 168, 7, 31,
    };
    char ep[96], path[96], name[64];
    uint32_t ip = 0;
    uint16_t port = 0;
    int ok = 0;

    if (probe_match(pm, ep, sizeof ep, &ip, &port, path, sizeof path)) {
        if (ip == IPV4(192, 168, 7, 31) && port == 5357) ok |= 1;
        if (same_ci(path, "/11112222-3333/")) ok |= 2;
        if (same_ci(ep, "urn:uuid:11112222-3333-4444-5555-666677778888"))
            ok |= 4;
    }
    if (computer_name(md, name, sizeof name) && same_ci(name, "STUDY-PC"))
        ok |= 8;
    ip = 0;
    if (llmnr_answer(ll, sizeof ll, &ip) && ip == IPV4(192, 168, 7, 31))
        ok |= 16;
    if (!probe_match(md, ep, sizeof ep, &ip, &port, path, sizeof path))
        ok |= 32;                       /* metadata is not a match */
    kprintf("netbrowse: selftest %s, %d of 63\n", ok == 63 ? "OK" : "WRONG",
            ok);
}
