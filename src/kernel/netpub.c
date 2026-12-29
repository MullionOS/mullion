/*
 * netpub.c - this computer found by the others on the network while it
 * shares a folder, milestone 46.
 *
 * Until now Mullion only asked (netbrowse.c); a Windows machine could
 * reach a folder shared here only by its typed address, and its Network
 * view never listed it. This answers the same three questions netbrowse
 * asks, as the computer named in SYSTEM.INI's [network] ComputerName:
 *
 *   - WS-DISCOVERY on 239.255.255.250:3702: a Probe for a device or a
 *     computer is answered with a ProbeMatch, a Resolve for our endpoint
 *     with a ResolveMatch, a Hello goes out when sharing starts and a Bye
 *     when it stops; and the WS-Transfer Get that follows, on TCP 5357,
 *     with the device profile's metadata and the pub:Computer element
 *     MS-PBSD documents, "NAME/Workgroup:WORKGROUP" - which is what puts
 *     a computer in Windows' Network view;
 *   - MULTICAST DNS on 224.0.0.251:5353 (RFC 6762): NAME.local's address,
 *     and the _smb._tcp service a Macintosh or Linux browser looks for,
 *     announced at the start and withdrawn at the end;
 *   - LLMNR on 224.0.0.252:5355 (RFC 4795): NAME's address, which is how
 *     a Windows machine resolves \\NAME when DNS knows nothing of it.
 *
 * **ONLY WHILE A FOLDER IS SHARED**, decided with the milestone: a
 * machine that shares nothing says nothing, and what it says is its name,
 * its workgroup, its address and that it shares files - nothing else.
 *
 * Datagrams arrive in interrupt context and an answer may have to wait
 * for an ARP reply, so the handlers only copy, and the answering is done
 * from the message loop - as the SMB server is.
 */

#include "netpub.h"
#include "net.h"
#include "sock.h"
#include "smbsrv.h"
#include "timer.h"
#include "crypto.h"
#include "serial.h"

#define MDNS_GROUP   IPV4(224, 0, 0, 251)
#define MDNS_PORT    5353
#define LLMNR_GROUP  IPV4(224, 0, 0, 252)
#define LLMNR_PORT   5355
#define WSD_GROUP    IPV4(239, 255, 255, 250)
#define WSD_PORT     3702
#define HTTP_PORT    5357

#define QUEUE        8
#define PKT_MAX      1472
#define CONNS        4
#define REQ_MAX      8192
#define OUT_MAX      4096

/* ---- small helpers ------------------------------------------------- */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static int same_ci(const char *a, const char *b)
{
    while (*a && *b && low(*a) == low(*b)) { a++; b++; }
    return !*a && !*b;
}

/* Where NEEDLE is in HAY (N bytes), or -1. */
static int find(const char *hay, int n, const char *needle)
{
    int i, j, k = slen(needle);

    for (i = 0; i + k <= n; i++) {
        for (j = 0; j < k && hay[i + j] == needle[j]; j++) {}
        if (j == k) return i;
    }
    return -1;
}

/* An output buffer that refuses to run over rather than cut. */
struct out {
    char *p;
    int   n, max, bad;
};

static void put(struct out *o, const char *s)
{
    while (*s) {
        if (o->n >= o->max - 1) { o->bad = 1; return; }
        o->p[o->n++] = *s++;
    }
    o->p[o->n] = 0;
}

static void put_num(struct out *o, uint32_t v)
{
    char t[12];
    int k = 0;

    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) {
        char one[2] = { t[--k], 0 };

        put(o, one);
    }
}

/* Text in XML, with the five characters that would break it escaped. */
static void put_xml(struct out *o, const char *s)
{
    for (; *s; s++) {
        char one[2] = { *s, 0 };

        put(o, *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
               : *s == '"' ? "&quot;" : *s == '\'' ? "&apos;" : one);
    }
}

static void put_ip(struct out *o, uint32_t ip)
{
    put_num(o, ip >> 24); put(o, ".");
    put_num(o, (ip >> 16) & 255); put(o, ".");
    put_num(o, (ip >> 8) & 255); put(o, ".");
    put_num(o, ip & 255);
}

/* ---- who we are ---------------------------------------------------- */

static char g_uuid[40];             /* this computer's endpoint */
static uint32_t g_boot_s, g_msgno;

/* A UUID out of 16 bytes, as text, version 5's bits set. */
static void uuid_text(const uint8_t b[16], char *out)
{
    static const char hx[] = "0123456789abcdef";
    int i, k = 0;

    for (i = 0; i < 16; i++) {
        uint8_t v = b[i];

        if (i == 6) v = (uint8_t)((v & 0x0F) | 0x50);
        if (i == 8) v = (uint8_t)((v & 0x3F) | 0x80);
        if (i == 4 || i == 6 || i == 8 || i == 10) out[k++] = '-';
        out[k++] = hx[v >> 4];
        out[k++] = hx[v & 15];
    }
    out[k] = 0;
}

