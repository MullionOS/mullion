/*
 * w32user.c - USER32 and GDI32 for a Win32s program over the Win16 USER
 * and GDI this kernel already is, stage 3: windows, their procedures,
 * messages, painting.
 *
 * WHAT WIN32S DID, AND WHAT THIS DOES. Win32s's USER32 was a layer of
 * thunks over the 16-bit USER: a Win32 window was a Win16 window, and a
 * message travelled in its 16-bit form and was translated into the 32-bit
 * one on the way into a 32-bit window procedure, and back on the way out.
 * This is the same arrangement and for the same reason - every path that
 * reaches a window procedure here, the message loop, SendMessage between
 * tasks, dialogs, hooks, subclassing, goes through the one field a Win16
 * procedure lives in, `proc16`.
 *
 * So a 32-bit window procedure is stored THERE, as a tag: W32_PROC_SEL in
 * the high word, which no LDT selector here ever is, and an index into a
 * table of program addresses in the low. win16_wndproc sees the tag and
 * comes here instead of entering 16-bit code, and here the message is
 * translated and the procedure called with w32_call.
 *
 * THE TRANSLATION. Most messages are the same in both: a word widened to
 * a doubleword. A handful moved their halves between wParam and lParam
 * when Win32 widened a handle - WM_COMMAND, the scroll messages,
 * WM_ACTIVATE, WM_MENUSELECT - and WM_CTLCOLOR became seven messages.
 * And the ones that carry a POINTER carry a Win16 far pointer to a Win16
 * structure, which a 32-bit program can neither reach nor read: the
 * structure is rebuilt in its 32-bit shape on the program's own stack,
 * and what the procedure wrote into it copied back.
 *
 * AND A MESSAGE HANDED BACK. A procedure passes what it does not handle
 * to DefWindowProcA with the 32-bit form it was given. Translating that
 * back would be a second translation that has to agree with the first,
 * so the message in flight is remembered instead, and DefWindowProcA
 * given the one it came from hands the native DefWindowProc the original.
 */

#include "win32.h"
#include "user.h"
#include "gdi.h"
#include "window.h"
#include "pe.h"
#include "win16.h"
#include "win16kernel.h"
#include "serial.h"
#include "win16seg.h"
#include "dialog.h"
#include "mdi.h"

HCURSOR W16LoadCursor(WORD inst, DWORD name);
HICON   W16LoadIcon(WORD inst, DWORD name);
WORD    W16GetDC(WORD hwnd);
void    w16_set_createparams(DWORD param);

#define W32_PROC_SEL 0xFFE7u
#define MAX_PROCS    256

static uint32_t g_procs[MAX_PROCS];
static int      g_nprocs;

void w32_user_start(void) { g_nprocs = 0; }

int w32_is_proc_tag(uint32_t p) { return (p >> 16) == W32_PROC_SEL; }

/* The tag a program address is stored under, made the first time. */
uint32_t w32_proc_tag(uint32_t addr)
{
    int i;

    if (!addr) return 0;
    if (w32_is_proc_tag(addr) || (addr >> 16) == 0xFFFF) return addr;
    for (i = 0; i < g_nprocs; i++)
        if (g_procs[i] == addr) return W32_PROC_SEL << 16 | (uint32_t)i;
    if (g_nprocs == MAX_PROCS) return 0;
    g_procs[g_nprocs] = addr;
    return W32_PROC_SEL << 16 | (uint32_t)g_nprocs++;
}

/* The classes a 32-bit library registered, released as it unloads: those
   whose procedure is inside the image from lo to hi. */
static uint32_t g_gone_lo, g_gone_hi;

static int proc_in_gone(DWORD p)
{
    uint32_t a;

    if (!w32_is_proc_tag(p) || (p & 0xFFFF) >= (uint32_t)g_nprocs) return 0;
    a = g_procs[p & 0xFFFF];
    return a >= g_gone_lo && a < g_gone_hi;
}

void w32_library_classes_gone(uint32_t lo, uint32_t hi)
{
    int n;

    g_gone_lo = lo;
    g_gone_hi = hi;
    n = win_classes_gone(proc_in_gone);
    if (n) kprintf("w32: %d class%s of the library released\n", n, n == 1 ? "" : "es");
}

/* What a 32-bit program is told a procedure is: its own address for one
   of its own, and the tag of anything else, which it can only hand back. */
static uint32_t proc_for_program(uint32_t p)
{
    if (w32_is_proc_tag(p) && (p & 0xFFFF) < (uint32_t)g_nprocs)
        return g_procs[p & 0xFFFF];
    return p;
}

/* ---- small helpers -------------------------------------------------- */

static uint32_t rd16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}
static void wr16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static int32_t s16(uint32_t v) { return (int32_t)(int16_t)(uint16_t)v; }

/* A string onto the program's stack, as a program address. */
static uint32_t push_str(const char *s)
{
    uint32_t n = 0, at, i;
    char *d;

    if (!s) return 0;
    while (s[n]) n++;
    at = w32_push(n + 1);
    d = (char *)w32_mem(at, n + 1);
    if (!d) return 0;
    for (i = 0; i <= n; i++) d[i] = s[i];
    return at;
}

/* ---- the message in flight ----------------------------------------- */

static struct flight {
    uint32_t hwnd, msg, wp, lp;     /* the 32-bit form the program got  */
    uint32_t msg16, wp16, lp16;     /* and the one it came from         */
    uint8_t *s16;                   /* a Win16 structure it carries     */
    uint32_t buf;                   /* and its 32-bit copy              */
} g_flight[16];
static int g_nflight;

