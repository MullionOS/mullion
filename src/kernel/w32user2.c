/*
 * w32user2.c - the rest of USER32 a Win32s program asks for, stage 3: what
 * Photoshop 3 imports beyond a window and its message loop - menus,
 * rectangles and points, dialog items, properties, strings and wsprintfA,
 * placement, timers, deferred positioning.
 *
 * Three shapes of handler, and which is which is the whole of the work:
 *
 *   - a NATIVE function that takes a flat pointer is handed the program's
 *     memory directly, through w32_mem: a string, a buffer of chars, an
 *     int, a PALETTEENTRY - anything whose layout is the same in both;
 *   - a RECT or a POINT is four words here and four doublewords there,
 *     and is converted both ways;
 *   - a WIN16 handler that takes a far pointer is handed a Win16 block
 *     the structure is copied into and out of, as Win32s did when it
 *     thunked down.
 *
 * Rectangle arithmetic needs no USER at all, and is done in 32 bits here,
 * as Win32 did it - a RECT narrowed to Win16's words and widened back
 * would lose what a program keeps in one past 32767.
 */

#include "win32.h"
#include "user.h"
#include "gdi.h"
#include "window.h"
#include "dialog.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "serial.h"
#include "cursor.h"
#include "clipboard.h"
#include "scroll.h"

BOOL W16SetWindowPos(WORD, WORD, int, int, int, int, WORD);
WORD W16GetSystemMetrics(int);

uint32_t w32_proc_tag(uint32_t addr);

/* the Win16 handlers called through a far pointer */
HCURSOR W16LoadCursor(WORD inst, DWORD name);
BOOL  W16RedrawWindow(WORD, DWORD, WORD, WORD);
int   W16ScrollWindow(WORD, int, int, DWORD, DWORD);
WORD  W16SetTimer(WORD, WORD, WORD, DWORD);
BOOL  W16SystemParametersInfo(WORD, WORD, DWORD, WORD);
BOOL  W16GetWindowPlacement(WORD, DWORD);
BOOL  W16WinHelp(WORD, DWORD, WORD, DWORD);

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static int32_t s32(uint32_t v) { return (int32_t)v; }

static const char *str(uint32_t a) { return a ? w32_str(a) : 0; }

/* ---- RECT and POINT, both ways -------------------------------------- */

static int rect16(uint32_t at, RECT *r)
{
    const uint8_t *p = (const uint8_t *)w32_mem(at, 16);

    if (!p) return 0;
    r->left = (int16_t)rd32(p); r->top = (int16_t)rd32(p + 4);
    r->right = (int16_t)rd32(p + 8); r->bottom = (int16_t)rd32(p + 12);
    return 1;
}

static void rect32(uint32_t at, const RECT *r)
{
    uint8_t *p = (uint8_t *)w32_mem(at, 16);

    if (!p) return;
    wr32(p, (uint32_t)(int32_t)r->left); wr32(p + 4, (uint32_t)(int32_t)r->top);
    wr32(p + 8, (uint32_t)(int32_t)r->right); wr32(p + 12, (uint32_t)(int32_t)r->bottom);
}

static int point16(uint32_t at, POINT *pt)
{
    const uint8_t *p = (const uint8_t *)w32_mem(at, 8);

    if (!p) return 0;
    pt->x = (int16_t)rd32(p); pt->y = (int16_t)rd32(p + 4);
    return 1;
}

static void point32(uint32_t at, const POINT *pt)
{
    uint8_t *p = (uint8_t *)w32_mem(at, 8);

    if (!p) return;
    wr32(p, (uint32_t)(int32_t)pt->x); wr32(p + 4, (uint32_t)(int32_t)pt->y);
}

/* A Win16 block to hand a far-pointer handler, given back after. */
static DWORD far16(WORD *h, uint32_t n)
{
    *h = W16GlobalAlloc(0x0042, n ? n : 1);
    return *h ? W16GlobalLock(*h) : 0;
}

