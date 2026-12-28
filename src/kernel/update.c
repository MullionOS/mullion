/*
 * update.c - the background update check, and a release written into
 * the slot that is not running. Milestone 24.4; the scheme is in update.h.
 */

#include "update.h"
#include "ab.h"
#include "vfs.h"
#include "serial.h"
#include "net.h"
#include "tls.h"
#include "crypto.h"
#include "rtc.h"
#include "profile.h"
#include "thread.h"
#include "timer.h"
#include "kalloc.h"
#include "win16seg.h"
#include "ldt.h"
#include "fb.h"

#include "../../build/relkey_gen.h"
#include "../../build/testkey_gen.h"

#define MAN_MAX     65536           /* a manifest is a page of text */
#define FILES_MAX   128
#define NAME_MAX    64
#define UFILE_MAX    (32u << 20)
#define TOTAL_MAX   (48u << 20)     /* the main heap is 64 MB */
#define URL_MAX     2048            /* GitHub's asset redirects are long */
#define HOPS_MAX    6

enum { MODE_INSTALL, MODE_NOTIFY, MODE_OFF };
/* Each channel takes everything the ones before it take. */
enum { CH_RELEASE, CH_TEST, CH_DEV };

enum {
    S_IDLE,         /* nothing under way */
    S_READY,        /* downloaded and verified: the message loop writes */
    S_WRITING,
    S_DONE,         /* in the spare slot, next set */
    S_FAILED        /* writing failed; the thread will try again later */
};

struct mfile {
    char     name[NAME_MAX];
    uint32_t size;
    uint8_t  sha[SHA256_LEN];
    uint8_t *data;
};

struct manifest {
    char     version[24];
    int64_t  expires;
    char     base[URL_MAX];
    int      n;
    struct mfile f[FILES_MAX];
};

static int   g_mode, g_channel;
static char  g_source[URL_MAX];
static char  g_test_source[URL_MAX];
static char  g_dev_source[URL_MAX];
static int   g_delay_s, g_interval_h;
static char  g_installed[24];       /* the running slot's VERSION */
static char  g_spare;               /* the slot an update goes into */
static char  g_sys;                 /* MULLIONSYS's letter */
static char  g_status[96] = "The updater has not run.";

/*
 * How far an update has got, for the Updates applet's gauge: bytes of the
 * whole release, counted by the thread while it downloads and by
 * update_tick while it writes the slot. `g_phase` is 0 when neither is
 * under way, and then the status line is g_status as it stands.
 */
enum { PH_NONE, PH_DOWNLOAD, PH_WRITE };
static volatile int      g_phase;
static volatile uint32_t g_prog_total, g_prog_done, g_prog_base;
static int g_prog_said;             /* the last quarter the log was told */

static int progress_pc(void);

/* A line in the log at each quarter, which is what a machine with no
   screen to look at - and the boot log on a stick - has of the gauge. */
static void progress_note(void)
{
    int pc = progress_pc();

    if (pc < 0 || pc / 25 <= g_prog_said / 25) return;
    g_prog_said = pc;
    kprintf("update: %s %d%%\n",
            g_phase == PH_DOWNLOAD ? "downloaded" : "written", pc / 25 * 25);
}

static struct manifest g_man;       /* the thread's; the message loop's
                                       once g_state is S_READY */
static struct manifest g_tman;      /* the test channel's, 24.6 */
static struct manifest g_dman;      /* the dev channel's, December 2026 */
static struct manifest *g_pick = &g_man;    /* the one being installed */
static const char *g_pick_src = g_source;   /* and where it came from */
static volatile int g_state;

/*
 * The settings applet's side (24.5): `g_wake` cuts a wait short, `g_force`
 * makes the next check install whatever the mode says, `g_busy` is set
 * while a check is under way, and `g_thread` once there is a thread at
 * all. `g_alert` is one sentence for Program Manager to say, taken once.
 */
static volatile int g_wake, g_force, g_busy, g_thread;
static char g_alert[192];
static volatile int g_alert_ready;
static char g_alerted[24];          /* the version last announced */

const char *update_status(void) { return g_status; }

static void alert(const char *a, const char *b, const char *c)
{
    int n = 0;

    if (g_alert_ready) return;
    while (*a && n < (int)sizeof g_alert - 1) g_alert[n++] = *a++;
    while (b && *b && n < (int)sizeof g_alert - 1) g_alert[n++] = *b++;
    while (c && *c && n < (int)sizeof g_alert - 1) g_alert[n++] = *c++;
    g_alert[n] = 0;
    g_alert_ready = 1;
}

int update_take_alert(char *out, int max)
{
    int n;

    if (!g_alert_ready) return 0;
    for (n = 0; g_alert[n] && n < max - 1; n++) out[n] = g_alert[n];
    out[n] = 0;
    g_alert_ready = 0;
    return 1;
}

