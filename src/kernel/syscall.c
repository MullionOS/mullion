/*
 * syscall.c - what the SYSCALL instruction lands in.
 *
 * Four calls, which is enough to prove a 64-bit process runs and exits
 * and can say so. The interesting part of this file is not the calls, it
 * is the three MSRs that make the instruction work at all and the two
 * places a user pointer is treated as hostile.
 */

#include "syscall.h"
#include "smp.h"
#include "fd.h"
#include "vfs.h"
#include "crypto.h"
#include "sock.h"
#include "poll.h"
#include "signal.h"
#include "exec.h"
#include "rtc.h"
#include "timer.h"
#include "seg.h"
#include "addrspace.h"
#include "vm.h"
#include "thread.h"
#include "vma.h"
#include "futex.h"
#include "cpu.h"
#include "serial.h"
#include "screenlog.h"
#include "io.h"

/* The two shapes a time is passed in. Used by the clock calls and by
   ppoll and pselect6, which is why they are here rather than beside
   the clock. */
struct timespec64 { int64_t sec; int64_t nsec; };
struct timeval64  { int64_t sec; int64_t usec; };

#define MSR_EFER    0xC0000080u
#define MSR_STAR    0xC0000081u
#define MSR_LSTAR   0xC0000082u
#define MSR_SFMASK  0xC0000084u

#define EFER_SCE    (1u << 0)

#define RFLAGS_IF   0x200u
#define RFLAGS_DF   0x400u
#define RFLAGS_TF   0x100u

void syscall_entry(void);
/* Each processor's SYSCALL stack and a place to park the user's, at
   the kernel GS base: syscall.S reads them as %gs:0 and %gs:8. */
struct sysc_cpu {
    uint64_t kernel_rsp;
    uint64_t user_rsp;
};
#define SYSC_CPUS 256
static struct sysc_cpu g_sysc[SYSC_CPUS];
#define MSR_KERNEL_GS_BASE 0xC0000102u

static int sysc_cpu(void)
{
    int c = cpu_index();
    return (c < 0 || c >= SYSC_CPUS) ? 0 : c;
}

/* The exit status of the last process to call exit, kept so a boot
   self-check can say whether it was the expected one. */
static int g_last_exit = -1;
static int g_exited;

/* ------------------------------------------------------------------ */

static uint64_t read_msr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static void write_msr(uint32_t msr, uint64_t v)
{
    __asm__ volatile ("wrmsr" :: "c"(msr), "a"((uint32_t)v),
                      "d"((uint32_t)(v >> 32)));
}

void syscall_set_stack(uint64_t rsp)
{
    /* Sixteen-byte aligned, because the entry stub's push count assumes
       it and a misaligned kernel stack fails in something unrelated. */
    g_sysc[sysc_cpu()].kernel_rsp = rsp & ~15ull;
}

void syscall_init(void)
{
    uint64_t star;

    /* SCE is the enable bit. Without it SYSCALL is an invalid opcode,
       which looks like a bad binary rather than a missing MSR. */
    write_msr(MSR_EFER, read_msr(MSR_EFER) | EFER_SCE);

    /*
     * STAR holds two selector bases and the processor derives four
     * selectors from them:
     *
     *   SYSCALL: CS = STAR[47:32],      SS = STAR[47:32] + 8
     *   SYSRETQ: CS = STAR[63:48] + 16, SS = STAR[63:48] + 8
     *
     * So the GDT layout is not a free choice, and seg.h says so where
     * the selectors are defined.
     */
    star = ((uint64_t)SYSRET_BASE << 48) | ((uint64_t)SEL_KCODE << 32);
    write_msr(MSR_STAR, star);
    write_msr(MSR_LSTAR, (uint64_t)syscall_entry);

    /*
     * SFMASK clears these flags on entry. IF matters most: it is what
     * makes the first few instructions of the entry stub - the ones that
     * run on the user's stack - uninterruptible. DF matters because the
     * C ABI requires it clear and ring 3 may have set it. TF, so that a
     * user debugger single-stepping does not single-step the kernel.
     */
    write_msr(MSR_SFMASK, RFLAGS_IF | RFLAGS_DF | RFLAGS_TF);
    write_msr(MSR_KERNEL_GS_BASE, (uint64_t)&g_sysc[sysc_cpu()]);

    kprintf("sys: SYSCALL ready, entry 0x%016lx\n", (uint64_t)syscall_entry);
}

/* Another processor's MSRs, which are its own (37.2): the same entry,
   and its own record behind the kernel GS base. */
void syscall_init_ap(void)
{
    write_msr(MSR_EFER, read_msr(MSR_EFER) | EFER_SCE);
    write_msr(MSR_STAR, ((uint64_t)SYSRET_BASE << 48) |
                        ((uint64_t)SEL_KCODE << 32));
    write_msr(MSR_LSTAR, (uint64_t)syscall_entry);
    write_msr(MSR_SFMASK, RFLAGS_IF | RFLAGS_DF | RFLAGS_TF);
    write_msr(MSR_KERNEL_GS_BASE, (uint64_t)&g_sysc[sysc_cpu()]);
}

/* ------------------------------------------------------------------ */

/*
 * A user buffer, checked before it is touched.
 *
 * What can be checked here is weaker than it will need to be. The
 * address is confirmed to be inside the process's own region and mapped
 * user-accessible, which catches a null, a kernel address and a wild
 * pointer. What it does not do is hold that answer: nothing else can
 * unmap the page while this runs, because this is uniprocessor and there
 * is no other thread in this address space - and both of those stop
 * being true later.
 */
static int user_range_ok(uint64_t addr, uint64_t len)
{
    uint64_t p;

    if (!addr || !len) return 0;
    if (addr + len < addr) return 0;             /* wrapped */
    if (addr < USER_BASE) return 0;              /* the shared region */

    for (p = addr & ~0xFFFull; p < addr + len; p += 0x1000)
        if (!vm_user_accessible(p)) return 0;

    return 1;
}

/*
 * There are three file descriptors and they are all the console.
 *
 * That is not a placeholder for a table, it is an honest description of
 * what exists: a real descriptor table arrives with open(), which needs
 * the VFS bridged to user mode, and inventing the table first would be
 * building the index of a book nobody has written. A libc's startup only
 * ever touches 0, 1 and 2, which is why this is enough to host one.
 */
/*
 * Everything below the descriptors is in fd.c. What is left here is the
 * system call boundary itself: check the pointers a program handed us,
 * copy its strings in, and turn fd.c's negative errno into what the ABI
 * wants - which is the same negative number, because Linux returns
 * errors as small negatives in rax and a libc turns them into errno.
 */

static struct process *me(void)
{
    struct thread *t = thread_current();

    return t ? t->proc : NULL;
}

/*
 * A path out of user memory. Checked a page at a time as it is copied,
 * because the string's length is not known until its end is found - so
 * a range check up front is not possible and a copy without one reads
 * whatever follows.
 */
static int64_t copy_path(uint64_t uptr, char *out, uint32_t cap)
{
    const char *src = (const char *)uptr;
    uint32_t i;

    if (!uptr) return -14;                      /* EFAULT */

    for (i = 0; i < cap; i++) {
        if (!user_range_ok(uptr + i, 1)) return -14;
        out[i] = src[i];
        if (!out[i]) return 0;
    }

    return -36;                                 /* ENAMETOOLONG */
}