static uint32_t far_rect(WORD *h, uint32_t at)
{
    RECT r;
    DWORD fp;

    *h = 0;
    if (!at || !rect16(at, &r)) return 0;
    fp = far16(h, sizeof(RECT));
    if (fp) *(RECT *)w16_ptr(fp) = r;
    return fp;
}

void w32_free16(WORD h);
static void free16(WORD h) { w32_free16(h); }

/* ---- rectangle arithmetic, in 32 bits ------------------------------- */

static uint32_t *r4(uint32_t at) { return (uint32_t *)w32_mem(at, 16); }

uint32_t W32SetRect(const uint32_t *a)
{
    uint32_t *r = r4(a[0]);

    if (!r) return 0;
    r[0] = a[1]; r[1] = a[2]; r[2] = a[3]; r[3] = a[4];
    return 1;
}

uint32_t W32SetRectEmpty(const uint32_t *a)
{
    uint32_t *r = r4(a[0]);

    if (!r) return 0;
    r[0] = r[1] = r[2] = r[3] = 0;
    return 1;
}

uint32_t W32IsRectEmpty(const uint32_t *a)
{
    uint32_t *r = r4(a[0]);

    return !r || s32(r[2]) <= s32(r[0]) || s32(r[3]) <= s32(r[1]);
}

uint32_t W32OffsetRect(const uint32_t *a)
{
    uint32_t *r = r4(a[0]);

    if (!r) return 0;
    r[0] += a[1]; r[2] += a[1]; r[1] += a[2]; r[3] += a[2];
    return 1;
}

uint32_t W32InflateRect(const uint32_t *a)
{
    uint32_t *r = r4(a[0]);

    if (!r) return 0;
    r[0] -= a[1]; r[2] += a[1]; r[1] -= a[2]; r[3] += a[2];
    return 1;
}

static int32_t mx(int32_t a, int32_t b) { return a > b ? a : b; }
static int32_t mn(int32_t a, int32_t b) { return a < b ? a : b; }

uint32_t W32IntersectRect(const uint32_t *a)
{
    uint32_t *d = r4(a[0]), *x = r4(a[1]), *y = r4(a[2]);
    int32_t l, t, rr, b;

    if (!d || !x || !y) return 0;
    l = mx(s32(x[0]), s32(y[0])); t = mx(s32(x[1]), s32(y[1]));
    rr = mn(s32(x[2]), s32(y[2])); b = mn(s32(x[3]), s32(y[3]));
    if (rr <= l || b <= t) { d[0] = d[1] = d[2] = d[3] = 0; return 0; }
    d[0] = (uint32_t)l; d[1] = (uint32_t)t; d[2] = (uint32_t)rr; d[3] = (uint32_t)b;
    return 1;
}

uint32_t W32UnionRect(const uint32_t *a)
{
    uint32_t *d = r4(a[0]), *x = r4(a[1]), *y = r4(a[2]);
    int ex, ey;

    if (!d || !x || !y) return 0;
    ex = s32(x[2]) <= s32(x[0]) || s32(x[3]) <= s32(x[1]);
    ey = s32(y[2]) <= s32(y[0]) || s32(y[3]) <= s32(y[1]);
    if (ex && ey) { d[0] = d[1] = d[2] = d[3] = 0; return 0; }
    if (ex) { d[0] = y[0]; d[1] = y[1]; d[2] = y[2]; d[3] = y[3]; return 1; }
    if (ey) { d[0] = x[0]; d[1] = x[1]; d[2] = x[2]; d[3] = x[3]; return 1; }
    d[0] = (uint32_t)mn(s32(x[0]), s32(y[0])); d[1] = (uint32_t)mn(s32(x[1]), s32(y[1]));
    d[2] = (uint32_t)mx(s32(x[2]), s32(y[2])); d[3] = (uint32_t)mx(s32(x[3]), s32(y[3]));
    return 1;
}

