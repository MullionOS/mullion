/*
 * THE BSD KERNEL, AS MUCH OF IT AS OPENBSD'S net80211 AND ITS INTEL WI-FI
 * DRIVERS ASK FOR.
 *
 * The ported files are kept as close to OpenBSD's as possible, so that
 * a later fix upstream can be carried across by eye. This header is where
 * the difference between the two kernels is absorbed instead: every
 * <sys/...>, <net/...> and <machine/...> header in compat/ includes this
 * one and nothing else.
 *
 * What the pieces become here:
 *
 *   - an mbuf is one contiguous buffer in the LOW arena, so its data has
 *     a physical address a card can DMA to - kalloc_low memory is
 *     identity mapped, so the address IS the bus address;
 *   - splnet() masks interrupts, which is what it meant on a uniprocessor
 *     BSD: the driver's interrupt handler and its thread-side code
 *     exclude each other with it;
 *   - tsleep waits with interrupts on for a wakeup() or a deadline;
 *   - timeouts and tasks run on one kernel thread, wifi_thread, so that
 *     nothing of net80211 runs inside the timer interrupt;
 *   - loadfirmware reads C:\WIN311\SYSTEM\FIRMWARE.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_BSD_H
#define WIFI_BSD_H

#include "types.h"
#include "serial.h"

#define _KERNEL 1
#ifndef IEEE80211_STA_ONLY
#define IEEE80211_STA_ONLY 1
#endif
#define NBPFILTER 0
#define NVLAN     0
#define NBRIDGE   0

/* ---- types ------------------------------------------------------- */

typedef uint8_t   u_int8_t;
typedef uint16_t  u_int16_t;
typedef uint32_t  u_int32_t;
typedef uint64_t  u_int64_t;
typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;
typedef char          *caddr_t;
struct proc;
typedef long           ssize_t;
typedef long long      time_t;
typedef long           suseconds_t;
typedef long long      int64_t_bsd;
typedef unsigned long  vaddr_t;
typedef unsigned long  paddr_t;
typedef unsigned long  vsize_t;
typedef unsigned long  psize_t;
typedef unsigned long  uintptr_t;
typedef long           intptr_t;
typedef unsigned long  bus_addr_t;
typedef unsigned long  bus_size_t;
typedef int            pid_t;
typedef unsigned int   sa_family_t;
typedef unsigned int   socklen_t;
typedef uint32_t       in_addr_t;
typedef uint64_t       uint64_bsd_t;

#define __packed      __attribute__((__packed__))
#define __aligned(x)  __attribute__((__aligned__(x)))
#define __unused      __attribute__((__unused__))
/* em(4) says bool, which the BSD kernel has from its types.h. */
#ifndef __cplusplus
typedef _Bool bool;
#define true  1
#define false 0
#endif
#define __predict_true(x)  __builtin_expect(!!(x), 1)
#define __predict_false(x) __builtin_expect(!!(x), 0)
#define __KERNEL_RCSID(a, b)
#define __BEGIN_DECLS
#define __END_DECLS
#define __bounded(x)
#define __dead        __attribute__((__noreturn__))
#define __P(x)        x

