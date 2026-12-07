/*
 * IPP, CLIENT SIDE - see ipp.h.
 *
 * **A PRINT-JOB IS ONE HTTP POST**: the IPP request - a version, the
 * operation, a request id, then attribute groups of tag, name and value
 * - with the document's bytes straight after its end tag, all of it the
 * body of one request with a Content-Length. The answer is the same
 * shape, and the two numbers worth reading in it are the status code in
 * its third and fourth bytes and the job-id the printer gave.
 *
 * **WHAT THE PRINTER IS TOLD IS WHAT IT CANNOT WORK OUT.** The document
 * format, because PWG Raster is not the printer's default; the name and
 * the copies, because those are the program's. The medium is in every
 * page's own header, so it is not said twice.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "ipp.h"
#include "net.h"
#include "mem.h"
#include "thread.h"
#include "kalloc.h"
#include "serial.h"
#include "timer.h"
#include "rtc.h"
#include "mdns.h"

#define IPP_PORT       631
#define CHUNK          65536u
#define REQ_MAX        1024

/* ------------------------------------------------------------------ */
/* The document buffer                                                 */
/* ------------------------------------------------------------------ */

static void mcopy(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n--) *d++ = *s++;
}

int ipp_buf_reserve(struct ipp_buf *b, uint32_t more)
{
    uint32_t want, frames;
    uint64_t phys;
    uint8_t *data;

    if (b->cap - b->len >= more) return 1;
    want = b->cap ? b->cap : 1u << 20;
    while (want - b->len < more) {
        if (want >= 0x80000000u) return 0;
        want *= 2;
    }
    frames = (want + 4095) / 4096;
    phys = phys_alloc(frames, MEM_4GB);
    if (!phys) {
        kprintf("ipp: no %u KB for the document\n", want / 1024);
        return 0;
    }
    data = (uint8_t *)phys_to_virt(phys);
    if (b->data) {
        mcopy(data, b->data, b->len);
        phys_free(b->phys, b->frames);
    }
    b->data = data;
    b->phys = phys;
    b->frames = frames;
    b->cap = frames * 4096;
    return 1;
}

void ipp_buf_free(struct ipp_buf *b)
{
    if (b->data) phys_free(b->phys, b->frames);
    b->data = NULL;
    b->len = b->cap = b->frames = 0;
    b->phys = 0;
}

/* ------------------------------------------------------------------ */
/* The address                                                         */
/* ------------------------------------------------------------------ */

static int slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int prefix(const char *s, const char *p)
{
    for (; *p; s++, p++) if (lower(*s) != *p) return 0;
    return 1;
}

int ipp_is_uri(const char *uri)
{
    return uri && prefix(uri, "ipp://") && uri[6];
}

/* ipp://host[:port]/path into its parts. */
static int split(const char *uri, char *host, int hmax, uint16_t *port,
                 const char **path)
{
    const char *p = uri + 6;
    int n = 0;

    if (!ipp_is_uri(uri)) return -1;
    while (*p && *p != ':' && *p != '/' && n < hmax - 1) host[n++] = *p++;
    host[n] = 0;
    if (!n) return -1;
    *port = IPP_PORT;
    if (*p == ':') {
        uint32_t v = 0;

        for (p++; *p >= '0' && *p <= '9'; p++) v = v * 10 + (uint32_t)(*p - '0');
        if (!v || v > 65535) return -1;
        *port = (uint16_t)v;
    }
    *path = *p == '/' ? p : "/";
    return 0;
}

/* A dotted quad, a ".local" name for mDNS - a printer found on the
   network is kept by its name - or a name for the resolver. */
static int address(const char *host, uint32_t *ip)
{
    uint32_t a = 0, v = 0;
    int dots = 0, digits = 0;
    const char *p;

    for (p = host; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            v = v * 10 + (uint32_t)(*p - '0');
            if (v > 255 || ++digits > 3) break;
        } else if (*p == '.' && digits) {
            a = a << 8 | v;
            v = 0; digits = 0; dots++;
        } else {
            break;
        }
    }
    if (!*p && dots == 3 && digits) { *ip = a << 8 | v; return 0; }
    if (mdns_is_local(host)) return mdns_resolve(host, ip, 2000);
    return dns_resolve(host, ip, 5000) == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* The request                                                         */
/* ------------------------------------------------------------------ */

#define TAG_OPERATION  0x01
#define TAG_JOB        0x02
#define TAG_END        0x03
#define TAG_PRINTER    0x04
#define TAG_INTEGER    0x21
#define TAG_BOOLEAN    0x22
#define TAG_ENUM       0x23
#define TAG_BEGCOL     0x34
#define TAG_ENDCOL     0x37
#define TAG_TEXT       0x41
#define TAG_NAME       0x42
#define TAG_KEYWORD    0x44
#define TAG_URI        0x45
#define TAG_CHARSET    0x47
#define TAG_LANGUAGE   0x48
#define TAG_MIME       0x49
#define TAG_MEMBER     0x4A