static int in_flight(uint32_t h, uint32_t m, uint32_t w, uint32_t l)
{
    int i;

    for (i = g_nflight - 1; i >= 0; i--)
        if (g_flight[i].hwnd == h && g_flight[i].msg == m
            && g_flight[i].wp == w && g_flight[i].lp == l)
            return i;
    return -1;
}

/* ---- sixteen to thirty-two: into a 32-bit procedure ---------------- */

static void fill32(uint32_t msg, uint32_t wp, const uint8_t *s16p, uint32_t buf);

#define WM_CREATE_          0x0001
#define WM_ACTIVATE_        0x0006
#define WM_SETTEXT_         0x000C
#define WM_GETTEXT_         0x000D
#define WM_CTLCOLOR16       0x0019
#define WM_GETMINMAXINFO_   0x0024
#define WM_WINDOWPOSCHANGING_ 0x0046
#define WM_WINDOWPOSCHANGED_  0x0047
#define WM_NCCREATE_        0x0081
#define WM_NCCALCSIZE_      0x0083
#define WM_COMMAND_         0x0111
#define WM_HSCROLL_         0x0114
#define WM_VSCROLL_         0x0115
#define WM_MENUSELECT_      0x011F
#define WM_CTLCOLORMSGBOX_  0x0132
#define WM_PARENTNOTIFY_    0x0210

/*
 * Call a 32-bit window procedure with a message in its Win16 form - the
 * only way into one, because every path ends at win16_wndproc.
 */
/* A Win16 far pointer a 32-bit procedure is to be handed as an address of
   its own instead: set by COMDLG32 around a dialog with a hook. */
/*
 * A Win16 block the 32-bit layer copied something into, given back:
 * unlocked first, because GlobalFree refuses a locked block and says so -
 * which is how Photoshop 3 used up all 2048 blocks a string at a time.
 */
void w32_free16(WORD h)
{
    int i;

    if (!h) return;
    for (i = 0; i < 8 && W16GlobalUnlock(h); i++) ;
    W16GlobalFree(h);
}

uint32_t g_w32_lp_from, g_w32_lp_to;

/* WM_MDICREATE's structure, in its Win16 copy and in the program's own:
   the child's WM_CREATE carries the first in lpCreateParams, and a
   32-bit child is handed the second */
static DWORD    g_mdi16;
static uint32_t g_mdi32;
const struct pe_image *w32_module_image(uint32_t hmod, uint32_t *at);