/* A path, resolved to what the VFS wants. Every path-taking call starts
   here, which is why the translation lives in exactly one place. */
static int64_t path_in(uint64_t uptr, int dirfd, char *out, uint32_t cap)
{
    char raw[FD_CWD_MAX];
    int64_t rc = copy_path(uptr, raw, sizeof(raw));

    if (rc != 0) return rc;
    return fd_resolve(me(), dirfd, raw, out, cap);
}

static uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t len)
{
    if (!len) return 0;
    if (!user_range_ok(buf, len)) return (uint64_t)-14;

    return (uint64_t)fd_write(me(), (int)fd, (const void *)buf, len);
}

static uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t len)
{
    if (!len) return 0;
    if (!user_range_ok(buf, len)) return (uint64_t)-14;

    return (uint64_t)fd_read(me(), (int)fd, (void *)buf, len);
}

/*
 * writev and readv, which is how a libc's stdio actually moves bytes: it
 * hands over the buffer and the not-yet-buffered tail in one call rather
 * than copying them together.
 */
struct iovec {
    uint64_t base;
    uint64_t len;
};

static uint64_t sys_iov(uint64_t fd, uint64_t iov, uint64_t count, int write)
{
    const struct iovec *v = (const struct iovec *)iov;
    uint64_t done = 0, i;

    if (count > 1024) return (uint64_t)-22;
    if (!count) return 0;
    if (!user_range_ok(iov, count * sizeof(struct iovec)))
        return (uint64_t)-14;

    for (i = 0; i < count; i++) {
        uint64_t n;

        if (!v[i].len) continue;
        n = write ? sys_write(fd, v[i].base, v[i].len)
                  : sys_read(fd, v[i].base, v[i].len);

        /* A short or failed transfer stops the whole call, and what was
           already moved is what is reported - which is the contract. */
        if ((int64_t)n < 0) return done ? done : n;
        done += n;
        if (n < v[i].len) break;
    }

    return done;
}

static uint64_t sys_openat(uint64_t dirfd, uint64_t path, uint64_t flags,
                           uint64_t mode)
{
    char vfspath[VFS_MAX_PATH];
    int64_t rc = path_in(path, (int)(int32_t)dirfd, vfspath, sizeof(vfspath));

    if (rc != 0) return (uint64_t)rc;
    return (uint64_t)fd_open(me(), vfspath, (int)flags, (int)mode);
}

static uint64_t sys_statat(uint64_t dirfd, uint64_t path, uint64_t out,
                           uint64_t at_flags)
{
    char vfspath[VFS_MAX_PATH];
    int64_t rc;

    if (!user_range_ok(out, sizeof(struct linux_stat))) return (uint64_t)-14;

    /*
     * AT_EMPTY_PATH with an empty string means "the descriptor itself",
     * which is how fstat is spelled through the at-family. Without it a
     * caller gets ENOENT on a file it plainly has open.
     */
    if (at_flags & AT_EMPTY_PATH) {
        char raw[4];

        if (copy_path(path, raw, sizeof(raw)) == 0 && !raw[0])
            return (uint64_t)fd_fstat(me(), (int)(int32_t)dirfd,
                                      (struct linux_stat *)out);
    }

    rc = path_in(path, (int)(int32_t)dirfd, vfspath, sizeof(vfspath));
    if (rc != 0) return (uint64_t)rc;

    return (uint64_t)fd_stat(vfspath, (struct linux_stat *)out);
}

/*
 * statx, which is the modern one and the reason a recent glibc never
 * calls stat. Most of the structure is fields this kernel has no answer
 * for, and the mask is how it says so honestly rather than by filling
 * them with zeroes and hoping.
 */
struct statx_timestamp { int64_t sec; uint32_t nsec; int32_t pad; };

struct linux_statx {
    uint32_t stx_mask, stx_blksize;
    uint64_t stx_attributes;
    uint32_t stx_nlink, stx_uid, stx_gid;
    uint16_t stx_mode, spare0;
    uint64_t stx_ino, stx_size, stx_blocks, stx_attributes_mask;
    struct statx_timestamp stx_atime, stx_btime, stx_ctime, stx_mtime;
    uint32_t stx_rdev_major, stx_rdev_minor;
    uint32_t stx_dev_major, stx_dev_minor;
    uint64_t stx_mnt_id;
    uint32_t stx_dio_mem_align, stx_dio_offset_align;
    uint64_t spare[12];
};

#define STATX_BASIC_STATS 0x07ff

static uint64_t sys_statx(uint64_t dirfd, uint64_t path, uint64_t at_flags,
                          uint64_t mask, uint64_t out)
{
    struct linux_stat st;
    struct linux_statx *sx = (struct linux_statx *)out;
    uint64_t rc;
    uint32_t i;

    (void)mask;
    if (!user_range_ok(out, sizeof(*sx))) return (uint64_t)-14;

    {
        /* Borrow the ordinary stat and widen it, rather than having two
           paths into the filesystem that could disagree. */
        char raw[4];

        if ((at_flags & AT_EMPTY_PATH) &&
            copy_path(path, raw, sizeof(raw)) == 0 && !raw[0])
            rc = (uint64_t)fd_fstat(me(), (int)(int32_t)dirfd, &st);
        else {
            char vfspath[VFS_MAX_PATH];
            int64_t r = path_in(path, (int)(int32_t)dirfd, vfspath,
                                sizeof(vfspath));

            if (r != 0) return (uint64_t)r;
            rc = (uint64_t)fd_stat(vfspath, &st);
        }
    }

    if ((int64_t)rc < 0) return rc;

    for (i = 0; i < sizeof(*sx); i++) ((uint8_t *)sx)[i] = 0;

    sx->stx_mask    = STATX_BASIC_STATS;
    sx->stx_blksize = (uint32_t)st.st_blksize;
    sx->stx_nlink   = (uint32_t)st.st_nlink;
    sx->stx_mode    = (uint16_t)st.st_mode;
    sx->stx_size    = (uint64_t)st.st_size;
    sx->stx_blocks  = (uint64_t)st.st_blocks;
    sx->stx_atime.sec = st.st_atime_sec;
    sx->stx_mtime.sec = st.st_mtime_sec;
    sx->stx_ctime.sec = st.st_ctime_sec;
    sx->stx_btime.sec = st.st_ctime_sec;

    return 0;
}

static uint64_t sys_ioctl(uint64_t fd, uint64_t req, uint64_t arg)
{
    (void)req;
    (void)arg;

    return (uint64_t)fd_isatty(me(), (int)fd);
}

/*
 * The socket calls. Every one of them is the same three steps: find the
 * socket behind the descriptor, copy the address in or out with its
 * length checked, and hand over to sock.c - which is where the actual
 * translation between a sockaddr and this stack lives.
 */
static int64_t sock_of(uint64_t fd)
{
    return fd_sock_of(me(), (int)fd);
}

static int64_t addr_in(uint64_t uptr, uint64_t ulen, struct sockaddr_in *out)
{
    uint32_t i;

    if (!uptr || ulen < sizeof(*out)) return -22;
    if (!user_range_ok(uptr, sizeof(*out))) return -14;

    for (i = 0; i < sizeof(*out); i++)
        ((uint8_t *)out)[i] = ((const uint8_t *)uptr)[i];

    return 0;
}

