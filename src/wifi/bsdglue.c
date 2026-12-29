/*
 * THE BSD KERNEL SERVICES THE PORTED WI-FI STACK CALLS, implemented over
 * include/wifi_kern.h. See compat/bsd.h for what each one becomes.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <sys/param.h>
#include <sys/mbuf.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/if_ether.h>
#include <net/if_dl.h>
#include <dev/pci/pcivar.h>
#include "wifi_kern.h"


/* ---- memory and strings ------------------------------------------- */

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;

    while (n--) *dp++ = *sp++;
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;

    if (dp == sp || n == 0) return d;
    if (dp < sp) {
        while (n--) *dp++ = *sp++;
    } else {
        dp += n; sp += n;
        while (n--) *--dp = *--sp;
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *dp = d;

    while (n--) *dp++ = (uint8_t)c;
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;

    for (; n; n--, x++, y++)
        if (*x != *y) return *x - *y;
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;

    while (s[n]) n++;
    return n;
}

size_t strlcpy(char *d, const char *s, size_t n)
{
    size_t len = strlen(s);

    if (n) {
        size_t c = len >= n ? n - 1 : len;

        memcpy(d, s, c);
        d[c] = 0;
    }
    return len;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) return 0;
    }
    return 0;
}

void explicit_bzero(void *d, size_t n)
{
    volatile uint8_t *p = d;

    while (n--) *p++ = 0;
}

int timingsafe_bcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    uint8_t r = 0;

    while (n--) r |= *x++ ^ *y++;
    return r != 0;
}

/* ---- formatting ---------------------------------------------------- */

typedef __builtin_va_list va_list;
#define va_start(v, l) __builtin_va_start(v, l)
#define va_end(v)      __builtin_va_end(v)
#define va_arg(v, t)   __builtin_va_arg(v, t)

static void put(char *buf, size_t n, size_t *at, char c)
{
    if (*at + 1 < n) buf[*at] = c;
    (*at)++;
}

static int wifi_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    size_t at = 0;

    for (; *fmt; fmt++) {
        char tmp[24], pad = ' ';
        int width = 0, lng = 0, i = 0, neg = 0, prec = -1, plus = 0;
        unsigned long long v;
        const char *s;

        if (*fmt != '%') { put(buf, n, &at, *fmt); continue; }
        fmt++;
        /* net80211 prints a signal level with %+4d. */
        while (*fmt == '-' || *fmt == '+') { if (*fmt == '+') plus = 1; fmt++; }
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h' || *fmt == 'q') {
            if (*fmt == 'l' || *fmt == 'z' || *fmt == 'q') lng++;
            fmt++;
        }
        switch (*fmt) {
        case 'd': case 'i':
            if (lng) { long long x = va_arg(ap, long long); neg = x < 0; v = neg ? -(unsigned long long)x : (unsigned long long)x; }
            else     { int x = va_arg(ap, int); neg = x < 0; v = neg ? -(unsigned long long)x : (unsigned)x; }
            goto num10;
        case 'u':
            v = lng ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
        num10:
            do { tmp[i++] = (char)('0' + v % 10); v /= 10; } while (v);
            if (neg) tmp[i++] = '-';
            else if (plus) tmp[i++] = '+';
            goto emit;
        case 'x': case 'X': case 'p':
            if (*fmt == 'p') { v = (unsigned long)va_arg(ap, void *); }
            else v = lng ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
            do { tmp[i++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
        emit:
            while (i < width) tmp[i++] = pad;
            while (i) put(buf, n, &at, tmp[--i]);
            break;
        case 'c':
            put(buf, n, &at, (char)va_arg(ap, int));
            break;
        case 's':
            s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s && prec != 0) { put(buf, n, &at, *s++); if (prec > 0) prec--; }
            break;
        case 'b':                     /* the BSD bitfield form: skip it */
            (void)va_arg(ap, int);
            (void)va_arg(ap, const char *);
            break;
        case '%':
            put(buf, n, &at, '%');
            break;
        default:
            put(buf, n, &at, '%');
            if (*fmt) put(buf, n, &at, *fmt);
            if (!*fmt) fmt--;
            break;
        }
    }
    if (n) buf[at < n ? at : n - 1] = 0;
    return (int)at;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = wifi_vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/*
 * BSD printf, which prints in pieces - "iwn0: " and then the rest - so a
 * line is assembled here and logged when it ends, with the prefix the
 * log uses for this subsystem.
 */
static char g_line[256];
static size_t g_line_at;

int wifi_printf(const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    int r, i;
    uint64_t fl;

    va_start(ap, fmt);
    r = wifi_vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);

    fl = wk_irq_save();
    for (i = 0; tmp[i]; i++) {
        if (g_line_at < sizeof g_line - 2) g_line[g_line_at++] = tmp[i];
        if (tmp[i] == '\n') {
            g_line[g_line_at] = 0;
            /* A wired card's lines name it - em0 - and are not Wi-Fi;
               the glue's own during its attach are said as its. */
            if (!(g_line[0] == 'e' && g_line[1] == 'm' &&
                  g_line[2] >= '0' && g_line[2] <= '9'))
                wk_log(bsd_attaching_wired ? "em0: " : "wifi: ");
            wk_log(g_line);
            g_line_at = 0;
        }
    }
    wk_irq_restore(fl);
    return r;
}

void panic(const char *fmt, ...)
{
    char tmp[200];
    va_list ap;

    va_start(ap, fmt);
    wifi_vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    wk_log("wifi: PANIC ");
    wk_log(tmp);
    wk_log("\n");
    for (;;) wk_halt_once();
}

void wifi_assert(const char *what, const char *file, int line)
{
    panic("assertion %s failed at %s:%d", what, file, line);
}

char *ether_sprintf(const uint8_t *a)
{
    static char buf[4][18];
    static int which;
    char *b = buf[which++ & 3];

    snprintf(b, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
             a[0], a[1], a[2], a[3], a[4], a[5]);
    return b;
}