int32_t w32_wndproc(uint32_t tag, uint16_t hwnd, uint16_t msg, uint16_t wp, int32_t lp)
{
    uint32_t idx = tag & 0xFFFF, a[4], esp = w32_esp(), r;
    uint32_t m32 = msg, w32 = wp, l32 = (uint32_t)lp, buf = 0, n;
    uint8_t *s16p = 0, *p;

    if (!g_w32_active || idx >= (uint32_t)g_nprocs) return 0;

    switch (msg) {
    case WM_COMMAND_:
        w32 = wp | (uint32_t)((DWORD)lp >> 16) << 16;
        l32 = (DWORD)lp & 0xFFFF;
        break;
    case WM_HSCROLL_: case WM_VSCROLL_:
        w32 = wp | ((DWORD)lp & 0xFFFF) << 16;
        l32 = (DWORD)lp >> 16;
        break;
    case WM_ACTIVATE_:
        w32 = wp | ((DWORD)lp >> 16) << 16;
        l32 = (DWORD)lp & 0xFFFF;
        break;
    case WM_MENUSELECT_:
        w32 = wp | ((DWORD)lp & 0xFFFF) << 16;
        l32 = (DWORD)lp >> 16;
        break;
    case WM_CTLCOLOR16:
        m32 = WM_CTLCOLORMSGBOX_ + ((DWORD)lp >> 16);
        l32 = (DWORD)lp & 0xFFFF;
        break;
    case WM_PARENTNOTIFY_:
        if (wp == WM_CREATE_ || wp == 0x0002) {         /* WM_DESTROY */
            w32 = wp | ((DWORD)lp >> 16) << 16;
            l32 = (DWORD)lp & 0xFFFF;
        }
        break;

    case WM_MDIACTIVATE:
        /* 3.1 says whether, and packs the two windows in lParam; Win32
           has the one losing the activation in wParam and the one
           gaining it in lParam */
        w32 = (DWORD)lp >> 16;
        l32 = (DWORD)lp & 0xFFFF;
        break;

    case WM_CREATE_: case WM_NCCREATE_:
        /* CREATESTRUCT: 34 bytes of words and far pointers, 48 of
           doublewords and program addresses */
        s16p = (uint8_t *)w16_ptr((DWORD)lp);
        if (!s16p) break;
        {
            uint32_t cls = (rd32(s16p + 26) >> 16) ? push_str((const char *)w16_ptr(rd32(s16p + 26)))
                                                    : rd32(s16p + 26) & 0xFFFF;
            uint32_t name = push_str((const char *)w16_ptr(rd32(s16p + 22)));

            buf = w32_push(48);
            p = (uint8_t *)w32_mem(buf, 48);
            wr32(p + 0, g_mdi16 && rd32(s16p + 0) == g_mdi16
                        ? g_mdi32 : rd32(s16p + 0));    /* lpCreateParams */
            wr32(p + 4, rd16(s16p + 4));                /* hInstance */
            wr32(p + 8, rd16(s16p + 6));                /* hMenu */
            wr32(p + 12, rd16(s16p + 8));               /* hwndParent */
            wr32(p + 16, (uint32_t)s16(rd16(s16p + 10)));   /* cy */
            wr32(p + 20, (uint32_t)s16(rd16(s16p + 12)));   /* cx */
            wr32(p + 24, (uint32_t)s16(rd16(s16p + 14)));   /* y */
            wr32(p + 28, (uint32_t)s16(rd16(s16p + 16)));   /* x */
            wr32(p + 32, rd32(s16p + 18));              /* style */
            wr32(p + 36, name);
            wr32(p + 40, cls);
            wr32(p + 44, rd32(s16p + 30));              /* dwExStyle */
            l32 = buf;
        }
        break;

    case WM_SETTEXT_:
        l32 = push_str((const char *)w16_ptr((DWORD)lp));
        break;
    case WM_GETTEXT_:
        s16p = (uint8_t *)w16_ptr((DWORD)lp);
        if (!s16p || !wp) break;
        buf = l32 = w32_push(wp);
        break;
    case WM_GETMINMAXINFO_:
        s16p = (uint8_t *)w16_ptr((DWORD)lp);
        if (s16p) buf = l32 = w32_push(40);
        break;
    case WM_NCCALCSIZE_:
        s16p = (uint8_t *)w16_ptr((DWORD)lp);
        if (s16p) buf = l32 = w32_push(wp ? 52 : 16);
        break;
    case WM_WINDOWPOSCHANGING_: case WM_WINDOWPOSCHANGED_:
        s16p = (uint8_t *)w16_ptr((DWORD)lp);
        if (s16p) buf = l32 = w32_push(28);
        break;
    }
    if (s16p && buf) fill32(msg, wp, s16p, buf);

    /* a common dialog's hook is handed the program's own structure where
       the Win16 dialog hands its Win16 copy */
    if (g_w32_lp_to && (uint32_t)lp == g_w32_lp_from) l32 = g_w32_lp_to;

    if (g_nflight < 16) {
        struct flight *f = &g_flight[g_nflight++];

        f->hwnd = hwnd; f->msg = m32; f->wp = w32; f->lp = l32;
        f->msg16 = msg; f->wp16 = wp; f->lp16 = (uint32_t)lp;
        f->s16 = buf ? s16p : 0;
        f->buf = buf;
    }
    a[0] = hwnd; a[1] = m32; a[2] = w32; a[3] = l32;
    r = w32_call(g_procs[idx], a, 4);
    if (g_nflight) g_nflight--;

    /* what the procedure wrote, back into the Win16 structure */
    if (s16p && buf) {
        p = (uint8_t *)w32_mem(buf, 4);
        switch (msg) {
        case WM_GETTEXT_:
            p = (uint8_t *)w32_mem(buf, wp);
            for (n = 0; p && n + 1 < wp && p[n]; n++) s16p[n] = p[n];
            s16p[n] = 0;
            r = n;
            break;
        case WM_GETMINMAXINFO_:
            p = (uint8_t *)w32_mem(buf, 40);
            for (n = 0; n < 10; n++) wr16(s16p + 2 * n, rd32(p + 4 * n));
            break;
        case WM_NCCALCSIZE_:
            p = (uint8_t *)w32_mem(buf, 16);
            for (n = 0; n < 4; n++) wr16(s16p + 2 * n, rd32(p + 4 * n));
            break;
        case WM_WINDOWPOSCHANGING_:
            p = (uint8_t *)w32_mem(buf, 28);
            wr16(s16p + 2, rd32(p + 4));
            for (n = 2; n < 6; n++) wr16(s16p + 2 * n, rd32(p + 4 * n));
            wr16(s16p + 12, rd32(p + 24));
            break;
        }
    }
    w32_set_esp(esp);
    return (LRESULT)r;
}

/*
 * A structure a message carries, from its Win16 shape into the 32-bit
 * copy on the program's stack. Done when the message goes in, and again
 * after the program hands it to DefWindowProcA - which answers in the
 * Win16 structure, and whose answer would otherwise be overwritten by the
 * copy back of a 32-bit structure nobody had written.
 */
static void fill32(uint32_t msg, uint32_t wp, const uint8_t *s16p, uint32_t buf)
{
    uint8_t *p;
    uint32_t n;

    switch (msg) {
    case WM_GETTEXT_:
        p = (uint8_t *)w32_mem(buf, wp);
        for (n = 0; p && n + 1 < wp && s16p[n]; n++) p[n] = s16p[n];
        if (p) p[n] = 0;
        break;
    case WM_GETMINMAXINFO_:                 /* five POINTs */
        p = (uint8_t *)w32_mem(buf, 40);
        for (n = 0; p && n < 10; n++) wr32(p + 4 * n, (uint32_t)s16(rd16(s16p + 2 * n)));
        break;
    case WM_NCCALCSIZE_:
        /* a RECT - or, with wParam set, three of them and a WINDOWPOS, of
           which only the first rectangle is ever written */
        p = (uint8_t *)w32_mem(buf, wp ? 52 : 16);
        for (n = 0; p && n < (wp ? 12u : 4u); n++)
            wr32(p + 4 * n, (uint32_t)s16(rd16(s16p + 2 * n)));
        if (p && wp) wr32(p + 48, 0);
        break;
    case WM_WINDOWPOSCHANGING_: case WM_WINDOWPOSCHANGED_:
        p = (uint8_t *)w32_mem(buf, 28);    /* seven words, seven doublewords */
        if (!p) break;
        wr32(p + 0, rd16(s16p + 0));
        wr32(p + 4, rd16(s16p + 2));
        for (n = 2; n < 6; n++) wr32(p + 4 * n, (uint32_t)s16(rd16(s16p + 2 * n)));
        wr32(p + 24, rd16(s16p + 12));
        break;
    }
}