/*
 * An address out, TRUNCATED to what the caller offered and with the
 * full length reported anyway - which is what the interface specifies
 * and what tells a caller its buffer was too small.
 */
static int64_t addr_out(uint64_t uptr, uint64_t ulenptr,
                        const struct sockaddr_in *sa)
{
    uint32_t want = (uint32_t)sizeof(*sa);
    uint32_t have;
    uint32_t i;

    if (!uptr || !ulenptr) return 0;
    if (!user_range_ok(ulenptr, 4)) return -14;

    have = *(uint32_t *)ulenptr;
    if (have > want) have = want;
    if (have && !user_range_ok(uptr, have)) return -14;

    for (i = 0; i < have; i++)
        ((uint8_t *)uptr)[i] = ((const uint8_t *)sa)[i];

    *(uint32_t *)ulenptr = want;
    return 0;
}

struct msghdr {
    uint64_t msg_name;
    uint32_t msg_namelen;
    uint32_t pad;
    uint64_t msg_iov;
    uint64_t msg_iovlen;
    uint64_t msg_control;
    uint64_t msg_controllen;
    int32_t  msg_flags;
};

/*
 * sendmsg and recvmsg, gathered through one buffer. A real
 * implementation would hand the vector down; this copies, which costs a
 * memory pass and is what makes it twenty lines instead of two hundred.
 * Control messages are refused rather than ignored - passing a
 * descriptor over a socket is a real feature and pretending to do it
 * would be worse than saying no.
 */
static uint64_t sys_sendmsg(uint64_t fd, uint64_t hdr, uint64_t flags)
{
    static uint8_t gather[8192];
    const struct msghdr *m = (const struct msghdr *)hdr;
    const struct iovec *v;
    struct sockaddr_in to;
    uint64_t at = 0, i;
    int64_t s = sock_of(fd);

    if (s < 0) return (uint64_t)s;
    if (!user_range_ok(hdr, sizeof(*m))) return (uint64_t)-14;
    if (m->msg_controllen) return (uint64_t)-95;    /* EOPNOTSUPP */
    if (m->msg_iovlen > 64) return (uint64_t)-22;

    v = (const struct iovec *)m->msg_iov;
    if (m->msg_iovlen &&
        !user_range_ok(m->msg_iov, m->msg_iovlen * sizeof(*v)))
        return (uint64_t)-14;

    for (i = 0; i < m->msg_iovlen; i++) {
        uint64_t k;

        if (!v[i].len) continue;
        if (at + v[i].len > sizeof(gather)) return (uint64_t)-90;
        if (!user_range_ok(v[i].base, v[i].len)) return (uint64_t)-14;
        for (k = 0; k < v[i].len; k++)
            gather[at + k] = ((const uint8_t *)v[i].base)[k];
        at += v[i].len;
    }

    if (m->msg_name) {
        if (addr_in(m->msg_name, m->msg_namelen, &to) != 0)
            return (uint64_t)-14;
        return (uint64_t)sock_send((int)s, gather, at, (int)flags, &to);
    }

    return (uint64_t)sock_send((int)s, gather, at, (int)flags, NULL);
}

static uint64_t sys_recvmsg(uint64_t fd, uint64_t hdr, uint64_t flags)
{
    static uint8_t scatter[8192];
    struct msghdr *m = (struct msghdr *)hdr;
    const struct iovec *v;
    struct sockaddr_in from;
    int64_t got;
    uint64_t at = 0, i;
    int64_t s = sock_of(fd);

    if (s < 0) return (uint64_t)s;
    if (!user_range_ok(hdr, sizeof(*m))) return (uint64_t)-14;
    if (m->msg_iovlen > 64) return (uint64_t)-22;

    v = (const struct iovec *)m->msg_iov;
    if (m->msg_iovlen &&
        !user_range_ok(m->msg_iov, m->msg_iovlen * sizeof(*v)))
        return (uint64_t)-14;

    for (i = 0; i < m->msg_iovlen; i++) at += v[i].len;
    if (at > sizeof(scatter)) at = sizeof(scatter);

    got = sock_recv((int)s, scatter, at, (int)flags, &from);
    if (got < 0) return (uint64_t)got;

    at = 0;
    for (i = 0; i < m->msg_iovlen && at < (uint64_t)got; i++) {
        uint64_t n = (uint64_t)got - at;
        uint64_t k;

        if (n > v[i].len) n = v[i].len;
        if (n && !user_range_ok(v[i].base, n)) return (uint64_t)-14;
        for (k = 0; k < n; k++) ((uint8_t *)v[i].base)[k] = scatter[at + k];
        at += n;
    }

    if (m->msg_name && m->msg_namelen >= sizeof(from)) {
        if (!user_range_ok(m->msg_name, sizeof(from))) return (uint64_t)-14;
        for (i = 0; i < sizeof(from); i++)
            ((uint8_t *)m->msg_name)[i] = ((const uint8_t *)&from)[i];
        m->msg_namelen = (uint32_t)sizeof(from);
    }

    m->msg_flags = 0;
    m->msg_controllen = 0;
    return (uint64_t)got;
}

/*
 * The clock, in the two shapes a program asks for it.
 *
 * CLOCK_REALTIME is seconds since 1970 from the CMOS clock; the
 * MONOTONIC clocks are milliseconds since boot, which is a different
 * thing and deliberately so - a monotonic clock that jumps when
 * somebody corrects the date is not monotonic, and timeouts computed
 * against one would fire at the wrong moment or never.
 */
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1

static uint64_t sys_clock_gettime(uint64_t which, uint64_t out)
{
    struct timespec64 *ts = (struct timespec64 *)out;

    if (!user_range_ok(out, sizeof(*ts))) return (uint64_t)-14;

    if (which == CLOCK_REALTIME) {
        ts->sec = rtc_unix_time();

        /*
         * The CMOS clock has one second of resolution, so the
         * sub-second part comes from the millisecond counter instead.
         * It is not phase-locked to the RTC's own tick and does not
         * pretend to be - but a nanosecond field that is ALWAYS ZERO
         * is worse than one that is merely imprecise: musl builds its
         * DNS query id out of it, and a query id of zero every time is
         * the spoofing hazard the randomisation exists to prevent.
         */
        ts->nsec = (int64_t)(timer_ms() % 1000) * 1000000;
    } else {
        DWORD ms = timer_ms();

        ts->sec = (int64_t)(ms / 1000);
        ts->nsec = (int64_t)(ms % 1000) * 1000000;
    }

    return 0;
}

static uint64_t sys_gettimeofday(uint64_t tv, uint64_t tz)
{
    struct timeval64 *t = (struct timeval64 *)tv;

    (void)tz;                           /* nobody has had a timezone here
                                           since it was deprecated */
    if (!tv) return 0;
    if (!user_range_ok(tv, sizeof(*t))) return (uint64_t)-14;

    t->sec = rtc_unix_time();
    t->usec = (int64_t)(timer_ms() % 1000) * 1000;
    return 0;
}

/*
 * Sleep until a deadline, or until a signal says stop.
 *
 * Shared by nanosleep and by restart_syscall, which is the whole point
 * of splitting it out: a restarted sleep resumes towards the SAME
 * deadline rather than starting a fresh one.
 */