/* A POINT passed by value is two doublewords on the stack. */
uint32_t W32PtInRect(const uint32_t *a)
{
    uint32_t *r = r4(a[0]);

    return r && s32(a[1]) >= s32(r[0]) && s32(a[1]) < s32(r[2])
             && s32(a[2]) >= s32(r[1]) && s32(a[2]) < s32(r[3]);
}

/* ---- points and the window's own rectangles ------------------------- */

uint32_t W32ClientToScreen(const uint32_t *a)
{
    POINT p;

    if (!point16(a[1], &p) || !ClientToScreen((HWND)a[0], &p)) return 0;
    point32(a[1], &p);
    return 1;
}

uint32_t W32ScreenToClient(const uint32_t *a)
{
    POINT p;

    if (!point16(a[1], &p) || !ScreenToClient((HWND)a[0], &p)) return 0;
    point32(a[1], &p);
    return 1;
}

uint32_t W32GetCursorPos(const uint32_t *a)
{
    POINT p;

    GetCursorPos(&p);
    point32(a[0], &p);
    return 1;
}

uint32_t W32WindowFromPoint(const uint32_t *a)
{
    POINT p;

    p.x = (int16_t)a[0]; p.y = (int16_t)a[1];
    return (uint32_t)WindowFromPoint(p);
}

uint32_t W32GetUpdateRect(const uint32_t *a)
{
    RECT r;
    BOOL b = GetUpdateRect((HWND)a[0], &r, (BOOL)a[2]);

    if (a[1]) rect32(a[1], &r);
    return (uint32_t)b;
}

uint32_t W32ValidateRect(const uint32_t *a)
{
    RECT r;

    return (uint32_t)ValidateRect((HWND)a[0], a[1] && rect16(a[1], &r) ? &r : 0);
}

uint32_t W32DrawFocusRect(const uint32_t *a)
{
    RECT r;

    return rect16(a[1], &r) ? (uint32_t)DrawFocusRect((HDC)a[0], &r) : 0;
}

uint32_t W32FrameRect(const uint32_t *a)
{
    RECT r;

    return rect16(a[1], &r) ? (uint32_t)FrameRect((HDC)a[0], &r, (HBRUSH)a[2]) : 0;
}

uint32_t W32InvertRect(const uint32_t *a)
{
    RECT r;

    return rect16(a[1], &r) ? (uint32_t)InvertRect((HDC)a[0], &r) : 0;
}

uint32_t W32DrawTextA(const uint32_t *a)
{
    RECT r;
    const char *s;
    int n = (int)a[2], k;

    if (!rect16(a[3], &r)) return 0;
    if (n < 0) { s = str(a[1]); n = -1; }
    else s = (const char *)w32_mem(a[1], n ? (uint32_t)n : 1);
    if (!s) return 0;
    k = DrawText((HDC)a[0], s, n, &r, (UINT)a[4]);
    rect32(a[3], &r);
    return (uint32_t)k;
}

uint32_t W32RedrawWindow(const uint32_t *a)
{
    WORD h;
    DWORD r = far_rect(&h, a[1]);
    BOOL b = W16RedrawWindow((WORD)a[0], r, (WORD)a[2], (WORD)a[3]);

    free16(h);
    return (uint32_t)b;
}

uint32_t W32ScrollWindow(const uint32_t *a)
{
    WORD h1, h2;
    DWORD r1 = far_rect(&h1, a[3]), r2 = far_rect(&h2, a[4]);
    int k = W16ScrollWindow((WORD)a[0], (int)a[1], (int)a[2], r1, r2);

    free16(h1);
    free16(h2);
    return (uint32_t)k;
}

/* WINDOWPLACEMENT: three words, two POINTs and a RECT - 22 bytes here,
   44 there. */