/* ---- thirty-two to sixteen: from a 32-bit program ------------------ */

/*
 * A message a program sends, into the form the Win16 side takes. A string
 * it carries is copied into a Win16 block that `done` gives back; a
 * buffer to be filled is one too, and copied out afterwards.
 */
struct out16 {
    WORD hmem; uint32_t back, backlen;
    int mdi; DWORD was16; uint32_t was32;   /* WM_MDICREATE's, put back */
    uint32_t maxed;                         /* WM_MDIGETACTIVE's BOOL */
};

static DWORD block16(struct out16 *o, uint32_t n)
{
    o->hmem = W16GlobalAlloc(0x0042, n ? n : 1);     /* moveable, zeroed */
    return o->hmem ? W16GlobalLock(o->hmem) : 0;
}

static void to16(uint32_t *msg, uint32_t *wp, uint32_t *lp, struct out16 *o)
{
    uint32_t w = *wp, l = *lp, n = 0;
    DWORD fp;
    const char *s;

    o->hmem = 0; o->back = 0; o->backlen = 0; o->mdi = 0; o->maxed = 0;
    switch (*msg) {
    case WM_MDICREATE: {
        /*
         * MDICREATESTRUCTA is two addresses, an instance, four coordinates,
         * a style and a long, every one a doubleword - thirty-six bytes
         * where 3.1's are twenty-six. The two strings go in the same
         * block behind it.
         */
        const uint8_t *m = (const uint8_t *)w32_mem(l, 36);
        const char *cls, *title;
        uint32_t nc = 0, nt = 0, i;
        uint8_t *d;

        if (!m) { *lp = 0; break; }
        cls = (rd32(m) >> 16) ? w32_str(rd32(m)) : 0;
        title = rd32(m + 4) ? w32_str(rd32(m + 4)) : 0;
        if (cls) while (cls[nc]) nc++;
        if (title) while (title[nt]) nt++;
        fp = block16(o, 26 + nc + 1 + nt + 1);
        d = fp ? (uint8_t *)w16_ptr(fp) : 0;
        if (!d) { *lp = 0; break; }
        for (i = 0; i <= nc && cls; i++) d[26 + i] = (uint8_t)cls[i];
        for (i = 0; i <= nt && title; i++) d[27 + nc + i] = (uint8_t)title[i];
        wr32(d + 0, cls ? fp + 26 : rd32(m) & 0xFFFF);
        wr32(d + 4, fp + 27 + nc);
        wr16(d + 8, rd32(m + 8));
        for (i = 0; i < 4; i++)                 /* CW_USEDEFAULT is 0x8000 */
            wr16(d + 10 + 2 * i, rd32(m + 12 + 4 * i) == 0x80000000u
                                 ? 0x8000 : rd32(m + 12 + 4 * i));
        wr32(d + 18, rd32(m + 28));
        wr32(d + 22, rd32(m + 32));
        o->mdi = 1; o->was16 = g_mdi16; o->was32 = g_mdi32;
        g_mdi16 = fp; g_mdi32 = l;
        *lp = fp;
        break;
    }
    case WM_MDIGETACTIVE:
        /* Win32 asks for "maximised" through a BOOL lParam points at,
           3.1 answers it in the high word */
        o->maxed = l;
        *lp = 0;
        break;
    case WM_MDISETMENU:
        /* Win32's two menus in the two parameters, 3.1's both in lParam */
        *wp = 0;
        *lp = (w & 0xFFFF) | (l & 0xFFFF) << 16;
        break;
    case 0x0234:                            /* WM_MDIREFRESHMENU */
        *msg = WM_MDISETMENU;
        *wp = 1; *lp = 0;
        break;
    case WM_MDIACTIVATE:
        /* sent TO the client, it names the child in wParam either way */
        break;
    case WM_COMMAND_:
        *wp = w & 0xFFFF;
        *lp = (l & 0xFFFF) | (w >> 16) << 16;
        break;
    case WM_HSCROLL_: case WM_VSCROLL_:
        *wp = w & 0xFFFF;
        *lp = (w >> 16) | (l & 0xFFFF) << 16;
        break;
    case WM_ACTIVATE_:
        *wp = w & 0xFFFF;
        *lp = (l & 0xFFFF) | (w >> 16) << 16;
        break;
    case WM_MENUSELECT_:
        *wp = w & 0xFFFF;
        *lp = (w >> 16) | (l & 0xFFFF) << 16;
        break;
    case WM_SETTEXT_:
        s = w32_str(l);
        if (!s) { *lp = 0; break; }
        while (s[n]) n++;
        fp = block16(o, n + 1);
        if (fp) { char *d = (char *)w16_ptr(fp); uint32_t i; for (i = 0; i <= n; i++) d[i] = s[i]; }
        *lp = fp;
        break;
    case WM_GETTEXT_:
        fp = block16(o, w);
        o->back = l; o->backlen = w;
        *lp = fp;
        break;
    default:
        if (*msg >= WM_CTLCOLORMSGBOX_ && *msg <= WM_CTLCOLORMSGBOX_ + 6) {
            *lp = (l & 0xFFFF) | (*msg - WM_CTLCOLORMSGBOX_) << 16;
            *msg = WM_CTLCOLOR16;
        }
        break;
    }
}