#define nitems(a)   (sizeof(a) / sizeof((a)[0]))
#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define MIN(a, b)   ((a) < (b) ? (a) : (b))
#define MAX(a, b)   ((a) > (b) ? (a) : (b))
#define min(a, b)   ((a) < (b) ? (a) : (b))
#define max(a, b)   ((a) > (b) ? (a) : (b))
#define imin(a, b)  ((int)(a) < (int)(b) ? (int)(a) : (int)(b))
#define imax(a, b)  ((int)(a) > (int)(b) ? (int)(a) : (int)(b))
#define ulmin(a, b) ((u_long)(a) < (u_long)(b) ? (u_long)(a) : (u_long)(b))
#define offsetof(t, m) __builtin_offsetof(t, m)
#define CTASSERT(x)  _Static_assert(x, "CTASSERT")
#define KASSERT(x)   do { if (!(x)) wifi_assert(#x, __FILE__, __LINE__); } while (0)
#define KDASSERT(x)  do { } while (0)
#define NBBY 8
#define setbit(a, i)   ((a)[(i) / NBBY] |= 1 << ((i) % NBBY))
#define clrbit(a, i)   ((a)[(i) / NBBY] &= ~(1 << ((i) % NBBY)))
#define isset(a, i)    ((a)[(i) / NBBY] & (1 << ((i) % NBBY)))
#define isclr(a, i)    (((a)[(i) / NBBY] & (1 << ((i) % NBBY))) == 0)
#define ISSET(t, f) ((t) & (f))
#define SET(t, f)   ((t) |= (f))
#define CLR(t, f)   ((t) &= ~(f))
#define ALIGNED_POINTER(p, t) ((((unsigned long)(p)) & (sizeof(t) - 1)) == 0)
#define powerof2(x)    ((((x) - 1) & (x)) == 0)
#define ALIGN(p)       (((unsigned long)(p) + 7) & ~7UL)
#define PAGE_SIZE      4096
#define INT_MAX        0x7fffffff
#define UINT_MAX       0xffffffffU
#define LONG_MAX       0x7fffffffffffffffL
#define INT32_MAX      0x7fffffff
#define UINT8_MAX      0xff
#define UINT16_MAX     0xffff
#define UINT32_MAX     0xffffffffU
#define CHAR_BIT       8
#define hz             1000

void wifi_assert(const char *what, const char *file, int line);

struct sockaddr { uint8_t sa_len; uint8_t sa_family; char sa_data[14]; };
struct rtentry;

/* ---- errno ------------------------------------------------------- */

#define EPERM       1
#define ENOENT      2
#define ESRCH       3
#define EINTR       4
#define EIO         5
#define ENXIO       6
#define E2BIG       7
#define ENOMEM     12
#define EACCES     13
#define EFAULT     14
#define EBUSY      16
#define EEXIST     17
#define ENODEV     19
#define EINVAL     22
#define ENOSPC     28
#define ENOTTY     25
#define EFBIG      27
#define ERANGE     34
#define EAGAIN     35
#define EWOULDBLOCK EAGAIN
#define EINPROGRESS 36
#define EALREADY   37
#define EMSGSIZE   40
#define ENOPROTOOPT 42
#define EOPNOTSUPP 45
#define ENETDOWN   50
#define ENETUNREACH 51
#define ENETRESET  52
#define ENOBUFS    55
#define EISCONN    56
#define ENOTCONN   57
#define ETIMEDOUT  60
#define EHOSTUNREACH 65
#define ENOTSUP    91
#define ECANCELED  88           /* iwx, when a firmware command is cut off */
#define ERESTART   (-1)
#define EJUSTRETURN (-2)

/* ---- memory and strings ------------------------------------------- */

void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strlcpy(char *d, const char *s, size_t n);
int   strcmp(const char *a, const char *b);
int   strncmp(const char *a, const char *b, size_t n);
int   snprintf(char *buf, size_t n, const char *fmt, ...);
#define bcopy(s, d, n) memmove((d), (s), (n))
#define bzero(d, n)    memset((d), 0, (n))
#define bcmp(a, b, n)  memcmp((a), (b), (n))
void explicit_bzero(void *d, size_t n);
/* Nothing here crosses a user boundary: the requests are made by the
   kernel's own code. */
#define copyin(u, k, n)  (memcpy((k), (u), (n)), 0)
#define copyout(k, u, n) (memcpy((u), (k), (n)), 0)
#define abs(x) __builtin_abs(x)
int  timingsafe_bcmp(const void *a, const void *b, size_t n);

#define M_DEVBUF  2
#define M_TEMP    3
#define M_80211_NODE 4
#define M_80211_CRYPTO 5
#define M_WAITOK  0x0001
#define M_NOWAIT  0x0002
#define M_ZERO    0x0008
#define M_CANFAIL 0x0004
void *malloc(size_t size, int type, int flags);
void *mallocarray(size_t n, size_t size, int type, int flags);
void  free(void *p, int type, size_t size);

