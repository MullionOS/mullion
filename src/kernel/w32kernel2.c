/*
 * w32kernel2.c - the rest of KERNEL32 a Win32s C runtime asks for, stage
 * 2: what the Photoshop disc's MSVCRT10.DLL and CRTDLL.DLL import beyond
 * what Open Watcom's runtime does - directories and the file search, the
 * time, the heap, string types and case mapping, and the calls that only
 * exist to be refused under Win32s. w32kernel.c is the first half.
 *
 * THE HEAP. MSVCRT10's malloc is HeapAlloc a block at a time, so this is
 * a real allocator rather than a page per call: arenas of a megabyte, each
 * a VirtualAlloc block of the region's, carved first-fit into blocks with
 * an eight-byte header - the size and a mark - and a freed block merged
 * with a free one after it. Every heap shares the one set of arenas, which
 * is what Win32s's single address space made of them anyway; HeapDestroy
 * gives nothing back, and a program's whole region goes when it ends.
 */

#include "win32.h"
#include "vfs.h"
#include "kalloc.h"
#include "dosfs.h"
#include "rtc.h"
#include "timer.h"
#include "serial.h"
#include "dialog.h"
#include "win16kernel.h"

#define INVALID 0xFFFFFFFFu
#define E_FILE_NOT_FOUND  2u
#define E_FILE_EXISTS     80u
#define E_PATH_NOT_FOUND  3u
#define E_ACCESS_DENIED   5u
#define E_INVALID_HANDLE  6u
#define E_NOT_ENOUGH_MEM  8u
#define E_NO_MORE_FILES   18u
#define E_NOT_SUPPORTED   50u
#define E_INVALID_PARAM   87u
#define E_INSUFFICIENT    122u

uint32_t w32_set_error(uint32_t err);   /* w32kernel.c's last error */

static uint32_t fail(uint32_t err, uint32_t ret)
{
    w32_set_error(err);
    return ret;
}

static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static uint32_t get16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static uint32_t get32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}

static const char *arg_str(uint32_t a) { return a ? w32_str(a) : 0; }

static uint32_t copy_out(uint32_t to, uint32_t max, const char *s)
{
    uint32_t n = 0, i;
    char *d;

    while (s[n]) n++;
    if (n + 1 > max) return n + 1;              /* the size it needs */
    d = (char *)w32_mem(to, n + 1);
    if (!d) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i <= n; i++) d[i] = s[i];
    return n;
}

/* ---- the heap ------------------------------------------------------ */

#define ARENA      (1024u * 1024)
#define HDR        8u
#define USED       0x80000000u
#define MAX_ARENAS 64
#define HEAP_ZERO  0x08u

static struct { uint32_t at, size; } g_arena[MAX_ARENAS];
static int g_narenas;


static uint32_t new_arena(uint32_t need)
{
    uint32_t size = need > ARENA ? (need + 0xFFFF) & ~0xFFFFu : ARENA, at;
    uint8_t *p;

    if (g_narenas == MAX_ARENAS) return 0;
    at = w32_reserve(0, size, W32_BLOCK);
    if (!at) return 0;
    p = (uint8_t *)w32_mem(at, HDR);
    put32(p, size);                             /* one free block */
    put32(p + 4, 0);
    g_arena[g_narenas].at = at;
    g_arena[g_narenas].size = size;
    g_narenas++;
    return at;
}

static uint32_t heap_alloc(uint32_t n, int zero)
{
    uint32_t want = ((n ? n : 1) + HDR + 7) & ~7u;
    int a, pass;

    for (pass = 0; pass < 2; pass++) {
        for (a = 0; a < g_narenas; a++) {
            uint32_t at = g_arena[a].at, end = at + g_arena[a].size;

            while (at < end) {
                uint8_t *h = (uint8_t *)w32_mem(at, HDR);
                uint32_t size = get32(h) & ~USED;

                if (!size) break;               /* never: a broken arena */
                if (!(get32(h) & USED) && size >= want) {
                    if (size - want >= 32) {    /* split off the rest */
                        uint8_t *r = (uint8_t *)w32_mem(at + want, HDR);
                        put32(r, size - want);
                        put32(r + 4, 0);
                        size = want;
                    }
                    put32(h, size | USED);
                    put32(h + 4, n);
                    if (zero) {
                        uint8_t *d = (uint8_t *)w32_mem(at + HDR, size - HDR);
                        uint32_t i;
                        for (i = 0; i < size - HDR; i++) d[i] = 0;
                    }
                    return at + HDR;
                }
                at += size;
            }
        }
        if (!new_arena(want)) break;
    }
    return 0;
}