uint32_t W32GetWindowPlacement(const uint32_t *a)
{
    WORD h;
    DWORD fp = far16(&h, 22);
    const uint8_t *s = fp ? (const uint8_t *)w16_ptr(fp) : 0;
    uint8_t *d = (uint8_t *)w32_mem(a[1], 44);
    int i;
    BOOL b = 0;

    if (s && d) {
        *(uint16_t *)(void *)w16_ptr(fp) = 22;
        b = W16GetWindowPlacement((WORD)a[0], fp);
        wr32(d, 44);
        for (i = 0; i < 2; i++) wr32(d + 4 + 4 * i, (uint32_t)(s[2 + 2 * i] | s[3 + 2 * i] << 8));
        for (i = 0; i < 8; i++)
            wr32(d + 12 + 4 * i, (uint32_t)(int32_t)(int16_t)(s[6 + 2 * i] | s[7 + 2 * i] << 8));
    }
    free16(h);
    return (uint32_t)b;
}

/* ---- menus ------------------------------------------------------------ */

#define MF_BITMAP_     0x0004
#define MF_OWNERDRAW_  0x0100
#define MF_SEPARATOR_  0x0800

/* The text is a string only for a string item; the other kinds carry a
   handle or a value there, which this menu does not draw. */
static const char *item_text(uint32_t flags, uint32_t v)
{
    if (flags & (MF_BITMAP_ | MF_OWNERDRAW_ | MF_SEPARATOR_)) return 0;
    return str(v);
}

uint32_t W32AppendMenuA(const uint32_t *a)
{
    return (uint32_t)AppendMenu((HMENU)a[0], (UINT)a[1], (UINT)a[2], item_text(a[1], a[3]));
}

uint32_t W32InsertMenuA(const uint32_t *a)
{
    return (uint32_t)InsertMenu((HMENU)a[0], (UINT)a[1], (UINT)a[2], (UINT)a[3],
                                item_text(a[2], a[4]));
}

uint32_t W32ModifyMenuA(const uint32_t *a)
{
    return (uint32_t)ModifyMenu((HMENU)a[0], (UINT)a[1], (UINT)a[2], (UINT)a[3],
                                item_text(a[2], a[4]));
}

uint32_t W32GetMenuStringA(const uint32_t *a)
{
    char *b = (char *)w32_mem(a[2], a[3] ? a[3] : 1);

    return b ? (uint32_t)GetMenuString((HMENU)a[0], (UINT)a[1], b, (int)a[3], (UINT)a[4]) : 0;
}

uint32_t W32TrackPopupMenu(const uint32_t *a)
{
    return (uint32_t)TrackPopupMenu((HMENU)a[0], (UINT)a[1], (int)a[2], (int)a[3],
                                    (int)a[4], (HWND)a[5], 0);
}

/* ---- dialog items, classes, properties, names ------------------------- */

uint32_t W32GetDlgItemTextA(const uint32_t *a)
{
    char *b = (char *)w32_mem(a[2], a[3] ? a[3] : 1);

    return b ? (uint32_t)GetDlgItemText((HWND)a[0], (int)a[1], b, (int)a[3]) : 0;
}

uint32_t W32SetDlgItemTextA(const uint32_t *a)
{
    return (uint32_t)SetDlgItemText((HWND)a[0], (int)a[1], a[2] ? str(a[2]) : "");
}

uint32_t W32GetClassNameA(const uint32_t *a)
{
    char *b = (char *)w32_mem(a[1], a[2] ? a[2] : 1);

    return b ? (uint32_t)GetClassName((HWND)a[0], b, (int)a[2]) : 0;
}

uint32_t W32FindWindowA(const uint32_t *a)
{
    return (uint32_t)FindWindow((a[0] >> 16) ? str(a[0]) : 0, str(a[1]));
}

uint32_t W32UnregisterClassA(const uint32_t *a)
{
    const char *n = str(a[0]);

    return n ? (uint32_t)UnregisterClass(n, 0) : 0;
}

uint32_t W32RegisterWindowMessageA(const uint32_t *a)
{
    const char *n = str(a[0]);

    return n ? (uint32_t)RegisterWindowMessage(n) : 0;
}

uint32_t W32RegisterClipboardFormatA(const uint32_t *a)
{
    const char *n = str(a[0]);

    return n ? (uint32_t)RegisterClipboardFormat(n) : 0;
}