void  arc4random_buf(void *buf, size_t n);
uint32_t arc4random(void);
uint32_t arc4random_uniform(uint32_t n);

#define printf wifi_printf
int  wifi_printf(const char *fmt, ...);
#define log(pri, ...) wifi_printf(__VA_ARGS__)
#define LOG_INFO 6
#define LOG_ERR  3
#define LOG_DEBUG 7
#define LOG_NOTICE 5
void panic(const char *fmt, ...) __attribute__((__noreturn__));
extern int cold;          /* 0: autoconf is long over by the time a card attaches */

/* ---- byte order --------------------------------------------------- */

#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN    4321
#define BYTE_ORDER    LITTLE_ENDIAN
#define _BYTE_ORDER   BYTE_ORDER
#define _LITTLE_ENDIAN LITTLE_ENDIAN
#define _BIG_ENDIAN   BIG_ENDIAN

#define swap16(x) ((uint16_t)(((uint16_t)(x) << 8) | ((uint16_t)(x) >> 8)))
#define swap32(x) ((uint32_t)__builtin_bswap32((uint32_t)(x)))
#define swap64(x) ((uint64_t)__builtin_bswap64((uint64_t)(x)))
#define htole16(x) ((uint16_t)(x))
#define htole32(x) ((uint32_t)(x))
#define htole64(x) ((uint64_t)(x))
#define letoh16(x) ((uint16_t)(x))
#define letoh32(x) ((uint32_t)(x))
#define letoh64(x) ((uint64_t)(x))
#define le16toh(x) ((uint16_t)(x))
#define le32toh(x) ((uint32_t)(x))
#define le64toh(x) ((uint64_t)(x))
#define htobe16(x) swap16(x)
#define htobe32(x) swap32(x)
#define htobe64(x) swap64(x)
#define betoh16(x) swap16(x)
#define betoh32(x) swap32(x)
#define betoh64(x) swap64(x)
#define be16toh(x) swap16(x)
#define be32toh(x) swap32(x)
#define be64toh(x) swap64(x)
#define htons(x) swap16(x)
#define ntohs(x) swap16(x)
#define htonl(x) swap32(x)
#define ntohl(x) swap32(x)

/* The last set bit, counting from 1; 0 for none - libkern's, for iwx. */
static inline int fls(int v)
{
    return v ? 32 - __builtin_clz((unsigned)v) : 0;
}
static inline int flsl(long v)
{
    return v ? 64 - __builtin_clzl((unsigned long)v) : 0;
}