static void done16(struct out16 *o)
{
    if (o->back && o->hmem) {
        const char *s = (const char *)w16_ptr(W16GlobalLock(o->hmem));
        char *d = (char *)w32_mem(o->back, o->backlen);
        uint32_t i;

        for (i = 0; s && d && i + 1 < o->backlen && s[i]; i++) d[i] = s[i];
        if (d && o->backlen) d[i] = 0;
    }
    if (o->hmem) w32_free16(o->hmem);
    if (o->mdi) { g_mdi16 = o->was16; g_mdi32 = o->was32; }
}

/* a result whose packing changed: WM_MDIGETACTIVE's maximised flag */
static uint32_t result32(uint32_t msg, struct out16 *o, uint32_t r)
{
    if (msg == WM_MDIGETACTIVE) {
        uint8_t *b = o->maxed ? (uint8_t *)w32_mem(o->maxed, 4) : 0;

        if (b) wr32(b, (r >> 16) & 1);
        r &= 0xFFFF;
    }
    return r;
}

uint32_t W32SendMessageA(const uint32_t *a)
{
    uint32_t m = a[1], w = a[2], l = a[3];
    struct out16 o;
    LRESULT r;

    to16(&m, &w, &l, &o);
    r = SendMessage((HWND)a[0], (UINT)m, (WPARAM)w, (LPARAM)l);
    done16(&o);
    return result32(a[1], &o, (uint32_t)r);
}

uint32_t W32PostMessageA(const uint32_t *a)
{
    uint32_t m = a[1], w = a[2], l = a[3];
    struct out16 o;

    to16(&m, &w, &l, &o);
    if (o.hmem) return 0;           /* a pointer cannot wait in a queue */
    return (uint32_t)PostMessage((HWND)a[0], (UINT)m, (WPARAM)w, (LPARAM)l);
}

uint32_t W32DefWindowProcA(const uint32_t *a)
{
    int i = in_flight(a[0], a[1], a[2], a[3]);
    uint32_t m = a[1], w = a[2], l = a[3];
    struct out16 o;
    LRESULT r;

    if (i >= 0) {
        struct flight *f = &g_flight[i];

        r = DefWindowProc((HWND)a[0], (UINT)f->msg16, (WPARAM)f->wp16,
                          (LPARAM)f->lp16);
        if (f->s16) fill32(f->msg16, f->wp16, f->s16, f->buf);
        return (uint32_t)r;
    }
    to16(&m, &w, &l, &o);
    r = DefWindowProc((HWND)a[0], (UINT)m, (WPARAM)w, (LPARAM)l);
    done16(&o);
    return (uint32_t)r;
}

uint32_t W32CallWindowProcA(const uint32_t *a)
{
    uint32_t p = w32_proc_tag(a[0]), m = a[2], w = a[3], l = a[4];
    struct out16 o;
    LRESULT r;

    if (w32_is_proc_tag(p) && (p & 0xFFFF) < (uint32_t)g_nprocs) {
        uint32_t args[4] = { a[1], a[2], a[3], a[4] };
        return w32_call(g_procs[p & 0xFFFF], args, 4);
    }
    /*
     * A message a subclass procedure was handed, passed on to the
     * procedure it replaced: that one takes the Win16 form the message
     * arrived in, which DefWindowProcA's reason as well. Photoshop 3
     * subclasses its MDI client and passes WM_MDICREATE on this way.
     */
    {
        int i = in_flight(a[1], a[2], a[3], a[4]);

        if (i >= 0) {
            struct flight *f = &g_flight[i];

            r = win16_wndproc(p, (HANDLE16)a[1], (WORD)f->msg16, (WORD)f->wp16,
                              (LONG)f->lp16);
            if (f->s16) fill32(f->msg16, f->wp16, f->s16, f->buf);
            return (uint32_t)r;
        }
    }
    to16(&m, &w, &l, &o);
    r = win16_wndproc(p, (HANDLE16)a[1], (WORD)m, (WORD)w, (LONG)l);
    done16(&o);
    return (uint32_t)r;
}

/* ---- classes and windows ------------------------------------------- */

static uint32_t register_class(const uint8_t *wc)
{
    const char *name = w32_str(rd32(wc + 36));
    uint32_t tag = w32_proc_tag(rd32(wc + 4));

    if (!name || !tag) return 0;
    return (uint32_t)win_register_class16(name, tag, (HBRUSH)rd32(wc + 28),
                                          (UINT)rd32(wc + 0), (int)rd32(wc + 12),
                                          (int)rd32(wc + 8), 0,
                                          (HICON)rd32(wc + 20),
                                          (HCURSOR)rd32(wc + 24),
                                          w32_module_word(rd32(wc + 16)));
}

/* WNDCLASSA: style, the procedure, two extras, the instance, icon,
   cursor, brush, the menu's name and the class's - forty bytes. */
uint32_t W32RegisterClassA(const uint32_t *a)
{
    const uint8_t *wc = (const uint8_t *)w32_mem(a[0], 40);

    return wc ? register_class(wc) : 0;
}

/* WNDCLASSEXA: a size in front and a small icon behind. */
uint32_t W32RegisterClassExA(const uint32_t *a)
{
    const uint8_t *wc = (const uint8_t *)w32_mem(a[0], 48);

    return wc ? register_class(wc + 4) : 0;
}