#define OP_PRINT_JOB   0x0002
#define OP_GET_PRINTER 0x000B

struct out { uint8_t *p; int n, max; };

static void put(struct out *o, const void *d, int n)
{
    const uint8_t *s = (const uint8_t *)d;

    while (n-- > 0) {
        if (o->n < o->max) o->p[o->n] = *s;
        o->n++; s++;
    }
}

static void put8(struct out *o, int v) { uint8_t b = (uint8_t)v; put(o, &b, 1); }
static void put16(struct out *o, int v) { put8(o, v >> 8); put8(o, v); }

static void attr(struct out *o, int tag, const char *name, const void *v,
                 int vlen)
{
    put8(o, tag);
    put16(o, slen(name));
    put(o, name, slen(name));
    put16(o, vlen);
    put(o, v, vlen);
}

static void attr_s(struct out *o, int tag, const char *name, const char *v)
{
    attr(o, tag, name, v, slen(v));
}

static void attr_i(struct out *o, int tag, const char *name, int v)
{
    uint8_t n[4];

    n[0] = (uint8_t)(v >> 24); n[1] = (uint8_t)(v >> 16);
    n[2] = (uint8_t)(v >> 8);  n[3] = (uint8_t)v;
    attr(o, tag, name, n, 4);
}

static void head(struct out *o, int op, const char *uri)
{
    put16(o, 0x0200);                      /* IPP 2.0 */
    put16(o, op);
    put16(o, 0); put16(o, 1);              /* request-id 1 */
    put8(o, TAG_OPERATION);
    attr_s(o, TAG_CHARSET, "attributes-charset", "utf-8");
    attr_s(o, TAG_LANGUAGE, "attributes-natural-language", "en");
    attr_s(o, TAG_URI, "printer-uri", uri);
    attr_s(o, TAG_NAME, "requesting-user-name", "Mullion");
}

/*
 * **ONLY WHAT IS NOT THE PRINTER'S DEFAULT IS SAID.** `sides` and
 * `print-quality` are plain job attributes; a paper source goes inside
 * `media-col`, a collection - a begin, a member name and its value, an
 * end - which is RFC 8011's form and the one IPP Everywhere asks for.
 */
static int request(uint8_t *buf, int max, const char *uri, const char *job,
                   const struct ipp_opts *op)
{
    static const char *const SIDES[3] = {
        "one-sided", "two-sided-long-edge", "two-sided-short-edge" };
    struct out o;

    o.p = buf; o.n = 0; o.max = max;
    head(&o, OP_PRINT_JOB, uri);
    attr_s(&o, TAG_NAME, "job-name", job && job[0] ? job : "Untitled");
    attr_s(&o, TAG_MIME, "document-format", "image/pwg-raster");
    if (op && (op->copies > 1 || op->sides || op->quality || op->source[0])) {
        put8(&o, TAG_JOB);
        if (op->copies > 1) attr_i(&o, TAG_INTEGER, "copies", op->copies);
        if (op->sides > 0 && op->sides < 3)
            attr_s(&o, TAG_KEYWORD, "sides", SIDES[op->sides]);
        if (op->quality >= 3 && op->quality <= 5)
            attr_i(&o, TAG_ENUM, "print-quality", op->quality);
        if (op->source[0]) {
            attr(&o, TAG_BEGCOL, "media-col", "", 0);
            attr_s(&o, TAG_MEMBER, "", "media-source");
            attr_s(&o, TAG_KEYWORD, "", op->source);
            attr(&o, TAG_ENDCOL, "", "", 0);
        }
    }
    put8(&o, TAG_END);
    return o.n <= max ? o.n : -1;
}

/* Get-Printer-Attributes, for the few this client reads. */
static int query_request(uint8_t *buf, int max, const char *uri)
{
    static const char *const WANT[] = {
        "printer-state", "printer-state-reasons", "printer-make-and-model",
        "sides-supported", "print-quality-supported",
        "media-source-supported", "pwg-raster-document-sheet-back" };
    struct out o;
    unsigned i;

    o.p = buf; o.n = 0; o.max = max;
    head(&o, OP_GET_PRINTER, uri);
    for (i = 0; i < sizeof WANT / sizeof WANT[0]; i++)
        attr_s(&o, TAG_KEYWORD, i ? "" : "requested-attributes", WANT[i]);
    put8(&o, TAG_END);
    return o.n <= max ? o.n : -1;
}

static int dec(char *o, uint32_t v)
{
    char t[12];
    int n = 0, k = 0;

    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) o[k++] = t[--n];
    o[k] = 0;
    return k;
}

static void cat(char *d, int max, const char *s)
{
    int n = slen(d);

    while (*s && n < max - 1) d[n++] = *s++;
    d[n] = 0;
}

