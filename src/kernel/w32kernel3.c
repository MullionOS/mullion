/*
 * w32kernel3.c - KERNEL32's third part, stage 3: what Photoshop 3 and its
 * libraries ask for that the C runtimes did not - the Global heap, the
 * profile files, the lstr functions, the old _lopen family and OpenFile,
 * a file's size and times, and the Windows directory.
 *
 * Win32s kept Win16's names alive for programs ported from 3.1, and their
 * Win32 meanings are the plain ones:
 *
 *   - a Global block is memory in the program's address space and its
 *     handle is its address: GlobalLock answers the handle, GlobalHandle
 *     the address. Underneath it is the same first-fit heap HeapAlloc
 *     draws from (w32kernel2.c).
 *   - _lopen, _lread and the rest are a file handle like CreateFile's,
 *     and OpenFile fills in an OFSTRUCT as 3.1's did.
 *   - a profile file named without a directory is in the Windows one.
 */

#include "win32.h"
#include "vfs.h"
#include "dosfs.h"
#include "profile.h"
#include "rtc.h"
#include "serial.h"

#define INVALID 0xFFFFFFFFu

uint32_t w32_set_error(uint32_t err);
uint32_t w32_heap_alloc(uint32_t n, int zero);
int      w32_heap_free(uint32_t p);
uint32_t w32_heap_size(uint32_t p);
uint32_t w32_heap_realloc(uint32_t p, uint32_t n, int zero);
struct vfs_file *w32_handle_file(uint32_t h);
const char *w16_win_ini(void);

uint32_t W32CreateFileA(const uint32_t *a);
uint32_t W32ReadFile(const uint32_t *a);
uint32_t W32WriteFile(const uint32_t *a);
uint32_t W32SetFilePointer(const uint32_t *a);
uint32_t W32CloseHandle(const uint32_t *a);
uint32_t W32DeleteFileA(const uint32_t *a);
uint32_t W32LoadLibraryA(const uint32_t *a);

static void wr16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}

static const char *str(uint32_t a) { return a ? w32_str(a) : 0; }

/* ---- the Global heap ------------------------------------------------ */

#define GMEM_ZEROINIT 0x0040u
#define GMEM_MODIFY   0x0080u

uint32_t W32GlobalAlloc(const uint32_t *a)
{
    uint32_t p = w32_heap_alloc(a[1], (a[0] & GMEM_ZEROINIT) != 0);

    if (!p) w32_set_error(8);
    return p;
}

uint32_t W32GlobalReAlloc(const uint32_t *a)
{
    uint32_t p;

    if (a[2] & GMEM_MODIFY) return a[0];
    p = w32_heap_realloc(a[0], a[1], (a[2] & GMEM_ZEROINIT) != 0);
    if (!p) w32_set_error(8);
    return p;
}

uint32_t W32GlobalFree(const uint32_t *a)
{
    if (!a[0]) return 0;
    return w32_heap_free(a[0]) == 0 ? 0 : a[0];
}

uint32_t W32GlobalLock(const uint32_t *a) { return a[0]; }
uint32_t W32GlobalUnlock(const uint32_t *a) { (void)a; return 0; }
uint32_t W32GlobalHandle(const uint32_t *a) { return a[0]; }

uint32_t W32GlobalSize(const uint32_t *a)
{
    uint32_t n = w32_heap_size(a[0]);

    return n == INVALID ? 0 : n;
}

/*
 * MEMORYSTATUS: the region is the program's memory, and it says so - what
 * is not yet reserved, HALF of it called physical and the rest the swap
 * file. Photoshop 3 takes the share of physical memory its Memory setting
 * names, 100 per cent by default, and a plug-in then allocates for itself:
 * on a real machine that came out of swap. Filter Factory asks for a
 * picture's size and was refused while this said 8 MB free whatever the
 * truth was, because Photoshop had taken all of it.
 */
uint32_t W32GlobalMemoryStatus(const uint32_t *a)
{
    uint8_t *m = (uint8_t *)w32_mem(a[0], 32);

    uint32_t total, free = w32_region_free(&total);

    if (!m) return 0;
    wr32(m, 32);
    wr32(m + 4, total ? 100 - (uint32_t)((uint64_t)free * 100 / total) : 100);
    wr32(m + 8, total);      wr32(m + 12, free / 2);
    wr32(m + 16, total);     wr32(m + 20, free - free / 2);
    wr32(m + 24, total);     wr32(m + 28, free);
    return 0;
}