static int arena_of(uint32_t p)
{
    int a;

    for (a = 0; a < g_narenas; a++)
        if (p >= g_arena[a].at + HDR && p < g_arena[a].at + g_arena[a].size)
            return a;
    return -1;
}

static int heap_free(uint32_t p)
{
    int a = arena_of(p);
    uint8_t *h, *nx;
    uint32_t size;

    if (a < 0) return -1;
    h = (uint8_t *)w32_mem(p - HDR, HDR);
    if (!(get32(h) & USED)) return -1;
    size = get32(h) & ~USED;
    /* merge with a free block after it */
    if (p - HDR + size < g_arena[a].at + g_arena[a].size) {
        nx = (uint8_t *)w32_mem(p - HDR + size, HDR);
        if (!(get32(nx) & USED)) size += get32(nx);
    }
    put32(h, size);
    put32(h + 4, 0);
    return 0;
}

static uint32_t heap_size(uint32_t p)
{
    uint8_t *h;

    if (arena_of(p) < 0) return INVALID;
    h = (uint8_t *)w32_mem(p - HDR, HDR);
    return (get32(h) & USED) ? get32(h + 4) : INVALID;
}

/* The same heap for the Global calls, in w32kernel3.c. */
uint32_t w32_heap_alloc(uint32_t n, int zero) { return heap_alloc(n, zero); }
int      w32_heap_free(uint32_t p) { return heap_free(p); }
uint32_t w32_heap_size(uint32_t p) { return heap_size(p); }

uint32_t w32_heap_realloc(uint32_t p, uint32_t n, int zero)
{
    uint32_t old = heap_size(p), q, i;
    uint8_t *d, *s;

    if (old == INVALID) return 0;
    q = heap_alloc(n, zero);
    if (!q) return 0;
    d = (uint8_t *)w32_mem(q, n ? n : 1);
    s = (uint8_t *)w32_mem(p, old ? old : 1);
    for (i = 0; d && s && i < old && i < n; i++) d[i] = s[i];
    heap_free(p);
    return q;
}

#define HEAP_HANDLE 0x00040000u
uint32_t W32GetProcessHeap(const uint32_t *a) { (void)a; return HEAP_HANDLE; }
uint32_t W32HeapCreate(const uint32_t *a) { (void)a; return HEAP_HANDLE + 0x10; }
uint32_t W32HeapDestroy(const uint32_t *a) { (void)a; return 1; }

uint32_t W32HeapAlloc(const uint32_t *a)
{
    uint32_t p = heap_alloc(a[2], (a[1] & HEAP_ZERO) != 0);

    return p ? p : fail(E_NOT_ENOUGH_MEM, 0);
}

uint32_t W32HeapFree(const uint32_t *a)
{
    if (!a[2]) return 1;
    return heap_free(a[2]) == 0 ? 1 : fail(E_INVALID_PARAM, 0);
}

uint32_t W32HeapSize(const uint32_t *a) { return heap_size(a[2]); }

uint32_t W32HeapReAlloc(const uint32_t *a)
{
    uint32_t old = heap_size(a[2]), p, i;
    uint8_t *d, *s;

    if (old == INVALID) return fail(E_INVALID_PARAM, 0);
    p = heap_alloc(a[3], (a[1] & HEAP_ZERO) != 0);
    if (!p) return fail(E_NOT_ENOUGH_MEM, 0);
    d = (uint8_t *)w32_mem(p, a[3] ? a[3] : 1);
    s = (uint8_t *)w32_mem(a[2], old ? old : 1);
    for (i = 0; i < old && i < a[3]; i++) d[i] = s[i];
    heap_free(a[2]);
    return p;
}