/* ------------------------------------------------------------------ */
/* The answer                                                          */
/* ------------------------------------------------------------------ */

static int find(const uint8_t *b, int n, const char *s)
{
    int i, k, m = slen(s);

    for (i = 0; i + m <= n; i++) {
        for (k = 0; k < m && lower(b[i + k]) == lower(s[k]); k++) ;
        if (k == m) return i;
    }
    return -1;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = lower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/*
 * **THE IPP MESSAGE OUT OF AN HTTP ANSWER**, past any 100 Continue and
 * with a chunked body joined back into one run, in place. Print-Job's
 * answer is a few hundred bytes and arrived in one chunk; a printer's
 * attributes can be several, which skipping only the first chunk's
 * length - all this did before Get-Printer-Attributes - would read as
 * attributes. The length of the message, or -1.
 */
static int body(uint8_t *b, int n, uint8_t **msg)
{
    int at = find(b, n, "\r\n\r\n"), i;

    while (at >= 0 && n - at > 12 && find(b, at + 4, "HTTP/1.1 100") == 0) {
        b += at + 4; n -= at + 4;              /* past a 100 Continue */
        at = find(b, n, "\r\n\r\n");
    }
    if (at < 0) return -1;
    if (find(b, 16, " 200") < 0) {
        kprintf("ipp: the printer answered \"");
        for (i = 0; i < n && b[i] != '\r' && i < 60; i++) kprintf("%c", b[i]);
        kprintf("\"\n");
        return -1;
    }
    if (find(b, at, "transfer-encoding: chunked") >= 0) {
        uint8_t *dst = b + at + 4, *src = dst, *end = b + n;
        int len = 0;

        for (;;) {
            int size = 0, d;

            while (src < end && (d = hexval(*src)) >= 0) { size = size * 16 + d; src++; }
            while (src < end && *src != '\n') src++;
            if (src < end) src++;
            if (!size || src + size > end) break;
            for (i = 0; i < size; i++) dst[len + i] = src[i];
            len += size;
            src += size;
            if (src + 2 <= end && src[0] == '\r') src += 2;
        }
        *msg = dst;
        return len;
    }
    *msg = b + at + 4;
    return n - (at + 4);
}

/*
 * The attributes of an IPP message, one value at a time: the name an
 * additional value repeats is the last one given, which is how a list -
 * sides-supported's several keywords - is spelled.
 */
struct walk {
    const uint8_t *b;
    int n, at;
    char name[48];
    int tag;
    const uint8_t *v;
    int vl;
};

static void walk_start(struct walk *w, const uint8_t *b, int n)
{
    w->b = b; w->n = n; w->at = 8; w->name[0] = 0;
}

static int walk_next(struct walk *w)
{
    while (w->at < w->n) {
        const uint8_t *b = w->b;
        int i = w->at, nl, vl, k;

        if (b[i] < 0x10) {
            if (b[i] == TAG_END) return 0;
            w->at++;
            continue;
        }
        if (i + 3 > w->n) return 0;
        nl = b[i + 1] << 8 | b[i + 2];
        if (i + 5 + nl > w->n) return 0;
        vl = b[i + 3 + nl] << 8 | b[i + 4 + nl];
        if (i + 5 + nl + vl > w->n) return 0;
        if (nl) {
            for (k = 0; k < nl && k < (int)sizeof w->name - 1; k++)
                w->name[k] = (char)b[i + 3 + k];
            w->name[k] = 0;
        }
        w->tag = b[i];
        w->v = b + i + 5 + nl;
        w->vl = vl;
        w->at = i + 5 + nl + vl;
        return 1;
    }
    return 0;
}

static int same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if (lower(*a) != lower(*b)) return 0;
    return *a == *b;
}

static int int_of(const struct walk *w)
{
    return w->vl == 4 ? (int)(w->v[0] << 24 | w->v[1] << 16 | w->v[2] << 8
                              | w->v[3]) : 0;
}

static void str_of(const struct walk *w, char *out, int max)
{
    int k;

    for (k = 0; k < w->vl && k < max - 1; k++) out[k] = (char)w->v[k];
    out[k] = 0;
}

/*
 * **WHETHER THE ANSWER HAS ALL ARRIVED**, because a printer is entitled
 * to keep the connection open whatever "Connection: close" asked - CUPS's
 * own test printer does - so waiting for its end costs the whole read
 * timeout. Done once a Content-Length's worth of body is in, or the last
 * chunk of a chunked one.
 */