static inline uint16_t bemtoh16(const void *p)
{ const uint8_t *b = p; return (uint16_t)(b[0] << 8 | b[1]); }
static inline uint32_t bemtoh32(const void *p)
{ const uint8_t *b = p; return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }
static inline uint64_t bemtoh64(const void *p)
{ const uint8_t *b = p; return (uint64_t)bemtoh32(b) << 32 | bemtoh32(b + 4); }
static inline uint16_t lemtoh16(const void *p)
{ const uint8_t *b = p; return (uint16_t)(b[1] << 8 | b[0]); }
static inline uint32_t lemtoh32(const void *p)
{ const uint8_t *b = p; return (uint32_t)b[3] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[1] << 8 | b[0]; }
static inline uint64_t lemtoh64(const void *p)
{ const uint8_t *b = p; return (uint64_t)lemtoh32(b + 4) << 32 | lemtoh32(b); }
static inline void htobem16(void *p, uint16_t v)
{ uint8_t *b = p; b[0] = (uint8_t)(v >> 8); b[1] = (uint8_t)v; }
static inline void htobem32(void *p, uint32_t v)
{ uint8_t *b = p; b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }
static inline void htobem64(void *p, uint64_t v)
{ htobem32(p, (uint32_t)(v >> 32)); htobem32((uint8_t *)p + 4, (uint32_t)v); }
static inline void htolem16(void *p, uint16_t v)
{ uint8_t *b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static inline void htolem32(void *p, uint32_t v)
{ uint8_t *b = p; b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }
static inline void htolem64(void *p, uint64_t v)
{ htolem32(p, (uint32_t)v); htolem32((uint8_t *)p + 4, (uint32_t)(v >> 32)); }

/* ---- time --------------------------------------------------------- */

struct timeval  { time_t tv_sec; long tv_usec; };
struct timespec { time_t tv_sec; long tv_nsec; };
#define MSEC_TO_NSEC(ms) ((uint64_t)(ms) * 1000000ULL)
#define SEC_TO_NSEC(s)   ((uint64_t)(s) * 1000000000ULL)
#define USEC_TO_NSEC(us) ((uint64_t)(us) * 1000ULL)
#define INFSLP           0xffffffffffffffffULL
#define USEC_TO_TIMEVAL(us, tv) \
    ((tv)->tv_sec = (time_t)((us) / 1000000), \
     (tv)->tv_usec = (long)((us) % 1000000))
void getmicrouptime(struct timeval *tv);
void microuptime(struct timeval *tv);
void getnanouptime(struct timespec *ts);
void nanouptime(struct timespec *ts);
time_t getuptime(void);
uint64_t nsecuptime(void);
extern volatile time_t time_uptime;
extern int ticks;
#define timercmp(a, b, CMP) \
    (((a)->tv_sec == (b)->tv_sec) ? ((a)->tv_usec CMP (b)->tv_usec) \
                                  : ((a)->tv_sec CMP (b)->tv_sec))
#define timersub(a, b, r) do { (r)->tv_sec = (a)->tv_sec - (b)->tv_sec; \
    (r)->tv_usec = (a)->tv_usec - (b)->tv_usec; \
    if ((r)->tv_usec < 0) { (r)->tv_sec--; (r)->tv_usec += 1000000; } } while (0)
#define timeradd(a, b, r) do { (r)->tv_sec = (a)->tv_sec + (b)->tv_sec; \
    (r)->tv_usec = (a)->tv_usec + (b)->tv_usec; \
    if ((r)->tv_usec >= 1000000) { (r)->tv_sec++; (r)->tv_usec -= 1000000; } } while (0)
#define timerclear(t) ((t)->tv_sec = (t)->tv_usec = 0)
#define timerisset(t) ((t)->tv_sec || (t)->tv_usec)
int ratecheck(struct timeval *last, const struct timeval *min);
void DELAY(int usec);
#define delay(us) DELAY(us)

/* ---- interrupt level and sleeping --------------------------------- */

int  splnet(void);
int  splvm(void);
int  splhigh(void);
int  splclock(void);
int  splsoftnet(void);
#define spltty() splnet()       /* one level is all there is - see splnet */
#define splbio() splnet()
#define splraise(ipl) splnet()
void splx(int s);
#define splassert(x) do { } while (0)
#define NET_ASSERT_LOCKED() do { } while (0)
#define NET_LOCK() do { } while (0)
#define NET_UNLOCK() do { } while (0)
#define KERNEL_LOCK() do { } while (0)
#define KERNEL_UNLOCK() do { } while (0)
#define KERNEL_ASSERT_LOCKED() do { } while (0)
#define IPL_NET 1
#define IPL_MPSAFE 0
#define IPL_SOFTNET 1
#define IPL_TTY 1
#define IPL_BIO 1
#define IPL_WAKEUP 0x100      /* masked off by pchgpio: no wakeups here */
#define PCATCH 0x100
#define PZERO 22
#define PWAIT 32
#define PRIBIO 16
extern int nowake;      /* what a sleep that only waits is keyed on */
/* The kernel is the only caller of an ioctl here, so it is root. */
#define curproc ((void *)0)
#define suser(p) 0