/* ---- the time ------------------------------------------------------ */
/*
 * FILETIME is hundreds of nanoseconds since 1601, SYSTEMTIME eight words.
 * The machine's clock is local time and Win32s had no time zones, so the
 * system time and the local time are one clock here.
 */

#define EPOCH_1601 11644473600LL

static void put_filetime(uint8_t *ft, int64_t t)
{
    uint64_t v = (uint64_t)(t + EPOCH_1601) * 10000000ull;

    put32(ft, (uint32_t)v);
    put32(ft + 4, (uint32_t)(v >> 32));
}

static int64_t get_filetime(const uint8_t *ft)
{
    uint64_t v = (uint64_t)get32(ft) | (uint64_t)get32(ft + 4) << 32;

    return (int64_t)(v / 10000000ull) - EPOCH_1601;
}

static void put_systime(uint8_t *st, int64_t t, uint32_t ms)
{
    struct rtc_time c;
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;

    rtc_civil_from_time(t, &c);
    put16(st + 0, c.year);
    put16(st + 2, c.month);
    put16(st + 4, (uint32_t)(((days % 7) + 11) % 7));   /* 1970 was a Thursday */
    put16(st + 6, c.day);
    put16(st + 8, c.hour);
    put16(st + 10, c.minute);
    put16(st + 12, c.second);
    put16(st + 14, ms);
}

static int64_t get_systime(const uint8_t *st)
{
    return rtc_time_from_civil((int)get16(st), (int)get16(st + 2),
                               (int)get16(st + 6), (int)get16(st + 8),
                               (int)get16(st + 10), (int)get16(st + 12));
}

static uint32_t now_time(const uint32_t *a)
{
    uint8_t *st = (uint8_t *)w32_mem(a[0], 16);

    if (st) put_systime(st, rtc_unix_time(), timer_ms() % 1000);
    return 0;
}

uint32_t W32GetSystemTime(const uint32_t *a) { return now_time(a); }
uint32_t W32GetLocalTime(const uint32_t *a) { return now_time(a); }