static int complete(const uint8_t *b, int n)
{
    int at, cl, i;

    for (;;) {
        at = find(b, n, "\r\n\r\n");
        if (at < 0) return 0;
        if (find(b, at + 4, "HTTP/1.1 100") != 0) break;
        b += at + 4; n -= at + 4;
    }
    if (find(b, at, "transfer-encoding: chunked") >= 0)
        return find(b + at, n - at, "\r\n0\r\n\r\n") >= 0;
    cl = find(b, at, "content-length:");
    if (cl < 0) return 0;
    cl += 15;
    while (b[cl] == ' ') cl++;
    for (i = 0; b[cl] >= '0' && b[cl] <= '9'; cl++) i = i * 10 + (b[cl] - '0');
    return n - (at + 4) >= i;
}

/* ------------------------------------------------------------------ */
/* Sending                                                             */
/* ------------------------------------------------------------------ */

/*
 * **ONE HTTP EXCHANGE**: the request and the document as the body of one
 * POST, and the answer read until it is complete. The bytes of the
 * answer, or a negative error: -1 the address is not one, -2 nothing
 * answers there, -3 the request did not go.
 */
/*
 * What the spooler is sending, as Print Manager's Size column reads it -
 * "%d%% of %uK" - and a deletion asked for while it goes. Both NULL when
 * ipp_print is called on its own, from a boot check.
 */
static volatile uint32_t *g_progress;
static volatile int      *g_cancel;

static int exchange(const char *uri, const uint8_t *req, int rlen,
                    const uint8_t *doc, uint32_t len, uint8_t *ans, int cap,
                    uint32_t wait, char *host, int hmax)
{
    static char hd[512];
    char num[12];
    const char *path;
    uint16_t port;
    uint32_t ip, sent = 0;
    int h, n, got = 0;

    if (split(uri, host, hmax, &port, &path) != 0) {
        kprintf("ipp: \"%s\" is not an ipp:// address\n", uri);
        return -1;
    }
    if (!net_up() || address(host, &ip) != 0) {
        kprintf("ipp: %s cannot be reached - %s\n", host,
                net_up() ? "the name does not resolve" : "no network");
        return -2;
    }

    hd[0] = 0;
    cat(hd, sizeof hd, "POST ");
    cat(hd, sizeof hd, path);
    cat(hd, sizeof hd, " HTTP/1.1\r\nHost: ");
    cat(hd, sizeof hd, host);
    cat(hd, sizeof hd, ":");
    dec(num, port); cat(hd, sizeof hd, num);
    cat(hd, sizeof hd, "\r\nContent-Type: application/ipp\r\n"
                       "Content-Length: ");
    dec(num, (uint32_t)rlen + len); cat(hd, sizeof hd, num);
    cat(hd, sizeof hd, "\r\nConnection: close\r\n\r\n");

    h = tcp_connect(ip, port, wait);
    if (h < 0) {
        kprintf("ipp: no connection to %s port %u (%d)\n", host, port, h);
        return -2;
    }
    if (tcp_send(h, hd, (uint32_t)slen(hd), wait) != slen(hd) ||
        tcp_send(h, req, (uint32_t)rlen, wait) != rlen) {
        kprintf("ipp: the request did not go\n");
        tcp_close(h);
        return -3;
    }
    while (sent < len) {
        uint32_t k = len - sent > CHUNK ? CHUNK : len - sent;

        if (g_cancel && *g_cancel) {
            kprintf("ipp: deleted while it was sent, at %u of %u bytes\n",
                    sent, len);
            tcp_close(h);
            return -6;
        }
        n = tcp_send(h, doc + sent, k, 30000);
        if (n <= 0) break;
        sent += (uint32_t)n;
        if (g_progress) *g_progress = sent;
    }
    if (sent < len) {
        kprintf("ipp: sent %u of %u document bytes\n", sent, len);
        tcp_close(h);
        return -3;
    }
    for (;;) {
        n = tcp_recv(h, ans + got, (uint32_t)(cap - got), wait * 3);
        if (n <= 0) break;
        got += n;
        if (got == cap || complete(ans, got)) break;
    }
    tcp_close(h);
    return got;
}