static uint64_t sleep_until(DWORD deadline, uint64_t rem)
{
    struct thread *t = thread_current();

    for (;;) {
        DWORD now = timer_ms();
        int32_t left = (int32_t)(deadline - now);

        if (left <= 0) return 0;

        if (sig_interrupted()) {
            /*
             * How much was left, which is what `rem` is for: a
             * portable program resumes the sleep itself with it, and
             * musl's sleep() returns it to its caller.
             */
            if (rem && user_range_ok(rem, sizeof(struct timespec64))) {
                struct timespec64 *r = (struct timespec64 *)rem;

                r->sec  = left / 1000;
                r->nsec = (int64_t)(left % 1000) * 1000000;
            }

            if (t) t->restart_deadline = deadline;
            return (uint64_t)-(int64_t)ERESTART_RESTARTBLOCK;
        }

        /* A wait rather than a sleep, so that a signal ends it at once
           rather than at the end of a slice. */
        if (t) {
            uint64_t flags = irq_save();

            t->sig_wake = 0;
            irq_restore(flags);
            thread_block_until(&t->sig_wake, deadline);
        } else {
            thread_sleep((DWORD)left);
        }
    }
}

static uint64_t sys_nanosleep(uint64_t req, uint64_t rem)
{
    const struct timespec64 *ts = (const struct timespec64 *)req;
    int64_t ms;

    if (!user_range_ok(req, sizeof(*ts))) return (uint64_t)-14;
    if (rem && user_range_ok(rem, sizeof(*ts))) {
        struct timespec64 *r = (struct timespec64 *)rem;

        r->sec = 0;
        r->nsec = 0;
    }

    if (ts->nsec < 0 || ts->nsec >= 1000000000 || ts->sec < 0)
        return (uint64_t)-22;

    ms = ts->sec * 1000 + ts->nsec / 1000000;
    if (!ms) { thread_yield(); return 0; }      /* a zero sleep is a yield */

    return sleep_until(timer_ms() + (DWORD)ms, rem);
}

static uint64_t sys_uname(uint64_t out)
{
    /* Six fixed-length fields, and a libc reads them as strings. */
    struct utsname {
        char sysname[65], nodename[65], release[65];
        char version[65], machine[65], domainname[65];
    } *u = (struct utsname *)out;
    static const char *v[6] = {
        "Linux", "mullion", "6.1.0", "mullion", "x86_64", "(none)"
    };
    uint32_t i, k;

    if (!user_range_ok(out, sizeof(*u))) return (uint64_t)-14;
    for (i = 0; i < sizeof(*u); i++) ((uint8_t *)u)[i] = 0;

    /*
     * It says Linux, and that is the point rather than a deception:
     * this kernel implements Linux's system call interface, and a
     * program that asks is asking which interface it is talking to.
     */
    for (i = 0; i < 6; i++)
        for (k = 0; v[i][k] && k < 64; k++)
            ((char *)u)[i * 65 + k] = v[i][k];

    return 0;
}

static uint64_t sys_getrandom(uint64_t buf, uint64_t len, uint64_t flags)
{
    (void)flags;

    if (!len) return 0;
    if (!user_range_ok(buf, len)) return (uint64_t)-14;
    if (len > 0x100000) len = 0x100000;

    crypto_random((void *)buf, (uint32_t)len);
    return len;
}

void syscall_note_exit(struct process *p, int status)
{
    g_last_exit = status;
    g_exited++;
    kprintf("sys: \"%s\" exited with %d\n", p->name, status);
}

static uint64_t sys_exit(uint64_t code)
{
    struct thread *t = thread_current();

    /*
     * Only the thread that ends the PROCESS sets its status. A worker
     * thread returning is an ordinary event and its exit code is not
     * the program's - reporting it would make whichever thread happened
     * to finish last decide whether the run passed.
     */
    /*
     * The status a parent will read, encoded the way wait has encoded
     * it since the seventies: an ordinary exit is the code shifted up
     * one byte, and a death by signal is the signal in the bottom seven
     * bits. A libc unpacks it with WIFEXITED and WEXITSTATUS, so this
     * is an ABI rather than a choice.
     */
    if (t && t->proc) t->proc->status = (int)(code & 0xFF) << 8;

    if (t && t->proc && t->proc->threads <= 1)
        syscall_note_exit(t->proc, (int)(code & 0xFF));

    thread_exit();
    return 0;                       /* not reached */
}

/*
 * The FS base is set through an MSR rather than an instruction, so a
 * process cannot do it itself - which is the whole reason arch_prctl
 * exists. Writing it here AND on the thread is not redundant: the MSR is
 * what the processor uses now, the field is what the next context switch
 * will put back.
 */
#define MSR_FS_BASE 0xC0000100u

static uint64_t sys_arch_prctl(uint64_t code, uint64_t addr)
{
    struct thread *t = thread_current();

    if (!t) return (uint64_t)-22;

    switch (code) {
    case ARCH_SET_FS:
        /* A non-canonical value would fault inside WRMSR, at ring 0,
           with a process's number in it. */
        if (addr >= 0x0000800000000000ull && addr < 0xFFFF800000000000ull)
            return (uint64_t)-22;
        t->fs_base = addr;
        write_msr(MSR_FS_BASE, addr);
        return 0;

    case ARCH_GET_FS:
        if (!user_range_ok(addr, 8)) return (uint64_t)-14;
        *(uint64_t *)addr = t->fs_base;
        return 0;

    default:
        return (uint64_t)-22;
    }
}

/*
 * clone, restricted to what a thread is.
 *
 * The argument order is x86-64's and is not the one the manual page
 * lists: flags, stack, parent_tid, CHILD_TID, tls. Two architectures
 * swap the last two, and getting it wrong here sets the thread pointer
 * to a pointer and the clear-tid address to a base, which fails in a
 * way that looks like memory corruption rather than a swapped argument.
 *
 * A fork - a clone without CLONE_VM - is refused rather than
 * half-implemented. It needs a copied address space, and this kernel
 * has no reason to have one yet.
 */
static uint64_t sys_clone(struct syscall_frame *f)
{
    struct thread *t = thread_current();
    uint64_t flags = f->rdi;
    uint64_t stack = f->rsi;
    uint64_t ptid  = f->rdx;
    uint64_t ctid  = f->r10;
    uint64_t tls   = f->r8;
    struct thread *child;

    if (!t || !t->proc) return (uint64_t)-11;           /* EAGAIN */

    /*
     * CLONE_VM WITHOUT CLONE_THREAD IS A PROCESS, not a thread, and
     * that is the shape posix_spawn uses: a second process sharing this
     * one's memory until it execs. It is the cheap way to start a
     * program on a kernel with no copy-on-write, and system() and
     * popen() are both built on it.
     */
    if ((flags & CLONE_VM) && !(flags & CLONE_THREAD))
        return (uint64_t)exec_vfork(t->proc, f, stack);

    if (!(flags & CLONE_VM)) {
        /* No shared memory and no shared thread: that is fork, however
           it was spelled. */
        return (uint64_t)exec_fork(t->proc, f);
    }

    if (!stack || stack < USER_BASE || stack >= USER_TOP)
        return (uint64_t)-22;                           /* EINVAL */

    child = thread_clone(t->proc, f, stack,
                         (flags & CLONE_SETTLS) ? tls : 0,
                         (flags & CLONE_CHILD_CLEARTID) ? ctid : 0);
    if (!child) return (uint64_t)-11;

    if (flags & CLONE_PARENT_SETTID) {
        if (!user_range_ok(ptid, 4)) return (uint64_t)-14;
        *(volatile uint32_t *)ptid = (uint32_t)child->tid;
    }

    return (uint64_t)child->tid;
}

