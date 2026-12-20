/*
 * w32kernel.c - KERNEL32 for a Win32s program, stage 2: what Open Watcom's
 * C runtime asks of it before WinMain runs, and what the Photoshop disc's
 * own C runtimes ask - memory, files, modules, TLS, critical sections,
 * code pages, the last error.
 *
 * WIN32S 1.30's BEHAVIOUR, COPIED. One thread: CreateThread fails, which
 * Win32s programs were written to expect, and a critical section has
 * nothing to exclude. GetVersion's top bit is set. No console: the
 * standard handles exist, and what a program writes to them goes to the
 * log, where somebody debugging it can read it.
 *
 * Every handler reads 32-bit words off the caller's stack, first argument
 * first; a pointer among them is a program address, which w32_mem and
 * w32_str turn into memory or refuse. A handle is a small table here, a
 * multiple of four as Windows' were.
 */

#include "win32.h"
#include "vfs.h"
#include "dosfs.h"
#include "serial.h"

#define INVALID 0xFFFFFFFFu

/* the errors these calls report */
#define E_FILE_NOT_FOUND  2u
#define E_ACCESS_DENIED   5u
#define E_INVALID_HANDLE  6u
#define E_NOT_ENOUGH_MEM  8u
#define E_NOT_SUPPORTED   50u
#define E_FILE_EXISTS     80u
#define E_INVALID_PARAM   87u
#define E_PROC_NOT_FOUND  127u
#define E_MOD_NOT_FOUND   126u

static uint32_t g_last_error;
static uint32_t g_tls[64];
static uint8_t  g_tls_used[64];
static uint32_t g_filter;
static uint32_t g_cmd_a, g_cmd_w;

#define MAX_HANDLES 32
#define H_BASE      0x100u
#define H_STDIN     0x10u
#define H_STDOUT    0x14u
#define H_STDERR    0x18u

/* H_GONE is a file the program closed while a mapping of it lives on: the
   file stays open until the mapping goes too. */
enum { H_FREE, H_FILE, H_EVENT, H_SEM, H_MAP, H_GONE };
static struct {
    int kind;
    struct vfs_file *f;
    int maps;                       /* mappings of this file           */
    int file;                       /* a mapping's file, -1 for none   */
    uint32_t size, mem, count;      /* a mapping's size and memory, a
                                       semaphore's count             */
    char name[32];                  /* a named mapping                 */
} g_h[MAX_HANDLES];

#define MAX_VIEWS 16
static struct { uint32_t at, len, off; int map, write; } g_views[MAX_VIEWS];

static uint32_t fail(uint32_t err, uint32_t ret)
{
    g_last_error = err;
    return ret;
}

uint32_t w32_set_error(uint32_t err)
{
    g_last_error = err;
    return 0;
}

void w32_kernel2_start(void);
void w32_res_start(void);
void w32_ut_start(void);

void w32_kernel_start(void)
{
    int i;

    w32_kernel2_start();
    w32_user_start();
    w32_res_start();
    w32_ut_start();
    g_last_error = 0;
    g_filter = 0;
    g_cmd_a = g_cmd_w = 0;
    for (i = 0; i < 64; i++) { g_tls[i] = 0; g_tls_used[i] = 0; }
    for (i = 0; i < MAX_HANDLES; i++) { g_h[i].kind = H_FREE; g_h[i].f = 0; }
    for (i = 0; i < MAX_VIEWS; i++) g_views[i].at = 0;
}

void w32_kernel_end(void)
{
    int i;

    /* a file a program left open is closed for it, as Windows did */
    for (i = 0; i < MAX_HANDLES; i++)
        if ((g_h[i].kind == H_FILE || g_h[i].kind == H_GONE) && g_h[i].f)
            vfs_close(g_h[i].f);
    for (i = 0; i < MAX_HANDLES; i++) { g_h[i].kind = H_FREE; g_h[i].f = 0; }
}

static int h_new(int kind)
{
    int i;

    for (i = 0; i < MAX_HANDLES; i++)
        if (g_h[i].kind == H_FREE) {
            g_h[i].kind = kind; g_h[i].f = 0; g_h[i].maps = 0; g_h[i].file = -1;
            g_h[i].size = g_h[i].mem = g_h[i].count = 0; g_h[i].name[0] = 0;
            return i;
        }
    return -1;
}