int ipp_print(const char *uri, const char *job, const struct ipp_opts *op,
              const uint8_t *doc, uint32_t len)
{
    static uint8_t req[REQ_MAX];
    static uint8_t ans[4096];
    char host[96];
    uint8_t *msg;
    uint32_t started = timer_ms(), lost = tcp_timeouts();
    uint32_t fast = tcp_fast_retransmits();
    int rlen, got, mlen, status, id = 0;
    struct walk w;

    rlen = request(req, REQ_MAX, uri, job, op);
    if (rlen < 0) return -1;
    got = exchange(uri, req, rlen, doc, len, ans, (int)sizeof ans, 10000,
                   host, (int)sizeof host);
    if (got < 0) return got;
    mlen = body(ans, got, &msg);
    if (mlen < 8) {
        kprintf("ipp: no IPP answer in %d bytes\n", got);
        return -4;
    }
    status = msg[2] << 8 | msg[3];
    walk_start(&w, msg, mlen);
    while (walk_next(&w))
        if (w.tag == TAG_INTEGER && same(w.name, "job-id")) id = int_of(&w);
    /* server-error-busy: printing another job, which is a reason to wait
       rather than one to throw the document away. */
    if (status == 0x0507) {
        kprintf("ipp: the printer is busy with another job\n");
        return -7;
    }
    if (status > 0x00FF) {
        kprintf("ipp: the printer refused the job, status 0x%04x\n", status);
        return -5;
    }
    kprintf("ipp: job %d accepted by %s, %u bytes in %u ms%s", id, host,
            len, (unsigned)(timer_ms() - started),
            status ? " (with a warning status)" : "");
    if (tcp_timeouts() != lost)
        kprintf(", %u retransmission timeout(s)", tcp_timeouts() - lost);
    if (tcp_fast_retransmits() != fast)
        kprintf(", %u fast retransmit(s)", tcp_fast_retransmits() - fast);
    kprintf("\n");
    return id;
}

/*
 * **WHAT THE PRINTER IS ASKED ABOUT ITSELF IS SEVEN NAMES**, the ones a
 * dialog and a job use; a printer that does not know one leaves it out,
 * and the answer then says nothing about it rather than a guess.
 */
int ipp_query(const char *uri, struct ipp_caps *c)
{
    static uint8_t req[REQ_MAX];
    static uint8_t ans[16384];
    char host[96];
    uint8_t *msg;
    int rlen, got, mlen, status;
    struct walk w;
    unsigned k;

    for (k = 0; k < sizeof *c; k++) ((uint8_t *)c)[k] = 0;
    rlen = query_request(req, REQ_MAX, uri);
    if (rlen < 0) return -1;
    got = exchange(uri, req, rlen, NULL, 0, ans, (int)sizeof ans, 3000,
                   host, (int)sizeof host);
    if (got < 0) return got;
    mlen = body(ans, got, &msg);
    if (mlen < 8) return -4;
    status = msg[2] << 8 | msg[3];
    if (status > 0x00FF) {
        kprintf("ipp: %s refused Get-Printer-Attributes, 0x%04x\n", host, status);
        return -5;
    }
    walk_start(&w, msg, mlen);
    while (walk_next(&w)) {
        char v[64];

        str_of(&w, v, (int)sizeof v);
        if (same(w.name, "printer-state") && w.tag == TAG_ENUM) {
            c->state = int_of(&w);
        } else if (same(w.name, "printer-state-reasons")) {
            if (!same(v, "none")) {
                if (c->reasons[0]) cat(c->reasons, sizeof c->reasons, ",");
                cat(c->reasons, sizeof c->reasons, v);
            }
        } else if (same(w.name, "printer-make-and-model")) {
            str_of(&w, c->model, (int)sizeof c->model);
        } else if (same(w.name, "sides-supported")) {
            if (same(v, "two-sided-long-edge")) c->duplex = 1;
        } else if (same(w.name, "print-quality-supported")) {
            int q = int_of(&w);
            if (q >= 3 && q <= 5) c->qualities |= 1 << q;
        } else if (same(w.name, "media-source-supported")) {
            if (c->nsources < IPP_MAX_SOURCES)
                str_of(&w, c->sources[c->nsources++], 24);
        } else if (same(w.name, "pwg-raster-document-sheet-back")) {
            str_of(&w, c->back, (int)sizeof c->back);
        }
    }
    kprintf("ipp: %s is \"%s\", state %d%s%s, %s, qualities 0x%x, "
            "%d source(s), back \"%s\"\n", host, c->model, c->state,
            c->reasons[0] ? " " : "", c->reasons,
            c->duplex ? "two-sided" : "one-sided", c->qualities,
            c->nsources, c->back);
    return 0;
}

/*
 * **THE REASONS ARE KEYWORDS, SAID AS WORDS**: the common ones a person
 * can act on, and anything else as the printer spelled it. A reason
 * ending -report is information and -warning a warning; the ones that
 * stop a printer end in -error or nothing.
 */
void ipp_state_text(const struct ipp_caps *c, char *out, int max)
{
    static const struct { const char *k, *s; } R[] = {
        { "media-empty",   "Out of paper" },
        { "media-needed",  "Out of paper" },
        { "media-jam",     "Paper jam" },
        { "toner-empty",   "Out of toner" },
        { "toner-low",     "Toner low" },
        { "door-open",     "A cover is open" },
        { "cover-open",    "A cover is open" },
        { "paused",        "Paused" },
        { "offline",       "Offline" },
    };
    const char *base = c->state == IPP_STATE_STOPPED ? "Stopped"
                     : c->state == IPP_STATE_PROCESSING ? "Printing"
                     : c->state == IPP_STATE_IDLE ? "Ready" : "Not known";
    unsigned i;

    out[0] = 0;
    cat(out, max, base);
    for (i = 0; i < sizeof R / sizeof R[0]; i++)
        if (find((const uint8_t *)c->reasons, slen(c->reasons), R[i].k) >= 0) {
            cat(out, max, ": ");
            cat(out, max, R[i].s);
            return;
        }
    if (c->reasons[0] && c->state == IPP_STATE_STOPPED) {
        cat(out, max, ": ");
        cat(out, max, c->reasons);
    }
}