static uint64_t sys_futex(uint64_t uaddr, uint64_t op, uint64_t val,
                          uint64_t timeout)
{
    uint32_t cmd = (uint32_t)op & FUTEX_CMD_MASK;

    switch (cmd) {
    case FUTEX_WAIT: {
        uint32_t ms = 0;

        /*
         * struct timespec, which is two 64-bit words here. Rounded up
         * to a millisecond because that is the clock this kernel has,
         * and rounding down would turn a short wait into a spin.
         */
        if (timeout) {
            const uint64_t *ts = (const uint64_t *)timeout;

            if (!user_range_ok(timeout, 16)) return (uint64_t)-14;
            ms = (uint32_t)(ts[0] * 1000 + (ts[1] + 999999) / 1000000);
            if (!ms) ms = 1;
        }
        return (uint64_t)(int64_t)futex_wait(uaddr, (uint32_t)val, ms);
    }

    case FUTEX_WAKE:
        return (uint64_t)(int64_t)futex_wake(uaddr, (int)val);

    default:
        kprintf("sys: futex op %u is not implemented\n", cmd);
        return (uint64_t)-38;
    }
}

static uint64_t dispatch_one(struct syscall_frame *f);

/*
 * A signal cannot be delivered in the middle of a system call, so the
 * dispatch is wrapped rather than edited: the call runs to its end, its
 * answer goes into the frame, and only then does the delivery path get
 * to rewrite that frame into a call to a handler.
 *
 * The call NUMBER is stashed first because the answer overwrites it,
 * and a restarted system call needs it back.
 */
uint64_t syscall_dispatch(struct syscall_frame *f)
{
    struct thread *t = thread_current();

    if (t) t->sig_orig_rax = f->rax;

    /* A program making system calls is not a stall, however quiet the
       log is - the boot's user checks sleep and poll for seconds. */
    screenlog_progress();

    f->rax = dispatch_one(f);
    sig_check(f);
    return f->rax;
}