static int h_get(uint32_t h, int kind)
{
    uint32_t i;

    if (h < H_BASE || (h - H_BASE) & 3) return -1;
    i = (h - H_BASE) / 4;
    if (i >= MAX_HANDLES || g_h[i].kind != kind) return -1;
    return (int)i;
}

static void put32(void *p, uint32_t v)
{
    uint8_t *b = (uint8_t *)p;

    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}

/* A program's string into a kernel buffer, or 0 when it is not there. */
static const char *arg_str(uint32_t a)
{
    return a ? w32_str(a) : 0;
}

/* The file behind a handle, for w32kernel2.c; null when it is not one. */
struct vfs_file *w32_handle_file(uint32_t h)
{
    int i = h_get(h, H_FILE);

    return i < 0 ? 0 : g_h[i].f;
}

/* ---- the process --------------------------------------------------- */

uint32_t W32ExitProcess(const uint32_t *a) { w32_exit(a[0]); }
uint32_t W32ExitThread(const uint32_t *a)  { w32_exit(a[0]); }

/* Win32s on Windows 3.1: the top bit says Win32s, the low word is 3.10. */
uint32_t W32GetVersion(const uint32_t *a) { (void)a; return 0x80000A03u; }

uint32_t W32GetLastError(const uint32_t *a) { (void)a; return g_last_error; }
uint32_t W32SetLastError(const uint32_t *a) { g_last_error = a[0]; return 0; }

uint32_t W32GetCurrentProcess(const uint32_t *a) { (void)a; return INVALID; }
uint32_t W32GetCurrentThread(const uint32_t *a) { (void)a; return 0xFFFFFFFEu; }
uint32_t W32GetCurrentProcessId(const uint32_t *a) { (void)a; return 1; }
uint32_t W32GetCurrentThreadId(const uint32_t *a) { (void)a; return 1; }

/* Win32s has one thread, and a program asking for another is told no. */
uint32_t W32CreateThread(const uint32_t *a) { (void)a; return fail(E_NOT_SUPPORTED, 0); }
uint32_t W32ResumeThread(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, INVALID); }

uint32_t W32GetCommandLineA(const uint32_t *a)
{
    const char *c = w32_cmdline();
    uint32_t n = 0;
    char *p;

    (void)a;
    if (g_cmd_a) return g_cmd_a;
    while (c[n]) n++;
    g_cmd_a = w32_kdata(n + 1);
    p = (char *)w32_mem(g_cmd_a, n + 1);
    if (!p) return 0;
    for (n = 0; c[n]; n++) p[n] = c[n];
    p[n] = 0;
    return g_cmd_a;
}

uint32_t W32GetCommandLineW(const uint32_t *a)
{
    const char *c = w32_cmdline();
    uint32_t n = 0;
    uint8_t *p;

    (void)a;
    if (g_cmd_w) return g_cmd_w;
    while (c[n]) n++;
    g_cmd_w = w32_kdata(2 * (n + 1));
    p = (uint8_t *)w32_mem(g_cmd_w, 2 * (n + 1));
    if (!p) return 0;
    for (n = 0; c[n]; n++) { p[2 * n] = (uint8_t)c[n]; p[2 * n + 1] = 0; }
    p[2 * n] = p[2 * n + 1] = 0;
    return g_cmd_w;
}

uint32_t W32SetEnvironmentVariableA(const uint32_t *a) { (void)a; return 1; }

/* ---- modules ------------------------------------------------------- */

uint32_t W32GetModuleHandleA(const uint32_t *a)
{
    uint32_t h;

    if (!a[0]) return w32_module_handle(0);
    if (!arg_str(a[0])) return fail(E_INVALID_PARAM, 0);
    h = w32_module_handle(arg_str(a[0]));
    return h ? h : fail(E_MOD_NOT_FOUND, 0);
}

uint32_t W32LoadLibraryA(const uint32_t *a)
{
    uint32_t h;

    if (!arg_str(a[0])) return fail(E_INVALID_PARAM, 0);
    h = w32_load_library(arg_str(a[0]));
    return h ? h : fail(E_MOD_NOT_FOUND, 0);
}