/* ------------------------------------------------------------------ */
/* The spooler                                                         */
/* ------------------------------------------------------------------ */


/*
 * **A QUEUE, AS 3.1's PRINT MANAGER KEPT ONE**: every document waiting
 * for a printer in the order it came, which Print Manager lists and can
 * pause, reorder and delete. One worker thread takes the first document
 * whose printer is not held and sends it; it exists while the queue has
 * anything in it and ends when the queue is empty.
 *
 * The list is under `g_queue`, held for a few instructions at a time and
 * never while a document is sent - so Print Manager, on the GUI thread,
 * is never kept waiting by a slow printer. The worker keeps a pointer to
 * the one document it is SENDING, and nothing else frees that one: a
 * deletion of it sets `cancel`, and the worker frees it when the send
 * stops.
 */
struct spool {
    struct spool *next;
    int  id;
    char uri[160];
    char device[64];
    char port[32];
    char job[64];
    struct ipp_opts opts;
    struct ipp_buf doc;
    int64_t when;
    int  state;                 /* IPP_JOB_ */
    volatile uint32_t sent;
    volatile int cancel;
};

/*
 * A printer is held by its PORT, which names exactly one printer in
 * WIN.INI: paused by a person, or stalled by the worker when a document
 * could not be sent, so that it waits for the printer to be put right
 * rather than being thrown away.
 */
#define HELD_MAX 16
static struct { char port[32]; int why; } g_held[HELD_MAX];

static struct mutex g_queue;
static int g_queue_ready;
static struct spool *g_head;
static int g_worker;
static int g_next_id = 1;
static volatile uint32_t g_changes;

static char g_alert[320];
static volatile int g_alert_set;

static void ready(void)
{
    if (!g_queue_ready) { mutex_init(&g_queue); g_queue_ready = 1; }
}