static uint64_t dispatch_one(struct syscall_frame *f)
{
    struct process *p = thread_current() ? thread_current()->proc : NULL;

    switch (f->rax) {
    case SYS_WRITE:  return sys_write(f->rdi, f->rsi, f->rdx);
    case SYS_READ:   return sys_read(f->rdi, f->rsi, f->rdx);
    case SYS_WRITEV: return sys_iov(f->rdi, f->rsi, f->rdx, 1);
    case SYS_READV:  return sys_iov(f->rdi, f->rsi, f->rdx, 0);
    case SYS_IOCTL:  return sys_ioctl(f->rdi, f->rsi, f->rdx);
    case SYS_CLOSE:  return (uint64_t)fd_close(me(), (int)f->rdi);

    /* ---- files ---- */

    case SYS_OPEN:
        return sys_openat((uint64_t)AT_FDCWD, f->rdi, f->rsi, f->rdx);
    case SYS_OPENAT:
        return sys_openat(f->rdi, f->rsi, f->rdx, f->r10);

    case SYS_LSEEK:
        return (uint64_t)fd_seek(me(), (int)f->rdi, (int64_t)f->rsi,
                                 (int)f->rdx);
    case SYS_PREAD:
        if (!f->rdx) return 0;
        if (!user_range_ok(f->rsi, f->rdx)) return (uint64_t)-14;
        return (uint64_t)fd_pread(me(), (int)f->rdi, (void *)f->rsi,
                                  f->rdx, (int64_t)f->r10);
    case SYS_PWRITE:
        if (!f->rdx) return 0;
        if (!user_range_ok(f->rsi, f->rdx)) return (uint64_t)-14;
        return (uint64_t)fd_pwrite(me(), (int)f->rdi, (const void *)f->rsi,
                                   f->rdx, (int64_t)f->r10);

    case SYS_FSTAT:
        if (!user_range_ok(f->rsi, sizeof(struct linux_stat)))
            return (uint64_t)-14;
        return (uint64_t)fd_fstat(me(), (int)f->rdi,
                                  (struct linux_stat *)f->rsi);

    /*
     * stat and lstat differ only over symbolic links, and no filesystem
     * here has any - so they are the same call, which is the honest
     * implementation rather than a shortcut.
     */
    case SYS_STAT:
    case SYS_LSTAT:
        return sys_statat((uint64_t)AT_FDCWD, f->rdi, f->rsi, 0);
    case SYS_NEWFSTATAT:
        return sys_statat(f->rdi, f->rsi, f->rdx, f->r10);
    case SYS_STATX:
        return sys_statx(f->rdi, f->rsi, f->rdx, f->r10, f->r8);

    case SYS_ACCESS:
    case SYS_FACCESSAT2: {
        char vfspath[VFS_MAX_PATH];
        int dirfd = (f->rax == SYS_ACCESS) ? AT_FDCWD : (int)(int32_t)f->rdi;
        uint64_t up = (f->rax == SYS_ACCESS) ? f->rdi : f->rsi;
        int64_t rc = path_in(up, dirfd, vfspath, sizeof(vfspath));

        if (rc != 0) return (uint64_t)rc;
        return (uint64_t)fd_access(vfspath, 0);
    }

    case SYS_GETDENTS64:
        if (!user_range_ok(f->rsi, f->rdx)) return (uint64_t)-14;
        return (uint64_t)fd_getdents(me(), (int)f->rdi, (void *)f->rsi,
                                     f->rdx);

    case SYS_MKDIR:
    case SYS_MKDIRAT: {
        char vfspath[VFS_MAX_PATH];
        int dirfd = (f->rax == SYS_MKDIR) ? AT_FDCWD : (int)(int32_t)f->rdi;
        uint64_t up = (f->rax == SYS_MKDIR) ? f->rdi : f->rsi;
        int64_t rc = path_in(up, dirfd, vfspath, sizeof(vfspath));

        if (rc != 0) return (uint64_t)rc;
        return vfs_mkdir(vfspath) == 0 ? 0 : (uint64_t)-30;
    }

    case SYS_UNLINK:
    case SYS_UNLINKAT: {
        char vfspath[VFS_MAX_PATH];
        int dirfd = (f->rax == SYS_UNLINK) ? AT_FDCWD : (int)(int32_t)f->rdi;
        uint64_t up = (f->rax == SYS_UNLINK) ? f->rdi : f->rsi;
        int64_t rc = path_in(up, dirfd, vfspath, sizeof(vfspath));

        if (rc != 0) return (uint64_t)rc;
        return vfs_unlink(vfspath) == 0 ? 0 : (uint64_t)-2;
    }

    /* Nothing here has symbolic links, so every path is itself. EINVAL
       is what readlink says about a file that is not one. */
    case SYS_READLINK:
    case SYS_READLINKAT:
        return (uint64_t)-22;

    case SYS_GETCWD:
        if (!user_range_ok(f->rdi, f->rsi)) return (uint64_t)-14;
        return (uint64_t)fd_getcwd(me(), (char *)f->rdi, f->rsi);

    case SYS_CHDIR: {
        char raw[FD_CWD_MAX];
        int64_t rc = copy_path(f->rdi, raw, sizeof(raw));

        if (rc != 0) return (uint64_t)rc;
        return (uint64_t)fd_chdir(me(), raw);
    }

    case SYS_DUP:
        return (uint64_t)fd_dup(me(), (int)f->rdi, -1, 0);
    case SYS_DUP2:
        return (uint64_t)fd_dup(me(), (int)f->rdi, (int)f->rsi, 0);
    case SYS_DUP3:
        if (f->rdi == f->rsi) return (uint64_t)-22;   /* dup3 refuses it */
        return (uint64_t)fd_dup(me(), (int)f->rdi, (int)f->rsi, (int)f->rdx);

    case SYS_FCNTL:
        return (uint64_t)fd_fcntl(me(), (int)f->rdi, (int)f->rsi, f->rdx);

    case SYS_PIPE:
    case SYS_PIPE2: {
        int pair[2];
        int64_t rc;

        if (!user_range_ok(f->rdi, 8)) return (uint64_t)-14;
        rc = fd_pipe(me(), pair, f->rax == SYS_PIPE2 ? (int)f->rsi : 0);
        if (rc != 0) return (uint64_t)rc;
        ((int *)f->rdi)[0] = pair[0];
        ((int *)f->rdi)[1] = pair[1];
        return 0;
    }

    /* ---- sockets ---- */

    case SYS_SOCKET:
        return (uint64_t)fd_socket(me(), (int)f->rdi, (int)f->rsi,
                                   (int)f->rdx);

    case SYS_BIND:
    case SYS_CONNECT: {
        struct sockaddr_in sa;
        int64_t s = sock_of(f->rdi);
        int64_t rc;

        if (s < 0) return (uint64_t)s;
        rc = addr_in(f->rsi, f->rdx, &sa);
        if (rc != 0) return (uint64_t)rc;

        return (uint64_t)(f->rax == SYS_BIND ? sock_bind((int)s, &sa)
                                             : sock_connect((int)s, &sa));
    }

    case SYS_LISTEN: {
        int64_t s = sock_of(f->rdi);

        if (s < 0) return (uint64_t)s;
        return (uint64_t)sock_listen((int)s, (int)f->rsi);
    }

    case SYS_ACCEPT:
    case SYS_ACCEPT4: {
        struct sockaddr_in from;
        int64_t s = sock_of(f->rdi);
        int64_t ns;

        if (s < 0) return (uint64_t)s;

        ns = sock_accept((int)s, &from);
        if (ns < 0) return (uint64_t)ns;

        /* The address goes out BEFORE the descriptor is handed over: if
           the caller's buffer is bad, the socket must not leak. */
        if (f->rsi) {
            int64_t rc = addr_out(f->rsi, f->rdx, &from);

            if (rc != 0) { sock_destroy((int)ns); return (uint64_t)rc; }
        }

        return (uint64_t)fd_adopt_sock(me(), (int)ns);
    }

    case SYS_SENDTO: {
        struct sockaddr_in to;
        int64_t s = sock_of(f->rdi);

        if (s < 0) return (uint64_t)s;
        if (f->rdx && !user_range_ok(f->rsi, f->rdx)) return (uint64_t)-14;

        if (f->r8) {
            if (addr_in(f->r8, f->r9, &to) != 0) return (uint64_t)-14;
            return (uint64_t)sock_send((int)s, (const void *)f->rsi, f->rdx,
                                       (int)f->r10, &to);
        }

        return (uint64_t)sock_send((int)s, (const void *)f->rsi, f->rdx,
                                   (int)f->r10, NULL);
    }

    case SYS_RECVFROM: {
        struct sockaddr_in from;
        int64_t s = sock_of(f->rdi);
        int64_t got;

        if (s < 0) return (uint64_t)s;
        if (f->rdx && !user_range_ok(f->rsi, f->rdx)) return (uint64_t)-14;

        got = sock_recv((int)s, (void *)f->rsi, f->rdx, (int)f->r10, &from);
        if (got < 0) return (uint64_t)got;

        if (f->r8) addr_out(f->r8, f->r9, &from);
        return (uint64_t)got;
    }

    case SYS_POLL:
    case SYS_PPOLL: {
        /*
         * The two differ only in how the timeout is spelled: poll
         * takes milliseconds in an int, ppoll a timespec pointer where
         * null means forever. The signal mask ppoll also takes is
         * ignored, because there are no signals until 12.19 - and
         * ignoring it is the behaviour a program gets when nothing
         * ever arrives to be masked.
         */
        uint64_t n = f->rsi;
        int64_t ms;

        if (n > 64) return (uint64_t)-22;       /* EINVAL */
        if (n && !user_range_ok(f->rdi, n * sizeof(struct pollfd)))
            return (uint64_t)-14;

        if (f->rax == SYS_POLL) {
            ms = (int64_t)(int32_t)f->rdx;
        } else if (!f->rdx) {
            ms = -1;
        } else {
            const struct timespec64 *ts;

            if (!user_range_ok(f->rdx, sizeof(*ts))) return (uint64_t)-14;
            ts = (const struct timespec64 *)f->rdx;
            ms = ts->sec * 1000 + ts->nsec / 1000000;
        }

        return (uint64_t)poll_do(proc_current(), (struct pollfd *)f->rdi,
                                 (uint32_t)n, ms);
    }

    case SYS_SELECT:
    case SYS_PSELECT6: {
        uint64_t bytes;
        int nfds = (int)f->rdi;
        int64_t ms;

        if (nfds < 0) return (uint64_t)-22;
        if (nfds > FD_MAX) nfds = FD_MAX;
        bytes = ((uint64_t)nfds + 7) / 8;

        if (f->rsi && !user_range_ok(f->rsi, bytes)) return (uint64_t)-14;
        if (f->rdx && !user_range_ok(f->rdx, bytes)) return (uint64_t)-14;
        if (f->r10 && !user_range_ok(f->r10, bytes)) return (uint64_t)-14;

        if (!f->r8) {
            ms = -1;
        } else if (f->rax == SYS_SELECT) {
            const struct timeval64 *tv;

            if (!user_range_ok(f->r8, sizeof(*tv))) return (uint64_t)-14;
            tv = (const struct timeval64 *)f->r8;
            ms = tv->sec * 1000 + tv->usec / 1000;
        } else {
            const struct timespec64 *ts;

            if (!user_range_ok(f->r8, sizeof(*ts))) return (uint64_t)-14;
            ts = (const struct timespec64 *)f->r8;
            ms = ts->sec * 1000 + ts->nsec / 1000000;
        }

        return (uint64_t)poll_select(proc_current(), nfds, (uint8_t *)f->rsi,
                                     (uint8_t *)f->rdx, (uint8_t *)f->r10, ms);
    }

    case SYS_EPOLL_CREATE:
    case SYS_EPOLL_CREATE1:
        return (uint64_t)fd_epoll_create(proc_current(), (int)f->rdi);

    case SYS_EPOLL_CTL: {
        int64_t ep = fd_epoll_of(proc_current(), (int)f->rdi);

        if (ep < 0) return (uint64_t)ep;

        /* EPOLL_CTL_DEL is the one that may pass a null event, and
           passing one anyway is what most programs do. */
        if (f->r10 && !user_range_ok(f->r10, sizeof(struct epoll_event)))
            return (uint64_t)-14;

        return (uint64_t)ep_ctl(proc_current(), (int)ep, (int)f->rsi,
                                (int)f->rdx,
                                (const struct epoll_event *)f->r10);
    }

    case SYS_EPOLL_WAIT:
    case SYS_EPOLL_PWAIT: {
        int64_t ep = fd_epoll_of(proc_current(), (int)f->rdi);
        int maxevents = (int)f->rdx;

        if (ep < 0) return (uint64_t)ep;
        if (maxevents <= 0 || maxevents > 64) return (uint64_t)-22;
        if (!user_range_ok(f->rsi,
                           (uint64_t)maxevents * sizeof(struct epoll_event)))
            return (uint64_t)-14;

        return (uint64_t)ep_wait(proc_current(), (int)ep,
                                 (struct epoll_event *)f->rsi, maxevents,
                                 (int64_t)(int32_t)f->r10);
    }

    case SYS_EVENTFD:
    case SYS_EVENTFD2:
        return (uint64_t)fd_eventfd(proc_current(), f->rdi,
                                    f->rax == SYS_EVENTFD2 ? (int)f->rsi : 0);

    case SYS_SENDMSG: return sys_sendmsg(f->rdi, f->rsi, f->rdx);
    case SYS_RECVMSG: return sys_recvmsg(f->rdi, f->rsi, f->rdx);

    case SYS_SHUTDOWN: {
        int64_t s = sock_of(f->rdi);

        if (s < 0) return (uint64_t)s;
        return (uint64_t)sock_shutdown((int)s, (int)f->rsi);
    }

    case SYS_GETSOCKNAME:
    case SYS_GETPEERNAME: {
        struct sockaddr_in sa;
        int64_t s = sock_of(f->rdi);
        int64_t rc;

        if (s < 0) return (uint64_t)s;
        rc = sock_name((int)s, &sa, f->rax == SYS_GETPEERNAME);
        if (rc != 0) return (uint64_t)rc;

        return (uint64_t)addr_out(f->rsi, f->rdx, &sa);
    }

    case SYS_SETSOCKOPT: {
        int64_t s = sock_of(f->rdi);

        if (s < 0) return (uint64_t)s;
        return (uint64_t)sock_setopt((int)s, (int)f->rsi, (int)f->rdx,
                                     (const void *)f->r10, (uint32_t)f->r8);
    }

    case SYS_GETSOCKOPT: {
        int64_t s = sock_of(f->rdi);
        uint32_t len;

        if (s < 0) return (uint64_t)s;
        if (!user_range_ok(f->r8, 4)) return (uint64_t)-14;
        len = *(uint32_t *)f->r8;
        if (len && !user_range_ok(f->r10, len)) return (uint64_t)-14;

        {
            int64_t rc = sock_getopt((int)s, (int)f->rsi, (int)f->rdx,
                                     (void *)f->r10, &len);

            *(uint32_t *)f->r8 = len;
            return (uint64_t)rc;
        }
    }

    /* ---- the ones that are a line each ---- */

    case SYS_UNAME:     return sys_uname(f->rdi);

    case SYS_CLOCK_GETTIME:   return sys_clock_gettime(f->rdi, f->rsi);
    case SYS_GETTIMEOFDAY:    return sys_gettimeofday(f->rdi, f->rsi);
    case SYS_TIME:
        if (f->rdi) {
            if (!user_range_ok(f->rdi, 8)) return (uint64_t)-14;
            *(int64_t *)f->rdi = rtc_unix_time();
        }
        return (uint64_t)rtc_unix_time();

    case SYS_NANOSLEEP:       return sys_nanosleep(f->rdi, f->rsi);

    case SYS_RESTART_SYSCALL: {
        /* Not a call a program ever makes. The signal path substitutes
           it for one that was interrupted and cannot simply be
           repeated. */
        struct thread *t = thread_current();

        if (!t) return (uint64_t)-22;
        return sleep_until(t->restart_deadline, 0);
    }
    case SYS_CLOCK_NANOSLEEP: return sys_nanosleep(f->rdx, f->r10);
    case SYS_GETRANDOM: return sys_getrandom(f->rdi, f->rsi, f->rdx);

    /*
     * There is one user and it is root, because there is no login, no
     * password file and nothing to be a different user FROM. Answering
     * zero is honest; refusing would stop a libc that only wanted to
     * know whether to look in a home directory.
     */
    case SYS_GETUID:
    case SYS_GETEUID:
    case SYS_GETGID:
    case SYS_GETEGID:
    case SYS_GETPPID:
        return 0;

    case SYS_MADVISE:
        return 0;               /* advice, and this kernel takes none */

    case SYS_PRLIMIT64:
        /* Asked at startup by every glibc program. Refusing to say is
           worse than saying there is no limit. */
        if (f->rdx) return (uint64_t)-22;
        if (f->r10) {
            struct { uint64_t cur, max; } *r = (void *)f->r10;

            if (!user_range_ok(f->r10, 16)) return (uint64_t)-14;
            r->cur = r->max = ~0ull;
        }
        return 0;

    case SYS_CLONE:  return sys_clone(f);
    case SYS_FUTEX:  return sys_futex(f->rdi, f->rsi, f->rdx, f->r10);

    case SYS_GETTID: {
        struct thread *t = thread_current();
        return t ? (uint64_t)t->tid : 0;
    }

    case SYS_SCHED_YIELD:
        thread_yield();
        return 0;

    case SYS_TKILL:
        /* One thread by name. This is how a libc implements abort and
           pthread_kill, and until 12.19 it answered ENOSYS. */
        return (uint64_t)sig_tkill((int)f->rdi, (int)f->rsi);

    case SYS_TGKILL:
        /* The same with the process named as well, which is how a
           caller guards against a thread id that has been reused. With
           one process the group is only ever ours. */
        if ((int)f->rdi > 0 && p && (int)f->rdi != p->id)
            return (uint64_t)-3;
        return (uint64_t)sig_tkill((int)f->rsi, (int)f->rdx);

    case SYS_EXIT:
        /* This thread only. With more than one in a process that is a
           different thing from ending the process, and a libc relies on
           the difference: it is how a thread function returns. */
        return sys_exit(f->rdi);

    case SYS_EXIT_GROUP:
        /*
         * The status is the process's here, whoever is left. Before
         * 37.2 step 4 proc_kill_others left this thread the last one and
         * sys_exit's own rule recorded it; a thread running on another
         * processor is now only told to go, so it still counts, and that
         * rule recorded nothing - the boot then read the PREVIOUS
         * program's status and called a failing one OK.
         */
        if (p) {
            proc_kill_others(p);
            p->status = (int)(f->rdi & 0xFF) << 8;
            syscall_note_exit(p, (int)(f->rdi & 0xFF));
        }
        thread_exit();
        return 0;                   /* not reached */

    /* ---- processes ---- */

    case SYS_EXECVE:
        if (!p) return (uint64_t)-22;
        return (uint64_t)exec_execve(p, (const char *)f->rdi,
                                     f->rsi, f->rdx, f);

    case SYS_FORK:
        return (uint64_t)exec_fork(p, f);

    case SYS_VFORK:
        /*
         * The classic spelling, which shares the address space AND the
         * stack. Refused: a child running on its parent's stack
         * unwinds frames the parent will return through, and the only
         * thing that makes that survivable on a real system is that
         * the child does nothing but exec. musl uses the clone form
         * above, which supplies a stack, so nothing here needs this.
         */
        return (uint64_t)-38;

    case SYS_WAIT4:
        return (uint64_t)exec_wait(p, (int)f->rdi, f->rsi, (int)f->rdx);

    case SYS_SET_ROBUST_LIST:
        /* A libc registers a list of locks to release if a thread dies
           holding one. Answering yes and doing nothing is what every
           small kernel does; the alternative is robust futexes. */
        return 0;

    case SYS_SET_TID: {
        /* Where to clear this thread's id when it ends. Recorded now
           rather than ignored, because pthread_join waits on it. */
        struct thread *t = thread_current();

        if (t) t->clear_tid = f->rdi;
        return t ? (uint64_t)t->tid : 1;
    }

    /* ---- signals ---- */

    case SYS_RT_SIGACTION: {
        struct k_sigaction act, old;
        int64_t rc;

        /*
         * The size of a sigset is the fourth argument and musl passes
         * 8. Anything else is a program built against a different
         * kernel's idea of how many signals there are, and guessing
         * would silently truncate a mask.
         */
        if (f->r10 != 8) return (uint64_t)-22;

        if (f->rsi) {
            if (!user_range_ok(f->rsi, sizeof(act))) return (uint64_t)-14;
            act = *(const struct k_sigaction *)f->rsi;
        }
        if (f->rdx && !user_range_ok(f->rdx, sizeof(old)))
            return (uint64_t)-14;

        rc = sig_action((int)f->rdi, f->rsi ? &act : NULL,
                        f->rdx ? &old : NULL);

        if (rc == 0 && f->rdx) *(struct k_sigaction *)f->rdx = old;
        return (uint64_t)rc;
    }

    case SYS_RT_SIGPROCMASK: {
        uint64_t set, old;
        int64_t rc;

        if (f->r10 != 8) return (uint64_t)-22;

        if (f->rsi) {
            if (!user_range_ok(f->rsi, 8)) return (uint64_t)-14;
            set = *(const uint64_t *)f->rsi;
        }
        if (f->rdx && !user_range_ok(f->rdx, 8)) return (uint64_t)-14;

        rc = sig_procmask((int)f->rdi, f->rsi ? &set : NULL, &old);
        if (rc == 0 && f->rdx) *(uint64_t *)f->rdx = old;
        return (uint64_t)rc;
    }

    case SYS_RT_SIGPENDING: {
        uint64_t out;
        int64_t rc;

        if (f->rsi != 8) return (uint64_t)-22;
        if (!user_range_ok(f->rdi, 8)) return (uint64_t)-14;

        rc = sig_pending_set(&out);
        if (rc == 0) *(uint64_t *)f->rdi = out;
        return (uint64_t)rc;
    }

    case SYS_RT_SIGSUSPEND: {
        uint64_t mask;

        if (f->rsi != 8) return (uint64_t)-22;
        if (!user_range_ok(f->rdi, 8)) return (uint64_t)-14;

        mask = *(const uint64_t *)f->rdi;
        return (uint64_t)sig_suspend(mask);
    }

    case SYS_RT_SIGRETURN:
        /*
         * The one call that does not return to its caller: it puts the
         * whole machine back the way the signal frame remembers it, so
         * what it "returns" is whatever the interrupted call was going
         * to.
         */
        return sig_return(f);

    case SYS_SIGALTSTACK: {
        struct k_stack ss, old;
        int64_t rc;

        if (f->rdi) {
            if (!user_range_ok(f->rdi, sizeof(ss))) return (uint64_t)-14;
            ss = *(const struct k_stack *)f->rdi;
        }
        if (f->rsi && !user_range_ok(f->rsi, sizeof(old)))
            return (uint64_t)-14;

        rc = sig_altstack(f->rdi ? &ss : NULL, f->rsi ? &old : NULL);
        if (rc == 0 && f->rsi) *(struct k_stack *)f->rsi = old;
        return (uint64_t)rc;
    }

    case SYS_KILL:
        return (uint64_t)sig_kill((int)f->rdi, (int)f->rsi);

    case SYS_ALARM:
        return (uint64_t)sig_alarm((uint32_t)f->rdi);

    case SYS_SETITIMER: {
        struct k_itimerval nv, old;
        int64_t rc;

        if (f->rsi) {
            if (!user_range_ok(f->rsi, sizeof(nv))) return (uint64_t)-14;
            nv = *(const struct k_itimerval *)f->rsi;
        }
        if (f->rdx && !user_range_ok(f->rdx, sizeof(old)))
            return (uint64_t)-14;

        rc = sig_setitimer((int)f->rdi, f->rsi ? &nv : NULL, &old);
        if (rc == 0 && f->rdx) *(struct k_itimerval *)f->rdx = old;
        return (uint64_t)rc;
    }

    case SYS_GETITIMER: {
        struct k_itimerval out;
        int64_t rc;

        if (!user_range_ok(f->rsi, sizeof(out))) return (uint64_t)-14;
        rc = sig_getitimer((int)f->rdi, &out);
        if (rc == 0) *(struct k_itimerval *)f->rsi = out;
        return (uint64_t)rc;
    }

    case SYS_PAUSE:
        /* Wait for a signal with the mask exactly as it is. sigsuspend
           with the current mask is that, and sharing the code means
           sharing the window it closes. */
        return (uint64_t)sig_suspend(thread_current()
                                     ? thread_current()->sig_blocked : 0);

    case SYS_MMAP:
        if (!p) return (uint64_t)-12;

        /*
         * The fifth argument is a file descriptor, and until 12.21 it had
         * to be -1 because there were no files. There are now, and a
         * dynamic linker maps one per shared object - see vma_mmap.
         */
        return vma_mmap(p, f->rdi, f->rsi, (uint32_t)f->rdx,
                        (uint32_t)f->r10, (int)(int64_t)f->r8,
                        (int64_t)f->r9);

    case SYS_MUNMAP:
        return p ? vma_munmap(p, f->rdi, f->rsi) : (uint64_t)-12;

    case SYS_MPROTECT:
        return p ? vma_mprotect(p, f->rdi, f->rsi, (uint32_t)f->rdx)
                 : (uint64_t)-12;

    case SYS_BRK:
        return p ? vma_brk(p, f->rdi) : (uint64_t)-12;

    case SYS_ARCH_PRCTL:
        return sys_arch_prctl(f->rdi, f->rsi);

    case SYS_GETPID: {
        struct thread *t = thread_current();
        return t && t->proc ? (uint64_t)t->proc->id : 0;
    }
    case SYS_GETCPU: {
        /* Which processor this is, and NUMA node nought: musl's
           sched_getcpu, which hellosmp asks (37.2 step 4). */
        uint32_t c = (uint32_t)(cpu_index() < 0 ? 0 : cpu_index()), z = 0;

        if (f->rdi && !user_range_ok(f->rdi, 4)) return (uint64_t)-14;
        if (f->rsi && !user_range_ok(f->rsi, 4)) return (uint64_t)-14;
        if (f->rdi) *(uint32_t *)f->rdi = c;
        if (f->rsi) *(uint32_t *)f->rsi = z;
        return 0;
    }
    default:
        /*
         * Named, counted, and reported once rather than on every call.
         * See sysname.c: this is the instrument the Linux-personality
         * route depends on, because "openat is not implemented" says
         * what to build next where "call 257" sends you to a table.
         */
        syscall_missing(f->rax);
        return (uint64_t)-38;       /* ENOSYS */
    }
}

int syscall_last_exit(void) { return g_last_exit; }
int syscall_exit_count(void) { return g_exited; }