/* Libraries stay for as long as the program runs: Win32s unloaded them at
   its end, and so does this. */
uint32_t W32FreeLibrary(const uint32_t *a) { return (uint32_t)w32_free_library(a[0]); }

uint32_t W32GetProcAddress(const uint32_t *a)
{
    uint32_t p;

    if (!(a[1] >> 16)) p = w32_proc_address(a[0], 0, a[1] & 0xFFFF);
    else if (arg_str(a[1])) p = w32_proc_address(a[0], arg_str(a[1]), 0);
    else p = 0;
    /* what a program looks up at run time no import survey can see, so a
       miss is said */
    if (!p) {
        if (a[1] >> 16) kprintf("w32: GetProcAddress(%s, \"%s\") found nothing\n",
                                w32_module_name(a[0]) ? w32_module_name(a[0]) : "?",
                                arg_str(a[1]) ? arg_str(a[1]) : "?");
        else kprintf("w32: GetProcAddress(%s, #%u) found nothing\n",
                     w32_module_name(a[0]) ? w32_module_name(a[0]) : "?", a[1]);
    }
    return p ? p : fail(E_PROC_NOT_FOUND, 0);
}

static uint32_t module_file(const uint32_t *a, int wide)
{
    const char *n = w32_module_name(a[0]);
    uint32_t i, len = 0, max = a[2];
    uint8_t *out;

    if (!n || !max) return fail(E_MOD_NOT_FOUND, 0);
    while (n[len]) len++;
    if (len > max - 1) len = max - 1;
    out = (uint8_t *)w32_mem(a[1], max * (wide ? 2u : 1u));
    if (!out) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i < len; i++) {
        if (wide) { out[2 * i] = (uint8_t)n[i]; out[2 * i + 1] = 0; }
        else out[i] = (uint8_t)n[i];
    }
    if (wide) out[2 * len] = out[2 * len + 1] = 0;
    else out[len] = 0;
    return len;
}

uint32_t W32GetModuleFileNameA(const uint32_t *a) { return module_file(a, 0); }
uint32_t W32GetModuleFileNameW(const uint32_t *a) { return module_file(a, 1); }

/* ---- memory -------------------------------------------------------- */

#define MEM_RELEASE 0x8000u

uint32_t W32VirtualAlloc(const uint32_t *a)
{
    uint32_t at, size;

    /* committing pages inside a block reserved earlier: already there */
    if (a[0] && w32_range_of(a[0], &at, &size) == W32_BLOCK
        && a[0] + a[1] <= at + size)
        return a[0] & ~0xFFFu;
    at = w32_reserve(a[0] & ~0xFFFFu, a[1], W32_BLOCK);
    return at ? at : fail(E_NOT_ENOUGH_MEM, 0);
}

uint32_t W32VirtualFree(const uint32_t *a)
{
    if (!(a[2] & MEM_RELEASE)) return 1;    /* decommitting keeps it    */
    return w32_release(a[0]) == 0 ? 1 : fail(E_INVALID_PARAM, 0);
}

/* MEMORY_BASIC_INFORMATION, seven words. */
uint32_t W32VirtualQuery(const uint32_t *a)
{
    uint8_t *mbi = (uint8_t *)w32_mem(a[1], 28);
    uint32_t at, size, page = a[0] & ~0xFFFu;
    int kind;

    if (!mbi || a[2] < 28) return fail(E_INVALID_PARAM, 0);
    kind = w32_range_of(a[0], &at, &size);
    put32(mbi + 0, page);
    put32(mbi + 4, kind ? at : 0);
    put32(mbi + 8, kind ? 0x04u : 0);                       /* READWRITE */
    put32(mbi + 12, kind ? at + size - page : 0x1000);
    put32(mbi + 16, kind ? 0x1000u : 0x10000u);             /* COMMIT, FREE */
    put32(mbi + 20, kind ? 0x04u : 0x01u);
    put32(mbi + 24, kind == W32_IMAGE ? 0x1000000u : kind ? 0x20000u : 0);
    return 28;
}

/* ---- thread-local storage and synchronisation ---------------------- */