int  tsleep(const volatile void *ident, int prio, const char *wmesg, int timo);
int  tsleep_nsec(const volatile void *ident, int prio, const char *wmesg,
                 uint64_t nsecs);
void wakeup(const volatile void *ident);
void bsd_poll_intr(void);          /* the card's handler, run from the thread */
void bsd_run_timers(void);         /* timeouts and tasks, one callback at a time */
void wakeup_one(const volatile void *ident);

struct rwlock { int rwl_owner; const char *rwl_name; };
#define rw_init(rw, n) ((rw)->rwl_owner = 0, (rw)->rwl_name = (n))
#define rw_enter_write(rw) ((void)(rw))
#define rw_exit_write(rw) ((void)(rw))
#define rw_enter(rw, f) (0)
#define rw_exit(rw) ((void)(rw))
#define rw_assert_wrlock(rw) ((void)(rw))
#define RW_WRITE 1
#define RW_READ 2
#define RW_NOSLEEP 4
#define RW_INTR 8
struct mutex { int mtx_ipl; int mtx_s; };
#define mtx_init(m, ipl) ((m)->mtx_ipl = (ipl))
void mtx_enter(struct mutex *m);
void mtx_leave(struct mutex *m);
#define MUTEX_ASSERT_LOCKED(m) do { } while (0)

/* ---- timeouts and tasks ------------------------------------------- */

struct timeout {
    struct timeout *to_next;
    void          (*to_func)(void *);
    void           *to_arg;
    uint64_t        to_due;     /* timer_ms() it fires at */
    int             to_pending;
};
void timeout_set(struct timeout *to, void (*fn)(void *), void *arg);
#define timeout_set_proc(to, fn, arg) timeout_set((to), (fn), (arg))
int  timeout_add(struct timeout *to, int ticks_);
int  timeout_add_msec(struct timeout *to, int ms);
int  timeout_add_sec(struct timeout *to, int s);
int  timeout_add_usec(struct timeout *to, int us);
int  timeout_del(struct timeout *to);
#define timeout_pending(to) ((to)->to_pending)
/* Nothing here runs a timeout on another processor, and timeout_del
   leaves one that is running to finish - which is all the barrier adds. */
#define timeout_del_barrier(to) timeout_del(to)
#define timeout_initialized(to) ((to)->to_func != NULL)
#define TIMEOUT_INITIALIZER(fn, arg) { NULL, (fn), (arg), 0, 0 }

struct task {
    struct task *t_next;
    void       (*t_func)(void *);
    void        *t_arg;
    int          t_queued;
};
struct taskq;
extern struct taskq *const systq;
extern struct taskq *const systqmp;
extern struct taskq *const net_tq_q;
#define net_tq(i) net_tq_q
/* The kernel has a task_set of its own, for Win16 tasks. */
#define task_set bsd_task_set
void task_set(struct task *t, void (*fn)(void *), void *arg);
int  task_add(struct taskq *q, struct task *t);
int  task_del(struct taskq *q, struct task *t);
#define task_pending(t) ((t)->t_queued)
#define TASK_INITIALIZER(fn, arg) { NULL, (fn), (arg), 0 }
struct taskq *taskq_create(const char *name, unsigned n, int ipl, unsigned f);
void taskq_barrier(struct taskq *q);

/* ---- devices ------------------------------------------------------ */

struct device {
    char dv_xname[16];
    int  dv_unit;
};
#define DV_IFNET 1
#define DV_DULL  0
/* Typed as OpenBSD types them, since milestone 40: ihidev's submatch
   calls ca_match through the cfdata, which a void * cannot be. */
struct cfattach {
    size_t ca_devsize;
    int  (*ca_match)(struct device *, void *, void *);
    void (*ca_attach)(struct device *, struct device *, void *);
    int  (*ca_detach)(struct device *, int);
    int  (*ca_activate)(struct device *, int);
};
/* Autoconf, for the I2C drivers of milestone 40 - src/wifi/i2cglue.c,
   which knows what each kind of parent attaches. cf_loc[0] is ihidev's
   report id locator. */