/*
 * A property is named by a string or by an atom. The atom is given a name
 * of its own here - "#" and its number - which is the same every time it
 * is asked, so a program setting by atom gets back by atom.
 */
static const char *prop_name(uint32_t v, char *buf)
{
    int i = 0, k;
    char t[8];

    if (v >> 16) return str(v);
    buf[i++] = '#';
    k = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) buf[i++] = t[--k];
    buf[i] = 0;
    return buf;
}

uint32_t W32GetPropA(const uint32_t *a)
{
    char b[12];
    const char *n = prop_name(a[1], b);

    return n ? (uint32_t)GetProp((HWND)a[0], n) : 0;
}

uint32_t W32SetPropA(const uint32_t *a)
{
    char b[12];
    const char *n = prop_name(a[1], b);

    return n ? (uint32_t)SetProp((HWND)a[0], n, (HANDLE16)a[2]) : 0;
}

uint32_t W32RemovePropA(const uint32_t *a)
{
    char b[12];
    const char *n = prop_name(a[1], b);

    return n ? (uint32_t)RemoveProp((HWND)a[0], n) : 0;
}

/* ---- scroll range, timers, deferred positions ------------------------ */

uint32_t W32GetScrollRange(const uint32_t *a)
{
    int lo = 0, hi = 0;
    uint8_t *p1 = (uint8_t *)w32_mem(a[2], 4), *p2 = (uint8_t *)w32_mem(a[3], 4);

    GetScrollRange((HWND)a[0], (int)a[1], &lo, &hi);
    if (p1) wr32(p1, (uint32_t)lo);
    if (p2) wr32(p2, (uint32_t)hi);
    return 1;
}

/* A timer's procedure is a 32-bit address, stored as a tag the way a
   window procedure is - see w32user.c. */
uint32_t W32SetTimer(const uint32_t *a)
{
    return (uint32_t)W16SetTimer((WORD)a[0], (WORD)a[1],
                                 (WORD)(a[2] > 0xFFFF ? 0xFFFF : a[2]),
                                 a[3] ? w32_proc_tag(a[3]) : 0);
}

/* Deferred positioning, done at once: the end result of a set of moves is
   the same, which is what a program relies on. */
uint32_t W32BeginDeferWindowPos(const uint32_t *a) { (void)a; return 1; }
uint32_t W32EndDeferWindowPos(const uint32_t *a) { (void)a; return 1; }
uint32_t W32DeferWindowPos(const uint32_t *a)
{
    W16SetWindowPos((WORD)a[1], (WORD)a[2], (int)a[3], (int)a[4], (int)a[5],
                    (int)a[6], (WORD)a[7]);
    return a[0];
}

/* ---- system settings and help ---------------------------------------- */

#define SPI_GETWORKAREA_ 48

uint32_t W32SystemParametersInfoA(const uint32_t *a)
{
    WORD h;
    DWORD fp;
    BOOL b;
    uint8_t *d;

    if (a[0] == SPI_GETWORKAREA_) {
        RECT r;

        r.left = 0; r.top = 0;
        r.right = (int16_t)W16GetSystemMetrics(0); r.bottom = (int16_t)W16GetSystemMetrics(1);
        rect32(a[2], &r);
        return 1;
    }
    /* the rest are a word, widened, or nothing */
    fp = far16(&h, 64);
    b = fp ? W16SystemParametersInfo((WORD)a[0], (WORD)a[1], fp, (WORD)a[3]) : 0;
    d = a[2] ? (uint8_t *)w32_mem(a[2], 4) : 0;
    if (b && d && fp) {
        const uint8_t *s = (const uint8_t *)w16_ptr(fp);
        wr32(d, (uint32_t)(int32_t)(int16_t)(s[0] | s[1] << 8));
    }
    free16(h);
    return (uint32_t)b;
}