/* The endpoint's UUID from the name and the card's address: the same
   every time this computer starts, so that a machine that has seen it
   before knows it again rather than finding a new device. */
static void make_uuid(void)
{
    struct sha256 s;
    uint8_t h[SHA256_LEN];
    const struct net_dev *d = net_device();
    const char *n = smbsrv_computer_name();

    sha256_init(&s);
    sha256_update(&s, "mullion-wsd", 11);
    sha256_update(&s, n, (uint32_t)slen(n));
    if (d) sha256_update(&s, d->mac, 6);
    sha256_final(&s, h);
    uuid_text(h, g_uuid);
}

/* A fresh message id. */
static void message_id(char *out)
{
    uint8_t b[16];

    crypto_random(b, 16);
    uuid_text(b, out);
}

/* ---- WS-Discovery -------------------------------------------------- */

#define WSD_NS \
    "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\"" \
    " xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\"" \
    " xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\"" \
    " xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\"" \
    " xmlns:wsx=\"http://schemas.xmlsoap.org/ws/2004/09/mex\"" \
    " xmlns:pnpx=\"http://schemas.microsoft.com/windows/pnpx/2005/10\"" \
    " xmlns:pub=\"http://schemas.microsoft.com/windows/pub/2005/07\">"
#define WSD_ACT "http://schemas.xmlsoap.org/ws/2005/04/discovery/"
#define ANON    "http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous"

/* The value of the first element whose name ends in TAG ("MessageID"),
   into OUT: its length, or -1. */
static int element(const char *x, int n, const char *tag, char *out, int max)
{
    char t[40];
    int i = 0, at, k;

    while (tag[i] && i < 36) { t[i] = tag[i]; i++; }
    t[i++] = '>';
    t[i] = 0;
    at = find(x, n, t);
    if (at < 0) return -1;
    at += i;
    for (k = 0; at + k < n && x[at + k] != '<' && k < max - 1; k++)
        out[k] = x[at + k];
    out[k] = 0;
    return k;
}

static void header(struct out *o, const char *to, const char *action,
                   const char *relates)
{
    char mid[40];

    message_id(mid);
    put(o, "<?xml version=\"1.0\" encoding=\"utf-8\"?>" WSD_NS "<soap:Header>");
    put(o, "<wsa:To>"); put(o, to); put(o, "</wsa:To>");
    put(o, "<wsa:Action>"); put(o, action); put(o, "</wsa:Action>");
    put(o, "<wsa:MessageID>urn:uuid:"); put(o, mid); put(o, "</wsa:MessageID>");
    if (relates) {
        put(o, "<wsa:RelatesTo>");
        put_xml(o, relates);
        put(o, "</wsa:RelatesTo>");
    }
    put(o, "<wsd:AppSequence InstanceId=\"");
    put_num(o, g_boot_s);
    put(o, "\" MessageNumber=\"");
    put_num(o, ++g_msgno);
    put(o, "\"/></soap:Header><soap:Body>");
}

/* The part of a Hello, a ProbeMatch and a ResolveMatch that names us. */
static void endpoint(struct out *o, uint32_t ip)
{
    put(o, "<wsa:EndpointReference><wsa:Address>urn:uuid:");
    put(o, g_uuid);
    put(o, "</wsa:Address></wsa:EndpointReference>"
           "<wsd:Types>wsdp:Device pub:Computer</wsd:Types><wsd:XAddrs>http://");
    put_ip(o, ip);
    put(o, ":5357/");
    put(o, g_uuid);
    put(o, "/</wsd:XAddrs><wsd:MetadataVersion>1</wsd:MetadataVersion>");
}

/*
 * Whether a Probe's Types are all ones this computer is: a Probe names
 * what it wants, and answering a printer's question as a computer would
 * put us in a list of printers. No Types at all asks for everything.
 */