uint32_t W32TlsAlloc(const uint32_t *a)
{
    uint32_t i;

    (void)a;
    for (i = 0; i < 64; i++)
        if (!g_tls_used[i]) { g_tls_used[i] = 1; g_tls[i] = 0; return i; }
    return fail(E_NOT_ENOUGH_MEM, INVALID);
}

uint32_t W32TlsFree(const uint32_t *a)
{
    if (a[0] >= 64 || !g_tls_used[a[0]]) return fail(E_INVALID_PARAM, 0);
    g_tls_used[a[0]] = 0;
    return 1;
}

uint32_t W32TlsGetValue(const uint32_t *a)
{
    if (a[0] >= 64 || !g_tls_used[a[0]]) return fail(E_INVALID_PARAM, 0);
    g_last_error = 0;
    return g_tls[a[0]];
}

uint32_t W32TlsSetValue(const uint32_t *a)
{
    if (a[0] >= 64 || !g_tls_used[a[0]]) return fail(E_INVALID_PARAM, 0);
    g_tls[a[0]] = a[1];
    return 1;
}

/* One thread: there is nobody to exclude. */
uint32_t W32InitializeCriticalSection(const uint32_t *a) { (void)a; return 0; }
uint32_t W32DeleteCriticalSection(const uint32_t *a) { (void)a; return 0; }
uint32_t W32EnterCriticalSection(const uint32_t *a) { (void)a; return 0; }
uint32_t W32LeaveCriticalSection(const uint32_t *a) { (void)a; return 0; }

uint32_t W32CreateEventA(const uint32_t *a)
{
    int i = h_new(H_EVENT);

    (void)a;
    return i < 0 ? fail(E_NOT_ENOUGH_MEM, 0) : H_BASE + 4u * (uint32_t)i;
}

/* ---- exceptions ---------------------------------------------------- */

uint32_t W32SetUnhandledExceptionFilter(const uint32_t *a)
{
    uint32_t old = g_filter;

    g_filter = a[0];
    return old;
}

/*
 * UnhandledExceptionFilter(EXCEPTION_POINTERS *): the filter the program
 * set is asked first, and its answer stands when it is to continue the
 * program (-1) or to run the handler (1). Otherwise the exception is put
 * in the log and the answer is EXCEPTION_EXECUTE_HANDLER, with which a C
 * runtime's own top-level handler ends the program - Win32s put up its
 * error box at the same moment. seh32.S's dispatch asks the same when
 * no handler at all took an exception.
 */
uint32_t w32_unhandled(uint32_t ptrs)
{
    const uint32_t *p = (const uint32_t *)w32_mem(ptrs, 8);

    if (g_filter) {
        uint32_t a[1] = { ptrs }, r = w32_call(g_filter, a, 1);

        if (r == 1 || r == 0xFFFFFFFFu) return r;
    }
    if (p) w32_report(p[0], p[1]);
    return 1;
}

uint32_t W32UnhandledExceptionFilter(const uint32_t *a) { return w32_unhandled(a[0]); }

/* ---- the console, which Win32s did not have ------------------------ */

uint32_t W32GetStdHandle(const uint32_t *a)
{
    switch (a[0]) {
    case 0xFFFFFFF6u: return H_STDIN;
    case 0xFFFFFFF5u: return H_STDOUT;
    case 0xFFFFFFF4u: return H_STDERR;
    }
    return fail(E_INVALID_HANDLE, INVALID);
}

uint32_t W32SetStdHandle(const uint32_t *a) { (void)a; return 1; }
uint32_t W32SetConsoleCtrlHandler(const uint32_t *a) { (void)a; return 1; }
uint32_t W32GetConsoleMode(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }
uint32_t W32SetConsoleMode(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }
uint32_t W32ReadConsoleInputA(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }
uint32_t W32WriteConsoleA(const uint32_t *a) { (void)a; return fail(E_INVALID_HANDLE, 0); }

/* ---- files --------------------------------------------------------- */

#define GENERIC_WRITE 0x40000000u