uint32_t W32SetLocalTime(const uint32_t *a)
{
    const uint8_t *st = (const uint8_t *)w32_mem(a[0], 16);
    struct rtc_time c;

    if (!st) return fail(E_INVALID_PARAM, 0);
    c.year = (uint16_t)get16(st); c.month = (uint8_t)get16(st + 2);
    c.day = (uint8_t)get16(st + 6); c.hour = (uint8_t)get16(st + 8);
    c.minute = (uint8_t)get16(st + 10); c.second = (uint8_t)get16(st + 12);
    c.valid = 1;
    return rtc_set(&c) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

uint32_t W32FileTimeToSystemTime(const uint32_t *a)
{
    const uint8_t *ft = (const uint8_t *)w32_mem(a[0], 8);
    uint8_t *st = (uint8_t *)w32_mem(a[1], 16);

    if (!ft || !st) return fail(E_INVALID_PARAM, 0);
    put_systime(st, get_filetime(ft), 0);
    return 1;
}

uint32_t W32SystemTimeToFileTime(const uint32_t *a)
{
    const uint8_t *st = (const uint8_t *)w32_mem(a[0], 16);
    uint8_t *ft = (uint8_t *)w32_mem(a[1], 8);

    if (!ft || !st) return fail(E_INVALID_PARAM, 0);
    put_filetime(ft, get_systime(st));
    return 1;
}

/* No zone: a bias of nought and TIME_ZONE_ID_UNKNOWN, 172 bytes of it. */
uint32_t W32GetTimeZoneInformation(const uint32_t *a)
{
    uint8_t *z = (uint8_t *)w32_mem(a[0], 172);
    uint32_t i;

    if (z) for (i = 0; i < 172; i++) z[i] = 0;
    return 0;
}

uint32_t W32GetTickCount(const uint32_t *a) { (void)a; return timer_ms(); }

/*
 * Sleep gives the processor up, as Win32s's did by yielding its task:
 * nought is one Yield, anything else Yields until the time is up.
 */
uint32_t W32Sleep(const uint32_t *a)
{
    uint32_t until = timer_ms() + a[0];

    do W16Yield(); while ((int32_t)(timer_ms() - until) < 0);
    return 0;
}

/* ---- the environment and the start ----------------------------------- */

static uint32_t g_env, g_error_mode;

uint32_t W32GetEnvironmentStrings(const uint32_t *a)
{
    uint32_t env = g_env;
    char block[160];
    const char *sys = vfs_system_dir();
    uint32_t n = 0, i;
    char *d;

    (void)a;
    if (env) return env;
    {
        const char *parts[] = { "PATH=", sys ? sys : "C:\\", "", "TEMP=C:\\", "", "" };
        int p;

        for (p = 0; p < 6 && n < sizeof(block) - 2; p++) {
            for (i = 0; parts[p][i] && n < sizeof(block) - 2; i++) block[n++] = parts[p][i];
            if (p == 1 || p == 3 || p == 5) block[n++] = 0;
        }
        block[n++] = 0;
    }
    env = g_env = w32_kdata(n);
    d = (char *)w32_mem(env, n);
    if (!d) return 0;
    for (i = 0; i < n; i++) d[i] = block[i];
    return env;
}

/* STARTUPINFO, sixty-eight bytes, nothing asked for. */
uint32_t W32GetStartupInfoA(const uint32_t *a)
{
    uint8_t *s = (uint8_t *)w32_mem(a[0], 68);
    uint32_t i;

    if (!s) return 0;
    for (i = 0; i < 68; i++) s[i] = 0;
    put32(s, 68);
    return 0;
}

uint32_t W32SetErrorMode(const uint32_t *a)
{
    uint32_t old = g_error_mode;

    g_error_mode = a[0];
    return old;
}

uint32_t W32Beep(const uint32_t *a) { (void)a; return 1; }

uint32_t W32FatalAppExitA(const uint32_t *a)
{
    const char *m = arg_str(a[1]);

    kprintf("w32: FatalAppExit: %s\n", m ? m : "(no message)");
    if (m) MessageBox(0, m, "Fatal Application Exit", 0x10);
    w32_exit(0xFF);
}

/* Win32s could not start a Win32 process with a handle to wait on, nor
   make a pipe or duplicate a handle: refused, as programs expected. */
uint32_t W32CreateProcessA(const uint32_t *a) { (void)a; return fail(E_NOT_SUPPORTED, 0); }
uint32_t W32GetExitCodeProcess(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }
uint32_t W32CreatePipe(const uint32_t *a) { (void)a; return fail(E_NOT_SUPPORTED, 0); }
uint32_t W32DuplicateHandle(const uint32_t *a) { (void)a; return fail(E_NOT_SUPPORTED, 0); }
uint32_t W32WaitForSingleObject(const uint32_t *a) { (void)a; return 0; }

/* The console, which Win32s did not have. */
uint32_t W32GetNumberOfConsoleInputEvents(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }
uint32_t W32PeekConsoleInputA(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }
uint32_t W32ReadConsoleA(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }

/*
 * RaiseException(code, flags, count, arguments): dispatched to the
 * program's own handler chain at FS:0, by seh32.S in the program, as a
 * fault is. RtlUnwind is the walk's other half and runs there too. See
 * win32.c's seh_raise.
 */
uint32_t W32RaiseException(const uint32_t *a)
{
    const uint32_t *info = 0;
    uint32_t n = a[2] > 15 ? 15 : a[2];

    if (n) info = (const uint32_t *)w32_mem(a[3], 4 * n);
    if (!info) n = 0;
    w32_raise(a[0], a[1], n, info);
    return 0;
}

uint32_t W32RtlUnwind(const uint32_t *a) { (void)a; w32_unwind(); return 0; }

/* ---- directories, and finding files --------------------------------- */

static const char *full(uint32_t a, char *buf, int max)
{
    const char *n = arg_str(a);

    return n ? dos_resolve(n, buf, max) : 0;
}

uint32_t W32GetCurrentDirectoryA(const uint32_t *a)
{
    char d[VFS_MAX_PATH];
    const char *c = dos_curdir();
    int n = 0;

    while (c[n] && n < (int)sizeof(d) - 1) { d[n] = c[n]; n++; }
    if (n > 3 && d[n - 1] == '\\') n--;         /* C:\DIR, but C:\ */
    d[n] = 0;
    return copy_out(a[1], a[0], d);
}

uint32_t W32SetCurrentDirectoryA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));
    struct vfs_dirent st;

    if (!p) return fail(E_INVALID_PARAM, 0);
    if (!(p[1] == ':' && (p[2] == 0 || (p[2] == '\\' && p[3] == 0)))
        && (vfs_stat(p, &st) != 0 || !(st.attr & VFS_ATTR_DIRECTORY)))
        return fail(E_PATH_NOT_FOUND, 0);
    dos_chdir(p);
    return 1;
}