static int w32_stricmp(const char *x, const char *y)
{
    for (;; x++, y++) {
        int c = (*x >= 'a' && *x <= 'z') ? *x - 32 : *x;
        int d = (*y >= 'a' && *y <= 'z') ? *y - 32 : *y;

        if (c != d || !c) return c - d;
    }
}

uint32_t W32CreateWindowExA(const uint32_t *a)
{
    const char *cls = (a[1] >> 16) ? w32_str(a[1]) : 0;
    const char *title = a[2] ? w32_str(a[2]) : "";
    HWND h;
    int x = (int)a[4], y = (int)a[5], cx = (int)a[6], cy = (int)a[7];

    /* CW_USEDEFAULT is 0x80000000 in Win32 and 0x8000 in Win16 */
    if (a[4] == 0x80000000u) x = (int16_t)0x8000;
    if (a[6] == 0x80000000u) cx = (int16_t)0x8000;
    if (!cls) return 0;
    /* lpCreateParams, which reaches the procedure in the CREATESTRUCT
       untouched: a program address that is its own to read */
    {
        struct out16 o;
        const uint8_t *cc = a[11] ? (const uint8_t *)w32_mem(a[11], 8) : 0;
        DWORD fp = 0;

        o.hmem = 0;
        if (cc && !w32_stricmp(cls, "MDICLIENT")) {
            uint8_t *d;

            fp = block16(&o, 4);
            d = fp ? (uint8_t *)w16_ptr(fp) : 0;
            if (d) { wr16(d, rd32(cc)); wr16(d + 2, rd32(cc + 4)); }
        }
        w16_set_createparams(fp ? fp : a[11]);
        h = CreateWindow(cls, title ? title : "", a[3], x, y, cx, cy, (HWND)a[8],
                         (HMENU)a[9], (HINSTANCE)w32_module_word(a[10]),
                         fp ? w16_ptr(fp) : 0);
        w16_set_createparams(0);
        if (o.hmem) w32_free16(o.hmem);
    }
    if (h) {
        struct window *w = win_get(h);

        if (w) w->exstyle = a[0];
    }
    return (uint32_t)h;
}

uint32_t W32ShowWindow(const uint32_t *a) { return (uint32_t)ShowWindow((HWND)a[0], (int)a[1]); }
uint32_t W32UpdateWindow(const uint32_t *a) { UpdateWindow((HWND)a[0]); return 1; }
uint32_t W32DestroyWindow(const uint32_t *a) { return (uint32_t)DestroyWindow((HWND)a[0]); }
uint32_t W32PostQuitMessage(const uint32_t *a) { PostQuitMessage((int)a[0]); return 0; }

uint32_t W32SetWindowTextA(const uint32_t *a)
{
    uint32_t args[4] = { a[0], WM_SETTEXT_, 0, a[1] };

    return W32SendMessageA(args) ? 1 : 1;
}

uint32_t W32GetWindowTextA(const uint32_t *a)
{
    uint32_t args[4] = { a[0], WM_GETTEXT_, a[2], a[1] };

    return W32SendMessageA(args);
}

/* RECT: four words here, four doublewords there. */
static void rect_out(uint32_t at, const RECT *r)
{
    uint8_t *p = (uint8_t *)w32_mem(at, 16);

    if (!p) return;
    wr32(p, (uint32_t)r->left); wr32(p + 4, (uint32_t)r->top);
    wr32(p + 8, (uint32_t)r->right); wr32(p + 12, (uint32_t)r->bottom);
}

static int rect_in(uint32_t at, RECT *r)
{
    const uint8_t *p = (const uint8_t *)w32_mem(at, 16);

    if (!p) return 0;
    r->left = (int16_t)rd32(p); r->top = (int16_t)rd32(p + 4);
    r->right = (int16_t)rd32(p + 8); r->bottom = (int16_t)rd32(p + 12);
    return 1;
}

uint32_t W32GetClientRect(const uint32_t *a)
{
    RECT r;

    if (!GetClientRect((HWND)a[0], &r)) return 0;
    rect_out(a[1], &r);
    return 1;
}

uint32_t W32GetWindowRect(const uint32_t *a)
{
    RECT r;

    if (!GetWindowRect((HWND)a[0], &r)) return 0;
    rect_out(a[1], &r);
    return 1;
}

uint32_t W32InvalidateRect(const uint32_t *a)
{
    RECT r;

    return (uint32_t)InvalidateRect((HWND)a[0], a[1] && rect_in(a[1], &r) ? &r : 0,
                                    (BOOL)a[2]);
}

/* PAINTSTRUCT: the DC, fErase, a RECT, two BOOLs and reserved bytes -
   64 of them, where Win16's is 32. The native one is kept beside it,
   because EndPaint wants back what BeginPaint gave. */
static PAINTSTRUCT g_ps[8];
static uint32_t g_ps_at[8];

uint32_t W32BeginPaint(const uint32_t *a)
{
    uint8_t *p = (uint8_t *)w32_mem(a[1], 64);
    int i;
    HDC dc;

    if (!p) return 0;
    for (i = 0; i < 8 && g_ps_at[i]; i++) ;
    if (i == 8) i = 7;
    dc = BeginPaint((HWND)a[0], &g_ps[i]);
    g_ps_at[i] = a[1];
    for (int k = 0; k < 64; k++) p[k] = 0;
    wr32(p, (uint32_t)dc);
    wr32(p + 4, (uint32_t)g_ps[i].fErase);
    rect_out(a[1] + 8, &g_ps[i].rcPaint);
    return (uint32_t)dc;
}