/* ---- lstr ------------------------------------------------------------- */

uint32_t W32lstrlenA(const uint32_t *a)
{
    const char *s = str(a[0]);
    uint32_t n = 0;

    while (s && s[n]) n++;
    return n;
}

uint32_t W32lstrcpyA(const uint32_t *a)
{
    const char *s = str(a[1]);
    uint32_t n = 0, i;
    char *d;

    if (!s) return 0;
    while (s[n]) n++;
    d = (char *)w32_mem(a[0], n + 1);
    if (!d) return 0;
    for (i = 0; i <= n; i++) d[i] = s[i];
    return a[0];
}

uint32_t W32lstrcatA(const uint32_t *a)
{
    const char *d0 = str(a[0]);
    uint32_t n = 0, args[2];

    if (!d0) return 0;
    while (d0[n]) n++;
    args[0] = a[0] + n; args[1] = a[1];
    return W32lstrcpyA(args) ? a[0] : 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int cmp(uint32_t x, uint32_t y, int nocase)
{
    const unsigned char *s = (const unsigned char *)str(x);
    const unsigned char *t = (const unsigned char *)str(y);

    if (!s) s = (const unsigned char *)"";
    if (!t) t = (const unsigned char *)"";
    for (;; s++, t++) {
        int c = *s, d = *t;

        if (nocase) { c = lower(c); d = lower(d); }
        if (c != d || !c) return c < d ? -1 : c > d ? 1 : 0;
    }
}

uint32_t W32lstrcmpA(const uint32_t *a) { return (uint32_t)cmp(a[0], a[1], 0); }
uint32_t W32lstrcmpiA(const uint32_t *a) { return (uint32_t)cmp(a[0], a[1], 1); }

/* The product, rounded, and -1 for a divisor of nought, as Windows did. */
uint32_t W32MulDiv(const uint32_t *a)
{
    int64_t p = (int64_t)(int32_t)a[0] * (int32_t)a[1], c = (int32_t)a[2], q;

    if (!c) return INVALID;
    q = (p + ((p < 0) != (c < 0) ? -c / 2 : c / 2)) / c;
    return (uint32_t)(int32_t)q;
}

/* ---- the Windows directory, and the profile files in it ------------ */

uint32_t W32GetWindowsDirectoryA(const uint32_t *a)
{
    const char *s = vfs_system_dir();
    uint32_t n = 0, i;
    char *d;

    if (!s) s = "C:\\";
    while (s[n]) n++;
    if (n + 1 > a[1]) return n + 1;
    d = (char *)w32_mem(a[0], n + 1);
    if (!d) return 0;
    for (i = 0; i <= n; i++) d[i] = s[i];
    return n;
}

uint32_t W32GetTempPathA(const uint32_t *a)
{
    const char *s = "C:\\";
    uint32_t i;
    char *d = (char *)w32_mem(a[1], 4);

    if (a[0] < 4) return 4;
    if (!d) return 0;
    for (i = 0; i < 4; i++) d[i] = s[i];
    return 3;
}

static const char *ini_path(uint32_t file, char *buf, int max)
{
    const char *f = str(file), *sys = vfs_system_dir();
    int i, n = 0;

    if (!f) return w16_win_ini();
    for (i = 0; f[i]; i++) if (f[i] == '\\' || f[i] == ':') return f;
    for (i = 0; sys && sys[i] && n < max - 2; i++) buf[n++] = sys[i];
    buf[n++] = '\\';
    for (i = 0; f[i] && n < max - 1; i++) buf[n++] = f[i];
    buf[n] = 0;
    return buf;
}

static uint32_t get_string(uint32_t sec, uint32_t key, uint32_t def, uint32_t out,
                           uint32_t max, const char *path)
{
    char *o = (char *)w32_mem(out, max ? max : 1);

    if (!o || !max) return 0;
    return (uint32_t)profile_get(path, str(sec), str(key), def ? str(def) : "", o, (int)max);
}

uint32_t W32GetPrivateProfileStringA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];

    return get_string(a[0], a[1], a[2], a[3], a[4], ini_path(a[5], buf, sizeof(buf)));
}

uint32_t W32GetProfileStringA(const uint32_t *a)
{
    return get_string(a[0], a[1], a[2], a[3], a[4], w16_win_ini());
}

uint32_t W32GetPrivateProfileIntA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];

    return (uint32_t)profile_get_int(ini_path(a[3], buf, sizeof(buf)), str(a[0]),
                                     str(a[1]), (int)a[2]);
}