uint32_t W32GetFullPathNameA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));
    uint32_t n, last = 0, i;

    if (!p) return fail(E_INVALID_PARAM, 0);
    n = copy_out(a[2], a[1], p);
    if (n >= a[1]) return n;
    for (i = 0; p[i]; i++) if (p[i] == '\\') last = i + 1;
    if (a[3]) {
        uint8_t *fp = (uint8_t *)w32_mem(a[3], 4);
        if (fp) put32(fp, a[2] + last);
    }
    return n;
}

uint32_t W32CreateDirectoryA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));

    if (!p) return fail(E_INVALID_PARAM, 0);
    return vfs_mkdir(p) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

uint32_t W32RemoveDirectoryA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));

    if (!p) return fail(E_INVALID_PARAM, 0);
    return vfs_unlink(p) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

uint32_t W32MoveFileA(const uint32_t *a)
{
    char b1[VFS_MAX_PATH], b2[VFS_MAX_PATH];
    const char *f = full(a[0], b1, sizeof(b1)), *t = full(a[1], b2, sizeof(b2));

    if (!f || !t) return fail(E_INVALID_PARAM, 0);
    return vfs_rename(f, t) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

/* CopyFileA(from, to, fail_if_exists): the whole file read and written,
   keeping its date and attributes, as Windows' copy does. A file of more
   than thirty-two megabytes is refused: the region a Win32s program runs in
   is no larger, so nothing it could make is bigger. */
uint32_t W32CopyFileA(const uint32_t *a)
{
    char b1[VFS_MAX_PATH], b2[VFS_MAX_PATH];
    const char *f = full(a[0], b1, sizeof(b1)), *t = full(a[1], b2, sizeof(b2));
    struct vfs_dirent st;
    struct vfs_file *out;
    uint8_t *data;
    uint32_t n = 0;
    int ok;

    if (!f || !t) return fail(E_INVALID_PARAM, 0);
    if (vfs_stat(f, &st) != 0) return fail(E_FILE_NOT_FOUND, 0);
    if (a[2] && vfs_stat(t, &st) == 0) return fail(E_FILE_EXISTS, 0);
    data = vfs_read_all(f, 32u << 20, &n, 0);
    if (!data && st.size) return fail(E_NOT_ENOUGH_MEM, 0);
    vfs_stat(f, &st);
    if (vfs_create(t, &out) != 0) {
        if (data) kfree(data);
        return fail(E_ACCESS_DENIED, 0);
    }
    ok = !n || vfs_write(out, data, n) == (int)n;
    if (st.mtime) vfs_set_mtime(out, st.mtime);
    vfs_close(out);
    if (data) kfree(data);
    if (!ok) return fail(E_ACCESS_DENIED, 0);
    if (st.attr & 0x27) vfs_setattr(t, (uint8_t)(st.attr & 0x27));
    return 1;
}

/* FILE_ATTRIBUTE_NORMAL is 0x80, and what a file with none of the others
   is said to have. */
uint32_t W32GetFileAttributesA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));
    struct vfs_dirent st;

    if (!p) return fail(E_INVALID_PARAM, INVALID);
    if (p[1] == ':' && p[2] == '\\' && !p[3]) return VFS_ATTR_DIRECTORY;
    if (vfs_stat(p, &st) != 0) return fail(E_FILE_NOT_FOUND, INVALID);
    return st.attr ? st.attr : 0x80u;
}