uint32_t W32WinHelpA(const uint32_t *a)
{
    const char *f = str(a[1]);
    WORD h = 0;
    DWORD fp = 0;
    uint32_t n = 0, i;
    BOOL b;

    if (f) {
        while (f[n]) n++;
        fp = far16(&h, n + 1);
        if (fp) { char *d = (char *)w16_ptr(fp); for (i = 0; i <= n; i++) d[i] = f[i]; }
    }
    b = W16WinHelp((WORD)a[0], fp, (WORD)a[2], a[3]);
    free16(h);
    return (uint32_t)b;
}

/* ---- hooks: accepted, not yet called ------------------------------------ */
/*
 * A 32-bit hook procedure would be called through the same translation a
 * window procedure is; until a program is found that needs its hook to
 * run, one is accepted and said so, rather than refused - Photoshop sets
 * one and goes on without it mattering.
 */
uint32_t W32SetWindowsHookExA(const uint32_t *a)
{
    kprintf("w32: SetWindowsHookExA(%d) accepted and not called\n", (int)a[0]);
    return 0x7E00u + (a[0] & 0xFF);
}

uint32_t W32UnhookWindowsHookEx(const uint32_t *a) { (void)a; return 1; }
uint32_t W32CallNextHookEx(const uint32_t *a) { (void)a; return 0; }

/* ---- characters --------------------------------------------------------- */

static char low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

uint32_t W32CharLowerA(const uint32_t *a)
{
    char *s;

    if (!(a[0] >> 16)) return (uint32_t)(uint8_t)low((char)a[0]);
    s = (char *)w32_str(a[0]);
    for (; s && *s; s++) *s = low(*s);
    return a[0];
}

/* The OEM and ANSI sets agree below 128, and nothing here draws above it
   in the system font: copied as they are. */
static uint32_t copy_chars(uint32_t from, uint32_t to, int32_t n)
{
    const char *s = n < 0 ? str(from) : (const char *)w32_mem(from, n ? (uint32_t)n : 1);
    char *d;
    int32_t i;

    if (!s) return 0;
    if (n < 0) { n = 0; while (s[n]) n++; n++; }
    d = (char *)w32_mem(to, n ? (uint32_t)n : 1);
    if (!d) return 0;
    for (i = 0; i < n; i++) d[i] = s[i];
    return 1;
}

uint32_t W32CharToOemA(const uint32_t *a) { return copy_chars(a[0], a[1], -1); }
uint32_t W32OemToCharA(const uint32_t *a) { return copy_chars(a[0], a[1], -1); }
uint32_t W32CharToOemBuffA(const uint32_t *a) { return copy_chars(a[0], a[1], (int32_t)a[2]); }

/* ---- wsprintfA ----------------------------------------------------------- */
/*
 * Windows' own formatter, which is not C's: %d %i %u %x %X %c %s with the
 * flags '-' and '0', a width, a precision for a string, and 'l' and 'h'
 * accepted and meaning nothing in 32 bits. wsprintfA is cdecl - the one
 * USER32 entry point that is - so its stub cleans nothing and the
 * arguments are read off the caller's stack past the format.
 */