uint32_t W32CreateFileA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *name = arg_str(a[0]), *path;
    struct vfs_dirent st;
    struct vfs_file *f = 0;
    int i, exists, wr = (a[1] & GENERIC_WRITE) != 0, r = -1;

    if (!name) return fail(E_INVALID_PARAM, INVALID);
    path = dos_resolve(name, buf, sizeof(buf));
    exists = vfs_stat(path, &st) == 0;
    switch (a[4]) {
    case 1: if (exists) return fail(E_FILE_EXISTS, INVALID);         /* CREATE_NEW */
            r = vfs_create(path, &f); break;
    case 2: r = vfs_create(path, &f); break;                          /* CREATE_ALWAYS */
    case 3: if (!exists) return fail(E_FILE_NOT_FOUND, INVALID);     /* OPEN_EXISTING */
            r = wr ? vfs_open_rw(path, &f) : vfs_open(path, &f); break;
    case 4: r = exists ? (wr ? vfs_open_rw(path, &f) : vfs_open(path, &f))   /* OPEN_ALWAYS */
                       : vfs_create(path, &f);
            break;
    case 5: if (!exists) return fail(E_FILE_NOT_FOUND, INVALID);     /* TRUNCATE_EXISTING */
            r = vfs_open_rw(path, &f);
            if (r == 0) vfs_truncate(f);
            break;
    default: return fail(E_INVALID_PARAM, INVALID);
    }
    if (r != 0 || !f) return fail(exists ? E_ACCESS_DENIED : E_FILE_NOT_FOUND, INVALID);
    i = h_new(H_FILE);
    if (i < 0) { vfs_close(f); return fail(E_NOT_ENOUGH_MEM, INVALID); }
    g_h[i].f = f;
    g_last_error = 0;
    return H_BASE + 4u * (uint32_t)i;
}

static void map_close(int i);

uint32_t W32CloseHandle(const uint32_t *a)
{
    int i = h_get(a[0], H_FILE);

    if (i >= 0) {
        if (g_h[i].maps) { g_h[i].kind = H_GONE; return 1; }
        vfs_close(g_h[i].f); g_h[i].f = 0; g_h[i].kind = H_FREE; return 1;
    }
    if ((i = h_get(a[0], H_EVENT)) >= 0 || (i = h_get(a[0], H_SEM)) >= 0) {
        g_h[i].kind = H_FREE;
        return 1;
    }
    if ((i = h_get(a[0], H_MAP)) >= 0) { map_close(i); return 1; }
    return fail(E_INVALID_HANDLE, 0);
}

/* ---- semaphores, with one thread to count for ------------------------ */

uint32_t W32CreateSemaphoreA(const uint32_t *a)
{
    int i = h_new(H_SEM);

    if (i < 0) return fail(E_NOT_ENOUGH_MEM, 0);
    g_h[i].count = a[1];
    return H_BASE + 4u * (uint32_t)i;
}

uint32_t W32ReleaseSemaphore(const uint32_t *a)
{
    uint32_t *prev = a[2] ? (uint32_t *)w32_mem(a[2], 4) : 0;
    int i = h_get(a[0], H_SEM);

    if (i < 0) return fail(E_INVALID_HANDLE, 0);
    if (prev) put32(prev, g_h[i].count);
    g_h[i].count += a[1];
    return 1;
}

/* ---- file mapping ------------------------------------------------------ */
/*
 * A mapping of a file, or of memory when its file is -1 - which, named,
 * is how two Win32s modules shared memory, and with one address space a
 * second CreateFileMappingA of the same name is the same mapping. A view
 * of memory is that memory; a view of a file is a block of the region the
 * file's bytes are read into, written back when it is unmapped if it was
 * mapped to be written. Nothing here pages, so a view is whole at once.
 */
static void map_close(int i)
{
    int f = g_h[i].file;

    if (g_h[i].mem) w32_release(g_h[i].mem);
    g_h[i].kind = H_FREE;
    if (f >= 0 && g_h[f].maps > 0 && --g_h[f].maps == 0 && g_h[f].kind == H_GONE) {
        vfs_close(g_h[f].f);
        g_h[f].f = 0;
        g_h[f].kind = H_FREE;
    }
}

static int same_map_name(const char *a, const char *b)
{
    int i;

    for (i = 0; i < 31 && a[i] && b[i]; i++)
        if ((a[i] | 0x20) != (b[i] | 0x20)) return 0;
    return i == 31 || a[i] == b[i];
}