uint32_t W32SetFileAttributesA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));

    if (!p) return fail(E_INVALID_PARAM, 0);
    return vfs_setattr(p, (uint8_t)(a[1] & 0x27)) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

static int drive_of(uint32_t a)
{
    const char *r = arg_str(a);
    char c;

    if (!r) {
        const char *cd = dos_curdir();
        c = cd[0];
    } else c = r[0];
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    return c >= 'A' && c <= 'Z' ? c : 0;
}

/* DRIVE_FIXED for a mounted volume, DRIVE_NO_ROOT_DIR for none. */
uint32_t W32GetDriveTypeA(const uint32_t *a)
{
    uint32_t c, t, f;
    int d = drive_of(a[0]);

    return d && vfs_space((char)d, &c, &t, &f) == 0 ? 3 : 1;
}

uint32_t W32GetLogicalDrives(const uint32_t *a)
{
    uint32_t mask = 0, c, t, f;
    int d;

    (void)a;
    for (d = 0; d < 26; d++)
        if (vfs_space((char)('A' + d), &c, &t, &f) == 0) mask |= 1u << d;
    return mask;
}

uint32_t W32GetDiskFreeSpaceA(const uint32_t *a)
{
    uint32_t c, t, f;
    int d = drive_of(a[0]);
    uint8_t *p;

    if (!d || vfs_space((char)d, &c, &t, &f) != 0) return fail(E_PATH_NOT_FOUND, 0);
    if ((p = (uint8_t *)w32_mem(a[1], 4)) != 0) put32(p, c / 512);
    if ((p = (uint8_t *)w32_mem(a[2], 4)) != 0) put32(p, 512);
    if ((p = (uint8_t *)w32_mem(a[3], 4)) != 0) put32(p, f);
    if ((p = (uint8_t *)w32_mem(a[4], 4)) != 0) put32(p, t);
    return 1;
}

/*
 * A search: the directory, the pattern - matched against the 8.3 name,
 * which is all Win32s's file system had - and where it has got to. A
 * handle is the slot's index past FIND_BASE.
 */
#define MAX_FINDS 8
#define FIND_BASE 0x200u
static struct { int used, index; char dir[VFS_MAX_PATH], pat[16]; } g_find[MAX_FINDS];

/* Every run starts with none of this half's state. */
void w32_kernel2_start(void)
{
    int i;

    g_narenas = 0;
    g_env = 0;
    g_error_mode = 0;
    for (i = 0; i < MAX_FINDS; i++) g_find[i].used = 0;
}

/* WIN32_FIND_DATAA: attributes, three FILETIMEs, the size, two reserved
   words, the name in 260 bytes and the short one in 14. */
static void put_find(uint8_t *fd, const struct vfs_dirent *e)
{
    uint32_t i;

    for (i = 0; i < 318; i++) fd[i] = 0;
    put32(fd, e->attr ? e->attr : 0x80u);
    put_filetime(fd + 4, e->mtime);
    put_filetime(fd + 12, e->mtime);
    put_filetime(fd + 20, e->mtime);
    put32(fd + 28, (uint32_t)(e->size >> 32));
    put32(fd + 32, (uint32_t)e->size);
    for (i = 0; e->name[i] && i < 259; i++) fd[44 + i] = (uint8_t)e->name[i];
}

static uint32_t find_next(int s, uint8_t *fd)
{
    struct vfs_dirent e;

    while (vfs_readdir(g_find[s].dir, g_find[s].index++, &e) == 0)
        if (!(e.attr & VFS_ATTR_VOLUME) && vfs_match_dos(g_find[s].pat, e.name)) {
            put_find(fd, &e);
            return 1;
        }
    return 0;
}