uint32_t W32GetProfileIntA(const uint32_t *a)
{
    return (uint32_t)profile_get_int(w16_win_ini(), str(a[0]), str(a[1]), (int)a[2]);
}

uint32_t W32WritePrivateProfileStringA(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];

    return (uint32_t)profile_write(ini_path(a[3], buf, sizeof(buf)), str(a[0]),
                                   str(a[1]), str(a[2]));
}

uint32_t W32WriteProfileStringA(const uint32_t *a)
{
    return (uint32_t)profile_write(w16_win_ini(), str(a[0]), str(a[1]), str(a[2]));
}

/* ---- the old file calls, over CreateFile's handles ----------------- */

static uint32_t open_as(uint32_t name, uint32_t access, uint32_t disp)
{
    uint32_t args[7] = { name, access, 3, 0, disp, 0x80, 0 };

    return W32CreateFileA(args);
}

#define GENERIC_READ  0x80000000u
#define GENERIC_WRITE 0x40000000u

static uint32_t access_of(uint32_t mode)
{
    switch (mode & 3) {
    case 1: return GENERIC_WRITE;
    case 2: return GENERIC_READ | GENERIC_WRITE;
    }
    return GENERIC_READ;
}

uint32_t W32_lopen(const uint32_t *a) { return open_as(a[0], access_of(a[1]), 3); }
uint32_t W32_lcreat(const uint32_t *a) { return open_as(a[0], GENERIC_READ | GENERIC_WRITE, 2); }

/* The count comes back through a doubleword ReadFile and WriteFile
   write, here a slot on the program's stack, given back after. */
static uint32_t rw(const uint32_t *a, int write)
{
    uint32_t mark = w32_esp(), slot = w32_push(4), args[5], done = INVALID;

    args[0] = a[0]; args[1] = a[1]; args[2] = a[2]; args[3] = slot; args[4] = 0;
    if (write ? W32WriteFile(args) : W32ReadFile(args))
        done = *(uint32_t *)w32_mem(slot, 4);
    w32_set_esp(mark);
    return done;
}

uint32_t W32_lread(const uint32_t *a) { return rw(a, 0); }
uint32_t W32_lwrite(const uint32_t *a) { return rw(a, 1); }

uint32_t W32_llseek(const uint32_t *a)
{
    uint32_t args[4] = { a[0], a[1], 0, a[2] };

    return W32SetFilePointer(args);
}

uint32_t W32_lclose(const uint32_t *a)
{
    return W32CloseHandle(a) ? 0 : INVALID;
}

/*
 * OpenFile: OF_EXIST asks and closes, OF_DELETE deletes, OF_CREATE makes,
 * anything else opens with the mode's access - and the OFSTRUCT is filled
 * in with the path that was used, 136 bytes as 3.1's.
 */
#define OF_DELETE 0x0200u
#define OF_CREATE 0x1000u
#define OF_EXIST  0x4000u

uint32_t W32OpenFile(const uint32_t *a)
{
    char buf[VFS_MAX_PATH];
    const char *n = str(a[0]), *path;
    uint8_t *of = (uint8_t *)w32_mem(a[1], 136);
    struct vfs_dirent st;
    uint32_t h, i;

    if (!n || !of) return INVALID;
    path = dos_resolve(n, buf, sizeof(buf));
    for (i = 0; i < 136; i++) of[i] = 0;
    of[0] = 136;
    of[1] = 1;
    for (i = 0; path[i] && i < 127; i++) of[8 + i] = (uint8_t)path[i];

    if (a[2] & OF_DELETE) return W32DeleteFileA(a) ? 1 : INVALID;
    if (a[2] & OF_EXIST) {
        if (vfs_stat(path, &st) != 0) { wr16(of + 2, 2); return INVALID; }
        return 1;
    }
    h = open_as(a[0], access_of(a[2]), (a[2] & OF_CREATE) ? 2 : 3);
    if (h == INVALID) wr16(of + 2, 2);
    return h;
}

/* ---- a file's size and times --------------------------------------- */

uint32_t W32GetFileSize(const uint32_t *a)
{
    struct vfs_file *f = w32_handle_file(a[0]);
    uint8_t *hi = a[1] ? (uint8_t *)w32_mem(a[1], 4) : 0;
    int64_t pos, size;

    if (!f) { w32_set_error(6); return INVALID; }
    pos = vfs_seek64(f, 0, 1);
    size = vfs_seek64(f, 0, 2);
    vfs_seek64(f, pos, 0);
    if (hi) wr32(hi, (uint32_t)((uint64_t)size >> 32));
    return (uint32_t)size;
}