uint8_t etherbroadcastaddr[ETHER_ADDR_LEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
uint8_t etheranyaddr[ETHER_ADDR_LEN];

/* ---- malloc and randomness ---------------------------------------- */

void *malloc(size_t size, int type, int flags)
{
    void *p = wk_alloc(size ? size : 1);

    if (p && (flags & M_ZERO)) memset(p, 0, size);
    if (!p && !(flags & (M_NOWAIT | M_CANFAIL)))
        panic("malloc of %u bytes failed", (unsigned)size);
    return p;
}

void *mallocarray(size_t n, size_t size, int type, int flags)
{
    if (size && n > 0xffffffffu / size) return NULL;
    return malloc(n * size, type, flags);
}

void free(void *p, int type, size_t size)
{
    wk_free(p);
}

void arc4random_buf(void *buf, size_t n) { wk_random(buf, n); }
uint32_t arc4random(void) { uint32_t v; wk_random(&v, sizeof v); return v; }
uint32_t arc4random_uniform(uint32_t n) { return n ? arc4random() % n : 0; }

/* ---- time ---------------------------------------------------------- */

volatile time_t time_uptime;
int ticks;

void getmicrouptime(struct timeval *tv)
{
    uint32_t ms = wk_ms();

    tv->tv_sec = ms / 1000;
    tv->tv_usec = (long)(ms % 1000) * 1000;
}
void microuptime(struct timeval *tv) { getmicrouptime(tv); }
void getnanouptime(struct timespec *ts)
{
    uint32_t ms = wk_ms();

    ts->tv_sec = ms / 1000;
    ts->tv_nsec = (long)(ms % 1000) * 1000000;
}
void nanouptime(struct timespec *ts) { getnanouptime(ts); }
time_t getuptime(void) { return wk_ms() / 1000; }
uint64_t nsecuptime(void) { return (uint64_t)wk_ms() * 1000000ULL; }

int ratecheck(struct timeval *last, const struct timeval *min)
{
    struct timeval now, delta;

    getmicrouptime(&now);
    timersub(&now, last, &delta);
    if (timercmp(&delta, min, >=) || (!last->tv_sec && !last->tv_usec)) {
        *last = now;
        return 1;
    }
    return 0;
}

/* A microsecond is one ISA bus cycle, which a read of port 80h is. */
void DELAY(int usec)
{
    while (usec-- > 0) {
        uint8_t v;

        __asm__ volatile("inb $0x80, %0" : "=a"(v));
    }
}

/* ---- interrupt level, mutexes and sleeping ------------------------ */

int  splnet(void)     { return (int)wk_irq_save(); }
int  splvm(void)      { return (int)wk_irq_save(); }
int  splhigh(void)    { return (int)wk_irq_save(); }
int  splclock(void)   { return (int)wk_irq_save(); }
int  splsoftnet(void) { return (int)wk_irq_save(); }
void splx(int s)      { wk_irq_restore((uint64_t)(uint32_t)s); }

void mtx_enter(struct mutex *m) { m->mtx_s = splnet(); }
void mtx_leave(struct mutex *m) { splx(m->mtx_s); }

#define SLEEPERS 8
static struct { const volatile void *ident; volatile int woken; } g_sleep[SLEEPERS];

/*
 * Wait for a wakeup() on `ident`, or a deadline. A BSD process that
 * sleeps lets interrupts in whatever spl it held, so this enables them
 * for the wait and puts the caller's level back afterwards - the driver
 * sleeps for its firmware's "alive" interrupt with splnet held.
 */
int tsleep_nsec(const volatile void *ident, int prio, const char *wmesg,
                uint64_t nsecs)
{
    uint64_t fl = wk_irq_save();
    uint32_t start = wk_ms();
    uint32_t limit = nsecs == INFSLP ? 0xffffffffu
                                     : (uint32_t)(nsecs / 1000000ULL);
    int slot, r = EWOULDBLOCK;

    for (slot = 0; slot < SLEEPERS; slot++)
        if (!g_sleep[slot].ident) break;
    if (slot == SLEEPERS) {
        wk_irq_restore(fl);
        wk_sleep_ms(limit > 50 ? 50 : (limit ? limit : 1));
        return EWOULDBLOCK;
    }
    g_sleep[slot].ident = ident;
    g_sleep[slot].woken = 0;

    for (;;) {
        __asm__ volatile("sti");
        if (g_sleep[slot].woken) { r = 0; break; }
        if (limit != 0xffffffffu && wk_ms() - start >= limit) break;
        wk_sleep_ms(1);
        bsd_poll_intr();
        bsd_run_timers();          /* only outside a callback - see there */
    }
    __asm__ volatile("cli");
    g_sleep[slot].ident = NULL;
    wk_irq_restore(fl);
    return r;
}

int tsleep(const volatile void *ident, int prio, const char *wmesg, int timo)
{
    return tsleep_nsec(ident, prio, wmesg,
                       timo ? (uint64_t)timo * 1000000ULL : INFSLP);
}

void wakeup(const volatile void *ident)
{
    int i;

    for (i = 0; i < SLEEPERS; i++)
        if (g_sleep[i].ident == ident) g_sleep[i].woken = 1;
}

void wakeup_one(const volatile void *ident) { wakeup(ident); }

/* ---- timeouts and tasks, run on the Wi-Fi thread ------------------- */

static struct timeout *g_timeouts;
static struct task *g_tasks;
static int g_tq_dummy;
struct taskq *const systq = (struct taskq *)&g_tq_dummy;
struct taskq *const systqmp = (struct taskq *)&g_tq_dummy;
struct taskq *const net_tq_q = (struct taskq *)&g_tq_dummy;

void timeout_set(struct timeout *to, void (*fn)(void *), void *arg)
{
    to->to_next = NULL;
    to->to_func = fn;
    to->to_arg = arg;
    to->to_pending = 0;
}

int timeout_del(struct timeout *to)
{
    uint64_t fl = wk_irq_save();
    struct timeout **pp;
    int was = to->to_pending;

    for (pp = &g_timeouts; *pp; pp = &(*pp)->to_next)
        if (*pp == to) { *pp = to->to_next; break; }
    to->to_pending = 0;
    wk_irq_restore(fl);
    return was;
}

int timeout_add_msec(struct timeout *to, int ms)
{
    uint64_t fl;
    int was = timeout_del(to);

    fl = wk_irq_save();
    to->to_due = (uint64_t)wk_ms() + (uint64_t)(ms > 0 ? ms : 0);
    to->to_pending = 1;
    to->to_next = g_timeouts;
    g_timeouts = to;
    wk_irq_restore(fl);
    return !was;
}

int timeout_add(struct timeout *to, int t)      { return timeout_add_msec(to, t); }
int timeout_add_sec(struct timeout *to, int s)  { return timeout_add_msec(to, s * 1000); }
int timeout_add_usec(struct timeout *to, int u) { return timeout_add_msec(to, (u + 999) / 1000); }

void task_set(struct task *t, void (*fn)(void *), void *arg)
{
    t->t_next = NULL;
    t->t_func = fn;
    t->t_arg = arg;
    t->t_queued = 0;
}

int task_add(struct taskq *q, struct task *t)
{
    uint64_t fl = wk_irq_save();
    struct task **pp;

    if (t->t_queued) { wk_irq_restore(fl); return 0; }
    for (pp = &g_tasks; *pp; pp = &(*pp)->t_next) ;
    t->t_next = NULL;
    *pp = t;
    t->t_queued = 1;
    wk_irq_restore(fl);
    return 1;
}

int task_del(struct taskq *q, struct task *t)
{
    uint64_t fl = wk_irq_save();
    struct task **pp;
    int was = t->t_queued;

    for (pp = &g_tasks; *pp; pp = &(*pp)->t_next)
        if (*pp == t) { *pp = t->t_next; break; }
    t->t_queued = 0;
    wk_irq_restore(fl);
    return was;
}

struct taskq *taskq_create(const char *name, unsigned n, int ipl, unsigned f)
{
    return (struct taskq *)&g_tq_dummy;
}

void taskq_barrier(struct taskq *q) { }
int cold = 0;

/* One pass of the thread's work: due timeouts, then queued tasks. */
/*
 * **ONE CALLBACK AT A TIME**, which is the guard that lets tsleep call
 * this too. OpenBSD runs timeouts and tasks on threads of their own, and
 * iwm counts on it: iwm_init starts a scan, which queues its newstate
 * task, and then SLEEPS until that task has moved the state to SCAN.
 * Here the only thread that runs tasks is the one asleep - so a sleep
 * that is not itself inside a callback runs the pending ones while it
 * waits, which is what the other threads would have done meanwhile. A
 * sleep inside a callback does not, because that would run one task in
 * the middle of another, which OpenBSD never does on one queue.
 */
static int g_in_callback;

void bsd_run_timers(void)
{
    struct timeout *to;
    struct task *t;
    uint64_t fl;

    /* Two threads run this now - the Wi-Fi card's and the wired card's -
       so taking the flag is done with interrupts off, which on a kernel
       that runs one processor is what makes it a test-and-set. */
    fl = wk_irq_save();
    if (g_in_callback) { wk_irq_restore(fl); return; }
    g_in_callback = 1;
    wk_irq_restore(fl);
    ticks = (int)wk_ms();
    time_uptime = wk_ms() / 1000;

    for (;;) {
        uint64_t now = wk_ms();
        struct timeout **pp;

        fl = wk_irq_save();
        for (pp = &g_timeouts; *pp; pp = &(*pp)->to_next)
            if ((*pp)->to_due <= now) break;
        to = *pp;
        if (to) { *pp = to->to_next; to->to_pending = 0; }
        wk_irq_restore(fl);
        if (!to) break;
        to->to_func(to->to_arg);
    }

    for (;;) {
        fl = wk_irq_save();
        t = g_tasks;
        if (t) { g_tasks = t->t_next; t->t_queued = 0; }
        wk_irq_restore(fl);
        if (!t) break;
        t->t_func(t->t_arg);
    }
    g_in_callback = 0;
}

/* ---- autoconf and firmware ---------------------------------------- */

static struct { struct device *dev; void (*fn)(struct device *); } g_mountroot[2];

void config_mountroot(struct device *dev, void (*fn)(struct device *))
{
    int i;

    for (i = 0; i < 2; i++)
        if (!g_mountroot[i].fn) {
            g_mountroot[i].dev = dev;
            g_mountroot[i].fn = fn;
            return;
        }
}

/* em(4) defers the end of its attach when the hardware is not ready;
   with no autoconf to wait for, it runs with the mountroot hooks. */
void config_defer(struct device *dev, void (*fn)(struct device *))
{
    config_mountroot(dev, fn);
}

void bsd_run_mountroot(void)
{
    int i;

    for (i = 0; i < 2; i++)
        if (g_mountroot[i].fn) {
            void (*fn)(struct device *) = g_mountroot[i].fn;

            g_mountroot[i].fn = NULL;
            fn(g_mountroot[i].dev);
        }
}

/*
 * The names the OpenBSD drivers ask for, and the 8.3 files mkdisk.sh puts
 * them in. Intel's own file names are kept in firmware/intel; these are
 * what fits a FAT directory.
 *
 * **THE FILES ARE READ ON THE MAIN THREAD, AT BOOT, AND NEVER AFTER.**
 * The VFS has no lock: until this stack nothing but the boot thread and
 * the cooperatively scheduled Win16 tasks touched a disk, and two threads
 * in one USB bulk transfer is a corrupt stick. So wifi_start preloads
 * what the driver will ask for and loadfirmware hands out copies - which
 * it has to anyway, because iwn reads its firmware on every init and
 * frees it afterwards.
 *
 * **iwx's ARE READ WHEN ASKED**, December 2026: it chooses one of a dozen
 * files from what the card says at attach, so preloading by its prefix
 * would read 23 MB off the stick at every boot for the one it uses. Its
 * entries are marked LATER, and loadfirmware hands the path to the boot
 * thread's message loop and waits (wk_read_file_later); what came back
 * is kept, for the next init.
 */
#define LATER 1
static struct {
    const char *bsd;
    const char *file;
    int         later;
    uint8_t    *data;
    uint32_t    len;
} g_fw[] = {
    /* In the Windows directory's SYSTEM, wherever vfs.c found it. */
    { "iwn-6005",     "SYSTEM\\FIRMWARE\\IWN6005.FW", 0, NULL, 0 },
    { "iwm-8000C-36", "SYSTEM\\FIRMWARE\\IWM8000C.FW", 0, NULL, 0 },
#define IWX(b, f) { b, "SYSTEM\\FIRMWARE\\" f, LATER, NULL, 0 }
    IWX("iwx-cc-a0-77",          "IWXCC.FW"),
    IWX("iwx-ty-a0-gf-a0-77",    "IWXTYGF.FW"),
    IWX("iwx-ty-a0-gf-a0.pnvm",  "IWXTYGF.PNV"),
    IWX("iwx-Qu-b0-hr-b0-77",    "IWXQBHR.FW"),
    IWX("iwx-Qu-b0-jf-b0-77",    "IWXQBJF.FW"),
    IWX("iwx-Qu-c0-hr-b0-77",    "IWXQCHR.FW"),
    IWX("iwx-Qu-c0-jf-b0-77",    "IWXQCJF.FW"),
    IWX("iwx-QuZ-a0-hr-b0-77",   "IWXQZHR.FW"),
    IWX("iwx-QuZ-a0-jf-b0-77",   "IWXQZJF.FW"),
    IWX("iwx-so-a0-gf-a0-77",    "IWXSOGF.FW"),
    IWX("iwx-so-a0-gf-a0.pnvm",  "IWXSOGF.PNV"),
    IWX("iwx-so-a0-gf4-a0-77",   "IWXSOG4.FW"),
    IWX("iwx-so-a0-gf4-a0.pnvm", "IWXSOG4.PNV"),
    IWX("iwx-so-a0-hr-b0-77",    "IWXSOHR.FW"),
    IWX("iwx-so-a0-jf-b0-77",    "IWXSOJF.FW"),
    IWX("iwx-ma-b0-hr-b0-89",    "IWXMAHR.FW"),
    IWX("iwx-ma-b0-gf-a0-89",    "IWXMAGF.FW"),
    IWX("iwx-ma-b0-gf-a0.pnvm",  "IWXMAGF.PNV"),
    IWX("iwx-ma-b0-gf4-a0-89",   "IWXMAG4.FW"),
    IWX("iwx-ma-b0-gf4-a0.pnvm", "IWXMAG4.PNV"),
    IWX("iwx-bz-b0-gf-a0-100",   "IWXBZGF.FW"),
    IWX("iwx-bz-b0-gf-a0.pnvm",  "IWXBZGF.PNV"),
#undef IWX
};

/* Every firmware whose name begins with `prefix`, read now. */
void bsd_preload_firmware(const char *prefix)
{
    unsigned i;
    size_t n = strlen(prefix);
    char path[64];

    for (i = 0; i < nitems(g_fw); i++) {
        if (strncmp(g_fw[i].bsd, prefix, n) != 0 || g_fw[i].data
            || g_fw[i].later)
            continue;
        wk_sys_path(g_fw[i].file, path, sizeof path);
        if (wk_read_file(path, &g_fw[i].data, &g_fw[i].len) != 0) {
            printf("firmware %s: %s is not there\n", g_fw[i].bsd, path);
            continue;
        }
        printf("firmware %s: %u bytes from %s\n", g_fw[i].bsd,
               g_fw[i].len, path);
    }
}

int loadfirmware(const char *name, u_char **buf, size_t *len)
{
    unsigned i;
    uint8_t *b;

    for (i = 0; i < nitems(g_fw); i++)
        if (strcmp(g_fw[i].bsd, name) == 0) {
            if (!g_fw[i].data && g_fw[i].later) {
                char path[64];

                wk_sys_path(g_fw[i].file, path, sizeof path);
                if (wk_read_file_later(path, &g_fw[i].data, &g_fw[i].len,
                                       120000) != 0) {
                    g_fw[i].data = NULL;
                    printf("firmware %s: %s is not there\n", name, path);
                    return ENOENT;
                }
                printf("firmware %s: %u bytes from %s\n", name,
                       g_fw[i].len, path);
            }
            if (!g_fw[i].data) {
                printf("firmware %s: was not read at boot\n", name);
                return ENOENT;
            }
            b = malloc(g_fw[i].len, M_DEVBUF, M_NOWAIT);
            if (!b) return ENOMEM;
            memcpy(b, g_fw[i].data, g_fw[i].len);
            *buf = b;
            *len = g_fw[i].len;
            return 0;
        }
    printf("firmware %s: no file is known for it\n", name);
    return ENOENT;
}

/* ---- DMA ------------------------------------------------------------ */

/*
 * Low memory at an alignment, with the pointer kalloc_low gave stored
 * just in front of the aligned one so that it can be freed. A ring the
 * card reads wants 256 or 4096-byte alignment; kalloc gives eight.
 *
 * **IT IS HANDED OUT THROUGH THE DIRECT MAP**, not the identity map
 * kalloc_low returns. The identity map is the kernel's address space
 * alone, and the card's interrupt walks its rings whatever CR3 holds -
 * including while a user process runs. So a pointer here is NOT its bus
 * address; wk_bus_addr is.
 */
/* How much of the low arena the stack holds, so a leak shows as a number
   rising in the ten-second report rather than as a program, much later,
   saying memory is short. */
static unsigned long g_low_live, g_low_bytes, g_mbufs_live;

/* **THE TWO WORDS BELOW A BLOCK ARE BOTH unsigned long.** size_t is
   32 bits in this kernel's types.h, so a size written as size_t[-2]
   landed on the low half of the pointer at [-1]: every free then handed
   kfree the block's SIZE, kfree refused it, and the block leaked - a
   megabyte every ten seconds on a busy channel, until Word said memory
   was short. */

static void *low_aligned(size_t size, size_t align)
{
    uint8_t *raw, *p;
    size_t whole;

    if (align < 16) align = 16;
    whole = size + align + 2 * sizeof(void *);
    raw = wk_alloc_low(whole);
    if (!raw) return NULL;
    p = (uint8_t *)(((unsigned long)raw + 2 * sizeof(void *) + align - 1)
                    & ~(unsigned long)(align - 1));
    p = wk_direct(p);
    ((void **)p)[-1] = raw;
    ((unsigned long *)p)[-2] = whole;
    __atomic_add_fetch(&g_low_live, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_low_bytes, whole, __ATOMIC_RELAXED);
    return p;
}

static void low_aligned_free(void *p)
{
    if (!p) return;
    __atomic_sub_fetch(&g_low_live, 1, __ATOMIC_RELAXED);
    __atomic_sub_fetch(&g_low_bytes, ((unsigned long *)p)[-2], __ATOMIC_RELAXED);
    wk_free(((void **)p)[-1]);
}

void bsd_mem_counts(unsigned long *blocks, unsigned long *bytes,
                    unsigned long *mbufs)
{
    *blocks = g_low_live;
    *bytes = g_low_bytes;
    *mbufs = g_mbufs_live;
}

int bus_dmamap_create(bus_dma_tag_t t, bus_size_t size, int nsegs,
                      bus_size_t maxsegsz, bus_size_t boundary, int flags,
                      bus_dmamap_t *mp)
{
    bus_dmamap_t m = malloc(sizeof *m, M_DEVBUF, M_NOWAIT | M_ZERO);

    if (!m) return ENOMEM;
    m->dm_maxsize = size;
    *mp = m;
    return 0;
}

void bus_dmamap_destroy(bus_dma_tag_t t, bus_dmamap_t m) { free(m, M_DEVBUF, 0); }

int bus_dmamap_load(bus_dma_tag_t t, bus_dmamap_t m, void *buf,
                    bus_size_t len, void *proc, int flags)
{
    uint64_t bus = wk_bus_addr(buf);

    if (bus == ~0ull) {
        printf("dma: a buffer at %p is not one a card can reach\n", buf);
        return EINVAL;
    }
    m->dm_segs[0].ds_addr = (bus_addr_t)bus;
    m->dm_segs[0].ds_len = len;
    m->dm_segs[0].ds_va = buf;
    m->dm_nsegs = 1;
    m->dm_mapsize = len;
    return 0;
}

int bus_dmamap_load_mbuf(bus_dma_tag_t t, bus_dmamap_t m, struct mbuf *mb,
                         int flags)
{
    bus_size_t len = mb->m_pkthdr.len ? mb->m_pkthdr.len : mb->m_len;

    if (mb->m_next) return EFBIG;     /* the driver defrags and tries again */
    /* An empty mbuf maps to NO segments, which is what OpenBSD's loader
       gives: it walks the chain and skips anything of length zero. A
       header-only frame reaches here empty, because iwn copies the 802.11
       header into its command and trims it off - and a transmit buffer of
       length zero in a TFD stops Intel's DMA on that queue. Every frame
       behind it then waits for ever: on the ProBook a bodiless data frame
       held up the DHCP request queued after it. */
    if (len == 0) {
        m->dm_nsegs = 0;
        m->dm_mapsize = 0;
        return 0;
    }
    return bus_dmamap_load(t, m, mb->m_data, len, NULL, flags);
}

int bus_dmamap_load_raw(bus_dma_tag_t t, bus_dmamap_t m,
                        bus_dma_segment_t *segs, int nsegs, bus_size_t size,
                        int flags)
{
    m->dm_segs[0] = segs[0];
    m->dm_segs[0].ds_len = size;
    m->dm_nsegs = 1;
    m->dm_mapsize = size;
    return 0;
}

void bus_dmamap_unload(bus_dma_tag_t t, bus_dmamap_t m)
{
    m->dm_nsegs = 0;
    m->dm_mapsize = 0;
}

int bus_dmamem_alloc(bus_dma_tag_t t, bus_size_t size, bus_size_t align,
                     bus_size_t boundary, bus_dma_segment_t *segs,
                     int nsegs, int *rsegs, int flags)
{
    void *p = low_aligned(size, align);

    if (!p) return ENOMEM;
    if (flags & BUS_DMA_ZERO) memset(p, 0, size);
    segs[0].ds_addr = (bus_addr_t)wk_bus_addr(p);
    segs[0].ds_len = size;
    segs[0].ds_va = p;
    *rsegs = 1;
    return 0;
}

void bus_dmamem_free(bus_dma_tag_t t, bus_dma_segment_t *segs, int nsegs)
{
    low_aligned_free(segs[0].ds_va);
}

int bus_dmamem_map(bus_dma_tag_t t, bus_dma_segment_t *segs, int nsegs,
                   size_t size, caddr_t *kvap, int flags)
{
    *kvap = (caddr_t)segs[0].ds_va;
    return 0;
}

void bus_dmamem_unmap(bus_dma_tag_t t, caddr_t kva, size_t size) { }
void bus_space_unmap(bus_space_tag_t t, bus_space_handle_t h, bus_size_t s) { }

/* ---- mbufs ---------------------------------------------------------- */

static struct mbuf *mbuf_new(unsigned size, int pkthdr)
{
    struct mbuf *m = wk_alloc(sizeof *m);

    if (!m) return NULL;
    memset(m, 0, sizeof *m);
    m->m_buf = low_aligned(size, size >= 4096 ? 4096 : 256);
    if (!m->m_buf) { wk_free(m); return NULL; }
    m->m_size = size;
    m->m_ext.ext_size = size;
    m->m_data = (caddr_t)m->m_buf;
    m->m_type = MT_DATA;
    if (pkthdr) m->m_flags |= M_PKTHDR;
    __atomic_add_fetch(&g_mbufs_live, 1, __ATOMIC_RELAXED);
    return m;
}

struct mbuf *m_get(int how, int type)    { return mbuf_new(MLEN, 0); }
struct mbuf *m_gethdr(int how, int type) { return mbuf_new(MHLEN, 1); }

struct mbuf *m_clget(struct mbuf *m, int how, unsigned size)
{
    uint8_t *b;

    if (!m) {
        m = mbuf_new(size, 1);
        if (m) m->m_flags |= M_EXT;
        return m;
    }
    b = low_aligned(size, size >= 4096 ? 4096 : 256);
    if (!b) return NULL;
    low_aligned_free(m->m_buf);
    m->m_buf = b;
    m->m_size = size;
    m->m_ext.ext_size = size;
    m->m_data = (caddr_t)b;
    m->m_flags |= M_EXT;
    return m;
}

void m_align(struct mbuf *m, int len)
{
    int adj = (int)m->m_size - len;

    if (adj > 0) m->m_data = (caddr_t)m->m_buf + (adj & ~(int)(sizeof(long) - 1));
}

struct mbuf *m_free(struct mbuf *m)
{
    struct mbuf *n;

    if (!m) return NULL;
    n = m->m_next;
    low_aligned_free(m->m_buf);
    wk_free(m);
    __atomic_sub_fetch(&g_mbufs_live, 1, __ATOMIC_RELAXED);
    return n;
}

void m_freem(struct mbuf *m)
{
    while (m) m = m_free(m);
}

int m_length(struct mbuf *m)
{
    int n = 0;

    for (; m; m = m->m_next) n += m->m_len;
    return n;
}

void m_adj(struct mbuf *mp, int req)
{
    struct mbuf *m;
    int len = req;

    if (!mp) return;
    if (len >= 0) {
        for (m = mp; m && len > 0; m = m->m_next) {
            int take = len < m->m_len ? len : m->m_len;

            m->m_len -= take;
            m->m_data += take;
            len -= take;
        }
        if (mp->m_flags & M_PKTHDR) mp->m_pkthdr.len -= req - len;
    } else {
        int total = m_length(mp), keep = total + len;

        if (keep < 0) keep = 0;
        for (m = mp; m; m = m->m_next) {
            if (m->m_len >= keep) {
                m->m_len = keep;
                for (m = m->m_next; m; m = m->m_next) m->m_len = 0;
                break;
            }
            keep -= m->m_len;
        }
        if (mp->m_flags & M_PKTHDR) mp->m_pkthdr.len = total + len < 0 ? 0 : total + len;
    }
}

void m_copydata(struct mbuf *m, int off, int len, void *cp)
{
    uint8_t *d = cp;

    while (m && off >= m->m_len) { off -= m->m_len; m = m->m_next; }
    while (m && len > 0) {
        int c = m->m_len - off < len ? m->m_len - off : len;

        memcpy(d, m->m_data + off, c);
        d += c; len -= c; off = 0;
        m = m->m_next;
    }
}

int m_copyback(struct mbuf *m, int off, int len, const void *cp, int how)
{
    const uint8_t *s = cp;

    while (m && off >= m->m_len) { off -= m->m_len; m = m->m_next; }
    while (m && len > 0) {
        int c = m->m_len - off < len ? m->m_len - off : len;

        memcpy(m->m_data + off, s, c);
        s += c; len -= c; off = 0;
        m = m->m_next;
    }
    return len ? ENOBUFS : 0;
}

/* The whole chain made one buffer, in place in the first mbuf. */
int m_defrag(struct mbuf *m, int how)
{
    int total = m_length(m);
    uint8_t *b;
    struct mbuf *n;

    if (!m->m_next) return 0;
    b = low_aligned(total + 64, 256);
    if (!b) return ENOBUFS;
    m_copydata(m, 0, total, b);
    m_freem(m->m_next);
    m->m_next = NULL;
    low_aligned_free(m->m_buf);
    m->m_buf = b;
    m->m_size = total + 64;
    m->m_ext.ext_size = m->m_size;
    m->m_data = (caddr_t)b;
    m->m_len = total;
    m->m_flags |= M_EXT;
    if (m->m_flags & M_PKTHDR) m->m_pkthdr.len = total;
    (void)n;
    return 0;
}

struct mbuf *m_pullup(struct mbuf *m, int len)
{
    if (m->m_len >= len) return m;
    if (m_length(m) < len || m_defrag(m, M_DONTWAIT)) { m_freem(m); return NULL; }
    return m;
}

struct mbuf *m_prepend(struct mbuf *m, int len, int how)
{
    if (M_LEADINGSPACE(m) >= len) {
        m->m_data -= len;
        m->m_len += len;
        if (m->m_flags & M_PKTHDR) m->m_pkthdr.len += len;
        return m;
    } else {
        int total = m_length(m);
        uint8_t *b = low_aligned(total + len + 64, 256);

        if (!b) { m_freem(m); return NULL; }
        m_copydata(m, 0, total, b + 64 + len);
        if (m->m_next) { m_freem(m->m_next); m->m_next = NULL; }
        low_aligned_free(m->m_buf);
        m->m_buf = b;
        m->m_size = total + len + 64;
        m->m_ext.ext_size = m->m_size;
        m->m_data = (caddr_t)b + 64;
        m->m_len = total + len;
        m->m_flags |= M_EXT;
        if (m->m_flags & M_PKTHDR) m->m_pkthdr.len = total + len;
        return m;
    }
}

int m_dup_pkthdr(struct mbuf *to, struct mbuf *from, int how)
{
    to->m_pkthdr = from->m_pkthdr;
    to->m_flags = (to->m_flags & M_EXT) | (from->m_flags & ~M_EXT) | M_PKTHDR;
    return 0;
}

struct mbuf *m_dup_pkt(struct mbuf *m, unsigned adj, int how)
{
    int total = m_length(m);
    struct mbuf *n = mbuf_new(total + adj + 64, 1);

    if (!n) return NULL;
    m_dup_pkthdr(n, m, how);
    n->m_data += adj;
    m_copydata(m, 0, total, n->m_data);
    n->m_len = total;
    n->m_pkthdr.len = total;
    return n;
}

/*
 * A copy of part of a packet. BSD shares the clusters read-only; ours are
 * never shared, so this copies - which iwm, the one caller, cannot tell
 * apart: it takes the whole of an A-MSDU this way and trims a subframe
 * out of each copy. The leading room is kept, and the header too when
 * the copy starts at the front.
 */
struct mbuf *m_copym(struct mbuf *m, int off, int len, int how)
{
    int total = m_length(m);
    int lead = (m->m_flags & M_EXT) ? (int)(m->m_data - (caddr_t)m->m_buf) : 0;
    struct mbuf *n;

    if (off < 0 || off > total) return NULL;
    if (len == M_COPYALL || off + len > total) len = total - off;
    if (lead < 0 || lead > 256) lead = 0;
    n = mbuf_new(lead + len + 64, off == 0 && (m->m_flags & M_PKTHDR));
    if (!n) return NULL;
    if (off == 0 && (m->m_flags & M_PKTHDR)) m_dup_pkthdr(n, m, how);
    n->m_data += lead;
    m_copydata(m, off, len, n->m_data);
    n->m_len = len;
    if (n->m_flags & M_PKTHDR) n->m_pkthdr.len = len;
    return n;
}

void m_cat(struct mbuf *m, struct mbuf *n)
{
    while (m->m_next) m = m->m_next;
    m->m_next = n;
}

struct mbuf *m_split(struct mbuf *m, int len, int how)
{
    int total = m_length(m);
    struct mbuf *n;

    if (len > total) return NULL;
    if (m_defrag(m, how)) return NULL;
    n = mbuf_new(total - len + 64, 1);
    if (!n) return NULL;
    m_dup_pkthdr(n, m, how);
    memcpy(n->m_data, m->m_data + len, total - len);
    n->m_len = n->m_pkthdr.len = total - len;
    m->m_len = len;
    if (m->m_flags & M_PKTHDR) m->m_pkthdr.len = len;
    return n;
}

struct mbuf *m_getptr(struct mbuf *m, int loc, int *off)
{
    while (m && loc >= m->m_len) { loc -= m->m_len; m = m->m_next; }
    if (m) *off = loc;
    return m;
}

struct mbuf *m_makespace(struct mbuf *m, int skip, int hlen, int *off)
{
    /* Contiguous here, so the room is made by moving the tail. */
    if (m_defrag(m, M_DONTWAIT)) return NULL;
    if (M_TRAILINGSPACE(m) < hlen) {
        uint8_t *b = low_aligned(m->m_len + hlen + 64, 256);

        if (!b) return NULL;
        memcpy(b, m->m_data, m->m_len);
        low_aligned_free(m->m_buf);
        m->m_buf = b;
        m->m_data = (caddr_t)b;
        m->m_size = m->m_len + hlen + 64;
        m->m_ext.ext_size = m->m_size;
    }
    memmove(m->m_data + skip + hlen, m->m_data + skip, m->m_len - skip);
    m->m_len += hlen;
    if (m->m_flags & M_PKTHDR) m->m_pkthdr.len += hlen;
    *off = skip;
    return m;
}

/* ---- packet lists and queues --------------------------------------- */

void ml_init(struct mbuf_list *ml) { ml->ml_head = ml->ml_tail = NULL; ml->ml_len = 0; }

void ml_enqueue(struct mbuf_list *ml, struct mbuf *m)
{
    m->m_nextpkt = NULL;
    if (ml->ml_tail) ml->ml_tail->m_nextpkt = m;
    else ml->ml_head = m;
    ml->ml_tail = m;
    ml->ml_len++;
}

struct mbuf *ml_dequeue(struct mbuf_list *ml)
{
    struct mbuf *m = ml->ml_head;

    if (m) {
        ml->ml_head = m->m_nextpkt;
        if (!ml->ml_head) ml->ml_tail = NULL;
        m->m_nextpkt = NULL;
        ml->ml_len--;
    }
    return m;
}

unsigned ml_purge(struct mbuf_list *ml)
{
    struct mbuf *m;
    unsigned n = 0;

    while ((m = ml_dequeue(ml)) != NULL) { m_freem(m); n++; }
    return n;
}

void mq_init(struct mbuf_queue *mq, unsigned maxlen, int ipl)
{
    ml_init(&mq->mq_list);
    mq->mq_maxlen = maxlen;
    mq->mq_drops = 0;
}

int mq_enqueue(struct mbuf_queue *mq, struct mbuf *m)
{
    uint64_t fl = wk_irq_save();

    if (mq->mq_list.ml_len >= mq->mq_maxlen) {
        mq->mq_drops++;
        wk_irq_restore(fl);
        m_freem(m);
        return ENOBUFS;
    }
    ml_enqueue(&mq->mq_list, m);
    wk_irq_restore(fl);
    return 0;
}

struct mbuf *mq_dequeue(struct mbuf_queue *mq)
{
    uint64_t fl = wk_irq_save();
    struct mbuf *m = ml_dequeue(&mq->mq_list);

    wk_irq_restore(fl);
    return m;
}

unsigned mq_purge(struct mbuf_queue *mq)
{
    struct mbuf_list ml;
    uint64_t fl = wk_irq_save();

    ml = mq->mq_list;
    ml_init(&mq->mq_list);
    wk_irq_restore(fl);
    return ml_purge(&ml);
}

void mq_delist(struct mbuf_queue *mq, struct mbuf_list *ml)
{
    uint64_t fl = wk_irq_save();

    *ml = mq->mq_list;
    ml_init(&mq->mq_list);
    wk_irq_restore(fl);
}

void ifq_init_maxlen(struct ifqueue *q, unsigned maxlen)
{
    ml_init(&q->ifq_list);
    q->ifq_maxlen = maxlen;
}

int ifq_enqueue(struct ifqueue *q, struct mbuf *m)
{
    uint64_t fl = wk_irq_save();

    if (q->ifq_maxlen && q->ifq_list.ml_len >= q->ifq_maxlen) {
        q->ifq_qdrops++;
        wk_irq_restore(fl);
        m_freem(m);
        return ENOBUFS;
    }
    ml_enqueue(&q->ifq_list, m);
    wk_irq_restore(fl);
    return 0;
}

struct mbuf *ifq_dequeue(struct ifqueue *q)
{
    uint64_t fl = wk_irq_save();
    struct mbuf *m = ml_dequeue(&q->ifq_list);

    wk_irq_restore(fl);
    return m;
}

void ifq_purge(struct ifqueue *q)
{
    struct mbuf *m;

    while ((m = ifq_dequeue(q)) != NULL) m_freem(m);
}

/* ---- ifnet ---------------------------------------------------------- */

/*
 * Two interfaces at most: the Wi-Fi card's, and since December 2026 a
 * wired card's, em(4). Which one an attach makes is said by wired.c
 * around its call, because nothing in the driver says it.
 */
static struct ifnet *g_ifp;
static struct ifnet *g_wired_ifp;
int bsd_attaching_wired;

void if_attach(struct ifnet *ifp)
{
    if (!ifp->if_snd.ifq_maxlen) ifq_init_maxlen(&ifp->if_snd, IFQ_MAXLEN);
    ifp->if_snd.ifq_if = ifp;
    ifp->if_rcv.ifiq_if = ifp;
    if (bsd_attaching_wired) g_wired_ifp = ifp;
    else g_ifp = ifp;
}
/* The interface the driver attached, which is how wifi.c finds a
   driver's ieee80211com without knowing the layout of its softc. */
struct ifnet *bsd_attached_ifp(void) { return g_ifp; }
struct ifnet *bsd_wired_ifp(void) { return g_wired_ifp; }

void if_attachhead(struct ifnet *ifp) { if_attach(ifp); }
void if_detach(struct ifnet *ifp)
{
    if (ifp == g_ifp) g_ifp = NULL;
    if (ifp == g_wired_ifp) g_wired_ifp = NULL;
}
void if_deactivate(struct ifnet *ifp) { }
void if_addgroup(struct ifnet *ifp, const char *g) { }
void if_counters_alloc(struct ifnet *ifp) { }

void if_start(struct ifnet *ifp)
{
    int s = splnet();

    if (ifp->if_qstart) ifp->if_qstart(&ifp->if_snd);
    else if (ifp->if_start) ifp->if_start(ifp);
    splx(s);
}

int if_enqueue(struct ifnet *ifp, struct mbuf *m)
{
    int e = ifq_enqueue(&ifp->if_snd, m);

    if (!e) if_start(ifp);
    return e;
}

/* What net80211 delivers is Ethernet frames: each goes to net.c. */
void if_input(struct ifnet *ifp, struct mbuf_list *ml)
{
    struct mbuf *m;

    while ((m = ml_dequeue(ml)) != NULL) {
        if (m->m_next && m_defrag(m, M_DONTWAIT)) { m_freem(m); continue; }
        ifp->if_ipackets++;
        wk_net_rx((const uint8_t *)m->m_data, (uint32_t)m->m_len);
        m_freem(m);
    }
}

/* em(4)'s receive path: the same, through the receive queue. Nought
   says the frames were taken and the ring is not livelocked. */
int ifiq_input(struct ifiqueue *q, struct mbuf_list *ml)
{
    if_input(q->ifiq_if, ml);
    return 0;
}

/*
 * A receive ring's accounting, if_rxr_get handing out up to the high
 * water mark - see net/if.h, where the adjusting OpenBSD does is
 * explained as left out.
 */
void if_rxr_init(struct if_rxring *r, unsigned lwm, unsigned hwm)
{
    r->rxr_alive = 0;
    r->rxr_lwm = lwm;
    r->rxr_hwm = hwm;
    r->rxr_cwm = hwm;
}

unsigned if_rxr_get(struct if_rxring *r, unsigned max)
{
    unsigned room = r->rxr_cwm > r->rxr_alive ? r->rxr_cwm - r->rxr_alive : 0;

    if (max > room) max = room;
    r->rxr_alive += max;
    return max;
}

int if_rxr_ioctl(struct if_rxrinfo *i, const char *n, unsigned size,
                 struct if_rxring *r)
{
    return ENOTTY;
}

/* Waiting for a handler running on another processor: there is none. */
void intr_barrier(void *cookie) { }

/*
 * The headers of an outgoing frame, for a card that offloads checksums
 * or segmentation. net.c computes its own checksums and asks for
 * neither, so em(4) reaches this only for a frame carrying an offload
 * flag, which none does - but the answer is the honest one regardless:
 * Ethernet, then IPv4 or IPv6, then TCP or UDP, in the first buffer.
 */
void ether_extract_headers(struct mbuf *m, struct ether_extracted *ext)
{
    uint8_t *p = (uint8_t *)m->m_data;
    unsigned len = (unsigned)m->m_len, off = ETHER_HDR_LEN, proto = 0;

    memset(ext, 0, sizeof *ext);
    if (len < ETHER_HDR_LEN) return;
    ext->eh = (struct ether_header *)p;
    if (((p[12] << 8) | p[13]) == ETHERTYPE_IP && len >= off + 20) {
        ext->ip4 = (struct ip *)(p + off);
        ext->iphlen = (unsigned)(p[off] & 0x0f) * 4;
        proto = p[off + 9];
        ext->paylen = (unsigned)((p[off + 2] << 8) | p[off + 3]);
        ext->paylen = ext->paylen > ext->iphlen ? ext->paylen - ext->iphlen : 0;
    } else if (((p[12] << 8) | p[13]) == ETHERTYPE_IPV6 && len >= off + 40) {
        ext->ip6 = (struct ip6_hdr *)(p + off);
        ext->iphlen = 40;
        proto = p[off + 6];
        ext->paylen = (unsigned)((p[off + 4] << 8) | p[off + 5]);
    } else
        return;
    off += ext->iphlen;
    if (proto == 6 && len >= off + 20) {
        ext->tcp = (struct tcphdr *)(p + off);
        ext->tcphlen = (unsigned)(p[off + 12] >> 4) * 4;
        ext->paylen = ext->paylen > ext->tcphlen ? ext->paylen - ext->tcphlen : 0;
    } else if (proto == 17 && len >= off + 8)
        ext->udp = (struct udphdr *)(p + off);
}

/* Segmentation offload's pseudo-header checksum, which em(4) writes
   into a frame it is about to segment. Nothing here asks a card to
   segment - ph_mss is always nought, which em tests first - so this is
   never reached. */
void ether_tso_cksum(struct ether_extracted *ext, int csum)
{
    (void)ext; (void)csum;
}

void ether_input(struct ifnet *ifp, struct mbuf *m)
{
    struct mbuf_list ml = MBUF_LIST_INITIALIZER();

    ml_enqueue(&ml, m);
    if_input(ifp, &ml);
}

int ether_output(struct ifnet *ifp, struct mbuf *m, struct sockaddr *dst,
                 struct rtentry *rt)
{
    m_freem(m);
    return EOPNOTSUPP;
}

/* A frame net.c wants sent: an Ethernet frame, queued for the driver. */
static int ifp_transmit(struct ifnet *ifp, const uint8_t *frame,
                        uint32_t len)
{
    struct mbuf *m;

    if (!ifp || len < ETHER_HDR_LEN || len > MCLBYTES - 64) return -1;
    if (!(ifp->if_flags & IFF_RUNNING) ||
        !LINK_STATE_IS_UP(ifp->if_link_state) ||
        ifp->if_link_state == LINK_STATE_UNKNOWN) {
        static unsigned refused;

        if (refused++ < 4)
            printf("%s: out frame refused: the link is not up\n",
                   ifp->if_xname);
        return -1;
    }
    m = m_clget(NULL, M_DONTWAIT, MCLBYTES);
    if (!m) return -1;
    m->m_data += 64;          /* room for the 802.11 header in front */
    memcpy(m->m_data, frame, len);
    m->m_len = m->m_pkthdr.len = (int)len;
    if (if_enqueue(ifp, m)) return -1;
    ifp->if_opackets++;          /* neither iwn nor em counts these */
    return 0;
}

static int wifi_transmit(const uint8_t *frame, uint32_t len)
{
    return ifp_transmit(g_ifp, frame, len);
}

static int wired_transmit(const uint8_t *frame, uint32_t len)
{
    return ifp_transmit(g_wired_ifp, frame, len);
}

/*
 * THE INTERFACE'S LINK-LEVEL ADDRESS, which OpenBSD's if_attach builds and
 * this glue had left NULL. iwn_init reloads ic_myaddr from it every time
 * the card comes up - `IEEE80211_ADDR_COPY(ic->ic_myaddr,
 * LLADDR(ifp->if_sadl))` - so through a NULL pointer it read the six bytes
 * at linear address 8, which under a BIOS boot are the real-mode vector
 * table: 00:f0:f1:2e:00:f0. The ProBook then authenticated, associated
 * and did the handshake as that address, while every data frame from the
 * network stack carried its real one - so the router deauthenticated a
 * station it had never seen, and the card acknowledged nothing addressed
 * to its real MAC and heard no acknowledgement sent to it. iwm never
 * reloads the address, which is why only the iwn card was affected.
 */
static struct sockaddr_dl g_sadl[2];

static void sadl_set(struct ifnet *ifp, const uint8_t *lladdr)
{
    struct sockaddr_dl *s = &g_sadl[ifp == g_wired_ifp];

    s->sdl_len = sizeof *s;
    s->sdl_family = 18;                 /* AF_LINK */
    s->sdl_type = 6;                    /* IFT_ETHER */
    s->sdl_nlen = 0;
    s->sdl_alen = ETHER_ADDR_LEN;
    memcpy(s->sdl_data, lladdr, ETHER_ADDR_LEN);
    ifp->if_sadl = s;
}

void ether_ifattach(struct ifnet *ifp)
{
    struct arpcom *ac = (struct arpcom *)ifp;

    if_attach(ifp);
    sadl_set(ifp, ac->ac_enaddr);
    if (ifp == g_wired_ifp)
        wk_net_attach_wired(ifp->if_xname, ac->ac_enaddr, wired_transmit);
    else
        wk_net_attach(ifp->if_xname, ac->ac_enaddr, wifi_transmit);
}

/*
 * iwm attaches its interface before it has read its address out of the
 * card's NVM, and sets it here afterwards - so the network layer, which
 * filters received frames on it, has to hear about the change.
 */
int if_setlladdr(struct ifnet *ifp, const uint8_t *lladdr)
{
    struct arpcom *ac = (struct arpcom *)ifp;

    memcpy(ac->ac_enaddr, lladdr, ETHER_ADDR_LEN);
    sadl_set(ifp, lladdr);
    wk_net_set_mac(lladdr);
    return 0;
}

void ether_ifdetach(struct ifnet *ifp) { }
int  ether_addmulti(struct ifreq *ifr, struct arpcom *ac) { return 0; }
int  ether_delmulti(struct ifreq *ifr, struct arpcom *ac) { return 0; }
int  ether_ioctl(struct ifnet *ifp, struct arpcom *ac, u_long cmd, caddr_t d)
{
    return ENOTTY;
}

static int g_link_pending = -1, g_wired_link_pending = -1;

void if_link_state_change(struct ifnet *ifp)
{
    int up = LINK_STATE_IS_UP(ifp->if_link_state) &&
             ifp->if_link_state != LINK_STATE_UNKNOWN;

    if (ifp == g_wired_ifp) g_wired_link_pending = up;
    else g_link_pending = up;
}

/* The wired card's half, from its own thread. */
void bsd_run_wired_link(void)
{
    int up;
    uint64_t fl = wk_irq_save();

    up = g_wired_link_pending;
    g_wired_link_pending = -1;
    wk_irq_restore(fl);
    if (up >= 0) wk_net_link_wired(up);
}

/* The thread's half of a link change: DHCP may block. */
void bsd_run_link(void)
{
    int up;
    uint64_t fl = wk_irq_save();

    up = g_link_pending;
    g_link_pending = -1;
    wk_irq_restore(fl);
    if (up >= 0) wk_net_link(up);
}

void rtm_80211info(struct ifnet *ifp, struct if_ieee80211_data *ifie)
{
    char ssid[33];
    unsigned n = ifie->ifie_nwid_len > 32 ? 32 : ifie->ifie_nwid_len;

    memcpy(ssid, ifie->ifie_nwid, n);
    ssid[n] = 0;
    printf("%s: joined \"%s\" at %s, channel %u\n", ifp->if_xname, ssid,
           ether_sprintf(ifie->ifie_addr), ifie->ifie_channel);
}

/* ---- ifmedia, which nothing here selects through ----------------- */

void ifmedia_init(struct ifmedia *ifm, uint64_t dontcare, ifm_change_cb_t ch,
                  ifm_stat_cb_t st)
{
    memset(ifm, 0, sizeof *ifm);
    TAILQ_INIT(&ifm->ifm_list);
    ifm->ifm_change_cb = ch;
    ifm->ifm_status_cb = st;
}
void ifmedia_add(struct ifmedia *ifm, uint64_t word, int data, void *aux) { }
void ifmedia_set(struct ifmedia *ifm, uint64_t word) { ifm->ifm_media = word; }
void ifmedia_delete_instance(struct ifmedia *ifm, uint64_t inst) { }
int  ifmedia_ioctl(struct ifnet *ifp, struct ifreq *ifr, struct ifmedia *ifm,
                   u_long cmd)
{
    return ENOTTY;
}
int  ifmedia_match(struct ifmedia *ifm, uint64_t t, uint64_t m) { return 0; }
uint64_t ifmedia_baudrate(uint64_t m) { return 0; }

/* ---- PCI ------------------------------------------------------------ */

pcireg_t pci_conf_read(pci_chipset_tag_t pc, pcitag_t tag, int reg)
{
    return wk_pci_read32(tag, reg);
}

void pci_conf_write(pci_chipset_tag_t pc, pcitag_t tag, int reg, pcireg_t v)
{
    wk_pci_write32(tag, reg, v);
}

int pci_get_capability(pci_chipset_tag_t pc, pcitag_t tag, int cap,
                       int *offset, pcireg_t *value)
{
    uint8_t off = wk_pci_find_cap(tag, cap);

    if (!off) return 0;
    if (offset) *offset = off;
    if (value) *value = wk_pci_read32(tag, off);
    return 1;
}

pcireg_t pci_mapreg_type(pci_chipset_tag_t pc, pcitag_t tag, int reg)
{
    pcireg_t v = wk_pci_read32(tag, reg);

    if (v & 1) return PCI_MAPREG_TYPE_IO;
    return PCI_MAPREG_TYPE_MEM | (v & PCI_MAPREG_MEM_TYPE_64BIT);
}

/*
 * How large a memory BAR is: all ones written, the low bits that stay
 * nought are the size, and the old value put back - with memory decoding
 * off meanwhile, so that nothing answers at the half-written address.
 * The Wi-Fi cards' registers fitted the 8 KB this mapped before; an
 * em(4) card's are 128 KB, with the flash of the newer ones at 0xe000.
 */
static bus_size_t bar_size(pcitag_t tag, int reg)
{
    uint32_t cmd = wk_pci_read32(tag, 0x04), old = wk_pci_read32(tag, reg);
    uint32_t v;

    wk_pci_write32(tag, 0x04, cmd & ~0x2u);
    wk_pci_write32(tag, reg, 0xffffffffu);
    v = wk_pci_read32(tag, reg) & ~0xfu;
    wk_pci_write32(tag, reg, old);
    wk_pci_write32(tag, 0x04, cmd);
    if (!v) return 0x2000;
    v = ~v + 1;
    return v < 0x2000 ? 0x2000 : v;
}

int pci_mapreg_map(struct pci_attach_args *pa, int reg, pcireg_t type,
                   int flags, bus_space_tag_t *tagp,
                   bus_space_handle_t *handlep, bus_addr_t *basep,
                   bus_size_t *sizep, bus_size_t maxsize)
{
    int idx = (reg - PCI_MAPREG_START) / 4;
    uint64_t phys = wk_pci_bar(pa->pa_tag, idx);
    volatile uint8_t *va;
    bus_size_t size;

    if (!phys) {
        printf("pci: BAR%d is empty\n", idx);
        return EINVAL;
    }
    if (wk_pci_bar_is_io(pa->pa_tag, idx)) {
        /* Ports: the handle is the first port, and nothing is mapped. */
        wk_pci_enable(pa->pa_tag);
        if (tagp) *tagp = BUS_SPACE_IO;
        if (handlep) *handlep = (bus_space_handle_t)(uintptr_t)phys;
        if (basep) *basep = phys;
        if (sizep) *sizep = 0x20;
        printf("pci: BAR%d at port 0x%llx\n", idx, (unsigned long long)phys);
        return 0;
    }
    size = bar_size(pa->pa_tag, reg);
    wk_pci_enable(pa->pa_tag);
    va = wk_mmio(phys, size);
    if (!va) return EINVAL;
    if (tagp) *tagp = 0;
    if (handlep) *handlep = va;
    if (basep) *basep = phys;
    if (sizep) *sizep = size;
    printf("pci: BAR%d at 0x%llx\n", idx, (unsigned long long)phys);
    return 0;
}

int pci_intr_map_msi(struct pci_attach_args *pa, pci_intr_handle_t *ih) { return 1; }

/*
 * MSI-X, December 2026 (the kernel's msi.c), for a wired card only - a
 * Wi-Fi driver is never offered it and keeps its line and the poll. igc
 * has no other kind of interrupt. A refusal sends a driver that has a
 * fallback to pci_intr_map, which is what every card did until now.
 */
int pci_intr_map_msix(struct pci_attach_args *pa, int v, pci_intr_handle_t *ih)
{
    if (!bsd_attaching_wired || v < 0 || v >= wk_msix_count(pa->pa_tag))
        return 1;
    ih->ih_irq = -1;
    ih->ih_msix = v;
    ih->ih_tag = pa->pa_tag;
    return 0;
}

int pci_intr_msix_count(struct pci_attach_args *pa)
{
    return bsd_attaching_wired ? wk_msix_count(pa->pa_tag) : 0;
}

/*
 * A line the firmware never programmed reads 0 or 255, which UEFI firmware
 * with no legacy support routinely leaves. That is not a reason to refuse
 * the card any more: bsd_poll_intr runs its handler anyway, so the card
 * attaches with no line and works on the poll alone, and the log says so.
 */
int pci_intr_map(struct pci_attach_args *pa, pci_intr_handle_t *ih)
{
    ih->ih_msix = -1;
    ih->ih_tag = pa->pa_tag;
    ih->ih_irq = wk_pci_irq(pa->pa_tag);
    if (ih->ih_irq <= 0 || ih->ih_irq > 15) {
        printf("no interrupt line (%d), polling only\n", ih->ih_irq);
        ih->ih_irq = -1;
    }
    return 0;
}

const char *pci_intr_string(pci_chipset_tag_t pc, pci_intr_handle_t ih)
{
    static char buf[16];

    if (ih.ih_msix >= 0) snprintf(buf, sizeof buf, "msix %d", ih.ih_msix);
    else snprintf(buf, sizeof buf, "irq %d", ih.ih_irq);
    return buf;
}

static int (*g_intr_fn)(void *);
static void *g_intr_arg;

/* Interrupts the line delivered that the card said were its own, and
   ones the poll below found instead - reported, because which route a
   machine's card works by is a fact about that machine. */
unsigned long g_intr_real, g_intr_polled;
int g_intr_irq = -1;

static void wifi_intr_trampoline(void)
{
    if (g_intr_fn && g_intr_fn(g_intr_arg)) g_intr_real++;
}

/*
 * **THE HANDLER IS ALSO POLLED**, from the stack's thread and from every
 * tsleep. The EliteBook puts its card on IRQ 11 beside the USB
 * controller and HD Audio, with the line programmed edge-triggered: an
 * interrupt raised while another device holds the line up makes no new
 * edge and is never delivered, and a firmware load waiting for "alive"
 * waits out its timeout. HD Audio met the same and refills from the
 * timer. A driver's handler reads its own status register first, so a
 * call with nothing pending does nothing; masking interrupts around it
 * keeps it from ever running beside the real one.
 */
void bsd_poll_intr(void)
{
    uint64_t fl = wk_irq_save();

    if (g_intr_fn && g_intr_fn(g_intr_arg)) g_intr_polled++;
    wk_irq_restore(fl);
}

/*
 * The wired card's handlers, kept and polled the same way - a table
 * since December 2026, because igc(4) has one per queue and one for the
 * link, each on an MSI-X entry of its own. Slot 0 is the line's.
 */
#define WIRED_INTRS 4
static struct { int (*fn)(void *); void *arg; } g_wired[WIRED_INTRS];
unsigned long g_wired_intr_real, g_wired_intr_polled;
int g_wired_intr_irq = -1;

static void wired_intr_trampoline(void)
{
    if (g_wired[0].fn && g_wired[0].fn(g_wired[0].arg))
        g_wired_intr_real++;
}

/* From msi.c's dispatch: the slot is the argument. */
static void wired_msix_trampoline(void *slot)
{
    int i = (int)(unsigned long)slot;

    if (g_wired[i].fn && g_wired[i].fn(g_wired[i].arg))
        g_wired_intr_real++;
}

void bsd_poll_wired_intr(void)
{
    uint64_t fl = wk_irq_save();
    int i;

    for (i = 0; i < WIRED_INTRS; i++)
        if (g_wired[i].fn && g_wired[i].fn(g_wired[i].arg))
            g_wired_intr_polled++;
    wk_irq_restore(fl);
}

void *pci_intr_establish(pci_chipset_tag_t pc, pci_intr_handle_t ih,
                         int level, int (*fn)(void *), void *arg,
                         const char *name)
{
    if (bsd_attaching_wired && ih.ih_msix >= 0) {
        int i;

        for (i = 1; i < WIRED_INTRS && g_wired[i].fn; i++) ;
        if (i == WIRED_INTRS) return NULL;
        if (wk_msix_setup(ih.ih_tag, ih.ih_msix, wired_msix_trampoline,
                          (void *)(unsigned long)i) != 0)
            return NULL;
        g_wired[i].fn = fn;
        g_wired[i].arg = arg;
        return (void *)(unsigned long)(16 + i);
    }
    if (bsd_attaching_wired) {
        g_wired[0].fn = fn;
        g_wired[0].arg = arg;
        g_wired_intr_irq = ih.ih_irq;
        if (ih.ih_irq >= 0) wk_irq_install(ih.ih_irq, wired_intr_trampoline);
        return (void *)2;
    }
    g_intr_fn = fn;
    g_intr_arg = arg;
    g_intr_irq = ih.ih_irq;
    if (ih.ih_irq >= 0) wk_irq_install(ih.ih_irq, wifi_intr_trampoline);
    return (void *)1;
}

void *pci_intr_establish_cpu(pci_chipset_tag_t pc, pci_intr_handle_t ih,
                             int level, struct cpu_info *ci,
                             int (*fn)(void *), void *arg, const char *name)
{
    (void)ci;                           /* every message to the first */
    return pci_intr_establish(pc, ih, level, fn, arg, name);
}

void pci_intr_disestablish(pci_chipset_tag_t pc, void *cookie)
{
    unsigned long c = (unsigned long)cookie;

    if (c == 2) g_wired[0].fn = NULL;
    else if (c >= 16 && c < 16 + WIRED_INTRS) g_wired[c - 16].fn = NULL;
    else g_intr_fn = NULL;
}

int pci_matchbyid(struct pci_attach_args *pa, const struct pci_matchid *ids,
                  int n)
{
    int i;

    for (i = 0; i < n; i++)
        if (PCI_VENDOR(pa->pa_id) == ids[i].pm_vid &&
            PCI_PRODUCT(pa->pa_id) == ids[i].pm_pid)
            return 1;
    return 0;
}