struct cfdriver;
struct cfdata { const struct cfattach *cf_attach; int cf_loc[4];
                const struct cfdriver *cf_driver; };
typedef int (*cfprint_t)(void *, const char *);
typedef int (*cfmatch_t)(struct device *, void *, void *);
#define UNCONF 1
#define QUIET  0
struct device *config_found_sm(struct device *, void *, cfprint_t, cfmatch_t);
#define config_found(p, a, pr) config_found_sm((p), (a), (pr), NULL)
int  config_activate_children(struct device *, int);
int  config_detach(struct device *, int);
struct cfdriver { void *cd_devs; const char *cd_name; int cd_class; };
#define DVACT_SUSPEND 1
#define DVACT_RESUME  2
#define DVACT_WAKEUP  3
#define DVACT_QUIESCE 4
#define DVACT_DEACTIVATE 5
void config_mountroot(struct device *dev, void (*fn)(struct device *));
void config_defer(struct device *dev, void (*fn)(struct device *));
/* Set by wired.c around a wired card's attach: the interface it makes is
   the wired one, which net.c is told about as such. */
extern int bsd_attaching_wired;
int  loadfirmware(const char *name, u_char **buf, size_t *len);

/* ---- bus space and DMA -------------------------------------------- */

typedef int  bus_space_tag_t;
typedef volatile uint8_t *bus_space_handle_t;
/* A pointer, as OpenBSD's is - igc(4) stores NULL in one; nothing here
   reads it, every map being the same identity-mapped memory. */
typedef struct bus_dma_tag *bus_dma_tag_t;

/*
 * Two spaces: memory, tag 0, where the handle is the registers' address;
 * and I/O ports, BUS_SPACE_IO, where it is the port number - which the
 * 8254x cards em(4) drives use beside their memory BAR for a few writes.
 * pci_mapreg_map says which a mapping is.
 */
#define BUS_SPACE_IO 1
#define BUS_PORT(h, o) ((uint16_t)((uintptr_t)(h) + (o)))
static inline uint32_t bus_space_read_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
    uint32_t v;
    if (t != BUS_SPACE_IO) return *(volatile uint32_t *)(h + o);
    __asm__ volatile ("inl %1, %0" : "=a"(v) : "Nd"(BUS_PORT(h, o)));
    return v;
}
static inline uint16_t bus_space_read_2(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
    uint16_t v;
    if (t != BUS_SPACE_IO) return *(volatile uint16_t *)(h + o);
    __asm__ volatile ("inw %1, %0" : "=a"(v) : "Nd"(BUS_PORT(h, o)));
    return v;
}
static inline uint8_t bus_space_read_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o)
{
    uint8_t v;
    if (t != BUS_SPACE_IO) return *(volatile uint8_t *)(h + o);
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(BUS_PORT(h, o)));
    return v;
}
static inline void bus_space_write_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, uint32_t v)
{
    if (t != BUS_SPACE_IO) { *(volatile uint32_t *)(h + o) = v; return; }
    __asm__ volatile ("outl %0, %1" :: "a"(v), "Nd"(BUS_PORT(h, o)));
}
static inline void bus_space_write_2(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, uint16_t v)
{
    if (t != BUS_SPACE_IO) { *(volatile uint16_t *)(h + o) = v; return; }
    __asm__ volatile ("outw %0, %1" :: "a"(v), "Nd"(BUS_PORT(h, o)));
}
static inline void bus_space_write_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, uint8_t v)
{
    if (t != BUS_SPACE_IO) { *(volatile uint8_t *)(h + o) = v; return; }
    __asm__ volatile ("outb %0, %1" :: "a"(v), "Nd"(BUS_PORT(h, o)));
}
static inline void bus_space_write_region_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, const uint32_t *p, bus_size_t n)
{ bus_size_t i; for (i = 0; i < n; i++) bus_space_write_4(t, h, o + i * 4, p[i]); }
static inline void bus_space_read_region_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, uint32_t *p, bus_size_t n)
{ bus_size_t i; for (i = 0; i < n; i++) p[i] = bus_space_read_4(t, h, o + i * 4); }
#define BUS_SPACE_BARRIER_READ  1
#define BUS_SPACE_BARRIER_WRITE 2
static inline void bus_space_barrier(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o, bus_size_t l, int f)
{ (void)t; (void)h; (void)o; (void)l; (void)f; __asm__ volatile("mfence" ::: "memory"); }
void bus_space_unmap(bus_space_tag_t t, bus_space_handle_t h, bus_size_t s);
/* A device's registers by their address, which an ACPI device names in
   its _CRS rather than in a BAR - see i2cglue.c. */