uint32_t W32FindFirstFileA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *p = full(a[0], buf, sizeof(buf));
    uint8_t *fd = (uint8_t *)w32_mem(a[1], 318);
    int s, i, cut = 0;

    if (!p || !fd) return fail(E_INVALID_PARAM, INVALID);
    for (s = 0; s < MAX_FINDS && g_find[s].used; s++) ;
    if (s == MAX_FINDS) return fail(E_NOT_ENOUGH_MEM, INVALID);
    for (i = 0; p[i]; i++) if (p[i] == '\\') cut = i;
    for (i = 0; i <= cut && i < VFS_MAX_PATH - 1; i++) g_find[s].dir[i] = p[i];
    g_find[s].dir[i] = 0;
    for (i = 0; p[cut + 1 + i] && i < 15; i++) g_find[s].pat[i] = p[cut + 1 + i];
    g_find[s].pat[i] = 0;
    g_find[s].index = 0;
    g_find[s].used = 1;
    if (!find_next(s, fd)) { g_find[s].used = 0; return fail(E_FILE_NOT_FOUND, INVALID); }
    return FIND_BASE + (uint32_t)s;
}

uint32_t W32FindNextFileA(const uint32_t *a)
{
    uint8_t *fd = (uint8_t *)w32_mem(a[1], 318);
    uint32_t s = a[0] - FIND_BASE;

    if (s >= MAX_FINDS || !g_find[s].used || !fd) return fail(E_INVALID_HANDLE, 0);
    return find_next((int)s, fd) ? 1 : fail(E_NO_MORE_FILES, 0);
}

uint32_t W32FindClose(const uint32_t *a)
{
    uint32_t s = a[0] - FIND_BASE;

    if (s >= MAX_FINDS || !g_find[s].used) return fail(E_INVALID_HANDLE, 0);
    g_find[s].used = 0;
    return 1;
}

/* ---- strings: types, case, comparison -------------------------------- */

static uint32_t ctype1(uint32_t c)
{
    uint32_t t = 0;

    if (c >= 'A' && c <= 'Z') t |= 0x001 | 0x100;
    if (c >= 'a' && c <= 'z') t |= 0x002 | 0x100;
    if (c >= '0' && c <= '9') t |= 0x004 | 0x080;
    if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= 0x080;
    if (c == ' ' || (c >= 9 && c <= 13)) t |= 0x008;
    if (c == ' ' || c == 9) t |= 0x040;
    if (c < 32 || c == 127) t |= 0x020;
    if (c > 32 && c < 127 && !(t & (0x100 | 0x004))) t |= 0x010;
    if (c >= 0xC0 && c <= 0xFF && c != 0xD7 && c != 0xF7)
        t |= 0x100 | (c >= 0xE0 ? 0x002 : 0x001);
    return t;
}

static uint32_t wide_len(uint32_t at)
{
    uint32_t n = 0;
    const uint8_t *w;

    while ((w = (const uint8_t *)w32_mem(at + 2 * n, 2)) != 0 && (w[0] | w[1])) n++;
    return n;
}

/* CT_CTYPE1 only, which is what a C runtime's isalpha table asks for. */
uint32_t W32GetStringTypeW(const uint32_t *a)
{
    uint32_t n = a[2] == INVALID ? wide_len(a[1]) + 1 : a[2], i;
    const uint8_t *s = (const uint8_t *)w32_mem(a[1], 2 * n);
    uint8_t *o = (uint8_t *)w32_mem(a[3], 2 * n);

    if (a[0] != 1) return fail(E_INVALID_PARAM, 0);
    if (!s || !o) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i < n; i++) put16(o + 2 * i, ctype1(get16(s + 2 * i)));
    return 1;
}

static uint32_t wcase(uint32_t c, int up)
{
    if (up && ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))) return c - 32;
    if (!up && ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7))) return c + 32;
    return c;
}

/* LCMAP_LOWERCASE 0x100 and LCMAP_UPPERCASE 0x200; nought asked for the
   size it would need. */