uint32_t W32CreateFileMappingA(const uint32_t *a)
{
    const char *name = a[5] ? arg_str(a[5]) : 0;
    uint32_t size = a[4];
    int i, f = -1, k;

    if (a[3]) return fail(E_NOT_ENOUGH_MEM, 0);         /* past 4 GB */
    if (name)
        for (i = 0; i < MAX_HANDLES; i++)
            if (g_h[i].kind == H_MAP && g_h[i].name[0] && same_map_name(g_h[i].name, name)) {
                g_last_error = 183;                     /* ERROR_ALREADY_EXISTS */
                return H_BASE + 4u * (uint32_t)i;
            }
    if (a[0] != INVALID) {
        f = h_get(a[0], H_FILE);
        if (f < 0) return fail(E_INVALID_HANDLE, 0);
        if (!size) {
            int64_t at = vfs_seek64(g_h[f].f, 0, 1), end = vfs_seek64(g_h[f].f, 0, 2);

            vfs_seek64(g_h[f].f, at, 0);
            if (end <= 0 || end > 0x7FFFFFFF) return fail(E_INVALID_PARAM, 0);
            size = (uint32_t)end;
        }
    } else if (!size) {
        return fail(E_INVALID_PARAM, 0);
    }
    i = h_new(H_MAP);
    if (i < 0) return fail(E_NOT_ENOUGH_MEM, 0);
    g_h[i].file = f;
    g_h[i].size = size;
    if (f < 0) {
        g_h[i].mem = w32_reserve(0, size, W32_BLOCK);
        if (!g_h[i].mem) { g_h[i].kind = H_FREE; return fail(E_NOT_ENOUGH_MEM, 0); }
    } else {
        g_h[f].maps++;
    }
    if (name) {
        for (k = 0; k < 31 && name[k]; k++) g_h[i].name[k] = name[k];
        g_h[i].name[k] = 0;
    }
    g_last_error = 0;
    return H_BASE + 4u * (uint32_t)i;
}

#define FILE_MAP_WRITE 2u

uint32_t W32MapViewOfFile(const uint32_t *a)
{
    int i = h_get(a[0], H_MAP), v;
    uint32_t off = a[3], len = a[4], at;
    struct vfs_file *f;

    if (i < 0) return fail(E_INVALID_HANDLE, 0);
    if (a[2] || off > g_h[i].size) return fail(E_INVALID_PARAM, 0);
    if (!len || len > g_h[i].size - off) len = g_h[i].size - off;
    if (g_h[i].mem) return g_h[i].mem + off;
    for (v = 0; v < MAX_VIEWS && g_views[v].at; v++) ;
    if (v == MAX_VIEWS) return fail(E_NOT_ENOUGH_MEM, 0);
    at = w32_reserve(0, len ? len : 1, W32_BLOCK);
    if (!at) return fail(E_NOT_ENOUGH_MEM, 0);
    f = g_h[g_h[i].file].f;
    {
        int64_t was = vfs_seek64(f, 0, 1);

        if (vfs_seek64(f, off, 0) >= 0 && len) vfs_read(f, w32_mem(at, len), len);
        vfs_seek64(f, was, 0);
    }
    g_views[v].at = at;
    g_views[v].len = len;
    g_views[v].off = off;
    g_views[v].map = i;
    g_views[v].write = (a[1] & FILE_MAP_WRITE) != 0;
    return at;
}

uint32_t W32UnmapViewOfFile(const uint32_t *a)
{
    int v;

    for (v = 0; v < MAX_VIEWS; v++)
        if (g_views[v].at && g_views[v].at == a[0]) {
            int m = g_views[v].map;

            if (g_views[v].write && g_h[m].kind == H_MAP && g_h[m].file >= 0) {
                struct vfs_file *f = g_h[g_h[m].file].f;
                int64_t was = vfs_seek64(f, 0, 1);

                if (vfs_seek64(f, g_views[v].off, 0) >= 0)
                    vfs_write(f, w32_mem(g_views[v].at, g_views[v].len), g_views[v].len);
                vfs_seek64(f, was, 0);
            }
            w32_release(g_views[v].at);
            g_views[v].at = 0;
            return 1;
        }
    /* a view of memory is the memory, and stays while the mapping does */
    return 1;
}