static int types_match(const char *x, int n)
{
    char t[256];
    int i = 0, k;

    if (element(x, n, "Types", t, sizeof t) < 0) return 1;
    while (t[i]) {
        char word[64];

        while (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n') i++;
        if (!t[i]) break;
        for (k = 0; t[i] && t[i] != ' ' && t[i] != '\t' && t[i] != '\r'
                    && t[i] != '\n' && k < 63; i++)
            word[k++] = t[i];
        word[k] = 0;
        for (k = slen(word); k > 0 && word[k - 1] != ':'; k--) {}
        if (!same_ci(word + k, "Device") && !same_ci(word + k, "Computer"))
            return 0;
    }
    return 1;
}

/* The answer to a WS-Discovery datagram, into OUT: its length, or 0 when
   it wants none. IP is the address to give. */
static int wsd_answer(const char *x, int n, uint32_t ip, char *buf, int max)
{
    struct out o = { buf, 0, max, 0 };
    char mid[128];

    if (element(x, n, "MessageID", mid, sizeof mid) < 0) return 0;
    if (find(x, n, "Probe>") >= 0 || find(x, n, "Probe ") >= 0) {
        if (find(x, n, "ProbeMatches") >= 0 || !types_match(x, n)) return 0;
        header(&o, ANON, WSD_ACT "ProbeMatches", mid);
        put(&o, "<wsd:ProbeMatches><wsd:ProbeMatch>");
        endpoint(&o, ip);
        put(&o, "</wsd:ProbeMatch></wsd:ProbeMatches></soap:Body></soap:Envelope>");
        return o.bad ? 0 : o.n;
    }
    if (find(x, n, "Resolve>") >= 0 || find(x, n, "Resolve ") >= 0) {
        if (find(x, n, "ResolveMatches") >= 0 || find(x, n, g_uuid) < 0) return 0;
        header(&o, ANON, WSD_ACT "ResolveMatches", mid);
        put(&o, "<wsd:ResolveMatches><wsd:ResolveMatch>");
        endpoint(&o, ip);
        put(&o, "</wsd:ResolveMatch></wsd:ResolveMatches></soap:Body></soap:Envelope>");
        return o.bad ? 0 : o.n;
    }
    return 0;
}

static int wsd_hello(uint32_t ip, char *buf, int max, int bye)
{
    struct out o = { buf, 0, max, 0 };

    header(&o, "urn:schemas-xmlsoap-org:ws:2005:04:discovery",
           bye ? WSD_ACT "Bye" : WSD_ACT "Hello", NULL);
    if (bye) {
        put(&o, "<wsd:Bye><wsa:EndpointReference><wsa:Address>urn:uuid:");
        put(&o, g_uuid);
        put(&o, "</wsa:Address></wsa:EndpointReference></wsd:Bye>");
    } else {
        put(&o, "<wsd:Hello>");
        endpoint(&o, ip);
        put(&o, "</wsd:Hello>");
    }
    put(&o, "</soap:Body></soap:Envelope>");
    return o.bad ? 0 : o.n;
}

/* The metadata a WS-Transfer Get is answered with: the device profile's
   three sections, the last naming the computer and its workgroup. */
static int wsd_metadata(const char *req, int n, char *buf, int max)
{
    struct out o = { buf, 0, max, 0 };
    char mid[128], mine[40];

    if (element(req, n, "MessageID", mid, sizeof mid) < 0) mid[0] = 0;
    message_id(mine);
    put(&o, "<?xml version=\"1.0\" encoding=\"utf-8\"?>" WSD_NS "<soap:Header>"
            "<wsa:To>" ANON "</wsa:To><wsa:Action>"
            "http://schemas.xmlsoap.org/ws/2004/09/transfer/GetResponse"
            "</wsa:Action><wsa:MessageID>urn:uuid:");
    put(&o, mine);
    put(&o, "</wsa:MessageID>");
    if (mid[0]) {
        put(&o, "<wsa:RelatesTo>");
        put_xml(&o, mid);
        put(&o, "</wsa:RelatesTo>");
    }
    put(&o, "</soap:Header><soap:Body><wsx:Metadata>"
            "<wsx:MetadataSection Dialect=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/ThisDevice\">"
            "<wsdp:ThisDevice><wsdp:FriendlyName>");
    put_xml(&o, smbsrv_computer_name());
    put(&o, "</wsdp:FriendlyName><wsdp:FirmwareVersion>1.0</wsdp:FirmwareVersion>"
            "<wsdp:SerialNumber>1</wsdp:SerialNumber></wsdp:ThisDevice>"
            "</wsx:MetadataSection>"
            "<wsx:MetadataSection Dialect=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/ThisModel\">"
            "<wsdp:ThisModel><wsdp:Manufacturer>Mullion</wsdp:Manufacturer>"
            "<wsdp:ModelName>Mullion</wsdp:ModelName>"
            "<pnpx:DeviceCategory>Computers</pnpx:DeviceCategory>"
            "</wsdp:ThisModel></wsx:MetadataSection>"
            "<wsx:MetadataSection Dialect=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/Relationship\">"
            "<wsdp:Relationship Type=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/host\">"
            "<wsdp:Host><wsa:EndpointReference><wsa:Address>urn:uuid:");
    put(&o, g_uuid);
    put(&o, "</wsa:Address></wsa:EndpointReference><wsdp:Types>pub:Computer"
            "</wsdp:Types><wsdp:ServiceId>urn:uuid:");
    put(&o, g_uuid);
    put(&o, "</wsdp:ServiceId><pub:Computer>");
    put_xml(&o, smbsrv_computer_name());
    put(&o, "/Workgroup:");
    put_xml(&o, smbsrv_workgroup());
    put(&o, "</pub:Computer></wsdp:Host></wsdp:Relationship>"
            "</wsx:MetadataSection></wsx:Metadata></soap:Body></soap:Envelope>");
    return o.bad ? 0 : o.n;
}

/* ---- mDNS and LLMNR ------------------------------------------------ */

#define T_A    1
#define T_PTR  12
#define T_TXT  16
#define T_AAAA 28
#define T_SRV  33
#define T_ANY  255

/* A DNS name at P in the message M (LEN bytes) as dotted text, following
   compression; the offset after it in the message, or -1. */
static int read_name(const uint8_t *m, int len, int p, char *out, int max)
{
    int n = 0, end = -1, hops = 0;

    while (p < len) {
        int l = m[p];

        if (l == 0) {
            if (end < 0) end = p + 1;
            if (n && out[n - 1] == '.') n--;
            out[n] = 0;
            return end;
        }
        if ((l & 0xC0) == 0xC0) {
            if (p + 1 >= len || ++hops > 16) return -1;
            if (end < 0) end = p + 2;
            p = ((l & 0x3F) << 8) | m[p + 1];
            continue;
        }
        if ((l & 0xC0) || p + 1 + l > len || n + l + 1 >= max) return -1;
        {
            int i;

            for (i = 0; i < l; i++) out[n++] = (char)m[p + 1 + i];
            out[n++] = '.';
        }
        p += 1 + l;
    }
    return -1;
}

struct dns {
    uint8_t *p;
    int      n, max, bad;
};

static void d8(struct dns *d, uint32_t v)
{
    if (d->n >= d->max) { d->bad = 1; return; }
    d->p[d->n++] = (uint8_t)v;
}

static void d16(struct dns *d, uint32_t v) { d8(d, v >> 8); d8(d, v); }
static void d32(struct dns *d, uint32_t v) { d16(d, v >> 16); d16(d, v); }

/* A dotted name as labels, with no compression - which every resolver
   reads, and which keeps the writer a loop. */
static void dname(struct dns *d, const char *s)
{
    while (*s) {
        int k = 0;

        while (s[k] && s[k] != '.') k++;
        d8(d, (uint32_t)k);
        while (k--) d8(d, (uint8_t)*s++);
        if (*s == '.') s++;
    }
    d8(d, 0);
}

/* A record's name, type, class and TTL; the caller writes the data. */
static void rr(struct dns *d, const char *name, uint32_t type, int flush,
               uint32_t ttl)
{
    dname(d, name);
    d16(d, type);
    d16(d, flush ? 0x8001 : 1);
    d32(d, ttl);
}

static void join3(char *out, int max, const char *a, const char *b,
                  const char *c)
{
    struct out o = { out, 0, max, 0 };

    put(&o, a); put(&o, b); put(&o, c);
}

/* The records this computer has, by which of them is wanted. */
#define R_A    1
#define R_PTR  2
#define R_SRV  4
#define R_TXT  8
#define R_SVCS 16

static int records(struct dns *d, int want, uint32_t ip, int legacy,
                   uint32_t ttl_scale)
{
    char host[80], inst[96];
    int n = 0;
    uint32_t short_ttl = 120 * ttl_scale, long_ttl = 4500 * ttl_scale;

    join3(host, sizeof host, smbsrv_computer_name(), ".local", "");
    join3(inst, sizeof inst, smbsrv_computer_name(), "._smb._tcp.local", "");
    if (want & R_PTR) {
        int at;

        rr(d, "_smb._tcp.local", T_PTR, 0, long_ttl);
        at = d->n; d16(d, 0);
        dname(d, inst);
        if (!d->bad) { d->p[at] = (uint8_t)((d->n - at - 2) >> 8);
                       d->p[at + 1] = (uint8_t)(d->n - at - 2); }
        n++;
    }
    if (want & R_SVCS) {
        int at;

        rr(d, "_services._dns-sd._udp.local", T_PTR, 0, long_ttl);
        at = d->n; d16(d, 0);
        dname(d, "_smb._tcp.local");
        if (!d->bad) { d->p[at] = (uint8_t)((d->n - at - 2) >> 8);
                       d->p[at + 1] = (uint8_t)(d->n - at - 2); }
        n++;
    }
    if (want & R_SRV) {
        int at;

        rr(d, inst, T_SRV, !legacy, short_ttl);
        at = d->n; d16(d, 0);
        d16(d, 0); d16(d, 0); d16(d, 445);
        dname(d, host);
        if (!d->bad) { d->p[at] = (uint8_t)((d->n - at - 2) >> 8);
                       d->p[at + 1] = (uint8_t)(d->n - at - 2); }
        n++;
    }
    if (want & R_TXT) {
        rr(d, inst, T_TXT, !legacy, long_ttl);
        d16(d, 1);
        d8(d, 0);
        n++;
    }
    if (want & R_A) {
        rr(d, host, T_A, !legacy, short_ttl);
        d16(d, 4);
        d32(d, ip);
        n++;
    }
    return n;
}

/*
 * The answer to an mDNS query, into OUT: its length, or 0. LEGACY is a
 * query from a port other than 5353 - RFC 6762's "legacy unicast" - which
 * is answered to its sender with its id and its question, and without
 * the cache-flush bit.
 */
static int mdns_answer(const uint8_t *m, int len, uint32_t ip, int legacy,
                       uint8_t *out, int max)
{
    struct dns d = { out, 0, max, 0 };
    char host[80], inst[96], name[256];
    int qd, i, p = 12, want = 0, qstart = 12, qend = 12, n;

    if (len < 12 || (m[2] & 0x80) || (m[2] & 0x78)) return 0;  /* a query */
    qd = (m[4] << 8) | m[5];
    join3(host, sizeof host, smbsrv_computer_name(), ".local", "");
    join3(inst, sizeof inst, smbsrv_computer_name(), "._smb._tcp.local", "");
    for (i = 0; i < qd && i < 16; i++) {
        int type;

        p = read_name(m, len, p, name, sizeof name);
        if (p < 0 || p + 4 > len) return 0;
        type = (m[p] << 8) | m[p + 1];
        p += 4;
        if (i == 0) qend = p;
        if (same_ci(name, host) && (type == T_A || type == T_ANY))
            want |= R_A;
        else if (same_ci(name, "_smb._tcp.local")
                 && (type == T_PTR || type == T_ANY))
            want |= R_PTR | R_SRV | R_TXT | R_A;
        else if (same_ci(name, inst)
                 && (type == T_SRV || type == T_TXT || type == T_ANY))
            want |= (type == T_TXT ? R_TXT : type == T_SRV ? R_SRV | R_A
                     : R_SRV | R_TXT | R_A);
        else if (same_ci(name, "_services._dns-sd._udp.local")
                 && (type == T_PTR || type == T_ANY))
            want |= R_SVCS;
    }
    if (!want) return 0;
    d16(&d, legacy ? (uint32_t)((m[0] << 8) | m[1]) : 0);
    d16(&d, 0x8400);                    /* a response, authoritative */
    d16(&d, legacy ? 1 : 0);
    d16(&d, 0);                         /* answers, filled below */
    d16(&d, 0); d16(&d, 0);
    if (legacy)
        for (i = qstart; i < qend; i++) d8(&d, m[i]);
    n = records(&d, want, ip, legacy, 1);
    if (d.bad || d.n < 12) return 0;
    out[6] = (uint8_t)(n >> 8);
    out[7] = (uint8_t)n;
    return d.n;
}

/* Every record, unasked: the announcement (TTL_SCALE 1) and the goodbye
   that withdraws them (0). */
static int mdns_announce(uint32_t ip, int goodbye, uint8_t *out, int max)
{
    struct dns d = { out, 0, max, 0 };
    int n;

    d16(&d, 0); d16(&d, 0x8400); d16(&d, 0); d16(&d, 0); d16(&d, 0); d16(&d, 0);
    n = records(&d, R_PTR | R_SRV | R_TXT | R_A | R_SVCS, ip, 0,
                goodbye ? 0 : 1);
    if (d.bad) return 0;
    out[6] = (uint8_t)(n >> 8);
    out[7] = (uint8_t)n;
    return d.n;
}

/* The answer to an LLMNR query for this computer's name: its length, or
   0 when it is for another. A question for a record we lack is answered
   with none, which RFC 4795 asks of the computer that owns the name. */
static int llmnr_answer(const uint8_t *m, int len, uint32_t ip, uint8_t *out,
                        int max)
{
    struct dns d = { out, 0, max, 0 };
    char name[256];
    int p, type, i, n = 0;

    if (len < 12 || (m[2] & 0x80) || (m[2] & 0x78)) return 0;
    if (((m[4] << 8) | m[5]) != 1) return 0;
    p = read_name(m, len, 12, name, sizeof name);
    if (p < 0 || p + 4 > len) return 0;
    if (!same_ci(name, smbsrv_computer_name())) return 0;
    type = (m[p] << 8) | m[p + 1];
    d16(&d, (uint32_t)((m[0] << 8) | m[1]));
    d16(&d, 0x8000);                    /* a response */
    d16(&d, 1); d16(&d, 0); d16(&d, 0); d16(&d, 0);
    for (i = 12; i < p + 4; i++) d8(&d, m[i]);
    if (type == T_A || type == T_ANY) {
        rr(&d, name, T_A, 0, 30);
        d16(&d, 4);
        d32(&d, ip);
        n = 1;
    }
    if (d.bad) return 0;
    out[6] = 0;
    out[7] = (uint8_t)n;
    return d.n;
}

/* ---- the datagrams, queued from interrupt context ------------------ */

static struct {
    volatile int used;
    uint16_t lport, port, len;
    uint32_t ip;
    uint8_t  d[PKT_MAX];
} g_q[QUEUE];

static void enqueue(uint16_t lport, uint32_t ip, uint16_t port,
                    const uint8_t *d, uint32_t len)
{
    int i;
    uint32_t k;

    if (ip == net_ip() || len > PKT_MAX) return;    /* our own, looped */
    for (i = 0; i < QUEUE; i++)
        if (!g_q[i].used) {
            for (k = 0; k < len; k++) g_q[i].d[k] = d[k];
            g_q[i].len = (uint16_t)len;
            g_q[i].ip = ip;
            g_q[i].port = port;
            g_q[i].lport = lport;
            g_q[i].used = 1;
            return;
        }
}

static void rx_mdns(uint32_t ip, uint16_t port, const uint8_t *d, uint32_t len)
{
    enqueue(MDNS_PORT, ip, port, d, len);
}

static void rx_llmnr(uint32_t ip, uint16_t port, const uint8_t *d, uint32_t len)
{
    enqueue(LLMNR_PORT, ip, port, d, len);
}

static void rx_wsd(uint32_t ip, uint16_t port, const uint8_t *d, uint32_t len)
{
    enqueue(WSD_PORT, ip, port, d, len);
}

/* ---- the metadata's HTTP ------------------------------------------- */

static struct conn {
    int      used, sock, len, sent, outlen;
    uint32_t since;
    char     req[REQ_MAX];
    char     out[OUT_MAX + 256];
} g_conn[CONNS];

static int g_listen = -1;

static void conn_close(struct conn *c)
{
    sock_destroy(c->sock);
    c->used = 0;
}

static void http_answer(struct conn *c)
{
    static char body[OUT_MAX];
    struct out o = { c->out, 0, sizeof c->out, 0 };
    int at = find(c->req, c->len, "\r\n\r\n"), n;

    n = wsd_metadata(c->req + at + 4, c->len - at - 4, body, sizeof body);
    if (!n) {
        put(&o, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n"
                "Connection: close\r\n\r\n");
    } else {
        put(&o, "HTTP/1.1 200 OK\r\nContent-Type: application/soap+xml\r\n"
                "Content-Length: ");
        put_num(&o, (uint32_t)n);
        put(&o, "\r\nConnection: close\r\n\r\n");
        put(&o, body);
    }
    c->outlen = o.bad ? 0 : o.n;
    c->sent = 0;
}

/* The Content-Length a request's headers give, or 0. */
static int content_length(const char *h, int n)
{
    int i, v = 0;

    for (i = 0; i + 15 < n; i++) {
        static const char k[] = "content-length:";
        int j;

        for (j = 0; j < 15 && low(h[i + j]) == k[j]; j++) {}
        if (j == 15) {
            i += 15;
            while (i < n && h[i] == ' ') i++;
            while (i < n && h[i] >= '0' && h[i] <= '9') v = v * 10 + h[i++] - '0';
            return v;
        }
    }
    return 0;
}

static void http_tick(void)
{
    int i;

    for (i = 0; i < CONNS; i++) {
        struct conn *c = &g_conn[i];
        int64_t k;

        if (!c->used) {
            struct sockaddr_in from;

            k = sock_accept(g_listen, &from);
            if (k < 0) continue;
            c->used = 1;
            c->sock = (int)k;
            c->len = c->sent = c->outlen = 0;
            c->since = timer_ms();
            sock_set_nonblock(c->sock, 1);
        }
        if (c->outlen) {
            k = sock_send(c->sock, c->out + c->sent,
                          (uint64_t)(c->outlen - c->sent), 0, 0);
            if (k > 0) c->sent += (int)k;
            if ((k < 0 && k != -11) || c->sent >= c->outlen) conn_close(c);
            continue;
        }
        k = sock_recv(c->sock, c->req + c->len,
                      (uint64_t)(REQ_MAX - 1 - c->len), 0, 0);
        if (k == 0 || (k < 0 && k != -11)
            || timer_ms() - c->since > 10000) {
            conn_close(c);
            continue;
        }
        if (k > 0) {
            int at;

            c->len += (int)k;
            c->req[c->len] = 0;
            at = find(c->req, c->len, "\r\n\r\n");
            if (at >= 0 && c->len >= at + 4 + content_length(c->req, at))
                http_answer(c);
            else if (c->len >= REQ_MAX - 1)
                conn_close(c);
        }
    }
}

/* ---- starting, answering, stopping --------------------------------- */

static int g_on;
static uint32_t g_on_ip, g_announce_at;
static int g_announced;

static void send_group(uint32_t group, uint16_t port, const void *d, int n)
{
    if (n > 0) udp_send(group, port, port, d, (uint32_t)n);
}

static void start(uint32_t ip)
{
    static char buf[2048];
    struct sockaddr_in sa;
    int one = 1, n;

    if (!g_uuid[0]) make_uuid();
    if (!g_boot_s) g_boot_s = timer_ms() / 1000 + 1;
    if (udp_bind(MDNS_PORT, rx_mdns) != 0
        || udp_bind(LLMNR_PORT, rx_llmnr) != 0
        || udp_bind(WSD_PORT, rx_wsd) != 0)
        kprintf("netpub: a discovery port could not be bound\n");
    net_join(MDNS_GROUP);
    net_join(LLMNR_GROUP);
    net_join(WSD_GROUP);

    g_listen = (int)sock_create(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (g_listen >= 0) {
        sock_setopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        for (n = 0; n < (int)sizeof sa; n++) ((uint8_t *)&sa)[n] = 0;
        sa.sin_family = AF_INET;
        sa.sin_port = (uint16_t)((HTTP_PORT >> 8) | (HTTP_PORT & 0xFF) << 8);
        if (sock_bind(g_listen, &sa) < 0 || sock_listen(g_listen, CONNS) < 0) {
            sock_destroy(g_listen);
            g_listen = -1;
        }
    }

    n = wsd_hello(ip, buf, sizeof buf, 0);
    send_group(WSD_GROUP, WSD_PORT, buf, n);
    n = mdns_announce(ip, 0, (uint8_t *)buf, sizeof buf);
    send_group(MDNS_GROUP, MDNS_PORT, buf, n);
    g_announce_at = timer_ms() + 1000;
    g_announced = 1;
    g_on = 1;
    g_on_ip = ip;
    kprintf("netpub: %s announced on the network as %s, workgroup %s\n",
            smbsrv_computer_name(), g_uuid, smbsrv_workgroup());
}

static void stop(void)
{
    static char buf[2048];
    int i, n;

    n = wsd_hello(g_on_ip, buf, sizeof buf, 1);
    send_group(WSD_GROUP, WSD_PORT, buf, n);
    n = mdns_announce(g_on_ip, 1, (uint8_t *)buf, sizeof buf);
    send_group(MDNS_GROUP, MDNS_PORT, buf, n);
    udp_unbind(MDNS_PORT);
    udp_unbind(LLMNR_PORT);
    udp_unbind(WSD_PORT);
    net_leave(MDNS_GROUP);
    net_leave(LLMNR_GROUP);
    net_leave(WSD_GROUP);
    for (i = 0; i < CONNS; i++) if (g_conn[i].used) conn_close(&g_conn[i]);
    if (g_listen >= 0) sock_destroy(g_listen);
    g_listen = -1;
    for (i = 0; i < QUEUE; i++) g_q[i].used = 0;
    g_on = 0;
    kprintf("netpub: no longer announced\n");
}

void netpub_withdraw(void)
{
    if (g_on) stop();
    g_uuid[0] = 0;                      /* the endpoint is the name's */
}

void netpub_tick(void)
{
    static char buf[2048];
    uint32_t ip = net_ip();
    int want = ip && smbsrv_share_count() > 0, i;

    if (g_on && (!want || ip != g_on_ip)) stop();
    if (!g_on && want) start(ip);
    if (!g_on) return;

    /* RFC 6762 8.3: announce twice, a second apart */
    if (g_announced == 1 && (int32_t)(timer_ms() - g_announce_at) >= 0) {
        int n = mdns_announce(ip, 0, (uint8_t *)buf, sizeof buf);

        send_group(MDNS_GROUP, MDNS_PORT, buf, n);
        g_announced = 2;
    }

    for (i = 0; i < QUEUE; i++) {
        int n = 0;

        if (!g_q[i].used) continue;
        if (g_q[i].lport == MDNS_PORT) {
            int legacy = g_q[i].port != MDNS_PORT;

            n = mdns_answer(g_q[i].d, g_q[i].len, ip, legacy,
                            (uint8_t *)buf, sizeof buf);
            if (n && legacy) udp_send(g_q[i].ip, g_q[i].port, MDNS_PORT, buf,
                                      (uint32_t)n);
            else if (n) send_group(MDNS_GROUP, MDNS_PORT, buf, n);
        } else if (g_q[i].lport == LLMNR_PORT) {
            n = llmnr_answer(g_q[i].d, g_q[i].len, ip, (uint8_t *)buf,
                             sizeof buf);
            if (n) udp_send(g_q[i].ip, g_q[i].port, LLMNR_PORT, buf,
                            (uint32_t)n);
        } else {
            n = wsd_answer((const char *)g_q[i].d, g_q[i].len, ip, buf,
                           sizeof buf);
            if (n) udp_send(g_q[i].ip, g_q[i].port, WSD_PORT, buf,
                            (uint32_t)n);
        }
        g_q[i].used = 0;
    }
    if (g_listen >= 0) http_tick();
}

/* ---- the self-check ------------------------------------------------ */

/*
 * The answers built for questions made here, with no network: what a
 * Windows machine's Probe, a printer's Probe, a Get, an mDNS query from
 * port 5353 and a legacy one, and LLMNR for us and for another name get.
 * Each bit is one answer read back by the parser netbrowse.c uses where
 * there is one, rather than only its length.
 */
void netpub_selftest(void)
{
    static char x[2048], o[4096];
    static uint8_t q[512], a[1024];
    uint32_t ip = IPV4(192, 168, 1, 20), score = 0;
    int n, k;
    char v[96];

    if (!g_uuid[0]) make_uuid();
    {
        struct out s = { x, 0, sizeof x, 0 };

        put(&s, WSD_NS "<soap:Header><wsa:MessageID>urn:uuid:1234</wsa:MessageID>"
                "</soap:Header><soap:Body><wsd:Probe><wsd:Types>wsdp:Device"
                "</wsd:Types></wsd:Probe></soap:Body></soap:Envelope>");
        n = wsd_answer(x, s.n, ip, o, sizeof o);
        if (n && find(o, n, "ProbeMatches") >= 0
            && element(o, n, "RelatesTo", v, sizeof v) > 0
            && same_ci(v, "urn:uuid:1234")
            && find(o, n, "http://192.168.1.20:5357/") >= 0)
            score |= 1;
    }
    {
        struct out s = { x, 0, sizeof x, 0 };

        put(&s, WSD_NS "<soap:Header><wsa:MessageID>urn:uuid:9</wsa:MessageID>"
                "</soap:Header><soap:Body><wsd:Probe><wsd:Types>wsdp:Device "
                "wprt:PrintDeviceType</wsd:Types></wsd:Probe></soap:Body>"
                "</soap:Envelope>");
        if (!wsd_answer(x, s.n, ip, o, sizeof o)) score |= 2;
    }
    n = wsd_metadata("<wsa:MessageID>urn:uuid:77</wsa:MessageID>", 41, o,
                     sizeof o);
    if (n && element(o, n, "Computer", v, sizeof v) > 0
        && find(v, slen(v), "/Workgroup:") > 0
        && element(o, n, "RelatesTo", v, sizeof v) > 0)
        score |= 4;

    /* mDNS: NAME.local A? from port 5353, then the same as legacy */
    {
        struct dns d = { q, 0, sizeof q, 0 };
        char host[80];

        join3(host, sizeof host, smbsrv_computer_name(), ".local", "");
        d16(&d, 0x1234); d16(&d, 0); d16(&d, 1); d16(&d, 0); d16(&d, 0); d16(&d, 0);
        dname(&d, host); d16(&d, T_A); d16(&d, 1);
        n = mdns_answer(q, d.n, ip, 0, a, sizeof a);
        if (n > 12 && a[0] == 0 && a[1] == 0 && a[7] == 1
            && a[n - 4] == 192 && a[n - 1] == 20)
            score |= 8;
        n = mdns_answer(q, d.n, ip, 1, a, sizeof a);
        if (n > 12 && a[0] == 0x12 && a[1] == 0x34 && a[5] == 1 && a[7] == 1
            && a[n - 1] == 20)
            score |= 16;
    }
    /* _smb._tcp.local PTR? gets the PTR, SRV, TXT and A */
    {
        struct dns d = { q, 0, sizeof q, 0 };

        d16(&d, 0); d16(&d, 0); d16(&d, 1); d16(&d, 0); d16(&d, 0); d16(&d, 0);
        dname(&d, "_smb._tcp.local"); d16(&d, T_PTR); d16(&d, 1);
        n = mdns_answer(q, d.n, ip, 0, a, sizeof a);
        if (n > 12 && a[7] == 4) score |= 32;
    }
    /* LLMNR for our name, and for another */
    {
        struct dns d = { q, 0, sizeof q, 0 };

        d16(&d, 0x0042); d16(&d, 0); d16(&d, 1); d16(&d, 0); d16(&d, 0); d16(&d, 0);
        dname(&d, smbsrv_computer_name()); d16(&d, T_A); d16(&d, 1);
        n = llmnr_answer(q, d.n, ip, a, sizeof a);
        if (n > 12 && a[1] == 0x42 && (a[2] & 0x80) && a[7] == 1
            && a[n - 2] == 1 && a[n - 1] == 20)
            score |= 64;
        d.n = 12;
        dname(&d, "SOMEONE-ELSE"); d16(&d, T_A); d16(&d, 1);
        if (!llmnr_answer(q, d.n, ip, a, sizeof a)) score |= 128;
    }
    /* the name reader follows a compression pointer */
    {
        static const uint8_t m[] = { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
            4, 'h', 'o', 's', 't', 5, 'l', 'o', 'c', 'a', 'l', 0,
            0xC0, 12 };
        char nm[64];

        k = read_name(m, sizeof m, 24, nm, sizeof nm);
        if (k == 26 && same_ci(nm, "host.local")) score |= 256;
    }
    kprintf("netpub: selftest %s, %u of 511\n", score == 511 ? "OK" : "WRONG",
            score);
}