uint32_t W32LCMapStringW(const uint32_t *a)
{
    uint32_t n = a[3] == INVALID ? wide_len(a[2]) + 1 : a[3], i;
    const uint8_t *s = (const uint8_t *)w32_mem(a[2], 2 * n);
    uint8_t *o;

    if (!s) return fail(E_INVALID_PARAM, 0);
    if (!a[5]) return n;
    if (a[5] < n) return fail(E_INSUFFICIENT, 0);
    o = (uint8_t *)w32_mem(a[4], 2 * n);
    if (!o) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i < n; i++) {
        uint32_t c = get16(s + 2 * i);
        if (a[1] & 0x100) c = wcase(c, 0);
        if (a[1] & 0x200) c = wcase(c, 1);
        put16(o + 2 * i, c);
    }
    return n;
}

/* CSTR_LESS_THAN 1, CSTR_EQUAL 2, CSTR_GREATER_THAN 3; NORM_IGNORECASE 1. */
uint32_t W32CompareStringW(const uint32_t *a)
{
    uint32_t n1 = a[3] == INVALID ? wide_len(a[2]) : a[3];
    uint32_t n2 = a[5] == INVALID ? wide_len(a[4]) : a[5], i;
    const uint8_t *s1 = (const uint8_t *)w32_mem(a[2], 2 * n1 + 2);
    const uint8_t *s2 = (const uint8_t *)w32_mem(a[4], 2 * n2 + 2);

    if (!s1 || !s2) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i < n1 && i < n2; i++) {
        uint32_t x = get16(s1 + 2 * i), y = get16(s2 + 2 * i);
        if (a[1] & 1) { x = wcase(x, 0); y = wcase(y, 0); }
        if (x != y) return x < y ? 1 : 3;
    }
    return n1 == n2 ? 2 : n1 < n2 ? 1 : 3;
}

uint32_t W32IsValidCodePage(const uint32_t *a)
{
    return a[0] == 1252 || a[0] == 437 || a[0] == 850;
}

uint32_t W32GetUserDefaultLCID(const uint32_t *a) { (void)a; return 0x0409; }

/* Nothing about a locale is known here beyond its code page; a C runtime
   asked for more falls back to its own "C" locale, which is what Win32s's
   own stood for. */
uint32_t W32GetLocaleInfoW(const uint32_t *a) { (void)a; return fail(E_INVALID_PARAM, 0); }

/* ---- files, the rest ----------------------------------------------- */

struct vfs_file *w32_handle_file(uint32_t h);     /* w32kernel.c */

/* BY_HANDLE_FILE_INFORMATION, thirteen words. */
uint32_t W32GetFileInformationByHandle(const uint32_t *a)
{
    struct vfs_file *f = w32_handle_file(a[0]);
    uint8_t *o = (uint8_t *)w32_mem(a[1], 52);
    int64_t pos, size;
    uint32_t i;

    if (!f || !o) return fail(E_INVALID_HANDLE, 0);
    pos = vfs_seek64(f, 0, 1);
    size = vfs_seek64(f, 0, 2);
    vfs_seek64(f, pos, 0);
    for (i = 0; i < 52; i++) o[i] = 0;
    put32(o, 0x80);
    put32(o + 32, (uint32_t)((uint64_t)size >> 32));
    put32(o + 36, (uint32_t)size);
    put32(o + 40, 1);
    return 1;
}

uint32_t W32SetEndOfFile(const uint32_t *a)
{
    struct vfs_file *f = w32_handle_file(a[0]);

    if (!f) return fail(E_INVALID_HANDLE, 0);
    return vfs_truncate(f) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

uint32_t W32SetFileTime(const uint32_t *a)
{
    struct vfs_file *f = w32_handle_file(a[0]);
    const uint8_t *w = a[3] ? (const uint8_t *)w32_mem(a[3], 8) : 0;

    if (!f) return fail(E_INVALID_HANDLE, 0);
    if (w) vfs_set_mtime(f, get_filetime(w));
    return 1;
}

/* One program at a time, so a lock has nobody to keep out. */
uint32_t W32LockFile(const uint32_t *a) { (void)a; return 1; }
uint32_t W32UnlockFile(const uint32_t *a) { (void)a; return 1; }