uint32_t W32EndPaint(const uint32_t *a)
{
    int i;

    for (i = 0; i < 8; i++)
        if (g_ps_at[i] == a[1]) {
            g_ps_at[i] = 0;
            return (uint32_t)EndPaint((HWND)a[0], &g_ps[i]);
        }
    return 0;
}

uint32_t W32GetDC(const uint32_t *a) { return (uint32_t)W16GetDC((WORD)a[0]); }
uint32_t W32ReleaseDC(const uint32_t *a) { return (uint32_t)ReleaseDC((HWND)a[0], (HDC)a[1]); }

/* Only the predefined ones: a program's own are in its PE's resources,
   which stage 3 does not read yet. */
uint32_t W32LoadCursorA(const uint32_t *a)
{
    return a[1] >> 16 ? 0 : (uint32_t)W16LoadCursor((WORD)a[0], a[1]);
}

uint32_t W32LoadIconA(const uint32_t *a)
{
    return a[1] >> 16 ? 0 : (uint32_t)W16LoadIcon((WORD)a[0], a[1]);
}

/* ---- the message loop ---------------------------------------------- */
/*
 * MSG: the window, the message, wParam, lParam, the time and a POINT -
 * twenty-eight bytes of doublewords. The native message is kept as well,
 * so that the TranslateMessage and DispatchMessage after it act on what
 * really came out of the queue rather than on a translation back.
 */
static MSG g_last;
static uint32_t g_last_at;

static void msg_out(uint32_t at, const MSG *m)
{
    uint8_t *p = (uint8_t *)w32_mem(at, 28);
    uint32_t mm = m->message, w = m->wParam, l = (uint32_t)m->lParam;

    if (!p) return;
    switch (mm) {
    case WM_COMMAND_: w = w | (l >> 16) << 16; l &= 0xFFFF; break;
    case WM_HSCROLL_: case WM_VSCROLL_: w = w | (l & 0xFFFF) << 16; l >>= 16; break;
    }
    wr32(p, (uint32_t)m->hwnd); wr32(p + 4, mm); wr32(p + 8, w); wr32(p + 12, l);
    wr32(p + 16, m->time);
    wr32(p + 20, (uint32_t)s16((uint16_t)m->pt.x));
    wr32(p + 24, (uint32_t)s16((uint16_t)m->pt.y));
    g_last = *m;
    g_last_at = at;
}

static const MSG *msg_in(uint32_t at, MSG *tmp)
{
    const uint8_t *p = (const uint8_t *)w32_mem(at, 28);
    uint32_t m, w, l;
    struct out16 o;

    if (!p) return 0;
    if (at == g_last_at && rd32(p) == (uint32_t)g_last.hwnd
        && rd32(p + 4) == g_last.message)
        return &g_last;
    m = rd32(p + 4); w = rd32(p + 8); l = rd32(p + 12);
    to16(&m, &w, &l, &o);
    if (o.hmem) { done16(&o); return 0; }
    tmp->hwnd = (HWND)rd32(p);
    tmp->message = (WORD)m;
    tmp->wParam = (WPARAM)w;
    tmp->lParam = (LPARAM)l;
    tmp->time = rd32(p + 16);
    tmp->pt.x = (int16_t)rd32(p + 20);
    tmp->pt.y = (int16_t)rd32(p + 24);
    return tmp;
}

uint32_t W32GetMessageA(const uint32_t *a)
{
    MSG m;
    BOOL r = GetMessage(&m, (HWND)a[1], (UINT)a[2], (UINT)a[3]);

    msg_out(a[0], &m);
    return (uint32_t)r;
}

uint32_t W32PeekMessageA(const uint32_t *a)
{
    MSG m;
    BOOL r = PeekMessage(&m, (HWND)a[1], (UINT)a[2], (UINT)a[3], (UINT)a[4]);

    if (r) msg_out(a[0], &m);
    return (uint32_t)r;
}

uint32_t W32TranslateMessage(const uint32_t *a)
{
    MSG tmp;
    const MSG *m = msg_in(a[0], &tmp);

    return m ? (uint32_t)TranslateMessage(m) : 0;
}

uint32_t W32DispatchMessageA(const uint32_t *a)
{
    MSG tmp;
    const MSG *m = msg_in(a[0], &tmp);

    return m ? (uint32_t)DispatchMessage(m) : 0;
}

/* A MSG for a Win16 handler that takes it through a far pointer. */
int  W16TranslateAccelerator(WORD, WORD, DWORD);
BOOL W16TranslateMDISysAccel(WORD, DWORD);

static DWORD msg_far(const MSG *m, struct out16 *o)
{
    DWORD fp = block16(o, sizeof(MSG));

    if (fp) *(MSG *)w16_ptr(fp) = *m;
    return fp;
}

uint32_t W32IsDialogMessageA(const uint32_t *a)
{
    MSG tmp;
    const MSG *m = msg_in(a[1], &tmp);

    return m ? (uint32_t)IsDialogMessage((HWND)a[0], (MSG *)m) : 0;
}

uint32_t W32TranslateAcceleratorA(const uint32_t *a)
{
    MSG tmp;
    const MSG *m = msg_in(a[2], &tmp);
    struct out16 o;
    DWORD fp;
    int r;

    if (!m) return 0;
    o.back = 0;
    fp = msg_far(m, &o);
    r = fp ? W16TranslateAccelerator((WORD)a[0], (WORD)a[1], fp) : 0;
    done16(&o);
    return (uint32_t)r;
}