/* The times a file was made, read and written: this VFS keeps the last,
   which is given for all three when it is not known. */
uint32_t W32GetFileTime(const uint32_t *a)
{
    int i;

    if (!w32_handle_file(a[0])) return 0;
    for (i = 1; i <= 3; i++) {
        uint8_t *ft = a[i] ? (uint8_t *)w32_mem(a[i], 8) : 0;
        if (ft) { wr32(ft, 0); wr32(ft + 4, 0); }
    }
    return 1;
}

uint32_t W32CompareFileTime(const uint32_t *a)
{
    const uint8_t *x = (const uint8_t *)w32_mem(a[0], 8), *y = (const uint8_t *)w32_mem(a[1], 8);
    uint64_t u, v;

    if (!x || !y) return 0;
    u = (uint64_t)rd32(x) | (uint64_t)rd32(x + 4) << 32;
    v = (uint64_t)rd32(y) | (uint64_t)rd32(y + 4) << 32;
    return u < v ? INVALID : u > v ? 1 : 0;
}

uint32_t W32FileTimeToLocalFileTime(const uint32_t *a)
{
    const uint8_t *x = (const uint8_t *)w32_mem(a[0], 8);
    uint8_t *y = (uint8_t *)w32_mem(a[1], 8);
    int i;

    if (!x || !y) return 0;
    for (i = 0; i < 8; i++) y[i] = x[i];
    return 1;
}

uint32_t W32FileTimeToDosDateTime(const uint32_t *a)
{
    const uint8_t *x = (const uint8_t *)w32_mem(a[0], 8);
    uint8_t *d = (uint8_t *)w32_mem(a[1], 2), *t = (uint8_t *)w32_mem(a[2], 2);
    uint64_t v;
    uint16_t date, time;

    if (!x || !d || !t) return 0;
    v = (uint64_t)rd32(x) | (uint64_t)rd32(x + 4) << 32;
    rtc_fat_pack((int64_t)(v / 10000000ull) - 11644473600LL, &date, &time);
    wr16(d, date);
    wr16(t, time);
    return 1;
}

/* VolumeName, serial, the longest name - 8.3's twelve - flags and "FAT". */
uint32_t W32GetVolumeInformationA(const uint32_t *a)
{
    char *nm = a[1] && a[2] ? (char *)w32_mem(a[1], a[2]) : 0;
    uint8_t *p;
    char *fs = a[6] && a[7] >= 4 ? (char *)w32_mem(a[6], 4) : 0;

    if (nm) nm[0] = 0;
    if ((p = (uint8_t *)w32_mem(a[3], 4)) != 0) wr32(p, 0);
    if ((p = (uint8_t *)w32_mem(a[4], 4)) != 0) wr32(p, 12);
    if ((p = (uint8_t *)w32_mem(a[5], 4)) != 0) wr32(p, 0);
    if (fs) { fs[0] = 'F'; fs[1] = 'A'; fs[2] = 'T'; fs[3] = 0; }
    return 1;
}

/* ---- the rest ------------------------------------------------------- */

uint32_t W32SetEvent(const uint32_t *a) { (void)a; return 1; }
uint32_t W32ResetEvent(const uint32_t *a) { (void)a; return 1; }
uint32_t W32TerminateThread(const uint32_t *a) { (void)a; w32_set_error(6); return 0; }

uint32_t W32DebugBreak(const uint32_t *a)
{
    (void)a;
    kprintf("w32: DebugBreak, which has no debugger here to stop for\n");
    return 0;
}

uint32_t W32LoadLibraryW(const uint32_t *a)
{
    const uint8_t *w = (const uint8_t *)w32_mem(a[0], 2);
    uint32_t n = 0, at, args[1], mark = w32_esp(), i;
    char *d;

    while (w && w32_mem(a[0] + 2 * n, 2) && (w[2 * n] | w[2 * n + 1]) && n < 255) n++;
    at = w32_push(n + 1);
    d = (char *)w32_mem(at, n + 1);
    if (!d || !w) { w32_set_esp(mark); return 0; }
    for (i = 0; i < n; i++) d[i] = (char)w[2 * i];
    d[n] = 0;
    args[0] = at;
    n = W32LoadLibraryA(args);
    w32_set_esp(mark);
    return n;
}