/* ---- pointers a program asks about ------------------------------------ */

static uint32_t bad(uint32_t p, uint32_t n) { return n && !w32_mem(p, n) ? 1 : 0; }

uint32_t W32IsBadReadPtr(const uint32_t *a) { return bad(a[0], a[1]); }
uint32_t W32IsBadWritePtr(const uint32_t *a) { return bad(a[0], a[1]); }
uint32_t W32IsBadCodePtr(const uint32_t *a) { return bad(a[0], 1); }

uint32_t W32IsBadStringPtrA(const uint32_t *a)
{
    uint32_t i;

    for (i = 0; i < a[1]; i++) {
        const uint8_t *c = (const uint8_t *)w32_mem(a[0] + i, 1);

        if (!c) return 1;
        if (!*c) return 0;
    }
    return 0;
}

uint32_t W32InterlockedExchange(const uint32_t *a)
{
    uint8_t *p = (uint8_t *)w32_mem(a[0], 4);
    uint32_t old;

    if (!p) return 0;
    old = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    put32(p, a[1]);
    return old;
}

/* What a program writes to its standard output goes to the log. */
static void to_log(const uint8_t *p, uint32_t n)
{
    char line[121];
    uint32_t i, k = 0;

    for (i = 0; i < n; i++) {
        if (p[i] == '\n' || k == sizeof(line) - 1) {
            line[k] = 0;
            kprintf("w32 out: %s\n", line);
            k = 0;
            if (p[i] == '\n') continue;
        }
        if (p[i] != '\r') line[k++] = (char)p[i];
    }
    if (k) { line[k] = 0; kprintf("w32 out: %s\n", line); }
}

uint32_t W32WriteFile(const uint32_t *a)
{
    const uint8_t *p = (const uint8_t *)w32_mem(a[1], a[2] ? a[2] : 1);
    uint32_t *done = a[3] ? (uint32_t *)w32_mem(a[3], 4) : 0;
    int i, n;

    if (!p) return fail(E_INVALID_PARAM, 0);
    if (a[0] == H_STDOUT || a[0] == H_STDERR) {
        to_log(p, a[2]);
        if (done) put32(done, a[2]);
        return 1;
    }
    i = h_get(a[0], H_FILE);
    if (i < 0) return fail(E_INVALID_HANDLE, 0);
    n = a[2] ? vfs_write(g_h[i].f, p, a[2]) : 0;
    if (n < 0) return fail(E_ACCESS_DENIED, 0);
    if (done) put32(done, (uint32_t)n);
    return 1;
}

uint32_t W32ReadFile(const uint32_t *a)
{
    uint8_t *p = (uint8_t *)w32_mem(a[1], a[2] ? a[2] : 1);
    uint32_t *done = a[3] ? (uint32_t *)w32_mem(a[3], 4) : 0;
    int i, n;

    if (!p) return fail(E_INVALID_PARAM, 0);
    if (a[0] == H_STDIN) { if (done) put32(done, 0); return 1; }
    i = h_get(a[0], H_FILE);
    if (i < 0) return fail(E_INVALID_HANDLE, 0);
    n = a[2] ? vfs_read(g_h[i].f, p, a[2]) : 0;
    if (n < 0) return fail(E_ACCESS_DENIED, 0);
    if (done) put32(done, (uint32_t)n);
    return 1;
}

uint32_t W32SetFilePointer(const uint32_t *a)
{
    uint32_t *hi = a[2] ? (uint32_t *)w32_mem(a[2], 4) : 0;
    int64_t off = hi ? (int64_t)((uint64_t)*hi << 32 | a[1]) : (int64_t)(int32_t)a[1];
    int64_t r;
    int i = h_get(a[0], H_FILE);

    if (i < 0) return fail(E_INVALID_HANDLE, INVALID);
    if (a[3] > 2) return fail(E_INVALID_PARAM, INVALID);
    r = vfs_seek64(g_h[i].f, off, (int)a[3]);
    if (r < 0) return fail(E_INVALID_PARAM, INVALID);
    if (hi) put32(hi, (uint32_t)((uint64_t)r >> 32));
    g_last_error = 0;
    return (uint32_t)r;
}