static uint32_t format(char *out, uint32_t max, const char *f, const uint32_t *arg, int nargs)
{
    uint32_t n = 0;
    int k = 0;

    while (*f && n + 1 < max) {
        char tmp[16], pad = ' ';
        const char *s;
        int left = 0, width = 0, prec = -1, len, neg = 0, i;
        uint32_t v;

        if (*f != '%') { out[n++] = *f++; continue; }
        f++;
        if (*f == '%') { out[n++] = '%'; f++; continue; }
        if (*f == '-') { left = 1; f++; }
        if (*f == '0') { pad = '0'; f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (*f == '.') { prec = 0; f++; while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0'); }
        while (*f == 'l' || *f == 'h') f++;
        v = k < nargs ? arg[k] : 0;
        k++;
        switch (*f) {
        case 'd': case 'i':
            if ((int32_t)v < 0) { neg = 1; v = (uint32_t)-(int32_t)v; }
            /* fall through */
        case 'u':
            len = 0;
            do { tmp[len++] = (char)('0' + v % 10); v /= 10; } while (v);
            if (neg) tmp[len++] = '-';
            break;
        case 'x': case 'X':
            len = 0;
            do {
                int d = (int)(v & 15);
                tmp[len++] = (char)(d < 10 ? '0' + d : (*f == 'x' ? 'a' : 'A') + d - 10);
                v >>= 4;
            } while (v);
            break;
        case 'c':
            tmp[0] = (char)v; len = 1;
            break;
        case 's':
            s = v ? w32_str(v) : "(null)";
            if (!s) s = "";
            len = 0;
            while (s[len] && (prec < 0 || len < prec)) len++;
            for (i = 0; !left && i < width - len && n + 1 < max; i++) out[n++] = ' ';
            for (i = 0; i < len && n + 1 < max; i++) out[n++] = s[i];
            for (i = 0; left && i < width - len && n + 1 < max; i++) out[n++] = ' ';
            f++;
            continue;
        default:
            f++;
            continue;
        }
        f++;
        if (neg && pad == '0' && !left) {   /* the sign before the zeros */
            out[n++] = '-'; len--; width--;
        }
        {
            int total = len;

            for (i = 0; !left && i < width - total && n + 1 < max; i++) out[n++] = pad;
            while (len && n + 1 < max) out[n++] = tmp[--len];
            for (i = 0; left && i < width - total && n + 1 < max; i++) out[n++] = ' ';
        }
    }
    out[n] = 0;
    return n;
}

uint32_t W32wsprintfA(const uint32_t *a)
{
    const char *f = str(a[1]);
    char *out = (char *)w32_mem(a[0], 1024);
    const uint32_t *args = (const uint32_t *)w32_mem(w32_addr(a) + 8, 32 * 4);

    if (!f || !out || !args) return 0;
    return format(out, 1024, f, args, 32);
}

uint32_t W32wvsprintfA(const uint32_t *a)
{
    const char *f = str(a[1]);
    char *out = (char *)w32_mem(a[0], 1024);
    const uint32_t *args = (const uint32_t *)w32_mem(a[2], 32 * 4);

    if (!f || !out || !args) return 0;
    return format(out, 1024, f, args, 32);
}

/* ---- what Photoshop's plug-ins ask for, stage 5 ---------------------- */

/* Win32's BOOL is four bytes and the number is a full int, sign extended
   when the caller asked for a signed one. */
uint32_t W32GetDlgItemInt(const uint32_t *a)
{
    BOOL t = 0;
    UINT v = GetDlgItemInt((HWND)a[0], (int)a[1], &t, (BOOL)(a[3] != 0));
    uint8_t *p = a[2] ? (uint8_t *)w32_mem(a[2], 4) : 0;

    if (p) wr32(p, t ? 1 : 0);
    return a[3] ? (uint32_t)(int32_t)(int16_t)v : (uint32_t)v;
}

/* Points from one window's client area to another's, zero the screen at
   either end; the answer is how far they moved, x low and y high. */
uint32_t W32MapWindowPoints(const uint32_t *a)
{
    POINT o = { 0, 0 }, q;
    uint32_t i;

    if (a[0]) ClientToScreen((HWND)a[0], &o);
    if (a[1]) ScreenToClient((HWND)a[1], &o);
    for (i = 0; i < a[3] && i < 0x4000; i++) {
        if (!point16(a[2] + 8 * i, &q)) return 0;
        q.x = (int16_t)(q.x + o.x);
        q.y = (int16_t)(q.y + o.y);
        point32(a[2] + 8 * i, &q);
    }
    return (uint32_t)(uint16_t)o.x | (uint32_t)(uint16_t)o.y << 16;
}

/* There is one screen and one person in front of it, so the window that
   is to be in front is made the active one. */
uint32_t W32SetForegroundWindow(const uint32_t *a)
{
    if (!IsWindow((HWND)a[0])) return 0;
    BringWindowToTop((HWND)a[0]);
    SetActiveWindow((HWND)a[0]);
    return 1;
}