uint32_t W32TranslateMDISysAccel(const uint32_t *a)
{
    MSG tmp;
    const MSG *m = msg_in(a[1], &tmp);
    struct out16 o;
    DWORD fp;
    BOOL r;

    if (!m) return 0;
    o.back = 0;
    fp = msg_far(m, &o);
    r = fp ? W16TranslateMDISysAccel((WORD)a[0], fp) : 0;
    done16(&o);
    return (uint32_t)r;
}

/* ---- the MDI and dialog defaults, which carry a message too ----------- */

uint32_t W32DefFrameProcA(const uint32_t *a)
{
    int i = in_flight(a[0], a[2], a[3], a[4]);
    uint32_t m = a[2], w = a[3], l = a[4];
    struct out16 o;
    LRESULT r;

    if (i >= 0) {
        struct flight *f = &g_flight[i];

        r = DefFrameProc((HWND)a[0], (HWND)a[1], (UINT)f->msg16, (WPARAM)f->wp16,
                         (LPARAM)f->lp16);
        if (f->s16) fill32(f->msg16, f->wp16, f->s16, f->buf);
        return (uint32_t)r;
    }
    to16(&m, &w, &l, &o);
    r = DefFrameProc((HWND)a[0], (HWND)a[1], (UINT)m, (WPARAM)w, (LPARAM)l);
    done16(&o);
    return (uint32_t)r;
}

uint32_t W32DefMDIChildProcA(const uint32_t *a)
{
    int i = in_flight(a[0], a[1], a[2], a[3]);
    uint32_t m = a[1], w = a[2], l = a[3];
    struct out16 o;
    LRESULT r;

    if (i >= 0) {
        struct flight *f = &g_flight[i];

        r = DefMDIChildProc((HWND)a[0], (UINT)f->msg16, (WPARAM)f->wp16, (LPARAM)f->lp16);
        if (f->s16) fill32(f->msg16, f->wp16, f->s16, f->buf);
        return (uint32_t)r;
    }
    to16(&m, &w, &l, &o);
    r = DefMDIChildProc((HWND)a[0], (UINT)m, (WPARAM)w, (LPARAM)l);
    done16(&o);
    return (uint32_t)r;
}

uint32_t W32SendDlgItemMessageA(const uint32_t *a)
{
    HWND c = GetDlgItem((HWND)a[0], (int)a[1]);
    uint32_t args[4];

    if (!c) return 0;
    args[0] = c; args[1] = a[2]; args[2] = a[3]; args[3] = a[4];
    return W32SendMessageA(args);
}

/* ---- GDI32 ---------------------------------------------------------- */

uint32_t W32TextOutA(const uint32_t *a)
{
    const char *s = (const char *)w32_mem(a[3], a[4] ? a[4] : 1);

    return s ? (uint32_t)TextOut((HDC)a[0], (int)a[1], (int)a[2], s, (int)a[4]) : 0;
}

uint32_t W32GetStockObject(const uint32_t *a) { return (uint32_t)GetStockObject((int)a[0]); }
uint32_t W32SelectObject(const uint32_t *a) { return (uint32_t)SelectObject((HDC)a[0], (HGDIOBJ)a[1]); }
uint32_t W32DeleteObject(const uint32_t *a) { return (uint32_t)DeleteObject((HGDIOBJ)a[0]); }
uint32_t W32SetBkMode(const uint32_t *a) { return (uint32_t)SetBkMode((HDC)a[0], (int)a[1]); }
uint32_t W32SetTextColor(const uint32_t *a) { return (uint32_t)SetTextColor((HDC)a[0], (COLORREF)a[1]); }
uint32_t W32CreateSolidBrush(const uint32_t *a) { return (uint32_t)CreateSolidBrush((COLORREF)a[0]); }
uint32_t W32Rectangle(const uint32_t *a)
{
    return (uint32_t)Rectangle((HDC)a[0], (int)a[1], (int)a[2], (int)a[3], (int)a[4]);
}
uint32_t W32GetPixel(const uint32_t *a) { return (uint32_t)GetPixel((HDC)a[0], (int)a[1], (int)a[2]); }

uint32_t W32FillRect(const uint32_t *a)
{
    RECT r;

    return rect_in(a[1], &r) ? (uint32_t)FillRect((HDC)a[0], &r, (HBRUSH)a[2]) : 0;
}

/* GetWindowLong's procedure: the program's own address for a procedure
   of its own. Everything else as the Win16 call answers. */
uint32_t W32GetWindowLongA(const uint32_t *a)
{
    /*
     * GWL_HINSTANCE is a module handle in Win32 - an address - where
     * Win16's was a data segment at -6 as a WORD, so the Win16 window
     * cannot hold it: a window of the program's own is the program's,
     * which is what Photoshop 3 asks of its frame to find its resources.
     */
    if ((int32_t)a[1] == -6) {
        uint32_t at = 0;

        struct window *w = win_get((HWND)a[0]);

        if (w && w32_module_of_word(w->instance)) return w32_module_of_word(w->instance);
        return w32_module_image(0, &at) && w ? at : 0;
    }
    return proc_for_program((uint32_t)GetWindowLong((HWND)a[0], (int)a[1]));
}

uint32_t W32SetWindowLongA(const uint32_t *a)
{
    uint32_t v = a[2];

    if ((int32_t)a[1] == -4) v = w32_proc_tag(v);           /* GWL_WNDPROC */
    return proc_for_program((uint32_t)SetWindowLong((HWND)a[0], (int)a[1], (LONG)v));
}