uint32_t W32FlushFileBuffers(const uint32_t *a)
{
    int i = h_get(a[0], H_FILE);

    if (i < 0) return a[0] == H_STDOUT || a[0] == H_STDERR ? 1 : fail(E_INVALID_HANDLE, 0);
    return vfs_commit(g_h[i].f) == 0 ? 1 : fail(E_ACCESS_DENIED, 0);
}

/* FILE_TYPE_DISK for a file, FILE_TYPE_CHAR for a standard handle. */
uint32_t W32GetFileType(const uint32_t *a)
{
    if (h_get(a[0], H_FILE) >= 0) return 1;
    if (a[0] == H_STDIN || a[0] == H_STDOUT || a[0] == H_STDERR) return 2;
    return fail(E_INVALID_HANDLE, 0);
}

uint32_t W32DeleteFileA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *name = arg_str(a[0]);

    if (!name) return fail(E_INVALID_PARAM, 0);
    return vfs_unlink(dos_resolve(name, buf, sizeof(buf))) == 0 ? 1
         : fail(E_FILE_NOT_FOUND, 0);
}

/* ---- code pages ---------------------------------------------------- */
/*
 * Windows-1252, read as Latin-1: the thirty-two characters between 0x80
 * and 0x9F that differ are the one thing this does not yet carry, and a
 * character past 0xFF going the other way becomes the default '?'.
 */

uint32_t W32GetACP(const uint32_t *a) { (void)a; return 1252; }
uint32_t W32GetOEMCP(const uint32_t *a) { (void)a; return 437; }

/* CPINFO: MaxCharSize, DefaultChar[2], LeadByte[12]. */
uint32_t W32GetCPInfo(const uint32_t *a)
{
    uint8_t *p = (uint8_t *)w32_mem(a[1], 18);
    int i;

    if (!p) return fail(E_INVALID_PARAM, 0);
    put32(p, 1);
    p[4] = '?'; p[5] = 0;
    for (i = 6; i < 18; i++) p[i] = 0;
    return 1;
}

uint32_t W32MultiByteToWideChar(const uint32_t *a)
{
    const char *src = (const char *)w32_mem(a[2], 1);
    uint32_t n = a[3], i;
    uint8_t *dst;

    if (!src) return fail(E_INVALID_PARAM, 0);
    if (n == INVALID) { const char *s = w32_str(a[2]); n = 0; while (s && s[n]) n++; n++; }
    if (!a[5]) return n;                                /* the size asked */
    if (n > a[5]) n = a[5];
    dst = (uint8_t *)w32_mem(a[4], 2 * n);
    if (!dst || !w32_mem(a[2], n)) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i < n; i++) { dst[2 * i] = (uint8_t)src[i]; dst[2 * i + 1] = 0; }
    return n;
}

uint32_t W32WideCharToMultiByte(const uint32_t *a)
{
    const uint8_t *src = (const uint8_t *)w32_mem(a[2], 2);
    uint32_t n = a[3], i;
    uint8_t *dst;

    if (!src) return fail(E_INVALID_PARAM, 0);
    if (n == INVALID) {
        n = 0;
        while (w32_mem(a[2] + 2 * n, 2) && (src[2 * n] | src[2 * n + 1])) n++;
        n++;
    }
    if (!a[5]) return n;
    if (n > a[5]) n = a[5];
    dst = (uint8_t *)w32_mem(a[4], n);
    if (!dst || !w32_mem(a[2], 2 * n)) return fail(E_INVALID_PARAM, 0);
    for (i = 0; i < n; i++) dst[i] = src[2 * i + 1] ? '?' : src[2 * i];
    return n;
}

/*
 * What W32CRT.EXE answers here, per src/win32/w32crt.c: every bit but
 * the file's two, and of those the one this machine's C: decides - a
 * volume this project built, writable, or none.
 */
uint32_t w32crt_expected(void)
{
    return 0xF9Fu | (vfs_writable("C:\\") ? 0x20u : 0x40u);
}