static void scopy_n(char *d, const char *s, int max)
{
    int i;

    for (i = 0; i < max - 1 && s && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static int same_port(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower(*a) == lower(*b);
}

/* Under the lock. */
static int held_slot(const char *port)
{
    int i;

    for (i = 0; i < HELD_MAX; i++)
        if (g_held[i].why && same_port(g_held[i].port, port)) return i;
    return -1;
}

static void hold(const char *port, int why)
{
    int i = held_slot(port);

    if (i < 0)
        for (i = 0; i < HELD_MAX && g_held[i].why; i++) ;
    if (i >= HELD_MAX) return;
    scopy_n(g_held[i].port, port, (int)sizeof g_held[i].port);
    g_held[i].why = why;
}

/* An alert from parts, the first one left standing until it is read. */
static void say(const char *const *parts, int n)
{
    int i, k, at = 0;

    if (g_alert_set) return;
    for (i = 0; i < n; i++)
        for (k = 0; parts[i][k] && at < (int)sizeof g_alert - 1; k++)
            g_alert[at++] = parts[i][k];
    g_alert[at] = 0;
    g_alert_set = 1;
}

/*
 * **THESE SENTENCES ARE OURS**, on the shape of 3.1's own - strings 12,
 * 13 and 25 of PRINTMAN.EXE, "The printer on %1 is not responding" and
 * "...and then resume printing" - because 3.1's name a parallel port and
 * a cable. A printer that cannot be reached or stops answering is
 * stalled and the document stays; one that refused the document, or an
 * address that is not one, would refuse it again, so it goes.
 */
static void alert(const struct spool *s, int rc)
{
    const char *doc = s->job[0] ? s->job : "Untitled";
    const char *p[7];

    if (rc == -2) {
        p[0] = "The printer "; p[1] = s->device;
        p[2] = " cannot be reached. Make sure it is switched on and "
               "connected to the network, and then resume printing.";
        say(p, 3);
    } else if (rc == -5) {
        p[0] = "The printer "; p[1] = s->device; p[2] = " refused \"";
        p[3] = doc; p[4] = "\", which has been deleted.";
        say(p, 5);
    } else if (rc == -1) {
        p[0] = "The address WIN.INI gives "; p[1] = s->device;
        p[2] = " is not an ipp:// address, so \""; p[3] = doc;
        p[4] = "\" has been deleted.";
        say(p, 5);
    } else {
        p[0] = "The printer "; p[1] = s->device;
        p[2] = " is not responding. Check the printer, and then resume "
               "printing.";
        say(p, 3);
    }
}

int ipp_take_alert(char *out, int max)
{
    int i;

    if (!g_alert_set) return 0;
    for (i = 0; g_alert[i] && i < max - 1; i++) out[i] = g_alert[i];
    out[i] = 0;
    g_alert_set = 0;
    return 1;
}

/*
 * **A STOPPED PRINTER IS SAID BEFORE THE JOB GOES, AND THE JOB STILL
 * GOES**: a printer out of paper holds what it is sent and prints it when
 * it is fed, so refusing to send would only lose the document - but the
 * person at the screen learns why nothing is coming out, which until now
 * they learned from the printer.
 */
static void alert_state(const struct spool *s, const struct ipp_caps *c)
{
    char what[96];
    const char *p[5];

    ipp_state_text(c, what, (int)sizeof what);
    p[0] = "\""; p[1] = s->job[0] ? s->job : "Untitled";
    p[2] = "\" is waiting at the printer, which says: "; p[3] = what;
    p[4] = ".";
    say(p, 5);
}

/* Under the lock: take `s` out of the list. */
static void unlink_job(struct spool *s)
{
    struct spool **pp;

    for (pp = &g_head; *pp; pp = &(*pp)->next)
        if (*pp == s) { *pp = s->next; return; }
}

static void free_job(struct spool *s)
{
    ipp_buf_free(&s->doc);
    kfree(s);
}

static void spool_worker(void *arg)
{
    (void)arg;
    for (;;) {
        struct ipp_caps c;
        struct spool *s;
        int rc;

        mutex_lock(&g_queue);
        if (!g_head) {
            g_worker = 0;
            mutex_unlock(&g_queue);
            thread_exit();
        }
        for (s = g_head; s; s = s->next)
            if (s->state == IPP_JOB_QUEUED && held_slot(s->port) < 0) break;
        if (s) { s->state = IPP_JOB_SENDING; s->sent = 0; g_changes++; }
        mutex_unlock(&g_queue);
        if (!s) { thread_sleep(200); continue; }

        if (ipp_query(s->uri, &c) == 0 && c.state == IPP_STATE_STOPPED)
            alert_state(s, &c);
        g_progress = &s->sent;
        g_cancel = &s->cancel;
        rc = s->cancel ? -6
           : ipp_print(s->uri, s->job, &s->opts, s->doc.data, s->doc.len);
        g_progress = NULL;
        g_cancel = NULL;

        mutex_lock(&g_queue);
        if (rc == -7 && !s->cancel) {
            /* Busy: back in its place, and asked again in a moment. */
            s->state = IPP_JOB_QUEUED;
            s->sent = 0;
            g_changes++;
            mutex_unlock(&g_queue);
            thread_sleep(2000);
            continue;
        }
        if (rc >= 0 || rc == -6 || rc == -5 || rc == -1 || s->cancel) {
            unlink_job(s);
            if (rc < 0 && rc != -6 && !s->cancel) alert(s, rc);
        } else {
            s->state = IPP_JOB_QUEUED;
            s->sent = 0;
            hold(s->port, IPP_HELD_STALLED);
            alert(s, rc);
            kprintf("ipp: %s stalled, \"%s\" kept in the queue\n",
                    s->device, s->job);
            s = NULL;
        }
        g_changes++;
        mutex_unlock(&g_queue);
        if (s) free_job(s);
    }
}

int ipp_submit(const char *uri, const char *device, const char *port,
               const char *job, const struct ipp_opts *o, struct ipp_buf *doc)
{
    struct spool *s = (struct spool *)kalloc(sizeof *s);
    struct spool **pp;
    int start;

    if (!s) return -1;
    ready();
    s->next = NULL;
    scopy_n(s->uri, uri, (int)sizeof s->uri);
    scopy_n(s->device, device, (int)sizeof s->device);
    scopy_n(s->port, port, (int)sizeof s->port);
    scopy_n(s->job, job, (int)sizeof s->job);
    if (o) s->opts = *o;
    else { s->opts.copies = 1; s->opts.sides = s->opts.quality = 0;
           s->opts.source[0] = 0; }
    s->doc = *doc;
    s->when = rtc_unix_time();
    s->state = IPP_JOB_QUEUED;
    s->sent = 0;
    s->cancel = 0;
    doc->data = NULL;
    doc->len = doc->cap = doc->frames = 0;
    doc->phys = 0;

    mutex_lock(&g_queue);
    s->id = g_next_id++;
    for (pp = &g_head; *pp; pp = &(*pp)->next) ;
    *pp = s;
    start = !g_worker;
    if (start) g_worker = 1;
    g_changes++;
    kprintf("ipp: \"%s\", %u bytes, queued for %s as document %d\n", s->job,
            s->doc.len, s->uri, s->id);
    mutex_unlock(&g_queue);

    if (start && !thread_create("ipp", spool_worker, NULL, 65536)) {
        kprintf("ipp: no thread for the spooler\n");
        mutex_lock(&g_queue);
        unlink_job(s);
        g_worker = 0;
        mutex_unlock(&g_queue);
        *doc = s->doc;
        kfree(s);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* What Print Manager reads and does                                   */
/* ------------------------------------------------------------------ */

int ipp_jobs(struct ipp_job *out, int max)
{
    struct spool *s;
    int n = 0;

    ready();
    mutex_lock(&g_queue);
    for (s = g_head; s && n < max; s = s->next, n++) {
        out[n].id = s->id;
        scopy_n(out[n].device, s->device, (int)sizeof out[n].device);
        scopy_n(out[n].port, s->port, (int)sizeof out[n].port);
        scopy_n(out[n].name, s->job, (int)sizeof out[n].name);
        out[n].state = s->state;
        out[n].size = s->doc.len;
        out[n].sent = s->sent;
        out[n].when = s->when;
    }
    mutex_unlock(&g_queue);
    return n;
}

static struct spool *by_id(int id)
{
    struct spool *s;

    for (s = g_head; s; s = s->next)
        if (s->id == id) return s;
    return NULL;
}

int ipp_job_pause(int id, int pause)
{
    struct spool *s;
    int ok = 0;

    ready();
    mutex_lock(&g_queue);
    s = by_id(id);
    if (s && s->state != IPP_JOB_SENDING) {
        s->state = pause ? IPP_JOB_PAUSED : IPP_JOB_QUEUED;
        g_changes++;
        ok = 1;
    }
    mutex_unlock(&g_queue);
    return ok;
}

int ipp_job_delete(int id)
{
    struct spool *s, *gone = NULL;
    int ok = 0;

    ready();
    mutex_lock(&g_queue);
    s = by_id(id);
    if (s && s->state == IPP_JOB_SENDING) {
        s->cancel = 1;                  /* the worker frees it */
        ok = 1;
    } else if (s) {
        unlink_job(s);
        gone = s;
        ok = 1;
    }
    g_changes++;
    mutex_unlock(&g_queue);
    if (gone) {
        kprintf("ipp: document %d, \"%s\", deleted\n", gone->id, gone->job);
        free_job(gone);
    }
    return ok;
}

/*
 * Up or down past the next document for the same printer, never past the
 * one being sent - which has gone as far as it can.
 */
int ipp_job_move(int id, int up)
{
    struct spool *s, *t, **ps = NULL, **pt = NULL, **pp, *tmp;
    int ok = 0;

    ready();
    mutex_lock(&g_queue);
    for (pp = &g_head; *pp; pp = &(*pp)->next)
        if ((*pp)->id == id) { ps = pp; break; }
    s = ps ? *ps : NULL;
    if (s && s->state != IPP_JOB_SENDING) {
        if (up) {
            for (pp = &g_head; *pp != s; pp = &(*pp)->next)
                if (same_port((*pp)->port, s->port)) pt = pp;
        } else {
            for (pp = &s->next; *pp; pp = &(*pp)->next)
                if (same_port((*pp)->port, s->port)) { pt = pp; break; }
        }
        t = pt ? *pt : NULL;
        if (t && t->state != IPP_JOB_SENDING) {
            /* Swap the two nodes' places by swapping what links to them. */
            struct spool *a = up ? t : s, *b = up ? s : t;
            struct spool **pa = up ? pt : ps;
            struct spool **pb;

            for (pb = &a->next; *pb != b; pb = &(*pb)->next) ;
            if (pb == &a->next) {       /* adjacent */
                a->next = b->next;
                b->next = a;
                *pa = b;
            } else {
                tmp = a->next;
                a->next = b->next;
                b->next = tmp;
                *pb = a;
                *pa = b;
            }
            g_changes++;
            ok = 1;
        }
    }
    mutex_unlock(&g_queue);
    return ok;
}

int ipp_printer_held(const char *port)
{
    int i, why;

    ready();
    mutex_lock(&g_queue);
    i = held_slot(port);
    why = i < 0 ? IPP_HELD_NONE : g_held[i].why;
    mutex_unlock(&g_queue);
    return why;
}

void ipp_printer_pause(const char *port, int pause)
{
    int i;

    ready();
    mutex_lock(&g_queue);
    if (pause) {
        hold(port, IPP_HELD_PAUSED);
    } else if ((i = held_slot(port)) >= 0) {
        g_held[i].why = IPP_HELD_NONE;
    }
    g_changes++;
    mutex_unlock(&g_queue);
}

int ipp_pending(void)
{
    struct spool *s;
    int n = 0;

    ready();
    mutex_lock(&g_queue);
    for (s = g_head; s; s = s->next) n++;
    mutex_unlock(&g_queue);
    return n;
}

uint32_t ipp_changes(void)
{
    return g_changes;
}