static void set_status(const char *a, const char *b)
{
    int n = 0;

    while (*a && n < (int)sizeof g_status - 1) g_status[n++] = *a++;
    while (b && *b && n < (int)sizeof g_status - 1) g_status[n++] = *b++;
    g_status[n] = 0;
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int same_str(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void scopy(char *d, const char *s, int max)
{
    int n = 0;

    while (s[n] && n < max - 1) { d[n] = s[n]; n++; }
    d[n] = 0;
}

static int starts(const char *s, const char *p)
{
    while (*p) if (*s++ != *p++) return 0;
    return 1;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Case-insensitive, for a header name. */
static int find_ci(const uint8_t *h, uint32_t n, const char *needle)
{
    uint32_t i, j;

    for (i = 0; i < n; i++) {
        for (j = 0; needle[j]; j++)
            if (i + j >= n || lower(h[i + j]) != lower(needle[j])) break;
        if (!needle[j]) return (int)i;
    }
    return -1;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(const char *s, int len, uint8_t *out)
{
    int i;

    for (i = 0; i < len; i++) {
        int a = hexval(s[2 * i]), b = hexval(s[2 * i + 1]);

        if (a < 0 || b < 0) return -1;
        out[i] = (uint8_t)(a * 16 + b);
    }
    return 0;
}

/*
 * A release's number: up to four parts of digits between dots, compared
 * part by part, so 2026.12.10 comes after 2026.12.9. -2 for a string
 * that is not one, which nothing is newer or older than.
 */
static int vparse(const char *s, uint32_t v[4])
{
    int part = 0, digits = 0;

    v[0] = v[1] = v[2] = v[3] = 0;
    for (; *s; s++) {
        if (*s == '.') {
            if (!digits || ++part > 3) return -1;
            digits = 0;
        } else if (*s >= '0' && *s <= '9') {
            if (++digits > 9) return -1;
            v[part] = v[part] * 10 + (uint32_t)(*s - '0');
        } else
            return -1;
    }
    return digits ? 0 : -1;
}

static int vcompare(const char *a, const char *b)
{
    uint32_t x[4], y[4];
    int i;

    if (vparse(a, x) != 0 || vparse(b, y) != 0) return -2;
    for (i = 0; i < 4; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* The manifest                                                        */
/* ------------------------------------------------------------------ */

/*
 * A name the file system and GRUB will both take as it is, and that
 * names nothing outside the slot: letters, digits, dot, dash, plus and
 * underscore, not beginning with a dot. VERSION is the updater's own.
 */
static int name_ok(const char *s, int n)
{
    int i;

    if (n < 1 || n >= NAME_MAX || s[0] == '.') return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || c == '.' || c == '-'
              || c == '+' || c == '_'))
            return 0;
    }
    return !(n == 7 && starts(s, "VERSION"));
}

static int date_of(const char *s, int n, int64_t *out)
{
    int y, m, d;

    if (n != 10 || s[4] != '-' || s[7] != '-') return -1;
    y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    m = (s[5] - '0') * 10 + (s[6] - '0');
    d = (s[8] - '0') * 10 + (s[9] - '0');
    if (y < 2026 || m < 1 || m > 12 || d < 1 || d > 31) return -1;
    *out = rtc_time_from_civil(y, m, d, 0, 0, 0);
    return 0;
}

static int dec_of(const char *s, int n, uint32_t *out)
{
    uint64_t v = 0;
    int i;

    if (n < 1 || n > 10) return -1;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    if (v > UFILE_MAX) return -1;
    *out = (uint32_t)v;
    return 0;
}

/*
 * The manifest, believed or refused: NULL and *m filled in, or the
 * reason. The signature is checked FIRST, over the raw bytes, and
 * nothing in the text is looked at until it has verified - a parser
 * that ran first would be a parser any stranger on the network could
 * aim at. `now` is the clock, a parameter so the self-check can choose.
 */
static const char *man_parse_key(const uint8_t key[32], const char *t,
                                 uint32_t len, int64_t now, struct manifest *m)
{
    static const uint8_t none[32];
    uint8_t sig[64];
    uint32_t sigat, i, total = 0;
    int k, have_ver = 0, have_exp = 0, kern = 0, cfg = 0;

    for (k = 0; k < 32 && key[k] == none[k]; k++) { }
    if (k == 32) return "no key to check it with was built into this kernel";

    /* the signature line: the last line, and the only one of its kind */
    if (len < 12 || t[len - 1] != '\n') return "the manifest is cut short";
    sigat = len - 1;
    while (sigat > 0 && t[sigat - 1] != '\n') sigat--;
    if (len - sigat != 10 + 128 + 1 || !starts(t + sigat, "signature "))
        return "the manifest's last line is not a signature";
    if (unhex(t + sigat + 10, 64, sig) != 0)
        return "the signature is not hexadecimal";
    if (ed25519_verify(sig, (const uint8_t *)t, sigat, key) != 0)  /* 0 is good */
        return "the signature does not verify";

    /* believed from here */
    m->n = 0;
    m->base[0] = 0;
    m->version[0] = 0;
    if (!starts(t, "mullion-release 1\n"))
        return "not a release manifest this kernel can read";
    for (i = 0; i < sigat; ) {
        const char *l = t + i;
        uint32_t n = 0, e;

        while (i + n < sigat && t[i + n] != '\n') n++;
        e = n;
        if (e && l[e - 1] == '\r') e--;
        i += n + 1;

        if (e > 8 && starts(l, "version ")) {
            if (e - 8 >= sizeof m->version) return "the version is too long";
            for (k = 0; k < (int)(e - 8); k++) m->version[k] = l[8 + k];
            m->version[k] = 0;
            if (vcompare(m->version, m->version) != 0)
                return "the version is not a release number";
            have_ver = 1;
        } else if (e > 8 && starts(l, "expires ")) {
            if (date_of(l + 8, (int)e - 8, &m->expires) != 0)
                return "the expiry is not a date";
            have_exp = 1;
        } else if (e > 5 && starts(l, "base ")) {
            if (e - 5 >= URL_MAX) return "the base URL is too long";
            for (k = 0; k < (int)(e - 5); k++) m->base[k] = l[5 + k];
            m->base[k] = 0;
            if (!starts(m->base, "https://") && !starts(m->base, "http://"))
                return "the base is not a URL";
        } else if (e > 5 && starts(l, "file ")) {
            struct mfile *f;
            uint32_t a = 5, b, c;

            if (m->n >= FILES_MAX) return "too many files";
            f = &m->f[m->n];
            b = a;
            while (b < e && l[b] != ' ') b++;
            c = b + 1;
            while (c < e && l[c] != ' ') c++;
            if (!name_ok(l + a, (int)(b - a))) return "a file name names outside the slot";
            if (c >= e || dec_of(l + b + 1, (int)(c - b - 1), &f->size) != 0)
                return "a file's size is not a number this kernel takes";
            if (e - c - 1 != 64 || unhex(l + c + 1, 32, f->sha) != 0)
                return "a file's SHA-256 is not 64 hexadecimal digits";
            for (k = 0; k < (int)(b - a); k++) f->name[k] = l[a + k];
            f->name[k] = 0;
            for (k = 0; k < m->n; k++) {
                const char *x = m->f[k].name, *y = f->name;
                while (*x && lower(*x) == lower(*y)) { x++; y++; }
                if (!*x && !*y) return "a file is named twice";
            }
            f->data = 0;
            total += f->size;
            if (total > TOTAL_MAX) return "the release is larger than this kernel will hold";
            if (slen(f->name) == 10 && starts(f->name, "kernel.elf")) kern = 1;
            if (slen(f->name) == 11 && starts(f->name, "modules.cfg")) cfg = 1;
            m->n++;
        }
        /* anything else is a line a later format added, and it is signed */
    }
    if (!have_ver || !have_exp) return "the manifest names no version or no expiry";
    if (!kern || !cfg) return "the release has no kernel.elf or no modules.cfg";
    if (now <= 0) return "the clock is unreadable, so the expiry cannot be checked";
    if (now >= m->expires) return "the manifest has expired";
    return 0;
}

static const char *man_parse(const char *t, uint32_t len, int64_t now,
                             struct manifest *m)
{
    return man_parse_key(g_release_key, t, len, now, m);
}

/* ------------------------------------------------------------------ */
/* HTTP                                                                */
/* ------------------------------------------------------------------ */

struct url {
    int      tls;
    uint16_t port;
    char     host[128];
    char     path[URL_MAX];
};

static int url_parse(const char *s, struct url *u)
{
    int n = 0, port = 0;

    if (starts(s, "https://")) { u->tls = 1; u->port = 443; s += 8; }
    else if (starts(s, "http://")) { u->tls = 0; u->port = 80; s += 7; }
    else return -1;
    while (*s && *s != '/' && *s != ':' && n < (int)sizeof u->host - 1)
        u->host[n++] = *s++;
    u->host[n] = 0;
    if (!n) return -1;
    if (*s == ':') {
        for (s++; *s >= '0' && *s <= '9'; s++) port = port * 10 + (*s - '0');
        if (port < 1 || port > 65535) return -1;
        u->port = (uint16_t)port;
    }
    if (*s && *s != '/') return -1;
    scopy(u->path, *s ? s : "/", URL_MAX);
    return 0;
}

static int ip_literal(const char *s, uint32_t *out)
{
    uint32_t v = 0, part = 0;
    int dots = 0, digits = 0;

    for (; *s; s++) {
        if (*s == '.') {
            if (!digits || part > 255 || ++dots > 3) return -1;
            v = (v << 8) | part;
            part = 0;
            digits = 0;
        } else if (*s >= '0' && *s <= '9') {
            part = part * 10 + (uint32_t)(*s - '0');
            if (++digits > 3) return -1;
        } else
            return -1;
    }
    if (dots != 3 || !digits || part > 255) return -1;
    *out = (v << 8) | part;
    return 0;
}

static int x_tls;
static int xsend(int h, const void *d, uint32_t n)
{
    return x_tls ? tls_send(h, d, n, 10000) : tcp_send(h, d, n, 10000);
}
static int xrecv(int h, void *d, uint32_t n)
{
    return x_tls ? tls_recv(h, d, n, 20000) : tcp_recv(h, d, n, 20000);
}
static void xclose(int h) { if (x_tls) tls_close(h); else tcp_close(h); }

/*
 * One GET, following redirects, into dst: 0 and *got, -1 for could not
 * reach, -2 for reached and the answer was not one to take. A redirect
 * from HTTPS to plain HTTP is refused, and a body longer than `max`
 * stops the transfer rather than being cut. What is sent is the path,
 * the host, and "Mullion" - see update.h.
 *
 * **A TRANSFER THAT BREAKS OFF IS RESUMED, NOT STARTED AGAIN.** With
 * `from` above nought the request asks for the rest with a Range header,
 * a 206 answer is written on at `from`, and a 200 - a server that sends
 * the whole thing anyway - from the start. On -1 *got says how much of
 * dst is good, so the caller can ask again from there. A ten-megabyte
 * file over Wi-Fi had been downloaded from byte nought five times running
 * because one dropped connection threw all of it away.
 */
static int http_get_from(const char *url, uint8_t *dst, uint32_t max,
                         uint32_t from, uint32_t *got)
{
    static struct url u;
    static char req[URL_MAX + 256], next[URL_MAX];
    static uint8_t head[16384];
    int hop, was_tls = -1;

    *got = from;
    scopy(next, url, URL_MAX);
    for (hop = 0; hop < HOPS_MAX; hop++) {
        uint32_t ip, kept = 0, body = 0, claimed = 0, start = 0;
        int h, n, at, status, has_len = 0, r;
        char range[40];

        if (url_parse(next, &u) != 0) {
            kprintf("update: %s is not a URL this updater follows\n", next);
            return -2;
        }
        if (was_tls == 1 && !u.tls) {
            kprintf("update: refused a redirect from HTTPS to plain HTTP\n");
            return -2;
        }
        was_tls = u.tls;
        if (ip_literal(u.host, &ip) != 0 && dns_resolve(u.host, &ip, 5000) != 0) {
            kprintf("update: no address for %s\n", u.host);
            return -1;
        }
        x_tls = u.tls;
        h = u.tls ? tls_connect(ip, u.port, u.host, 20000)
                  : tcp_connect(ip, u.port, 20000);
        if (h < 0) {
            if (u.tls && tls_reached()) {
                kprintf("update: %s did not verify: %s\n", u.host, tls_error());
                return -2;
            }
            kprintf("update: could not reach %s\n", u.host);
            return -1;
        }

        n = 0;
        range[0] = 0;
        if (from) {
            char d[11];
            int q = 10, k = 0;
            uint32_t v = from;
            const char *pre = "Range: bytes=";

            d[10] = 0;
            do { d[--q] = (char)('0' + v % 10); v /= 10; } while (v);
            while (*pre) range[k++] = *pre++;
            while (d[q]) range[k++] = d[q++];
            range[k++] = '-'; range[k++] = '\r'; range[k++] = '\n';
            range[k] = 0;
        }
        {
            const char *parts[] = { "GET ", u.path, " HTTP/1.0\r\nHost: ", u.host,
                                    "\r\nUser-Agent: Mullion\r\n", range,
                                    "Connection: close\r\n\r\n" };
            int p;

            for (p = 0; p < 7; p++) {
                const char *s = parts[p];
                while (*s && n < (int)sizeof req) req[n++] = *s++;
            }
        }
        if (xsend(h, req, (uint32_t)n) != n) {
            xclose(h);
            kprintf("update: the request to %s was not sent\n", u.host);
            return -1;
        }

        /* the headers, then whatever of the body came with them */
        at = -1;
        while (at < 0) {
            if (kept >= sizeof head) { xclose(h); kprintf("update: headers too long\n"); return -2; }
            r = xrecv(h, head + kept, (uint32_t)(sizeof head - kept));
            if (r <= 0) { xclose(h); kprintf("update: %s closed before answering\n", u.host); return -1; }
            kept += (uint32_t)r;
            at = find_ci(head, kept, "\r\n\r\n");
        }
        if (kept < 12 || !starts((const char *)head, "HTTP/1.")) {
            xclose(h);
            kprintf("update: %s did not answer in HTTP\n", u.host);
            return -2;
        }
        status = (head[9] - '0') * 100 + (head[10] - '0') * 10 + (head[11] - '0');

        if (status == 301 || status == 302 || status == 303
            || status == 307 || status == 308) {
            int l = find_ci(head, (uint32_t)at, "\r\nlocation:"), k = 0;
            const uint8_t *v;

            xclose(h);
            if (l < 0) { kprintf("update: a redirect with nowhere to go\n"); return -2; }
            v = head + l + 11;
            while (*v == ' ') v++;
            if (*v == '/') {            /* the same host */
                const char *pfx = u.tls ? "https://" : "http://";
                while (*pfx) next[k++] = *pfx++;
                for (n = 0; u.host[n]; n++) next[k++] = u.host[n];
                if ((u.tls && u.port != 443) || (!u.tls && u.port != 80)) {
                    char d[6]; int q = 5; uint16_t pt = u.port;
                    d[5] = 0;
                    do { d[--q] = (char)('0' + pt % 10); pt /= 10; } while (pt);
                    next[k++] = ':';
                    while (d[q]) next[k++] = d[q++];
                }
            }
            while (v < head + at && *v != '\r' && k < URL_MAX - 1) next[k++] = (char)*v++;
            next[k] = 0;
            continue;
        }
        if (status == 206 && from) {
            start = from;               /* the rest, written on */
        } else if (status != 200) {
            xclose(h);
            kprintf("update: %s answered %d\n", u.host, status);
            return status == 404 ? -1 : -2;
        }
        body = start;
        *got = start;

        n = find_ci(head, (uint32_t)at, "\r\ncontent-length:");
        if (n >= 0) {
            const uint8_t *v = head + n + 17;
            while (*v == ' ') v++;
            while (*v >= '0' && *v <= '9') claimed = claimed * 10 + (uint32_t)(*v++ - '0');
            has_len = 1;
            if (claimed > max - start) {
                xclose(h);
                kprintf("update: %u bytes offered where %u were expected\n", claimed, max);
                return -2;
            }
        }
        for (n = at + 4; n < (int)kept; n++) {
            if (body >= max) { xclose(h); kprintf("update: the body is too long\n"); return -2; }
            dst[body++] = head[n];
        }
        for (;;) {
            if (body > max) { xclose(h); return -2; }
            r = xrecv(h, dst + body, max - body);
            if (r == 0) {
                if (body == max) {
                    /* a full buffer reads 0 as well: one more byte says
                       whether that was the end */
                    uint8_t extra;
                    r = xrecv(h, &extra, 1);
                    if (r > 0) { xclose(h); kprintf("update: the body is too long\n"); return -2; }
                }
                break;
            }
            if (r < 0) {
                xclose(h);
                *got = body;
                kprintf("update: the transfer from %s broke off at %u bytes\n",
                        u.host, body);
                return -1;
            }
            body += (uint32_t)r;
            if (g_phase == PH_DOWNLOAD) {
                g_prog_done = g_prog_base + body;
                progress_note();
            }
        }
        xclose(h);
        if (has_len && body - start != claimed) {
            kprintf("update: %u of %u bytes arrived\n", body - start, claimed);
            *got = body;
            return -1;
        }
        *got = body;
        return 0;
    }
    kprintf("update: more than %d redirects\n", HOPS_MAX);
    return -2;
}

static int http_get(const char *url, uint8_t *dst, uint32_t max, uint32_t *got)
{
    return http_get_from(url, dst, max, 0, got);
}

/* ------------------------------------------------------------------ */
/* The thread                                                          */
/* ------------------------------------------------------------------ */

static void free_files(struct manifest *m)
{
    int i;

    for (i = 0; i < m->n; i++)
        if (m->f[i].data) { kfree(m->f[i].data); m->f[i].data = 0; }
}

/* The file's URL: the manifest's base, else the directory of SRC, the
   manifest's own address. */
static void file_url(const struct manifest *m, const char *src,
                     const char *name, char *out)
{
    int n = 0, cut = 0, i;
    const char *b = m->base[0] ? m->base : src;

    for (i = 0; b[i] && n < URL_MAX - 1; i++) {
        if (!m->base[0] && b[i] == '?') break;
        out[n++] = b[i];
        if (b[i] == '/') cut = n;
    }
    if (!m->base[0]) n = cut;
    else if (n && out[n - 1] != '/' && n < URL_MAX - 1) out[n++] = '/';
    for (i = 0; name[i] && n < URL_MAX - 1; i++) out[n++] = name[i];
    out[n] = 0;
}

/* C_AGAIN: an update was found and its download did not finish, which
   is tried again within minutes rather than at the next check. */
enum { C_NOTHING, C_RETRY, C_INSTALLED, C_AGAIN };

/*
 * Which manifest a check installs from: 0 none, 1 the release, 2 the test
 * build (24.6), 3 the dev build (December 2026). Each _OK says whether
 * that manifest was believed - the release with the release key, the
 * other two with the test key - and the newest believed one the channel
 * allows wins, a tie going to the steadier. **ON THE RELEASE CHANNEL THE
 * ANSWER IS NEVER 2 OR 3, AND ON THE TEST CHANNEL NEVER 3**, whatever is
 * handed in: that is the whole of what keeps a build off a machine that
 * did not ask for it, so it is one function the self-check holds to it.
 */
static int pick(int channel, int rel_ok, const char *rel_ver,
                int test_ok, const char *test_ver,
                int dev_ok, const char *dev_ver)
{
    int best = rel_ok ? 1 : 0;
    const char *v = rel_ver;

    /*
     * **THE DEV CHANNEL TAKES DEV AND TEST BUILDS, NEVER A RELEASE**,
     * decided December 2026 by the person whose project this is: first
     * dev builds alone, after a machine on it installed a release over
     * its dev build - a release may be older code than dev while its
     * number is higher - and then test builds too, after a machine moved
     * from Dev to Test to take one. A test build is made from main, which
     * only ever catches up with dev, so the two number the same code the
     * same and the newer code wins; a tie goes to the dev build. Leaving
     * the channel needs no rule of its own: on Releases only a machine
     * installs the first release NEWER than what it runs.
     */
    if (channel == CH_DEV) {
        if (test_ok && (!dev_ok || vcompare(test_ver, dev_ver) == 1))
            return 2;
        return dev_ok ? 3 : 0;
    }
    if (channel >= CH_TEST && test_ok
        && (!best || vcompare(test_ver, v) == 1)) {
        best = 2;
        v = test_ver;
    }
    return best;
}

static const char *channel_name(void)
{
    return g_channel == CH_DEV ? "dev builds"
         : g_channel == CH_TEST ? "release and test builds" : "releases";
}

static int check(void)
{
    static uint8_t text[MAN_MAX];
    static char url[URL_MAX];
    uint32_t len = 0;
    const char *why, *twhy = "not asked", *dwhy = "not asked";
    int i, r, rt = 1, rd = 1, cmp, which;
    struct manifest *M;

    /* the release manifest, which the dev channel never asks */
    r = 1;
    why = "not asked";
    if (g_channel != CH_DEV) {
        kprintf("update: asking %s\n", g_source);
        r = http_get(g_source, text, MAN_MAX, &len);
        why = r ? "unreachable"
            : man_parse((const char *)text, len, rtc_unix_time(), &g_man);
        if (why && !r) kprintf("update: manifest REFUSED - %s\n", why);
    }

    /* the test and dev channels ask the test manifest, believed with the
       test key alone - and the release channel never asks it at all */
    if (g_channel >= CH_TEST) {
        kprintf("update: asking %s\n", g_test_source);
        rt = http_get(g_test_source, text, MAN_MAX, &len);
        twhy = rt ? "unreachable"
             : man_parse_key(g_test_key, (const char *)text, len,
                             rtc_unix_time(), &g_tman);
        if (twhy && !rt) kprintf("update: test manifest REFUSED - %s\n", twhy);
    }
    /* and the dev channel its own, believed with the test key too */
    if (g_channel == CH_DEV) {
        kprintf("update: asking %s\n", g_dev_source);
        rd = http_get(g_dev_source, text, MAN_MAX, &len);
        dwhy = rd ? "unreachable"
             : man_parse_key(g_test_key, (const char *)text, len,
                             rtc_unix_time(), &g_dman);
        if (dwhy && !rd) kprintf("update: dev manifest REFUSED - %s\n", dwhy);
    }

    which = pick(g_channel, !why, g_man.version, !twhy, g_tman.version,
                 !dwhy, g_dman.version);
    if (!which) {
        set_status(r && rt && rd
                   ? "The last check could not reach the release server."
                   : "The last check found a release that could not be trusted.",
                   0);
        return C_RETRY;
    }
    M = g_pick = which == 3 ? &g_dman : which == 2 ? &g_tman : &g_man;
    g_pick_src = which == 3 ? g_dev_source
               : which == 2 ? g_test_source : g_source;
    if (which == 2) kprintf("update: the test build %s is the newest\n",
                            M->version);
    if (which == 3) kprintf("update: the dev build %s is the newest\n",
                            M->version);

    cmp = vcompare(M->version, g_installed);
    if (cmp != -2 && cmp <= 0) {
        kprintf("update: %s is the latest release, and this is %s\n",
                M->version, g_installed);
        set_status("Mullion is up to date: ", g_installed);
        return C_NOTHING;
    }
    /* An unnumbered build is never installed over, except on the dev
       channel, whose purpose is to follow the dev builds. */
    if (cmp == -2 && g_channel != CH_DEV) {
        kprintf("update: %s is available; this is a developer system (%s), "
                "so it is not installed\n", M->version, g_installed);
        set_status("An unnumbered build; the latest release is ", M->version);
        return C_NOTHING;
    }
    if (g_mode == MODE_NOTIFY && !g_force) {
        int k;

        kprintf("update: %s is available, and the settings say to ask\n",
                M->version);
        set_status("An update is available: ", M->version);
        /* said once a version, not once a check */
        for (k = 0; g_alerted[k] && g_alerted[k] == M->version[k]; k++) { }
        if (g_alerted[k] || M->version[k]) {
            scopy(g_alerted, M->version, sizeof g_alerted);
            alert("Mullion ", M->version, " is available. To install it, "
                  "open Control Panel, choose Updates and then Update Now.");
        }
        return C_NOTHING;
    }

    kprintf("update: %s is newer than %s - %d files into slot %c\n",
            M->version, g_installed, M->n, g_spare);
    set_status("Downloading ", M->version);
    g_prog_total = 0;
    for (i = 0; i < M->n; i++) g_prog_total += M->f[i].size;
    g_prog_base = g_prog_done = 0;
    g_prog_said = 0;
    g_phase = PH_DOWNLOAD;
    for (i = 0; i < M->n; i++) {
        struct mfile *f = &M->f[i];
        uint8_t h[SHA256_LEN];
        uint32_t got = 0;
        int k;

        f->data = kalloc(f->size ? f->size : 1);
        if (!f->data) {
            kprintf("update: no memory for %s (%u bytes)\n", f->name, f->size);
            free_files(M);
            g_phase = PH_NONE;
            return C_RETRY;
        }
        file_url(M, g_pick_src, f->name, url);
        {
            /* Asked again from where it broke off: up to three tries in
               a row that bring nothing, a few seconds apart. */
            int idle = 0;
            uint32_t had = 0;

            for (;;) {
                r = http_get_from(url, f->data, f->size, had, &got);
                if (r == 0 || r == -2) break;
                if (got > had) { had = got; idle = 0; }
                else if (++idle >= 3) break;
                kprintf("update: %s broke off at %u of %u bytes; asking "
                        "for the rest\n", f->name, had, f->size);
                thread_sleep(3000);
            }
        }
        if (r != 0 || got != f->size) {
            kprintf("update: %s did not download (%u of %u bytes)\n",
                    f->name, got, f->size);
            free_files(M);
            g_phase = PH_NONE;
            return C_AGAIN;
        }
        sha256_hash(f->data, f->size, h);
        for (k = 0; k < SHA256_LEN && h[k] == f->sha[k]; k++) { }
        if (k < SHA256_LEN) {
            kprintf("update: %s REFUSED - its SHA-256 is not the manifest's\n",
                    f->name);
            free_files(M);
            g_phase = PH_NONE;
            set_status("The last download did not match its release.", 0);
            return C_RETRY;
        }
        g_prog_base += f->size;
        g_prog_done = g_prog_base;
        progress_note();
    }
    kprintf("update: all %d files downloaded and verified\n", M->n);

    g_state = S_READY;
    while (g_state == S_READY || g_state == S_WRITING) thread_sleep(500);
    g_phase = PH_NONE;
    free_files(M);
    if (g_state == S_DONE) return C_INSTALLED;
    g_state = S_IDLE;
    return C_RETRY;
}

/* A wait the settings applet can cut short. */
static void nap(DWORD ms)
{
    DWORD start = timer_ms();

    while (!g_wake && timer_ms() - start < ms) thread_sleep(1000);
}

static void thread_main(void *arg)
{
    (void)arg;
    /* a machine with no address says so, rather than "Checking" for ever
       when Update Now is chosen before the network is up */
    if (!net_ip()) set_status("Waiting for a network connection.", 0);
    while (!net_ip()) thread_sleep(2000);
    if (!g_force) {
        kprintf("update: the network is up; the first check in %d s\n",
                g_delay_s);
        nap((DWORD)g_delay_s * 1000);
    }
    for (;;) {
        static int again_s;
        int r = C_NOTHING, forced = g_force;

        if (g_mode != MODE_OFF || g_force) {
            g_wake = 0;
            g_busy = 1;
            r = check();
            g_busy = 0;
            g_force = 0;
        }
        if (r == C_INSTALLED) return;       /* until the machine restarts */
        g_wake = 0;

        /*
         * **AN UPDATE WHOSE DOWNLOAD DID NOT FINISH IS TRIED AGAIN UNTIL IT
         * DOES**: a minute, then two, four and so on to half an hour,
         * for as long as it takes - each try resuming its files where they
         * broke off - and one asked for with Update Now goes on being
         * asked for, whatever the settings say about installing. Turning
         * updates off in the applet stops it.
         */
        if (r == C_AGAIN && g_mode != MODE_OFF) {
            char line[64];
            int m;

            again_s = again_s ? again_s * 2 : 60;
            if (again_s > 1800) again_s = 1800;
            m = again_s / 60;
            scopy(line, "The download did not finish; trying again in ", 64);
            {
                int n = slen(line);

                if (m >= 10) line[n++] = (char)('0' + m / 10);
                line[n++] = (char)('0' + m % 10);
                line[n] = 0;
            }
            set_status(line, m == 1 ? " minute." : " minutes.");
            kprintf("update: the download did not finish; trying again in "
                    "%d s\n", again_s);
            if (forced) g_force = 1;
            nap((DWORD)again_s * 1000);
            continue;
        }
        again_s = 0;
        /* a failure is tried again in an hour, an answer in the interval */
        nap(r == C_RETRY && g_interval_h > 1
            ? 3600000u : (DWORD)g_interval_h * 3600000u);
    }
}

/* ------------------------------------------------------------------ */
/* The disk, from the message loop                                     */
/* ------------------------------------------------------------------ */

static char *slot_path(char *out, const char *name)
{
    int n = 0;

    out[n++] = g_sys;
    scopy(out + n, ":\\SLOTS\\", 16);
    n = slen(out);
    out[n++] = g_spare;
    out[n++] = '\\';
    scopy(out + n, name, NAME_MAX);
    return out;
}

static int empty_spare(void)
{
    static char names[FILES_MAX + 32][NAME_MAX];
    struct vfs_dirent e;
    char dir[24], path[96];
    int i, n = 0;

    slot_path(dir, "");
    dir[slen(dir) - 1] = 0;             /* no trailing backslash */
    for (i = 0; vfs_readdir(dir, i, &e) == 0; i++) {
        const char *nm = e.long_name[0] ? e.long_name : e.name;

        if (e.attr & VFS_ATTR_DIRECTORY) continue;
        if (n >= FILES_MAX + 32) return -1;
        scopy(names[n++], nm, NAME_MAX);
    }
    for (i = 0; i < n; i++)
        if (vfs_unlink(slot_path(path, names[i])) != 0) {
            kprintf("update: %s would not go\n", path);
            return -1;
        }
    return 0;
}

static void fail_write(const char *what)
{
    kprintf("update: writing slot %c FAILED - %s; nothing is asked of the "
            "next boot\n", g_spare, what);
    set_status("The last update could not be written.", 0);
    g_phase = PH_NONE;
    g_state = S_FAILED;
}

/*
 * A step at a time, from the message loop, so that a release of a dozen
 * megabytes on a slow stick does not stop the desktop: the old contents
 * go first, then each file in pieces of 128K, then VERSION, then `next`.
 */
void update_tick(void)
{
    static struct vfs_file *f;
    static int file, step;
    static uint32_t done;
    static char path[96];
    uint32_t budget = 128u << 10;

    if (g_state == S_READY) {
        int i;

        g_prog_total = 0;
        for (i = 0; i < g_pick->n; i++) g_prog_total += g_pick->f[i].size;
        g_prog_done = 0;
        g_prog_said = 0;
        g_phase = PH_WRITE;
        g_state = S_WRITING;
        file = 0;
        done = 0;
        f = 0;
        step = 0;
        return;
    }
    if (g_state != S_WRITING) return;

    if (step == 0) {
        /* a request left from before names the slot being rewritten */
        if (ab_set_next(0) != 0) { fail_write("GRUB's block"); return; }
        if (empty_spare() != 0) { fail_write("emptying the slot"); return; }
        step = 1;
        return;
    }

    while (budget && file < g_pick->n) {
        struct mfile *m = &g_pick->f[file];
        uint32_t chunk;

        if (!f && vfs_create(slot_path(path, m->name), &f) != 0) {
            f = 0;
            fail_write(m->name);
            return;
        }
        chunk = m->size - done;
        if (chunk > budget) chunk = budget;
        if (chunk && vfs_write(f, m->data + done, chunk) != (int)chunk) {
            vfs_close(f);
            f = 0;
            fail_write(m->name);
            return;
        }
        done += chunk;
        budget -= chunk;
        g_prog_done += chunk;
        progress_note();
        if (done == m->size) {
            vfs_close(f);
            f = 0;
            done = 0;
            file++;
        }
        if (!chunk) budget = budget > 4096 ? budget - 4096 : 0;
    }
    if (file < g_pick->n) return;

    {
        char v[32];
        int n = slen(g_pick->version);

        scopy(v, g_pick->version, sizeof v - 1);
        v[n++] = '\n';
        if (vfs_create(slot_path(path, "VERSION"), &f) != 0
            || vfs_write(f, v, (uint32_t)n) != n) {
            if (f) vfs_close(f);
            f = 0;
            fail_write("VERSION");
            return;
        }
        vfs_close(f);
        f = 0;
    }
    if (ab_set_next(g_spare) != 0) { fail_write("GRUB's block"); return; }

    kprintf("update: %s is in slot %c and will be tried at the next start\n",
            g_pick->version, g_spare);
    set_status("Restart to finish installing ", g_pick->version);
    g_phase = PH_NONE;
    alert("Mullion ", g_pick->version, " has been installed. It will be used "
          "the next time you start Mullion.");
    g_state = S_DONE;
}

/* ------------------------------------------------------------------ */
/* At boot                                                             */
/* ------------------------------------------------------------------ */

/* Three numbers and two dots: a release, as against a test or dev build's
   four or an unnumbered build's "dev". */
static int is_release(const char *v)
{
    int dots = 0, digits = 0;

    for (; *v; v++) {
        if (*v == '.') {
            if (!digits) return 0;
            dots++;
            digits = 0;
        } else if (*v >= '0' && *v <= '9') {
            digits++;
        } else {
            return 0;
        }
    }
    return dots == 2 && digits > 0;
}

static void read_version(void)
{
    static char path[32] = "?:\\SLOTS\\?\\VERSION";
    uint32_t size = 0;
    uint8_t *b;
    int n = 0;

    path[0] = g_sys;
    path[9] = ab_booted();
    scopy(g_installed, "dev", sizeof g_installed);
    b = vfs_read_all(path, 64, &size, 0);
    if (!b) return;
    while (n < (int)size && n < (int)sizeof g_installed - 1
           && b[n] != '\n' && b[n] != '\r')
        { g_installed[n] = (char)b[n]; n++; }
    g_installed[n] = 0;
    kfree(b);
    if (!n) scopy(g_installed, "dev", sizeof g_installed);
}

/* UPDATE.INI, read on the thread that owns the disk - at boot, and again
   whenever the settings applet says it changed them. */
static void read_settings(void)
{
    char ini[VFS_MAX_PATH], mode[16], channel[16];
    const char *d = vfs_system_dir();
    int n;

    scopy(ini, d, VFS_MAX_PATH - 16);
    n = slen(ini);
    scopy(ini + n, "\\UPDATE.INI", 16);
    profile_get(ini, "Update", "Mode", "Install", mode, sizeof mode);
    profile_get(ini, "Update", "Source", UPDATE_SOURCE, g_source, sizeof g_source);
    profile_get(ini, "Update", "Channel", "Release", channel, sizeof channel);
    profile_get(ini, "Update", "TestSource", UPDATE_TEST_SOURCE, g_test_source,
                sizeof g_test_source);
    profile_get(ini, "Update", "DevSource", UPDATE_DEV_SOURCE, g_dev_source,
                sizeof g_dev_source);
    g_delay_s = profile_get_int(ini, "Update", "Delay", 300);
    g_interval_h = profile_get_int(ini, "Update", "Interval", 24);
    if (g_delay_s < 0) g_delay_s = 0;
    if (g_interval_h < 1) g_interval_h = 1;
    g_mode = lower(mode[0]) == 'o' ? MODE_OFF
           : lower(mode[0]) == 'n' ? MODE_NOTIFY : MODE_INSTALL;
    g_channel = lower(channel[0]) == 'd' ? CH_DEV
              : lower(channel[0]) == 't' ? CH_TEST : CH_RELEASE;
}

static void start_thread(void)
{
    if (g_thread) return;
    if (thread_create("update", thread_main, 0, 32768)) g_thread = 1;
    else kprintf("update: no thread to check with\n");
}

/*
 * **THE SYSTEM'S OWN FILES ON C:, FROM THE SLOT THAT BOOTED.** Control
 * Panel's applets (WMAIN.CPL, in the system directory, where Control
 * Panel scans) and the help files (in the Windows directory, where Help
 * looks) are read off C:, which an update does not write - so until
 * December 2026 a machine that had updated kept the applets and the help
 * its image was first made with, and the Passwords applet and the
 * Updates applet's dev channel never reached it. A slot carries them now
 * (tools/mkslot.sh), and each boot copies any that differ out of the
 * slot it booted - so they follow the system, back again too if a tried
 * slot falls back. Only onto a volume that may be written.
 */
static int same_file(const char *a, const char *b)
{
    uint32_t na = 0, nb = 0, i;
    uint8_t *x = vfs_read_all(a, 4u << 20, &na, 0);
    uint8_t *y = x ? vfs_read_all(b, 4u << 20, &nb, 0) : 0;
    int same = x && y && na == nb;

    for (i = 0; same && i < na; i++) if (x[i] != y[i]) same = 0;
    if (x) kfree(x);
    if (y) kfree(y);
    return same;
}

static int copy_file(const char *from, const char *to)
{
    uint32_t n = 0;
    uint8_t *b = vfs_read_all(from, 4u << 20, &n, 0);
    struct vfs_file *f;
    int ok;

    if (!b) return -1;
    vfs_unlink(to);
    if (vfs_create(to, &f) != 0) { kfree(b); return -1; }
    ok = vfs_write(f, b, n) == (int)n;
    vfs_close(f);
    kfree(b);
    return ok ? 0 : -1;
}

static int ends_with(const char *s, const char *tail)
{
    int n = slen(s), k = slen(tail), i;

    if (n < k) return 0;
    for (i = 0; i < k; i++) {
        char c = s[n - k + i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c != tail[i]) return 0;
    }
    return 1;
}

static void system_files(void)
{
    const char *d = vfs_system_dir();
    char dir[24], from[64], to[80];
    struct vfs_dirent de;
    int i, n, copied = 0, failed = 0, fw_failed = 0, fw_current;
    char ver[40], had[40], stamp[80];
    uint8_t *vb;
    uint32_t vn = 0, k;

    if (!d || !d[0]) return;
    dir[0] = g_sys;
    scopy(dir + 1, ":\\SLOTS\\?\\", 16);
    dir[9] = ab_booted();

    /*
     * **THE FIRMWARE IS COMPARED ONLY WHEN THE SLOT CHANGES.** It is 23 MB
     * since iwx, and reading it twice over at every boot is seconds on a
     * USB stick. FROM.TXT beside it says which slot version it came from;
     * while that is the booted slot's VERSION the firmware is left alone.
     */
    ver[0] = had[0] = 0;
    scopy(from, dir, sizeof from);
    scopy(from + slen(from), "VERSION", sizeof from - slen(from));
    if ((vb = vfs_read_all(from, 64, &vn, 0)) != 0) {
        for (k = 0; k < vn && k < sizeof ver - 1 && vb[k] >= ' '; k++)
            ver[k] = (char)vb[k];
        ver[k] = 0;
        kfree(vb);
    }
    scopy(stamp, d, sizeof stamp);
    scopy(stamp + slen(stamp), "\\SYSTEM\\FIRMWARE\\FROM.TXT",
          sizeof stamp - slen(stamp));
    if ((vb = vfs_read_all(stamp, 64, &vn, 0)) != 0) {
        for (k = 0; k < vn && k < sizeof had - 1 && vb[k] >= ' '; k++)
            had[k] = (char)vb[k];
        had[k] = 0;
        kfree(vb);
    }
    fw_current = ver[0] && same_str(ver, had);

    for (i = 0; vfs_readdir(dir, i, &de) == 0; i++) {
        int cpl = ends_with(de.name, ".CPL"), hlp = ends_with(de.name, ".HLP");
        int fw = ends_with(de.name, ".FW") || ends_with(de.name, ".PNV");

        if (!cpl && !hlp && !fw) continue;
        if (fw && fw_current) continue;
        scopy(from, dir, sizeof from);
        scopy(from + slen(from), de.name, sizeof from - slen(from));
        scopy(to, d, sizeof to);
        n = slen(to);
        if (cpl || fw) {
            scopy(to + n, "\\SYSTEM", sizeof to - n);
            vfs_mkdir(to);
            n = slen(to);
        }
        if (fw) {                       /* the Wi-Fi cards', since iwx */
            scopy(to + n, "\\FIRMWARE", sizeof to - n);
            vfs_mkdir(to);
            n = slen(to);
        }
        to[n++] = '\\';
        scopy(to + n, de.name, sizeof to - n);
        if (!vfs_writable(to) || same_file(from, to)) continue;
        if (copy_file(from, to) == 0) copied++;
        else { failed++; if (fw) fw_failed++; }
    }
    if (!fw_current && ver[0] && !fw_failed && vfs_writable(stamp)) {
        struct vfs_file *f;

        vfs_unlink(stamp);
        if (vfs_create(stamp, &f) == 0) {
            vfs_write(f, ver, (uint32_t)slen(ver));
            vfs_close(f);
        }
    }
    if (copied || failed)
        kprintf("update: %d of the system's files brought up to date from "
                "slot %c%s\n", copied, ab_booted(),
                failed ? ", and some would not be written" : "");
}

void update_boot(void)
{
    if (!ab_booted()) {
        kprintf("update: the live image, nothing to update\n");
        set_status("The live image is not updated.", 0);
        return;
    }
    g_sys = ab_sys_letter();
    if (!g_sys) {
        kprintf("update: no MULLIONSYS volume, nothing to update\n");
        set_status("There is no system partition to update.", 0);
        return;
    }
    g_spare = ab_booted() == 'A' ? 'B' : 'A';
    system_files();
    read_version();
    read_settings();

    /*
     * **A RELEASE HAS NO STAMP IN THE CORNER**, decided December 2026 by
     * the person whose project this is: the build stamp is for test and
     * dev builds, which a photograph has to tell apart, and a release
     * says what it is in the Updates applet and in an error report. So
     * the slot's own VERSION decides, at every boot - a release is three
     * numbers, 2026.12.3, a test or dev build four - and a machine that
     * moves between channels gets the stamp that fits what it runs. The
     * live image says the same through `nowatermark` on its boot line,
     * which a PUBLIC=1 ISO's menu carries (tools/mkgrubcfg.sh).
     */
    if (is_release(g_installed)) {
        kprintf("update: %s is a release, so no build stamp\n", g_installed);
        fb_set_stamp(0);
    }

    if (g_mode == MODE_OFF) {
        kprintf("update: slot %c holds %s; checking is off\n", ab_booted(),
                g_installed);
        set_status("Checking for updates is off.", 0);
        return;
    }
    kprintf("update: slot %c holds %s; checking every %d h, %s, %s\n",
            ab_booted(), g_installed, g_interval_h,
            g_mode == MODE_NOTIFY ? "reporting only" : "installing",
            channel_name());
    set_status("Not checked yet since Mullion started.", 0);
    start_thread();
}

/* ------------------------------------------------------------------ */
/* UPDATE, the settings applet's module                                */
/* ------------------------------------------------------------------ */

/* How many bytes a far pointer may be written through. */
static uint32_t room(DWORD fp)
{
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t lim = ldt_limit(sel);

    return off > lim ? 0 : lim - off + 1;
}

/* Megabytes to one decimal, "12.3", at OUT. */
static char *put_mb(char *out, uint32_t bytes)
{
    uint32_t tenths = (uint32_t)(((uint64_t)bytes * 10 + 524288) >> 20);
    char d[12];
    int q = 11, n = 0;

    d[11] = 0;
    d[--q] = (char)('0' + tenths % 10);
    d[--q] = '.';
    tenths /= 10;
    do { d[--q] = (char)('0' + tenths % 10); tenths /= 10; } while (tenths);
    while (d[q]) out[n++] = d[q++];
    out[n] = 0;
    return out + n;
}

/* How far, in per cent, or -1 when no download or write is under way. */
static int progress_pc(void)
{
    uint32_t t = g_prog_total, d = g_prog_done;

    if (g_phase == PH_NONE) return -1;
    if (!t) return 0;
    if (d > t) d = t;
    return (int)((uint64_t)d * 100 / t);
}

/*
 * The status line, with the progress in it while there is any:
 * "Downloading 2026.12.3: 4.1 of 9.8 MB" and "Installing 2026.12.3
 * into slot B: 62%". Built on demand from the counts, which the thread
 * and update_tick only ever add to.
 */
static const char *progress_line(void)
{
    static char line[96];
    char *p = line;
    const char *v = g_pick->version;
    int pc = progress_pc();

    if (pc < 0) return g_status;
    if (g_phase == PH_DOWNLOAD) {
        scopy(p, "Downloading ", 16); p += slen(p);
        scopy(p, v, 24); p += slen(p);
        *p++ = ':'; *p++ = ' ';
        p = put_mb(p, g_prog_done > g_prog_total ? g_prog_total : g_prog_done);
        scopy(p, " of ", 8); p += slen(p);
        p = put_mb(p, g_prog_total);
        scopy(p, " MB", 8);
    } else {
        scopy(p, "Installing ", 16); p += slen(p);
        scopy(p, v, 24); p += slen(p);
        scopy(p, " into slot ", 16); p += slen(p);
        *p++ = g_spare; *p++ = ':'; *p++ = ' ';
        if (pc >= 100) *p++ = '1';
        if (pc >= 10) *p++ = (char)('0' + pc / 10 % 10);
        *p++ = (char)('0' + pc % 10);
        *p++ = '%';
        *p = 0;
    }
    return line;
}

/* What the gauge shows: per cent, or 0xFFFF when there is nothing to
   show. */
WORD W16UpdateProgress(void)
{
    int pc = progress_pc();

    return pc < 0 ? 0xFFFF : (WORD)pc;
}

/*
 * One of four strings into BUF - 0 the status line, 1 the release this
 * slot holds, 2 the slot, 3 the release last seen on the server - and
 * the state: 0 nothing to update (the live image), 1 idle, 2 a check or
 * a download under way, 3 installed and waiting for a restart.
 */
WORD W16UpdateGetInfo(DWORD buf, WORD which, WORD max)
{
    char *d = (char *)w16_ptr(buf);
    const char *s = "";
    char slot[2] = { ab_booted(), 0 };
    uint32_t lim = room(buf);
    WORD state;
    int i;

    state = !ab_booted() || !g_sys ? 0
          : g_state == S_DONE ? 3
          : g_busy || g_state == S_READY || g_state == S_WRITING ? 2 : 1;
    switch (which) {
    case 0: s = progress_line(); break;
    case 1: s = ab_booted() ? g_installed : ""; break;
    case 2: s = slot; break;
    case 3: s = g_pick->version; break;
    }
    if (d && max) {
        if (lim < max) max = (WORD)lim;
        for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
        d[i] = 0;
    }
    return state;
}

/* The applet wrote UPDATE.INI: read it again, and start checking if it
   had been off since boot. */
void W16UpdateReload(void)
{
    if (!ab_booted() || !g_sys) return;
    read_settings();
    kprintf("update: settings read again - %s, every %d h, %s\n",
            g_mode == MODE_OFF ? "off" : g_mode == MODE_NOTIFY
            ? "reporting only" : "installing", g_interval_h,
            channel_name());
    if (g_mode == MODE_OFF) set_status("Checking for updates is off.", 0);
    else start_thread();
}

/* Update Now: a check at once, installing whatever the mode says. FALSE
   when there is nothing to update or one is already under way. */
BOOL W16UpdateCheckNow(void)
{
    if (!ab_booted() || !g_sys || g_busy || g_state != S_IDLE) return 0;
    read_settings();
    g_force = 1;
    set_status(net_ip() ? "Checking for updates..."
                        : "Waiting for a network connection.", 0);
    if (g_thread) g_wake = 1;
    else start_thread();
    kprintf("update: a check asked for now\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* The self-check                                                      */
/* ------------------------------------------------------------------ */

/*
 * Manifests signed with RFC 8032's first test key by `relsign.py
 * vectors`, judged against that key: the good one believed, the same
 * with one byte changed refused, an expired one, one naming a file
 * outside the slot and one with no modules.cfg refused - all three of
 * those validly signed, so that what refuses them is the reading and not
 * the signature. And release numbers compared.
 */
static const char T_GOOD[] =
    "mullion-release 1\n"
    "version 2026.12.2\n"
    "expires 2027-01-15\n"
    "file kernel.elf 3 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
    "file modules.cfg 0 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
    "signature 8c56e96dc94e2e79b5618070e0b71c0412020690cd1231c5abab7da3c2d5e3a137557bb0a1ee7f393db902157f88af353d3921da9d7fa8fa51a2fc7b78deac0e\n";
static const char T_EXPIRED[] =
    "mullion-release 1\n"
    "version 2026.12.2\n"
    "expires 2026-01-01\n"
    "file kernel.elf 3 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
    "file modules.cfg 0 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
    "signature 9f2c7cd88ed783d63779f74a3dc48186a8c263804462582c346afed2406fc94a32862a065f0622f40c97cc0e952aa2148db8c82063958bdd1ada750d780dce0e\n";
static const char T_BADNAME[] =
    "mullion-release 1\n"
    "version 2026.12.2\n"
    "expires 2027-01-15\n"
    "file kernel.elf 3 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
    "file ../x 0 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
    "file modules.cfg 0 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
    "signature 96b8b2aaeee8db94f9c3d0c106ac8e6886908a53bd61f006f2e0374b2d681ef9f4561f6e5a02c9b342fc4c208e21e37c5ad42950b4d0e135db2fe9cefaafa004\n";
static const char T_NOCFG[] =
    "mullion-release 1\n"
    "version 2026.12.2\n"
    "expires 2027-01-15\n"
    "file kernel.elf 3 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n"
    "signature f35d5fa31d92d5f0c957e3634a9740bb92503215b6302abd5d96de5e9ca9060309acb1008fffda3e346e7b482a20c5b5f6f408e05512abe6b04f069cb5a0050a\n";

static const uint8_t TEST_KEY[32] = {
    0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b, 0xfe, 0xd3,
    0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6, 0x23, 0x25,
    0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a
};

void update_selftest(void)
{
    static char bad[sizeof T_GOOD];
    static struct manifest m;
    int64_t now = rtc_time_from_civil(2026, 12, 6, 12, 0, 0);
    int score = 0, i;

    if (!man_parse_key(TEST_KEY, T_GOOD, sizeof T_GOOD - 1, now, &m)
        && m.n == 2 && m.f[0].size == 3 && m.f[0].sha[0] == 0xba
        && slen(m.version) == 9 && starts(m.version, "2026.12.2"))
        score |= 1;
    for (i = 0; i < (int)sizeof T_GOOD; i++) bad[i] = T_GOOD[i];
    bad[27] = '3';                      /* "version 2026.12.3" */
    if (man_parse_key(TEST_KEY, bad, sizeof T_GOOD - 1, now, &m))
        score |= 2;
    if (man_parse_key(TEST_KEY, T_EXPIRED, sizeof T_EXPIRED - 1, now, &m))
        score |= 4;
    if (man_parse_key(TEST_KEY, T_BADNAME, sizeof T_BADNAME - 1, now, &m))
        score |= 8;
    if (man_parse_key(TEST_KEY, T_NOCFG, sizeof T_NOCFG - 1, now, &m))
        score |= 16;
    /* the good one, judged with no clock, and with another key */
    if (man_parse_key(TEST_KEY, T_GOOD, sizeof T_GOOD - 1, 0, &m))
        score |= 32;
    if (man_parse_key(g_release_key, T_GOOD, sizeof T_GOOD - 1, now, &m))
        score |= 64;
    if (vcompare("2026.12.10", "2026.12.9") == 1
        && vcompare("2026.12.1", "2026.12.1") == 0
        && vcompare("2026.12", "2026.12.1") == -1
        && vcompare("2027.1.1", "2026.12.31") == 1
        && vcompare("dev", "2026.12.1") == -2
        && vcompare("2026..1", "2026.1") == -2)
        score |= 128;
    {
        static const char *u1 = "https://github.com/a/b/releases/latest/download/MANIFEST.TXT";
        static struct url u;
        static char out[URL_MAX];
        uint32_t ip = 0;

        m.base[0] = 0;
        file_url(&m, u1, "kernel.elf", out);
        if (starts(out, "https://github.com/a/b/releases/latest/download/kernel.elf")
            && slen(out) == 58
            && url_parse("http://10.0.2.2:8000/r/M.TXT", &u) == 0 && !u.tls
            && u.port == 8000 && starts(u.path, "/r/M.TXT")
            && ip_literal(u.host, &ip) == 0 && ip == IPV4(10, 0, 2, 2)
            && url_parse("ftp://x/y", &u) != 0)
            score |= 256;
    }
    /* the channels: Release never takes a test or dev build however new,
       Test never a dev build, and each takes the newest believed manifest
       it allows, falling back when one was not believed */
    if (pick(CH_RELEASE, 1, "2026.12.1", 1, "2026.12.1.7", 1, "2026.12.1.9") == 1
        && pick(CH_RELEASE, 0, "", 1, "2026.12.1.7", 1, "2026.12.1.9") == 0
        && pick(CH_TEST, 1, "2026.12.1", 1, "2026.12.1.7", 1, "2026.12.1.9") == 2
        && pick(CH_TEST, 1, "2026.12.2", 1, "2026.12.1.7", 0, "") == 1
        && pick(CH_TEST, 0, "", 1, "2026.12.1.7", 0, "") == 2
        && pick(CH_TEST, 1, "2026.12.1", 0, "", 1, "2026.12.1.9") == 1
        && pick(CH_TEST, 0, "", 0, "", 1, "2026.12.1.9") == 0
        && pick(CH_DEV, 1, "2026.12.1", 1, "2026.12.1.7", 1, "2026.12.1.9") == 3
        && pick(CH_DEV, 1, "2026.12.1", 1, "2026.12.1.9", 1, "2026.12.1.7") == 2
        && pick(CH_DEV, 1, "2026.12.1", 1, "2026.12.1.9", 1, "2026.12.1.9") == 3
        && pick(CH_DEV, 1, "2026.12.2", 1, "2026.12.1.7", 1, "2026.12.1.9") == 3
        && pick(CH_DEV, 1, "2026.12.2", 0, "", 0, "") == 0
        && pick(CH_DEV, 1, "2026.12.2", 1, "2026.12.1.7", 0, "") == 2
        && pick(CH_DEV, 0, "", 0, "", 1, "2026.12.1.9") == 3
        && pick(CH_DEV, 0, "", 0, "", 0, "") == 0)
        score |= 512;
    /* a test key is built in, and it is not the release key */
    {
        int z = 1, same = 1;

        for (i = 0; i < 32; i++) {
            if (g_test_key[i]) z = 0;
            if (g_test_key[i] != g_release_key[i]) same = 0;
        }
        if (!z && !same) score |= 1024;
    }
    /* a test build sorts after the release it follows, before the next */
    if (vcompare("2026.12.1.7", "2026.12.1") == 1
        && vcompare("2026.12.1.7", "2026.12.2") == -1
        && vcompare("2026.12.1.10", "2026.12.1.9") == 1)
        score |= 2048;

    if (score == 4095)
        kprintf("update: selftest OK, %d of 4095\n", score);
    else
        kprintf("update: selftest WRONG, %d of 4095\n", score);
}