int  bus_space_map(bus_space_tag_t t, bus_addr_t a, bus_size_t s, int f,
                  bus_space_handle_t *h);

typedef struct bus_dma_segment {
    bus_addr_t ds_addr;
    bus_size_t ds_len;
    void      *ds_va;           /* where it is mapped, which is here */
} bus_dma_segment_t;

struct bus_dmamap {
    bus_size_t        dm_mapsize;
    int               dm_nsegs;
    bus_dma_segment_t dm_segs[1];
    bus_size_t        dm_maxsize;
};
typedef struct bus_dmamap *bus_dmamap_t;

#define BUS_DMA_WAITOK    0x0000
#define BUS_DMA_NOWAIT    0x0001
#define BUS_DMA_ALLOCNOW  0x0002
#define BUS_DMA_COHERENT  0x0004
#define BUS_DMA_ZERO      0x0008
#define BUS_DMA_READ      0x0010
#define BUS_DMA_WRITE     0x0020
#define BUS_DMA_64BIT     0x0040
#define BUS_DMA_STREAMING 0x0100
#define BUS_DMASYNC_PREREAD   1
#define BUS_DMASYNC_POSTREAD  2
#define BUS_DMASYNC_PREWRITE  4
#define BUS_DMASYNC_POSTWRITE 8

struct mbuf;
int  bus_dmamap_create(bus_dma_tag_t t, bus_size_t size, int nsegs,
                       bus_size_t maxsegsz, bus_size_t boundary, int flags,
                       bus_dmamap_t *mp);
void bus_dmamap_destroy(bus_dma_tag_t t, bus_dmamap_t m);
int  bus_dmamap_load(bus_dma_tag_t t, bus_dmamap_t m, void *buf,
                     bus_size_t len, void *proc, int flags);
int  bus_dmamap_load_mbuf(bus_dma_tag_t t, bus_dmamap_t m, struct mbuf *mb,
                          int flags);
int  bus_dmamap_load_raw(bus_dma_tag_t t, bus_dmamap_t m,
                         bus_dma_segment_t *segs, int nsegs, bus_size_t size,
                         int flags);
void bus_dmamap_unload(bus_dma_tag_t t, bus_dmamap_t m);
static inline void bus_dmamap_sync(bus_dma_tag_t t, bus_dmamap_t m,
                                   bus_addr_t o, bus_size_t l, int ops)
{ (void)t; (void)m; (void)o; (void)l; (void)ops; __asm__ volatile("mfence" ::: "memory"); }
int  bus_dmamem_alloc(bus_dma_tag_t t, bus_size_t size, bus_size_t align,
                      bus_size_t boundary, bus_dma_segment_t *segs,
                      int nsegs, int *rsegs, int flags);
void bus_dmamem_free(bus_dma_tag_t t, bus_dma_segment_t *segs, int nsegs);
int  bus_dmamem_map(bus_dma_tag_t t, bus_dma_segment_t *segs, int nsegs,
                    size_t size, caddr_t *kvap, int flags);
void bus_dmamem_unmap(bus_dma_tag_t t, caddr_t kva, size_t size);

/* ---- sysctl, unused --------------------------------------------- */

#define CTL_NET 4

#endif
