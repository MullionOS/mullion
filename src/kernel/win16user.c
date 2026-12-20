/*
 * win16user.c - the USER entry points that cannot name their
 * implementation directly.
 *
 * Fourteen of the twenty-seven USER functions milestone 16.1 exposed are
 * in spec/user.spec pointing straight at the native code; the thirteen
 * here are the ones that take a pointer. Most are three lines, because
 * of a decision made in milestone 5 rather than anything done here:
 * RECT and PAINTSTRUCT are declared field for field as the SDK declares
 * them, so a 1993 program's rectangle IS our rectangle and the handler
 * converts the pointer and nothing else.
 *
 * MSG needed one thing done to it - see user.h, where it is now packed,
 * because a compiler aligning lParam made our MSG twenty bytes against
 * Win16's eighteen.
 *
 * And the last two are not marshalling at all. RegisterClass and
 * CreateWindow are where this kernel stops calling a 1993 program and
 * starts being called BY one: a WNDCLASS carries a window procedure, and
 * a Win16 window procedure is 16-bit code at a far address rather than a
 * function pointer. Everything else in this file is a conversion; those
 * two are a direction.
 */

#include "task.h"
#include "icon.h"
#include "comm.h"
#include "seg.h"
#include "ldt.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "winhelp.h"
#include "win16.h"
#include "win16seg.h"
#include "scroll.h"
#include "neres.h"
#include "cursor.h"
#include "ps2.h"
#include "dib.h"
#include "dialog.h"
#include "caret.h"
#include "fontdlg.h"
#include "clipboard.h"
#include "snd.h"
#include "ps2.h"
#include "vk.h"
#include "font.h"
#include "profile.h"
#include "wintimer.h"
#include "atom.h"
#include "metafile.h"
#include "timer.h"
#include "win16kernel.h"
#include "hook.h"
#include "mdi.h"
#include "serial.h"

/* ---- rectangles --------------------------------------------------- */

BOOL W16GetWindowRect(WORD hwnd, DWORD lprc)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    if (!r) return 0;
    return GetWindowRect((HWND)hwnd, r);
}

BOOL W16GetClientRect(WORD hwnd, DWORD lprc)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    if (!r) return 0;
    return GetClientRect((HWND)hwnd, r);
}

int W16FillRect(WORD hdc, DWORD lprc, WORD hbr)
{
    const RECT *r = (const RECT *)w16_ptr(lprc);

    if (!r) return 0;
    return FillRect((HDC)hdc, r, (HBRUSH)hbr);
}

/*
 * The rectangle is optional here and a null one means the whole window,
 * which is how most callers invalidate. w16_ptr keeps zero as null for
 * exactly this.
 */
BOOL W16InvalidateRect(WORD hwnd, DWORD lprc, WORD erase)
{
    return InvalidateRect((HWND)hwnd, (const RECT *)w16_ptr(lprc),
                          (BOOL)(erase != 0));
}

/* ---- painting ------------------------------------------------------ */

/*
 * BeginPaint fills in the caller's PAINTSTRUCT, which is the entire
 * reason it takes one rather than returning it: the structure lives in
 * the program's own memory and EndPaint reads the same bytes back.
 */
WORD W16BeginPaint(WORD hwnd, DWORD lpps)
{
    PAINTSTRUCT *ps = (PAINTSTRUCT *)w16_ptr(lpps);

    if (!ps) {
        kprintf("usr: BeginPaint(0x%08x) is not reachable\n", lpps);
        return 0;
    }
    return (WORD)BeginPaint((HWND)hwnd, ps);
}

BOOL W16EndPaint(WORD hwnd, DWORD lpps)
{
    const PAINTSTRUCT *ps = (const PAINTSTRUCT *)w16_ptr(lpps);

    if (!ps) return 0;
    return EndPaint((HWND)hwnd, ps);
}

/* ---- strings ------------------------------------------------------- */

/*
 * **SetWindowText IS A WM_SETTEXT, AND A PROGRAM'S OWN WINDOW CLASS HEARS
 * IT.** Windows sent the message and let DefWindowProc store the text;
 * this kernel stores it directly, which is the same thing for every
 * window whose procedure is ours and nothing at all for one whose
 * procedure is the program's. Excel 5's font, size and zoom boxes are
 * its own class and keep the text they draw from that message, so the
 * text was stored where nothing drew it and the boxes stood empty.
 *
 * So a window with a 16-bit procedure is SENT the message, with the far
 * pointer the caller passed - which is what that procedure expects, and
 * what defwnd.c's WM_SETTEXT converts when it is passed on. A native
 * procedure keeps the direct store, because a native SendMessage cannot
 * carry a flat pointer in an LPARAM (milestone 10).
 */
static BOOL set_text16(HWND h, DWORD lpsz)
{
    struct window *w = win_get(h);
    const char *s = (const char *)w16_ptr(lpsz);

    if (!w || !s) return 0;
    if (w->proc16) return SendMessage(h, WM_SETTEXT, 0, (LPARAM)lpsz) != 0;
    return SetWindowText(h, s);
}

BOOL W16SetWindowText(WORD hwnd, DWORD lpsz)
{
    return set_text16((HWND)hwnd, lpsz);
}

/*
 * A separator has no text and passes a null pointer, which is ordinary
 * rather than an error - so this one does not refuse on null.
 */
/* An item's text, or for MF_BITMAP the bitmap handle in the low word of
   what would have been the pointer - menu.c's item_face reads it so. */
static LPCSTR menu_arg(WORD flags, DWORD lpsz)
{
    if (flags & MF_BITMAP) return (LPCSTR)(unsigned long)(lpsz & 0xFFFF);
    return (LPCSTR)w16_ptr(lpsz);
}

BOOL W16AppendMenu(WORD hmenu, WORD flags, WORD id, DWORD lpsz)
{
    return AppendMenu((HMENU)hmenu, (UINT)flags, (UINT)id,
                      menu_arg(flags, lpsz));
}

BOOL W16InsertMenu(WORD hmenu, WORD before, WORD flags, WORD id, DWORD lpsz)
{
    return InsertMenu((HMENU)hmenu, (UINT)before, (UINT)flags, (UINT)id,
                      menu_arg(flags, lpsz));
}

/* ---- messages ------------------------------------------------------ */

BOOL W16GetMessage(DWORD lpmsg, WORD hwnd, WORD first, WORD last)
{
    MSG *m = (MSG *)w16_ptr(lpmsg);

    if (!m) {
        kprintf("usr: GetMessage(0x%08x) is not reachable\n", lpmsg);
        return 0;
    }
    return GetMessage(m, (HWND)hwnd, (UINT)first, (UINT)last);
}

BOOL W16TranslateMessage(DWORD lpmsg)
{
    const MSG *m = (const MSG *)w16_ptr(lpmsg);

    if (!m) return 0;
    return TranslateMessage(m);
}

LONG W16DispatchMessage(DWORD lpmsg)
{
    const MSG *m = (const MSG *)w16_ptr(lpmsg);

    if (!m) return 0;
    return (LONG)DispatchMessage(m);
}

/* ---- the class, and the window ------------------------------------- */

/*
 * A Win16 WNDCLASS, which is not ours. Twenty-six bytes, and every
 * pointer in it is a far pointer:
 *
 *      0   WORD   style
 *      2   DWORD  lpfnWndProc      far
 *      6   int    cbClsExtra
 *      8   int    cbWndExtra
 *     10   WORD   hInstance
 *     12   WORD   hIcon
 *     14   WORD   hCursor
 *     16   WORD   hbrBackground
 *     18   DWORD  lpszMenuName     far
 *     22   DWORD  lpszClassName    far
 *
 * Read field by field out of the caller's memory rather than cast onto,
 * because the layout is a fact about 1993 and not about this compiler.
 * A structure declaration here would be one more thing that has to be
 * kept packed and in step; the offsets above are the specification.
 */
#define WC_STYLE        0
#define WC_WNDPROC      2
#define WC_CLSEXTRA     6
#define WC_WNDEXTRA     8
#define WC_HINSTANCE   10
#define WC_HICON       12
#define WC_HCURSOR     14
#define WC_BACKGROUND  16
#define WC_MENUNAME    18
#define WC_CLASSNAME   22

/* Defined below, and wanted above it: a class that names a menu has it
   loaded when a window of that class is created. */
WORD W16LoadMenu(WORD inst, DWORD nameref);

static WORD rd16at(const uint8_t *p, int off)
{
    return (WORD)(p[off] | ((WORD)p[off + 1] << 8));
}

static DWORD rd32at(const uint8_t *p, int off)
{
    return (DWORD)p[off] | ((DWORD)p[off + 1] << 8)
         | ((DWORD)p[off + 2] << 16) | ((DWORD)p[off + 3] << 24);
}

WORD W16RegisterClass(DWORD lpwc)
{
    const uint8_t *wc = (const uint8_t *)w16_ptr(lpwc);
    DWORD proc16, namefp;
    const char *name;

    if (!wc) {
        kprintf("usr: RegisterClass(0x%08x) is not reachable\n", lpwc);
        return 0;
    }

    proc16 = rd32at(wc, WC_WNDPROC);
    namefp = rd32at(wc, WC_CLASSNAME);
    name   = (const char *)w16_ptr(namefp);

    if (!name) {
        kprintf("usr: RegisterClass with an unreachable name 0x%08x\n",
                namefp);
        return 0;
    }
    if (!proc16) {
        kprintf("usr: RegisterClass \"%s\" with no window procedure\n", name);
        return 0;
    }

    /*
     * **AND THE INSTANCE, WHICH IS WHAT MAKES THE CLASS'S RESOURCES
     * FINDABLE.** A window created from this class with no instance of
     * its own falls back to it - see `win->instance` in CreateWindow -
     * so a control in a dialog whose template named the application's
     * class can still reach the application's own icons.
     */
    return (WORD)win_register_class16(name, proc16,
                                      (HBRUSH)rd16at(wc, WC_BACKGROUND),
                                      (UINT)rd16at(wc, WC_STYLE),
                                      (int)(int16_t)rd16at(wc, WC_WNDEXTRA),
                                      (int)(int16_t)rd16at(wc, WC_CLSEXTRA),
                                      rd32at(wc, WC_MENUNAME),
                                      (HICON)rd16at(wc, WC_HICON),
                                      (HCURSOR)rd16at(wc, WC_HCURSOR),
                                      rd16at(wc, WC_HINSTANCE));
}

/*
 * CreateWindow's class argument is either a far pointer to a name or an
 * ATOM in the low word with a zero selector, which is what RegisterClass
 * returned. Both are ordinary; the atom form is what a program that kept
 * the return value uses.
 *
 * The last argument is CREATESTRUCT's lpCreateParams, and 16.1 passed it
 * as null with a note saying it needed "the far pointer to stay a far
 * pointer all the way to the window procedure, which is a change to
 * WM_CREATE rather than to this line". This is that change; see
 * `build_createstruct` below for what a program does with it.
 */
/*
 * **WM_CREATE CARRIES A CREATESTRUCT, AND UNTIL NOW IT CARRIED ZERO.**
 *
 * `CreateWindow` sends WM_CREATE with a far pointer to a structure
 * holding everything the call was given - which is how a program reads
 * back its own arguments without storing them, and is the ONLY way it
 * can reach `lpCreateParams` at all. Our native CreateWindow passes the
 * flat address of a `void *`, which is right for native code and is a
 * meaningless far pointer to a 16-bit one.
 *
 * CHARMAP.EXE is the first program here to read it. Its character-grid
 * window's procedure does `les si,[bp+6]` - lParam, as a far pointer -
 * and adds `es:[si+0x0e]`, which is the structure's `y`. With ES zero
 * that is a page fault at offset 14, inside a window procedure, with
 * nothing to connect it to a CreateWindow four calls earlier.
 *
 * **THE STRUCTURE HAS TO LIVE WHERE THE PROGRAM CAN REACH IT**, so it
 * is a real Win16 global block with a real selector - the same thing
 * EnumFontFamilies does with its LOGFONT in 16.15, and what Windows
 * itself did. It is freed when CreateWindow returns, which is the
 * documented lifetime: a program that keeps the pointer past WM_CREATE
 * was reading freed memory in 1993 too.
 *
 * **Thirty-four bytes, and the offsets were measured rather than
 * remembered** - the vendor's own `win16.h` compiled with assertions on
 * the size and on three field offsets, run in both directions. Nine
 * fields of three widths around a far pointer is the shape a compiler
 * lays out differently from what anybody expects, which is the same
 * question TEXTMETRIC asked in 16.1, LOGFONT in 16.15 and OPENFILENAME in
 * 16.17.
 */
/*
 * **AND IT HAS TO REACH A PROCEDURE THE PROGRAM DID NOT CREATE THE
 * WINDOW FOR**, which is what MPLAYER.EXE found in 16.29 and 16.18 did
 * not cover. This block used to be built in `W16CreateWindow` and
 * published in a global for `window.c` to pick up, so a 16-bit window
 * procedure saw a CREATESTRUCT exactly when the PROGRAM had called
 * CreateWindow - and a control in a DIALOG is created by `dlg_build`
 * calling the native one.
 *
 * MPLAYER's main window is a dialog of its own class whose template
 * holds seven controls of two classes it registered itself, `SButton`
 * and `SScrollBar`, and both of their procedures read the CREATESTRUCT
 * on WM_CREATE: `les di,[bp+6]` and then `es:[di+0x10]`, which is `x`.
 * With lParam zero that is a page fault at offset 16 with ES null,
 * inside a window procedure, four calls from anything named create.
 *
 * So it is built in `window.c` for any window whose procedure is
 * 16-bit, and what a program called CreateWindow with is published
 * here rather than the whole structure.
 */
static DWORD g_createparams;

static void cs_w(uint8_t *p, int off, WORD v)
{
    p[off]     = (uint8_t)(v & 0xFF);
    p[off + 1] = (uint8_t)(v >> 8);
}

static void cs_d(uint8_t *p, int off, DWORD v)
{
    cs_w(p, off, (WORD)(v & 0xFFFF));
    cs_w(p, off + 2, (WORD)((v >> 16) & 0xFFFF));
}

#define CS_SIZE 34
#define CS_STRS 128             /* room for the two names after it */

static int cs_str(uint8_t *p, int at, const char *s)
{
    int i = 0;

    if (!s) return 0;
    while (s[i] && at + i < CS_SIZE + CS_STRS - 1) { p[at + i] = (uint8_t)s[i]; i++; }
    p[at + i] = 0;
    return i + 1;
}

/*
 * **THE CLASS AND THE WINDOW NAME ARE COPIED IN RATHER THAN POINTED
 * AT.** A program that called CreateWindow has them as far pointers
 * already, but a control in a dialog has them as flat kernel strings
 * out of a template - and a CREATESTRUCT whose `lpszClass` a program
 * cannot dereference is one the program faults on rather than reads.
 * One layout for both, at the cost of a hundred and twenty-eight bytes
 * of a block that lives for the length of one message.
 */
DWORD w16_createstruct(WORD inst, WORD menu, WORD parent,
                       int cy, int cx, int y, int x, DWORD style,
                       const char *name, const char *cls)
{
    WORD sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, CS_SIZE + CS_STRS);
    uint8_t *p;
    int at = CS_SIZE, n;

    if (!sel) return 0;

    p = (uint8_t *)w16_ptr((DWORD)sel << 16);
    if (!p) { W16GlobalFree(sel); return 0; }

    cs_d(p,  0, g_createparams);
    cs_w(p,  4, inst);
    cs_w(p,  6, menu);
    cs_w(p,  8, parent);
    cs_w(p, 10, (WORD)cy);
    cs_w(p, 12, (WORD)cx);
    cs_w(p, 14, (WORD)y);
    cs_w(p, 16, (WORD)x);
    cs_d(p, 18, style);

    n = cs_str(p, at, name);
    cs_d(p, 22, n ? (((DWORD)sel << 16) | (DWORD)at) : 0);
    at += n;

    n = cs_str(p, at, cls);
    cs_d(p, 26, n ? (((DWORD)sel << 16) | (DWORD)at) : 0);

    cs_d(p, 30, 0);                 /* no extended styles here */

    return (DWORD)sel << 16;
}

void w16_createstruct_free(DWORD cs)
{
    if (cs) W16GlobalFree((WORD)(cs >> 16));
}

/* What a PROGRAM passed as lpCreateParams, which only W16CreateWindow
   knows: it is the one field of the structure that is a far pointer of
   the caller's rather than something the window manager has. */
void w16_set_createparams(DWORD far_param)
{
    g_createparams = far_param;
}

DWORD w16_get_createparams(void)
{
    return g_createparams;
}

/*
 * **A MESSAGE FILTER IS HANDED A FAR POINTER TO THE MSG**, so the MSG
 * has to be somewhere a 16-bit program can read - a real Win16 global
 * block with a real selector, on the same terms as the CREATESTRUCT
 * above and the LOGFONT EnumFontFamilies builds in 16.15.
 *
 * **ONE BLOCK, KEPT**, rather than one per call. A WH_MSGFILTER filter
 * is called for every message a modal loop pumps, so allocating and
 * freeing a selector around each one would be the shape of the mistake
 * 16.10's MessageBeep made in the other direction - and a block this
 * kernel owns for ever costs eighteen bytes and one descriptor.
 *
 * MSG is already declared exactly as Win16 declares it, packed, with a
 * compile-time assertion on its eighteen bytes - that was 16.1's work
 * and this is the first thing to hand one OUT rather than take one in.
 */
static WORD g_msgsel;

DWORD w16_msg_far(const MSG *m)
{
    MSG *p;

    if (!m) return 0;

    if (!g_msgsel) {
        g_msgsel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, sizeof(MSG));
        if (!g_msgsel) return 0;
    }

    p = (MSG *)w16_ptr((DWORD)g_msgsel << 16);
    if (!p) return 0;

    *p = *m;
    return (DWORD)g_msgsel << 16;
}

/*
 * And an EVENTMSG, for the journal hooks. One selector for the life of
 * the machine, like the MSG above: there is one input event being
 * recorded or played back at a time, because a Win16 task is never
 * preempted and nothing reaches these hooks except PeekMessage.
 *
 * **The block is handed out and read back, which is what makes it two
 * functions rather than one.** A record hook is given an EVENTMSG the
 * system filled in and reads it; a playback hook is given one to FILL IN
 * and the system reads it afterwards. Only one of those directions is
 * how the CREATESTRUCT and the MSG work, and getting the other one wrong
 * is a playback that supplies whatever was in the block last time.
 */
static WORD g_evsel;

DWORD w16_eventmsg_far(const EVENTMSG *e)
{
    EVENTMSG *p;

    if (!g_evsel) {
        g_evsel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, sizeof(EVENTMSG));
        if (!g_evsel) return 0;
    }

    p = (EVENTMSG *)w16_ptr((DWORD)g_evsel << 16);
    if (!p) return 0;

    if (e) {
        *p = *e;
    } else {
        /* Field by field rather than a memset, which this kernel does
           not have - and a struct assignment from a zeroed local is what
           the compiler turns INTO one. */
        p->message = 0;
        p->paramL  = 0;
        p->paramH  = 0;
        p->time    = 0;
    }

    return (DWORD)g_evsel << 16;
}

int w16_eventmsg_read(DWORD far_ev, EVENTMSG *out)
{
    const EVENTMSG *p = (const EVENTMSG *)w16_ptr(far_ev);

    if (!p || !out) return 0;
    *out = *p;
    return 1;
}

/*
 * Any structure, in memory a 16-bit program can reach. The two above
 * with the layout taken out of them - see win16.h for why these are
 * allocated per call where those two are cached for the life of the
 * machine.
 *
 * Byte at a time rather than a struct assignment, because the caller
 * knows the type and this does not, and because `memcpy` is not
 * available here.
 */
DWORD w16_block_far(const void *src, int bytes)
{
    const uint8_t *s = (const uint8_t *)src;
    uint8_t *p;
    WORD sel;
    int i;

    if (!src || bytes <= 0) return 0;

    sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, (DWORD)bytes);
    if (!sel) return 0;

    p = (uint8_t *)w16_ptr((DWORD)sel << 16);
    if (!p) { W16GlobalFree(sel); return 0; }

    for (i = 0; i < bytes; i++) p[i] = s[i];
    return (DWORD)sel << 16;
}

int w16_block_read(DWORD blk, void *dst, int bytes)
{
    const uint8_t *p = (const uint8_t *)w16_ptr(blk);
    uint8_t *d = (uint8_t *)dst;
    int i;

    if (!blk || !p || !dst || bytes <= 0) return 0;
    for (i = 0; i < bytes; i++) d[i] = p[i];
    return 1;
}

void w16_block_free(DWORD blk)
{
    if (blk) W16GlobalFree((WORD)(blk >> 16));
}

WORD W16CreateWindow(DWORD lpClass, DWORD lpName, DWORD style,
                     int x, int y, int w, int h,
                     WORD parent, WORD menu, WORD inst, DWORD param)
{
    const char *cls  = NULL;
    const char *name = (const char *)w16_ptr(lpName);

    if ((lpClass >> 16) == 0 && (lpClass & 0xFFFF) != 0) {
        cls = win_class_name((ATOM)(lpClass & 0xFFFF));
        if (!cls) {
            kprintf("usr: CreateWindow with atom %u, which is not a class\n",
                    (uint32_t)(lpClass & 0xFFFF));
            return 0;
        }
    } else {
        cls = (const char *)w16_ptr(lpClass);
        if (!cls) {
            kprintf("usr: CreateWindow class 0x%08x is not reachable\n",
                    lpClass);
            return 0;
        }
    }

    /*
     * **A WINDOW WITH NO MENU OF ITS OWN TAKES ITS CLASS'S.** That is
     * how most programs of the era got a menu bar at all - the WNDCLASS
     * names a resource and USER loads it - and it is why SOL.EXE never
     * calls LoadMenu once.
     *
     * The instance is the WINDOW's rather than the class's, because the
     * resource is looked for in the module creating the window. Only a
     * top-level window: the ninth argument of a child is its control
     * identifier and not a menu at all, which is the trap 16.8 records.
     */
    if (!menu && !(style & WS_CHILD)) {
        DWORD menuname = win_class_menu16(cls);

        if (menuname) menu = W16LoadMenu(inst, menuname);
    }

    {
        DWORD saved = g_createparams;
        WORD  hwnd;

        w16_set_createparams(param);

        /*
         * **lpCreateParams HAS TO REACH A NATIVE CLASS TOO**, and it did
         * not until 16.21. The far pointer went into the CREATESTRUCT
         * above, which is what a SIXTEEN-BIT window procedure reads, and
         * NULL was passed to the native CreateWindow - so a class whose
         * procedure is ours saw nothing.
         *
         * That was invisible for as long as every class a 1993 program
         * created was its own. MDICLIENT is the first one that is not,
         * and its creation parameter is the CLIENTCREATESTRUCT naming
         * the Window menu - so an MDI frame built its workspace and the
         * workspace was never told what it was for.
         *
         * Converted here rather than in window.c, because this is where
         * a far pointer is known to be one.
         */
        hwnd = (WORD)CreateWindow(cls, name, style, x, y, w, h,
                                  (HWND)parent, (HMENU)menu,
                                  (HINSTANCE)inst, w16_ptr(param));

        g_createparams = saved;
        return hwnd;
    }
}

/* ---- the rest of what already existed ------------------------------ */

/*
 * POINT is four bytes here and four bytes in 1993 - two 16-bit fields,
 * the same as RECT - so these two are pointer conversions like the
 * rectangle ones above.
 */
BOOL W16ClientToScreen(WORD hwnd, DWORD lppt)
{
    POINT *pt = (POINT *)w16_ptr(lppt);

    if (!pt) return 0;
    return ClientToScreen((HWND)hwnd, pt);
}

BOOL W16ScreenToClient(WORD hwnd, DWORD lppt)
{
    POINT *pt = (POINT *)w16_ptr(lppt);

    if (!pt) return 0;
    return ScreenToClient((HWND)hwnd, pt);
}

/*
 * WindowFromPoint takes its POINT BY VALUE, and a structure passed by
 * value in Win16 is pushed as its bytes: four of them, so it arrives as
 * a DWORD with x in the low word. That is not a pointer and there is
 * nothing to convert - it is a different thing wearing the same shape,
 * which is why the spec line says `d`.
 */
WORD W16WindowFromPoint(DWORD packed)
{
    POINT pt;

    pt.x = (int16_t)(packed & 0xFFFF);
    pt.y = (int16_t)((packed >> 16) & 0xFFFF);
    return (WORD)WindowFromPoint(pt);
}

/*
 * The buffer belongs to the caller and the count is how much of it there
 * is, which is the contract that stops this writing past the end of a
 * 1993 program's stack variable.
 */
int W16GetWindowText(WORD hwnd, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf || max <= 0) return 0;
    return GetWindowText((HWND)hwnd, buf, max);
}

/*
 * GETSCROLLRANGE IS THE ONE ENTRY HERE THAT IS REAL MARSHALLING rather
 * than a converted pointer, and it is worth its comment for that.
 *
 * It takes two `int *` out parameters. A Win16 int is two bytes and ours
 * is four, so the native function cannot be handed the caller's memory:
 * it would write eight bytes into four, over whatever the program keeps
 * next to them. So the values come back into locals and are stored as
 * the two bytes each the caller allocated.
 *
 * Every other pointer in this file crosses unchanged because the thing
 * behind it has the same layout on both sides. This one does not, and
 * the failure if it were treated the same way would be a corrupted local
 * variable in the program rather than anything traceable to here.
 */
void W16GetScrollRange(WORD hwnd, int which, DWORD lpmin, DWORD lpmax)
{
    uint8_t *pmin = (uint8_t *)w16_ptr(lpmin);
    uint8_t *pmax = (uint8_t *)w16_ptr(lpmax);
    int lo = 0, hi = 0;

    GetScrollRange((HWND)hwnd, which, &lo, &hi);

    if (pmin) {
        pmin[0] = (uint8_t)(lo & 0xFF);
        pmin[1] = (uint8_t)((lo >> 8) & 0xFF);
    }
    if (pmax) {
        pmax[0] = (uint8_t)(hi & 0xFF);
        pmax[1] = (uint8_t)((hi >> 8) & 0xFF);
    }
}

int W16FrameRect(WORD hdc, DWORD lprc, WORD hbr)
{
    const RECT *r = (const RECT *)w16_ptr(lprc);

    if (!r) return 0;
    return FrameRect((HDC)hdc, r, (HBRUSH)hbr);
}

BOOL W16ValidateRect(WORD hwnd, DWORD lprc)
{
    return ValidateRect((HWND)hwnd, (const RECT *)w16_ptr(lprc));
}

BOOL W16PeekMessage(DWORD lpmsg, WORD hwnd, WORD first, WORD last,
                    WORD flags)
{
    MSG *m = (MSG *)w16_ptr(lpmsg);

    if (!m) {
        kprintf("usr: PeekMessage(0x%08x) is not reachable\n", lpmsg);
        return 0;
    }
    /*
     * **AN EMPTY PEEK IS A YIELD**, unless the caller says otherwise -
     * which is how 3.1 kept a program that polls from starving every
     * other: Excel and Terminal both loop on PeekMessage rather than
     * waiting in GetMessage. See task.h.
     */
    if (PeekMessage(m, (HWND)hwnd, (UINT)first, (UINT)last, (UINT)flags))
        return TRUE;
    if (!(flags & PM_NOYIELD)) ctx_yield();
    return FALSE;
}

/* ---- the startup path, milestone 16.2 ------------------------------ */

/*
 * InitApp gives the task its message queue. There is one queue in this
 * kernel and it is created at boot, so what is left is the answer:
 * non-zero, because a program whose InitApp fails exits immediately and
 * says nothing about why.
 */
BOOL Win16InitApp(WORD inst)
{
    kprintf("usr: InitApp for instance 0x%04x\n", (uint32_t)inst);
    return 1;
}

/*
 * UpdateWindow is how a program says "paint now" rather than "paint
 * eventually", and the distinction is the reason it exists: every
 * WinMain in the SDK calls ShowWindow and then UpdateWindow, so the
 * window is on the screen before the message loop starts rather than
 * after the first message arrives.
 *
 * WM_PAINT is synthesised rather than queued here - see the gotchas -
 * so this sends one directly, and only when there is something to
 * paint, which is what stops it from being an unconditional repaint.
 */
void UpdateWindow(HWND hwnd)
{
    struct window *w = win_get(hwnd);

    /*
     * **A WINDOW THAT IS NOT ON THE SCREEN IS NOT PAINTED.** Its visible
     * region is empty, so in 3.1 there was nothing to update and no
     * WM_PAINT went out. SimCity 2000 counts on it: its graph windows are
     * hidden dialogs that build their buffers only when shown, and it
     * invalidates and updates them while they are hidden - so a paint
     * sent here locked a buffer that did not exist yet and faulted.
     * The window keeps its need to paint, and is painted when shown.
     */
    if (w && w->needs_paint && !win_on_screen(hwnd)) return;

    if (w && w->needs_paint) {
        /* **THE FRAME FIRST, AS DispatchMessage DOES.** WM_NCPAINT is
           sent with every paint because one clip rectangle cannot
           invalidate the two apart (see msgq.c), and this road skipped
           it - so a program that shows a window and paints it here
           before its first message, which is the SDK's own WinMain, had
           a window with no frame until something else painted one. */
        /* **BUT NOT WHILE THE FRAME IS BEING PAINTED.** Word's toolbars
           call UpdateWindow on themselves from inside WM_NCPAINT, and
           the window still needs its paint then, so this sent
           WM_NCPAINT again, thirty-one deep, until call16 refused. A
           frame under way is not a frame still to paint. */
        if (!w->in_ncpaint) {
            w->in_ncpaint = 1;
            SendMessage(hwnd, WM_NCPAINT, 0, 0);
            w = win_get(hwnd);
            if (!w) return;
            w->in_ncpaint = 0;
        }
        win_erase_now(hwnd);
        SendMessage(hwnd, WM_PAINT, 0, 0);
        /* "Now" means on the screen, which a busy program's splash
           would otherwise reach only at its first message. */
        msg_present();
    }
}

/*
 * LoadCursor and LoadIcon take either a resource name or one of the
 * predefined constants, which are not pointers at all: MAKEINTRESOURCE
 * puts a small integer in the offset with a ZERO SELECTOR, and that is
 * how a caller asks for IDC_ARROW rather than a cursor of its own.
 *
 * Resources from the module's own file are milestone 16.4 and are
 * refused here rather than guessed at - a program handed the wrong
 * cursor draws the wrong thing, where a program handed nothing uses the
 * class default and is merely plain.
 */
HCURSOR W16LoadCursor(WORD inst, DWORD name)
{
    HCURSOR h;

    /*
     * **A PROGRAM'S OWN CURSOR IS AN INTEGER AS OFTEN AS IT IS A NAME**,
     * which is the same order 16.27 had to settle for LoadIcon: the
     * predefined shapes are 32512 upwards, and PBRUSH's seven are ids
     * 672 to 712. So the RESOURCE is looked for first and the arrow is
     * the fallback - the other way round hands every program with a
     * low-numbered cursor the system arrow and says nothing.
     */
    if ((name >> 16) == 0) {
        h = inst ? icon_from_res(inst, (WORD)name, 0, 1) : 0;
        if (h) return h;

        /*
         * **ALL ELEVEN ARE DRAWN, AND ANY OTHER NUMBER IS NAMED RATHER
         * THAN SILENTLY SUBSTITUTED**, which is the rule 16.34 set when
         * there was one. 16.47 measured the eleven out of VGA.DRV and
         * drew seven; 16.55 drew the last four.
         *
         * **AND THIS ASKS cursor.c RATHER THAN KEEPING ITS OWN LIST**,
         * which is the thing that would otherwise rot: a hardcoded
         * "everything but IDC_ARROW" went on being true for two
         * milestones and would have gone on claiming IDC_WAIT was
         * missing after it had been drawn.
         */
        if (inst == 0) {
            HCURSOR drawn = cursor_predefined((WORD)name);

            if (drawn) return drawn;

            /*
             * Once PER SHAPE rather than once per call, and a table
             * rather than one slot: PBRUSH alternates IDC_WAIT and
             * IDC_IBEAM, so remembering only the last one prints on
             * every call. **A log that repeats is a log nobody reads**,
             * which is what 16.28 recorded about a check that skipped
             * in every boot. There are eleven predefined cursors.
             */
            static WORD said[12];
            int i;

            for (i = 0; i < 12; i++) {
                if (said[i] == (WORD)name) break;
                if (said[i]) continue;
                said[i] = (WORD)name;
                kprintf("usr: LoadCursor wants predefined cursor #%u, "
                        "which is not one of the eleven\n",
                        (uint32_t)(WORD)name);
                break;
            }
        }
        return cursor_arrow();
    }

    {
        const char *s = (const char *)w16_ptr(name);

        if (!s) return cursor_arrow();
        h = icon_from_res(inst, 0, s, 1);
        if (!h) kprintf("usr: no cursor \"%s\" in this module\n", s);
        return h ? h : cursor_arrow();
    }
}

/*
 * **A PREDEFINED ICON IS ONE OF FIVE NUMBERS AND A RESOURCE IS
 * ANYTHING ELSE**, which is the same split every resource-naming entry
 * point makes: a zero selector means the low word is a number, and a
 * non-zero one means a far pointer to a name.
 *
 * The five are IDI_APPLICATION, HAND, QUESTION, EXCLAMATION and
 * ASTERISK, and this kernel has one drawn icon to answer them with -
 * which is honest rather than lazy, on the terms 16.6 set for the system
 * font: there is one, it is what everything gets, and saying so beats
 * inventing four more.
 *
 * **BUT A PROGRAM'S OWN ICON IS AN INTEGER TOO.** WINMINE's group is
 * id 100 and NOTEPAD's is 1 - CALC, CLOCK and WINVER name theirs
 * instead - so the number cannot simply be read as predefined. The
 * resource is looked for FIRST and the predefined answer is the
 * fallback. A version that tested the range the other way round would
 * give every program with a low-numbered icon the shell's artwork, and
 * nothing would say so.
 */
HICON W16LoadIcon(WORD inst, DWORD name)
{
    HICON h;

    if ((name >> 16) == 0) {
        h = inst ? icon_from_res(inst, (WORD)name, 0, 0) : 0;
        return h ? h : IDI_APP;
    }

    {
        const char *s = (const char *)w16_ptr(name);

        if (!s) return IDI_APP;
        h = icon_from_res(inst, 0, s, 0);
        if (!h) kprintf("usr: no icon \"%s\" in this module\n", s);
        return h ? h : IDI_APP;
    }
}

BOOL W16DestroyIcon(HICON icon)
{
    return DestroyIcon(icon);
}

/*
 * 3.1's CopyIcon takes the instance first - `CopyIcon(HINSTANCE, HICON)`,
 * the one-argument form is Win32's - which mkstubs.py's check against the
 * vendor's headers found: the spec cleaned two bytes where the caller
 * pushed four. The copy belongs to whoever is running, as any icon made
 * here does, so the instance names nothing more.
 */
HICON W16CopyIcon(WORD inst, HICON icon)
{
    (void)inst;
    return CopyIcon(icon);
}

/*
 * A resource argument is EITHER a far pointer to a name OR a small
 * integer with a zero selector, which is what MAKEINTRESOURCE builds.
 * Both forms are ordinary and a program may use either, so every entry
 * point naming a resource splits it the same way.
 */
static const char *res_arg(DWORD nameref, uint16_t *id)
{
    if ((nameref >> 16) == 0) {
        *id = (uint16_t)(nameref & 0xFFFF);
        return NULL;
    }
    *id = 0;
    return (const char *)w16_ptr(nameref);
}

int W16LoadString(WORD inst, WORD id, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf || max <= 0) return 0;
    return ne_res_string(inst, id, buf, max);
}

/*
 * A menu built out of the module's own resource rather than by a program
 * calling AppendMenu for every item. This is how every shipped
 * application of the era got its menu bar.
 */
WORD W16LoadMenu(WORD inst, DWORD nameref)
{
    uint16_t id;
    const char *name = res_arg(nameref, &id);

    return (WORD)ne_res_menu(inst, id, name);
}

WORD W16GetSubMenu(WORD menu, int pos)
{
    return (WORD)GetSubMenu((HMENU)menu, pos);
}

/* ---- accelerators --------------------------------------------------- */

/*
 * A loaded accelerator table is a pointer into the module image and a
 * count, and nothing else: the table is read-only and lives as long as
 * the module does, so a handle is an index here rather than anything
 * allocated.
 *
 * **AND IT LIVES EXACTLY AS LONG AS THE MODULE DOES**, which is the
 * whole reason a slot has to be given back. The pointer is into a
 * segment `ne_unload` frees, so a table left behind is a dangling one -
 * and before that becomes a problem the table simply fills, which is
 * the seventh instance of the shape this project keeps meeting: the
 * local heaps in 16.14, the process slots in 12.16, the menus in 16.15, the
 * scroll state in 16.17, the dialog slots in 16.18 and the module names in
 * 16.19. Found by running an eleventh application, at which point eight
 * slots was not enough for one boot.
 */
#define ACCEL_MAX 32

static struct {
    const uint8_t *table;
    int            count;
    int            task;
} g_accel[ACCEL_MAX];

/*
 * Every one of them, with no owner flag - because unlike a menu, which
 * the shell's own code also builds, an accelerator table can only ever
 * have come from `W16LoadAccelerators`, which is reachable from a thunk
 * and nowhere else. So "everything here" IS the ending task's, for as
 * long as one task runs at a time; the moment two can, this needs the
 * owner selector menus and hooks already keep.
 */
int accel_release_task16(int task)
{
    int i, n = 0;

    for (i = 0; i < ACCEL_MAX; i++) {
        if (!g_accel[i].table || g_accel[i].task != task) continue;
        g_accel[i].table = NULL;
        g_accel[i].count = 0;
        n++;
    }
    return n;
}

/* A table of Win16 entries already in memory, for Win32s's
   LoadAcceleratorsA, which converts its own into this shape. */
WORD w16_accel_register(const uint8_t *t, int count)
{
    int i;

    for (i = 0; i < ACCEL_MAX; i++) {
        if (g_accel[i].table) continue;
        g_accel[i].table = t;
        g_accel[i].count = count;
        g_accel[i].task  = task_cur();
        return (WORD)(i + 1);
    }
    return 0;
}

WORD W16LoadAccelerators(WORD inst, DWORD nameref)
{
    uint16_t id;
    const char *name = res_arg(nameref, &id);
    const uint8_t *t;
    int count, i;

    t = ne_res_accel(inst, id, name, &count);
    if (!t || !count) return 0;

    for (i = 0; i < ACCEL_MAX; i++) {
        if (g_accel[i].table) continue;
        g_accel[i].table = t;
        g_accel[i].count = count;
        g_accel[i].task  = task_cur();
        kprintf("usr: accelerator table %d, %d entries\n", i + 1, count);
        return (WORD)(i + 1);
    }

    kprintf("usr: no room for another accelerator table\n");
    return 0;
}

/*
 * TranslateAccelerator sits in the message loop BEFORE TranslateMessage,
 * and what it does is turn a keystroke into a command - so a menu item
 * and its shortcut reach the window procedure as the same WM_COMMAND and
 * the program needs one piece of code rather than two.
 *
 * **Returning non-zero means the message was consumed**, and the loop
 * must not go on to translate or dispatch it. A version that always
 * returned zero would leave every shortcut being typed into the window
 * instead of acted on, which is a difference nothing reports.
 *
 * An entry is five bytes: flags, key, command. FVIRTKEY says the key is
 * a virtual key code rather than a character, and the shift and control
 * bits have to match what is actually held - which is why Ctrl+C does
 * not fire when C is typed on its own.
 */
#define FVIRTKEY  0x01
#define FSHIFT    0x04
#define FCONTROL  0x08
#define FALT      0x10

int W16TranslateAccelerator(WORD hwnd, WORD haccel, DWORD lpmsg)
{
    const MSG *m = (const MSG *)w16_ptr(lpmsg);
    const uint8_t *t;
    int count, i;

    if (!m || !haccel || haccel > ACCEL_MAX) return 0;
    t     = g_accel[haccel - 1].table;
    count = g_accel[haccel - 1].count;
    if (!t) return 0;

    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN
        && m->message != WM_CHAR)
        return 0;

    for (i = 0; i < count; i++) {
        const uint8_t *e = t + i * 5;
        uint8_t  flags = e[0];
        uint16_t key   = (uint16_t)(e[1] | ((uint16_t)e[2] << 8));
        uint16_t cmd   = (uint16_t)(e[3] | ((uint16_t)e[4] << 8));
        int virt = (flags & FVIRTKEY) != 0;

        /*
         * A virtual key matches a key message and a character matches a
         * character message. Matching one against the other is how an
         * accelerator fires on the wrong keystroke - and both messages
         * carry their value in wParam, so nothing else distinguishes
         * them.
         */
        if (virt && m->message == WM_CHAR) continue;
        if (!virt && m->message != WM_CHAR) continue;
        if (m->wParam != key) continue;

        /*
         * **AND ALT IS COMPARED TOO**, which it was not until 17.9:
         * CARDFILE.EXE's Undo is Alt+Backspace, so with FALT ignored a
         * plain Backspace on a card matched it and undid where it
         * should have deleted a character. Alt arrives as a SYSKEYDOWN,
         * which is the one place this has to be asked of the key state
         * rather than read off the message.
         */
        if (virt) {
            int shift = ps2_key_down(VK_SHIFT);
            int ctrl  = ps2_key_down(VK_CONTROL);
            int alt   = ps2_key_down(VK_MENU);

            if (!!(flags & FSHIFT) != !!shift) continue;
            if (!!(flags & FCONTROL) != !!ctrl) continue;
            if (!!(flags & FALT) != !!alt) continue;
        }

        PostMessage((HWND)hwnd, WM_COMMAND, cmd, 0);
        return 1;
    }

    return 0;
}

/*
 * DrawText takes a far pointer to the text and another to the box, and
 * the box is a RECT, which is byte-identical - so this is a conversion
 * like the rest.
 */
int W16DrawText(WORD hdc, DWORD lpsz, int n, DWORD lprc, WORD format)
{
    const char *s = (const char *)w16_ptr(lpsz);
    RECT *r = (RECT *)w16_ptr(lprc);

    if (!s || !r) return 0;
    return DrawText((HDC)hdc, s, n, r, (UINT)format);
}

/*
 * MessageBox, which was a stub until 16.8 and is not one now: it builds
 * a real modal dialog with real buttons and does not return until one
 * of them is pressed. See dialog.c.
 *
 * The deviation that used to be recorded here is gone with it - a
 * program using MB_YESNO to ask before doing something destructive is
 * asked rather than answered for.
 */
int W16MessageBox(WORD hwnd, DWORD lptext, DWORD lpcaption, WORD style)
{
    return MessageBox((HWND)hwnd,
                      (const char *)w16_ptr(lptext),
                      (const char *)w16_ptr(lpcaption),
                      (UINT)style);
}



/* ---- the rest of CALC's list, milestone 16.10 ----------------------- */

/*
 * **MessageBeep MAKES A SOUND HERE**, which it could not before 12.10 and
 * which is worth doing properly rather than logging: it is the only
 * audible thing in the whole system, a program uses it to say "that was
 * not allowed", and a beep that does not happen is indistinguishable
 * from the program not noticing.
 *
 * One tone, because that is what a machine with no WIN.INI had: the
 * [sounds] section mapped each MB_ value to a .WAV file, and with no
 * INI file every one of them falls back to the standard beep. See the
 * profile API, where the default a caller passes is the whole point.
 */
#define BEEP_HZ     880
#define BEEP_MS     120
#define BEEP_FRAMES (SND_RATE * BEEP_MS / 1000)

void W16MessageBeep(WORD type)
{
    /*
     * **ONE STREAM, OPENED ONCE AND NEVER CLOSED.**
     *
     * The first version opened a stream, wrote the tone and closed it -
     * and `snd_close` frees the ring immediately, so the beep was
     * written and thrown away before the card ever reached it. Nothing
     * fails and nothing is logged: the program beeps and the machine is
     * silent, which is precisely the failure 12.10's own note describes -
     * "a beep that does not happen is indistinguishable from the program
     * not noticing".
     *
     * A system sound is a reasonable thing to keep one stream for
     * anyway, and it makes a second beep during the first one APPEND
     * rather than overlap, which is what a notification should do.
     */
    static struct snd_stream *beep;
    static int16_t tone[BEEP_FRAMES * 2];
    static int built;
    uint32_t i, period = SND_RATE / BEEP_HZ;

    (void)type;

    if (!snd_available()) {
        kprintf("usr: MessageBeep, no sound device\n");
        return;
    }

    if (!built) {
        built = 1;

        /*
         * A SQUARE wave, computed rather than tabulated - this kernel
         * touches no floating point register anywhere and a sine table
         * would be a page of constants nobody could check. A square wave
         * is also what the PC speaker produced, so it is the
         * period-correct shape as well as the cheap one.
         *
         * Faded out over the last eighth, because a waveform that stops
         * at full amplitude ends in a click - the discontinuity IS the
         * click.
         */
        for (i = 0; i < BEEP_FRAMES; i++) {
            long v = ((i / (period / 2)) & 1) ? 8000 : -8000;

            if (i > BEEP_FRAMES - BEEP_FRAMES / 8)
                v = v * (long)(BEEP_FRAMES - i) / (long)(BEEP_FRAMES / 8);

            tone[i * 2]     = (int16_t)v;
            tone[i * 2 + 1] = (int16_t)v;
        }
    }

    if (!beep) beep = snd_open(SND_RATE, 2);
    if (!beep) return;

    snd_write(beep, tone, BEEP_FRAMES);
}

/*
 * **AnsiUpper TAKES EITHER A POINTER OR A CHARACTER**, and tells them
 * apart by the segment being zero - the same convention MAKEINTRESOURCE
 * uses and the same one `res_arg` already splits. A program uppercasing
 * one letter passes it in the low byte; a program uppercasing a string
 * passes a far pointer. Reading one as the other dereferences 'A'.
 *
 * Only A to Z, because the accented range is what an ANSI code page
 * decides and there is one font here covering printable ASCII. A byte
 * outside that range comes back unchanged, which is the honest answer
 * rather than a guess at somebody's code page.
 */
static char ansi_up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static char ansi_down(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

DWORD W16AnsiUpper(DWORD ref)
{
    char *s;
    int i;

    if ((ref >> 16) == 0) return (DWORD)(uint8_t)ansi_up((char)ref);

    s = (char *)w16_ptr(ref);
    if (!s) return ref;
    for (i = 0; s[i]; i++) s[i] = ansi_up(s[i]);
    return ref;
}

DWORD W16AnsiLower(DWORD ref)
{
    char *s;
    int i;

    if ((ref >> 16) == 0) return (DWORD)(uint8_t)ansi_down((char)ref);

    s = (char *)w16_ptr(ref);
    if (!s) return ref;
    for (i = 0; s[i]; i++) s[i] = ansi_down(s[i]);
    return ref;
}

/*
 * WinHelp, which needs a .HLP reader and therefore a whole application -
 * it is milestone 17.5, and it is listed there as "not an application so
 * much as the thing every other one calls".
 *
 * FALSE is what a caller gets when help is not installed, which was
 * ordinary in 1993: the file simply was not on the disk. Every program
 * of the era coped, because plenty of installations shipped without it.
 *
 * **EXCEPT HELP_QUIT, WHICH IS NOT A REQUEST TO SHOW ANYTHING.** It says
 * "I have finished with help, you may shut down", and the SDK requires
 * every application that has called WinHelp to send one before it exits
 * - so it is on the way OUT of 21 of the twenty-four rather than on the
 * way in to any of them. A help engine that was never started has
 * already quit, which is `LockSegment` in 16.3 and the OLE server in
 * 16.31 for the fourth time: a promise over something that cannot
 * happen has already been kept.
 *
 * **NOTEPAD IS WHAT FOUND IT AND WHAT IT SAID WAS "NOT ENOUGH
 * MEMORY".** Asked to close, it calls HELP_QUIT, reads the FALSE as a
 * failure and puts up "Not enough memory available to complete this
 * operation. Quit one or more applications..." on a machine with
 * gigabytes free - and then does not close. The message names the one
 * thing that is not wrong, which is the shape CONTROL's missing .CPL,
 * WINHELP's "Cannot open Help file." and PBRUSH's "Not enough memory
 * for this operation" all had.
 *
 * It was reached by Alt+F4, which 16.44 put behind the accelerator
 * column it had just drawn - and it was not Alt+F4's doing: closing
 * from the system menu's own Close item gives a byte-identical screen,
 * because both are the same SC_CLOSE. The route was new and the defect
 * was not.
 */
BOOL W16WinHelp(WORD hwnd, DWORD lphelp, WORD command, DWORD data)
{
    const char *file = (const char *)w16_ptr(lphelp);

    const char *key = NULL;

    (void)hwnd;

    /* The three that carry a string carry a far pointer to it. */
    if (command == HELP_KEY || command == HELP_PARTIALKEY
        || command == HELP_COMMAND)
        key = (const char *)w16_ptr(data);
    return winhelp_request(file, command, data, key) ? 1 : 0;
}

/* ---- the clipboard, milestone 16.10 -------------------------------- */

/*
 * Every one of these is the native call with the handle widened, which
 * is what a clipboard is once the table exists: see clipboard.c, where
 * the only interesting thing is who owns the memory.
 */

BOOL W16OpenClipboard(WORD hwnd)
{
    return OpenClipboard((HWND)hwnd);
}

BOOL W16CloseClipboard(void)
{
    return CloseClipboard();
}

BOOL W16EmptyClipboard(void)
{
    return EmptyClipboard();
}

WORD W16SetClipboardData(WORD format, WORD data)
{
    return (WORD)SetClipboardData((UINT)format, (HANDLE16)data);
}

WORD W16GetClipboardData(WORD format)
{
    return (WORD)GetClipboardData((UINT)format);
}

BOOL W16IsClipboardFormatAvailable(WORD format)
{
    return IsClipboardFormatAvailable((UINT)format);
}

int W16CountClipboardFormats(void)
{
    return CountClipboardFormats();
}

WORD W16EnumClipboardFormats(WORD after)
{
    return (WORD)EnumClipboardFormats((UINT)after);
}

WORD W16RegisterClipboardFormat(DWORD lpname)
{
    const char *name = (const char *)w16_ptr(lpname);

    return name ? (WORD)RegisterClipboardFormat(name) : 0;
}

int W16GetClipboardFormatName(WORD format, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf || max <= 0) return 0;
    return GetClipboardFormatName((UINT)format, buf, max);
}

WORD W16GetOpenClipboardWindow(void)
{
    return (WORD)GetOpenClipboardWindow();
}

WORD W16GetClipboardOwner(void)
{
    return (WORD)GetClipboardOwner();
}

/* ---- the caret, milestone 16.9 -------------------------------------- */

/*
 * **THE CARET ENTRY POINTS RETURN NOTHING**, and the native ones return
 * BOOL, so each of these is a wrapper rather than a spec line pointing
 * straight at the function. That is not busywork: the generated table
 * declares a prototype from the spec and the compiler checks it against
 * the real one, so a `void` spec line over a `BOOL` function is a build
 * error - which is the check 16.1 added and the reason to keep the two
 * shapes apart rather than papering over them.
 */

void W16CreateCaret(WORD hwnd, WORD bitmap, int width, int height)
{
    CreateCaret((HWND)hwnd, (HBITMAP)bitmap, width, height);
}

void W16DestroyCaret(void)
{
    DestroyCaret();
}

void W16ShowCaret(WORD hwnd)
{
    ShowCaret((HWND)hwnd);
}

void W16HideCaret(WORD hwnd)
{
    HideCaret((HWND)hwnd);
}

void W16SetCaretPos(int x, int y)
{
    SetCaretPos(x, y);
}

void W16GetCaretPos(DWORD lppt)
{
    POINT *pt = (POINT *)w16_ptr(lppt);

    if (pt) GetCaretPos(pt);
}

void W16SetCaretBlinkTime(WORD ms)
{
    SetCaretBlinkTime((UINT)ms);
}

WORD W16GetCaretBlinkTime(void)
{
    return (WORD)GetCaretBlinkTime();
}

/* ---- the dialog manager, milestone 16.8 ----------------------------- */

/*
 * Twenty entry points, and every one of them is three lines, because the
 * work is behind them in dialog.c. That is what "counting entry points
 * measures the width of an interface, not the depth of the work" looks
 * like from the other side: the spec file grew by twenty and the
 * milestone was one template parser.
 *
 * **A 16-BIT DIALOG PROCEDURE IS A FAR ADDRESS**, not a function
 * pointer, which is why these call dlg_box16 rather than DialogBoxParam.
 * The two are separate entry points rather than one with a flag, because
 * the two are ENTERED differently - one is a call and the other is a
 * privilege change onto the program's own stack.
 */

int W16DialogBox(WORD inst, DWORD tmpl, WORD owner, DWORD proc)
{
    uint16_t id;
    const char *name = res_arg(tmpl, &id);

    return dlg_box16(inst, id, name, (HWND)owner, proc, 0);
}

int W16DialogBoxParam(WORD inst, DWORD tmpl, WORD owner, DWORD proc,
                      LONG param)
{
    uint16_t id;
    const char *name = res_arg(tmpl, &id);

    return dlg_box16(inst, id, name, (HWND)owner, proc, (LPARAM)param);
}

WORD W16CreateDialog(WORD inst, DWORD tmpl, WORD owner, DWORD proc)
{
    uint16_t id;
    const char *name = res_arg(tmpl, &id);

    return (WORD)dlg_create16(inst, id, name, (HWND)owner, proc, 0);
}

WORD W16CreateDialogParam(WORD inst, DWORD tmpl, WORD owner, DWORD proc,
                          LONG param)
{
    uint16_t id;
    const char *name = res_arg(tmpl, &id);

    return (WORD)dlg_create16(inst, id, name, (HWND)owner, proc,
                              (LPARAM)param);
}

BOOL W16EndDialog(WORD dlg, int result)
{
    return EndDialog((HWND)dlg, result);
}

BOOL W16IsDialogMessage(WORD dlg, DWORD lpmsg)
{
    MSG *m = (MSG *)w16_ptr(lpmsg);

    if (!m) return 0;
    return IsDialogMessage((HWND)dlg, m);
}

WORD W16GetDlgItem(WORD dlg, int id)
{
    return (WORD)GetDlgItem((HWND)dlg, id);
}

int W16GetDlgCtrlID(WORD ctl)
{
    return GetDlgCtrlID((HWND)ctl);
}

void W16SetDlgItemText(WORD dlg, int id, DWORD lptext)
{
    HWND h = GetDlgItem((HWND)dlg, id);

    if (h) set_text16(h, lptext);
}

int W16GetDlgItemText(WORD dlg, int id, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf || max <= 0) return 0;
    /*
     * **A CONTROL THAT IS NOT THERE LEAVES THE BUFFER ALONE.** 3.1's
     * GetDlgItemText is a WM_GETTEXT sent to the item, and a message
     * sent to no window answers 0 and writes nothing. TERMINAL.EXE
     * relies on it: its Modem Commands OK reads ids 10 to 21 into the
     * settings, three of which its 3.1 template no longer has, and one
     * of those three carries a default - "ATQ1E0S0=1" - that an empty
     * string written over it would erase on every OK (17.9). The
     * native call still empties the buffer, which is what this
     * kernel's own callers were written against.
     */
    if (!GetDlgItem((HWND)dlg, id)) return 0;
    return GetDlgItemText((HWND)dlg, id, buf, max);
}

void W16SetDlgItemInt(WORD dlg, int id, WORD value, BOOL sign)
{
    SetDlgItemInt((HWND)dlg, id, (UINT)value, sign);
}

/*
 * The out parameter is a BOOL the CALLER supplies, and a Win16 BOOL is
 * two bytes. Writing four would step on whatever the program put after
 * it - which is the ordinary hazard of every pointer that crosses here
 * and the reason this one is written as a word by hand.
 */
WORD W16GetDlgItemInt(WORD dlg, int id, DWORD lptrans, BOOL sign)
{
    WORD *out = (WORD *)w16_ptr(lptrans);
    BOOL ok = 0;
    UINT v = GetDlgItemInt((HWND)dlg, id, &ok, sign);

    if (out) *out = (WORD)(ok ? 1 : 0);
    return (WORD)v;
}

void W16CheckDlgButton(WORD dlg, int id, WORD check)
{
    CheckDlgButton((HWND)dlg, id, (UINT)check);
}

WORD W16IsDlgButtonChecked(WORD dlg, int id)
{
    return (WORD)IsDlgButtonChecked((HWND)dlg, id);
}

void W16CheckRadioButton(WORD dlg, int first, int last, int check)
{
    CheckRadioButton((HWND)dlg, first, last, check);
}

LONG W16SendDlgItemMessage(WORD dlg, int id, WORD msg, WORD wp, LONG lp)
{
    return (LONG)SendDlgItemMessage((HWND)dlg, id, (UINT)msg,
                                    (WPARAM)wp, (LPARAM)lp);
}

void W16MapDialogRect(WORD dlg, DWORD lprc)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    if (r) MapDialogRect((HWND)dlg, r);
}

WORD W16GetNextDlgTabItem(WORD dlg, WORD ctl, BOOL previous)
{
    return (WORD)GetNextDlgTabItem((HWND)dlg, (HWND)ctl, previous);
}

WORD W16GetNextDlgGroupItem(WORD dlg, WORD ctl, BOOL previous)
{
    return (WORD)GetNextDlgGroupItem((HWND)dlg, (HWND)ctl, previous);
}

/*
 * **DefDlgProc IS NOT DefWindowProc**, and a dialog procedure that calls
 * the wrong one is a dialog whose OK button does nothing.
 *
 * It is the one place in this file that is not a conversion, because
 * what it has to do is call the program back: a dialog whose template
 * names a class of its own is a window of the APPLICATION'S class, and
 * the only route from there to the dialog procedure the application
 * passed to CreateDialog is this call. See dialog.c, where that lives.
 */
LONG W16DefDlgProc(WORD dlg, WORD msg, WORD wp, LONG lp)
{
    return (LONG)DefDlgProc((HWND)dlg, (UINT)msg, (WPARAM)wp, (LPARAM)lp);
}


/* ---- the rest of CLOCK's list, milestone 16.6 ----------------------- */

WORD W16GetSystemMetrics(int index)
{
    return (WORD)wm_metric(index);
}

DWORD W16GetSysColor(int index)
{
    return wm_syscolor(index);
}

/*
 * The rectangle helpers. Trivial, and they exist in the API for one
 * reason worth remembering: a Win16 RECT is four 16-bit fields and a
 * program doing this arithmetic itself would do it in its own int, which
 * is also sixteen bits - so the overflow behaviour is the same either
 * way and nothing here has to be careful about it.
 */
BOOL W16SetRect(DWORD lprc, int l, int t, int r, int b)
{
    RECT *rc = (RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    rc->left = (int16_t)l; rc->top = (int16_t)t;
    rc->right = (int16_t)r; rc->bottom = (int16_t)b;
    return 1;
}

BOOL W16OffsetRect(DWORD lprc, int dx, int dy)
{
    RECT *rc = (RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    rc->left = (int16_t)(rc->left + dx);
    rc->right = (int16_t)(rc->right + dx);
    rc->top = (int16_t)(rc->top + dy);
    rc->bottom = (int16_t)(rc->bottom + dy);
    return 1;
}

/* Positive grows the rectangle outwards, which is why the signs differ
   between the two edges of each axis. */
BOOL W16InflateRect(DWORD lprc, int dx, int dy)
{
    RECT *rc = (RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    rc->left = (int16_t)(rc->left - dx);
    rc->right = (int16_t)(rc->right + dx);
    rc->top = (int16_t)(rc->top - dy);
    rc->bottom = (int16_t)(rc->bottom + dy);
    return 1;
}

/*
 * `IsZoomed` was a handler here answering a flat zero, with a note saying
 * that was true rather than a stub and would stop being so the moment
 * maximising worked. 16.42 is that moment, so the spec line names the
 * native function directly and this wrapper is gone - which is 16.1's
 * "53 of the 77 name the native function and cost no code at all",
 * arriving in the other direction for once.
 */

WORD W16GetLastActivePopup(WORD hwnd)
{
    /* With no owned popups, a window is its own last active one. That is
       what the documentation says to return, not a fallback. */
    return hwnd;
}

WORD W16SetCursor(WORD cursor)
{
    /* Returning the previous handle is what lets a program put back what
       it found, and it will: SetCursor is what a WM_SETCURSOR handler
       calls, so a version answering nothing loses the shape on the first
       control that changes it. A null handle is the arrow rather than no
       pointer at all - hiding one is ShowCursor's job. */
    return (WORD)cursor_set((HCURSOR)cursor);
}

/*
 * GetAsyncKeyState moved to keyboard.c in 16.15, where it sits beside the
 * GetKeyState it is so easily confused with - the two answer different
 * questions and keeping them apart is most of what that file is for.
 */

/*
 * The width and height of the dialog base unit, packed high and low.
 * A dialog template measures everything in quarters of the average
 * character width and eighths of its height, so this is what turns a
 * template into pixels - and the value comes from the system font
 * because that is what a dialog is laid out in.
 */
DWORD W16GetDialogBaseUnits(void)
{
    return GetDialogBaseUnits();
}

/*
 * SetWindowPos, with the flags that mean something here. SWP_NOMOVE and
 * SWP_NOSIZE are the ones every caller uses, because moving and resizing
 * are usually separate intentions.
 */
#define SWP_NOSIZE      0x0001
#define SWP_NOMOVE      0x0002
#define SWP_NOZORDER    0x0004
#define SWP_NOREDRAW    0x0008
#define SWP_NOACTIVATE  0x0010
#define SWP_SHOWWINDOW  0x0040
#define SWP_HIDEWINDOW  0x0080

BOOL W16SetWindowPos(WORD hwnd, WORD after, int x, int y, int cx, int cy,
                     WORD flags)
{
    struct window *w = win_get((HWND)hwnd);
    RECT r;

    if (!w) return 0;

    /*
     * HWND_TOPMOST and HWND_NOTOPMOST, -1 and -2 in a WORD, because a
     * window kept in front of the others is something a person sees:
     * Office Manager's toolbar asks for it and was buried by the first
     * maximised program. And HWND_TOP, HWND_BOTTOM and a sibling to go
     * beneath, since Photoshop 3 raises its toolbox over the MDI client
     * that way - made later, the toolbox had gone beneath it.
     */
    if (!(flags & SWP_NOZORDER)) {
        if (after == 0xFFFF) win_set_topmost((HWND)hwnd, 1);
        else if (after == 0xFFFE) win_set_topmost((HWND)hwnd, 0);
        else win_set_after((HWND)hwnd, (HWND)after);
    }

    r = w->rect;
    if (!(flags & SWP_NOMOVE)) {
        int dw = r.right - r.left, dh = r.bottom - r.top;

        r.left = (int16_t)x; r.top = (int16_t)y;
        r.right = (int16_t)(x + dw); r.bottom = (int16_t)(y + dh);
    }
    if (!(flags & SWP_NOSIZE)) {
        r.right = (int16_t)(r.left + cx);
        r.bottom = (int16_t)(r.top + cy);
    }

    /*
     * **win_move_screen, NOT MoveWindow.** `r` starts as the window's
     * own rectangle, which this kernel keeps in SCREEN coordinates -
     * and `MoveWindow` converts a child's position from its parent's
     * client area, which 16.20 added and which is right for a caller
     * passing the coordinates the API documents. Going through it here
     * would convert a screen rectangle a second time, so a child asked
     * to keep its position with SWP_NOMOVE would move by its parent's
     * client origin on every call.
     *
     * The caller's own x and y ARE in the parent's client area, so they
     * are converted here, once, at the point where they are known to be
     * the caller's rather than ours. Two names rather than a flag is
     * exactly what 16.20 created them for.
     */
    if (!(flags & SWP_NOMOVE) && (w->style & WS_CHILD) && w->parent) {
        struct window *pw = win_get(w->parent);

        if (pw) {
            int dw = r.right - r.left, dh = r.bottom - r.top;

            r.left   = (int16_t)(x + pw->client.left);
            r.top    = (int16_t)(y + pw->client.top);
            r.right  = (int16_t)(r.left + dw);
            r.bottom = (int16_t)(r.top + dh);
        }
    }

    /*
     * **A SetWindowPos THAT CHANGES NOTHING REDRAWS NOTHING**, as in 3.1.
     * The redraw here was the whole screen, every time: SimCity 2000's
     * control bar places its GoTo button from inside its own WM_PAINT, so
     * each paint asked for every window to be painted again, and the game
     * painted that bar for ever and drew nothing else. SWP_FRAMECHANGED
     * (0x0020) is a program asking for the redraw on purpose.
     */
    {
        int changed = r.left != w->rect.left || r.top != w->rect.top
                   || r.right != w->rect.right || r.bottom != w->rect.bottom;

        win_move_screen((HWND)hwnd, r.left, r.top, r.right - r.left,
                        r.bottom - r.top,
                        !(flags & SWP_NOREDRAW)
                        && (changed || (flags & 0x0020)));
    }

    if (flags & SWP_SHOWWINDOW)
        ShowWindow((HWND)hwnd, (flags & SWP_NOACTIVATE) ? SW_SHOWNA
                                                        : SW_SHOW);
    else if (!(flags & (SWP_NOACTIVATE | SWP_HIDEWINDOW)))
        win_child_activate((HWND)hwnd);
    if (flags & SWP_HIDEWINDOW) ShowWindow((HWND)hwnd, SW_HIDE);
    return 1;
}

/* ---- timers --------------------------------------------------------- */

WORD W16SetTimer(WORD hwnd, WORD id, WORD ms, DWORD proc)
{
    return (WORD)win_set_timer((HWND)hwnd, (UINT)id, (UINT)ms, proc);
}

BOOL W16KillTimer(WORD hwnd, WORD id)
{
    return win_kill_timer((HWND)hwnd, (UINT)id);
}

/* ---- menu state ----------------------------------------------------- */

DWORD W16CheckMenuItem(WORD menu, WORD item, WORD flags)
{
    return (DWORD)menu_set_state((HMENU)menu, (UINT)item, (UINT)flags,
                                 MF_CHECKED);
}

BOOL W16EnableMenuItem(WORD menu, WORD item, WORD flags)
{
    return menu_set_state((HMENU)menu, (UINT)item, (UINT)flags,
                          MF_GRAYED | MF_DISABLED) >= 0;
}

/*
 * `W16GetSystemMenu` is gone: the spec names the native `GetSystemMenu`
 * directly, which is 16.1's 53-of-77 case - no wrapper and no
 * marshalling, because an HWND and an HMENU are both words.
 *
 * What it used to say is worth keeping, because it is the shape this
 * project keeps finding: "there is nothing to hand back... a program
 * that gets it simply does not customise the menu". The second half is
 * a claim about callers, and it was wrong about eight of the
 * twenty-four - CLOCK.EXE's "Always on Top" is appended to this menu and
 * appears nowhere else, so with zero handed back that item did not
 * exist.
 */

/*
 * wsprintf, which is not printf.
 *
 * It is in USER rather than in a C library because it takes FAR
 * pointers, the same reason lstrlen is in KERNEL - and it supports a
 * deliberately small set of conversions, because it existed to format a
 * caption rather than to be a general formatter.
 *
 * **THE ARGUMENTS ARE ON THE CALLER'S 16-BIT STACK**, above the format
 * pointer, and they are pushed PASCAL order - so the first argument is
 * the one furthest from the top. That is why this walks upwards through
 * the caller's stack rather than using anything resembling varargs: a
 * DWORD occupies two words and a WORD one, and only the format string
 * says which comes next.
 */
static int w16_format(DWORD lpout, DWORD lpfmt, const uint8_t *stack);

static int w16_fmt_num(char *out, long v, int base, int is_signed, int width,
                       int zero)
{
    char tmp[16];
    int n = 0, len = 0, neg = 0;
    unsigned long u;

    if (is_signed && v < 0) { neg = 1; u = (unsigned long)(-v); }
    else                     u = (unsigned long)v;

    if (!u) tmp[n++] = '0';
    while (u) { int d = (int)(u % (unsigned)base);
                tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
                u /= (unsigned)base; }
    if (neg) tmp[n++] = '-';

    while (n + len < width) out[len++] = zero ? '0' : ' ';
    while (n) out[len++] = tmp[--n];
    return len;
}

/*
 * **wsprintf IS THE ONE FUNCTION IN THE API THAT IS NOT PASCAL.**
 *
 * It cannot be: PASCAL makes the callee clean the stack, and a callee
 * cannot know how many bytes a variadic call pushed. So wsprintf is
 * cdecl - the CALLER cleans - and that changes two things at once.
 * The `retf` takes no immediate, and the arguments are pushed RIGHT TO
 * LEFT, so lpOut is nearest the top of the stack where under PASCAL it
 * would be furthest.
 *
 * That is why this takes the interrupt frame rather than declared
 * arguments: the generated forwarder computes PASCAL offsets and there
 * is no count for it to work from. The `regs` convention from 16.2 is
 * exactly the escape hatch needed, and a spec line with no arguments
 * generates the `retf` with no immediate that cdecl requires.
 */
void Win16wsprintf(struct regs *r)
{
    struct win16_ctx c;
    const uint8_t *stack;
    DWORD lpout, lpfmt;

    r->rax = 0;

    if (!win16_context(&c)) return;

    /* Past the far return address the call pushed. */
    stack = (const uint8_t *)seg_pointer(ldt_flat(c.ss, (uint16_t)(c.sp + 4)));
    if (!stack) return;

    lpout = (DWORD)(stack[0] | (stack[1] << 8)
          | ((uint32_t)stack[2] << 16) | ((uint32_t)stack[3] << 24));
    lpfmt = (DWORD)(stack[4] | (stack[5] << 8)
          | ((uint32_t)stack[6] << 16) | ((uint32_t)stack[7] << 24));

    r->rax = (uint64_t)(uint16_t)w16_format(lpout, lpfmt, stack + 8);
}

/*
 * wvsprintf, which IS PASCAL - and the reason is the whole difference
 * between the two. The arguments have already been gathered into a
 * block by whoever called it, so there is a count after all: three far
 * pointers and nothing variadic about the call itself.
 *
 * **THE ARGUMENT BLOCK IS LAID OUT EXACTLY AS THE STACK WAS**, which is
 * what makes this three lines rather than a second formatter: a caller
 * building one by hand writes a WORD per `%d` and a DWORD per `%ld` or
 * `%s`, in order, which is what wsprintf reads off the stack. One
 * `w16_format` serves both, so a fix to a conversion is a fix to both -
 * the failure 16.15 recorded when the callback convention existed in two
 * places and they disagreed within a week.
 */
int W16wvsprintf(DWORD lpout, DWORD lpfmt, DWORD lparg)
{
    const uint8_t *args = (const uint8_t *)w16_ptr(lparg);

    if (!args) return 0;
    return w16_format(lpout, lpfmt, args);
}

static int w16_format(DWORD lpout, DWORD lpfmt, const uint8_t *stack)
{
    char *out = (char *)w16_ptr(lpout);
    const char *f = (const char *)w16_ptr(lpfmt);
    int o = 0, a = 0;

    if (!out || !f) return 0;

    while (*f) {
        int width = 0, zero = 0, is_long = 0;

        if (*f != '%') { out[o++] = *f++; continue; }
        f++;
        if (*f == '%') { out[o++] = *f++; continue; }

        if (*f == '0') { zero = 1; f++; }
        while (*f >= '0' && *f <= '9') { width = width * 10 + (*f - '0'); f++; }
        if (*f == 'l') { is_long = 1; f++; }

        switch (*f) {
        case 'd': case 'i': {
            long v = is_long ? (long)(int32_t)(stack[a] | (stack[a+1] << 8)
                     | ((uint32_t)stack[a+2] << 16)
                     | ((uint32_t)stack[a+3] << 24))
                             : (long)(int16_t)(stack[a] | (stack[a+1] << 8));
            a += is_long ? 4 : 2;
            o += w16_fmt_num(out + o, v, 10, 1, width, zero);
            break;
        }
        case 'u': case 'x': case 'X': {
            long v = is_long ? (long)(uint32_t)(stack[a] | (stack[a+1] << 8)
                     | ((uint32_t)stack[a+2] << 16)
                     | ((uint32_t)stack[a+3] << 24))
                             : (long)(uint16_t)(stack[a] | (stack[a+1] << 8));
            a += is_long ? 4 : 2;
            o += w16_fmt_num(out + o, v, *f == 'u' ? 10 : 16, 0, width, zero);
            break;
        }
        case 'c':
            out[o++] = (char)stack[a];
            a += 2;
            break;
        case 's': {
            /*
             * A string argument is a FAR pointer, four bytes, because
             * the string it names is usually in the caller's own data
             * segment and this function is not.
             */
            DWORD fp = (DWORD)(stack[a] | (stack[a+1] << 8)
                     | ((uint32_t)stack[a+2] << 16)
                     | ((uint32_t)stack[a+3] << 24));
            const char *s = (const char *)w16_ptr(fp);

            a += 4;
            while (s && *s) out[o++] = *s++;
            break;
        }
        default:
            out[o++] = *f;
            break;
        }
        f++;
    }

    out[o] = 0;
    return o;
}

int W16ShowCursor(BOOL show)
{
    /*
     * A COUNT, not a flag: the pointer is visible when it is zero or
     * above, and a program that hides twice must show twice. Returning
     * the new count is what lets it check.
     *
     * It DRIVES the pointer as of 16.34 rather than only being counted -
     * which was the honest thing to do while every shape was the same
     * arrow and is not once a program can change one. A program that
     * hides the pointer to draw its own and is not obeyed draws two.
     */
    return cursor_display(show);
}

DWORD W16GetTickCount(void)
{
    return timer_ms();
}

/* ---- TabbedTextOut, milestone 16.18 --------------------------------- */

/*
 * **A TAB IS A POSITION, NOT A WIDTH.** That is the whole of this call
 * and it is what a program cannot do with TextOut: a tab advances to the
 * next STOP, so where the text lands depends on how wide everything
 * before it was rather than on how many tabs there are. Notepad uses it
 * to lay out a file with tabs in it, which is most files.
 *
 * Three conventions the SDK sets and each of which produces a plausible
 * wrong answer if it is missed:
 *
 *  - **No tab list at all means every EIGHT AVERAGE CHARACTERS**, not
 *    every eight pixels and not every eight characters of this string.
 *    That is the default Notepad relies on.
 *  - **A list of exactly ONE is a repeating interval**, not a single
 *    stop. A version that treated it as one stop puts everything after
 *    the first tab in the same place.
 *  - **The stops are measured from `origin`, not from `x`**, which
 *    matters the moment a caller draws a line that does not start at the
 *    left margin - a scrolled window, or a second column.
 *
 * The return is the extent, packed high word height and low word width,
 * because a caller uses it to decide where the next line goes.
 */
/*
 * The native half, which a list box with LBS_USETABSTOPS draws through
 * as well (17.9) - one place for the three conventions rather than two.
 */
/*
 * **MEASURED THROUGH THE DC, NOT THE SYSTEM FONT** - which it was until
 * 19.2, when Notepad printed through it: every run after a tab landed
 * at the screen font's width in a page of Liberation, and the extent's
 * height said thirteen on a printer. GetTextExtent and GetTextMetrics
 * answer for whatever font the DC holds, in its logical units, which is
 * what the pen is in.
 */
static DWORD tabbed_walk(HDC hdc, int x, int y, const char *s, int n,
                         int ntabs, const int16_t *tabs, int origin, int draw)
{
    int start = 0, i, pen = x, height;
    int step;
    TEXTMETRIC tm;

    if (GetTextMetrics(hdc, &tm)) {
        step = tm.tmAveCharWidth * 8;
        height = tm.tmHeight;
    } else {
        step = font_avg_width() * 8;
        height = font_height();
    }
    if (!s) return 0;
    if (n < 0) { n = 0; while (s[n]) n++; }
    if (ntabs > 0 && !tabs) return 0;

    /* One stop is an interval; several are positions. */
    if (ntabs == 1 && tabs[0] > 0) { step = tabs[0]; ntabs = 0; tabs = 0; }

    for (i = 0; i <= n; i++) {
        if (i < n && s[i] != '\t') continue;

        if (i > start && draw) TextOut((HDC)hdc, pen, y, s + start, i - start);
        if (i > start) pen += (int)LOWORD(GetTextExtent(hdc, s + start, i - start));

        if (i == n) break;

        /* To the next stop past where the pen is. */
        if (tabs) {
            int j;

            for (j = 0; j < ntabs; j++)
                if (origin + tabs[j] > pen) { pen = origin + tabs[j]; break; }
            if (j == ntabs) pen += step;        /* past the last one */
        } else if (step > 0) {
            pen = origin + ((pen - origin) / step + 1) * step;
        }

        start = i + 1;
    }

    return MAKELONG(pen - x, height);
}

DWORD tabbed_text_out(HDC hdc, int x, int y, const char *s, int n,
                      int ntabs, const int16_t *tabs, int origin)
{
    return tabbed_walk(hdc, x, y, s, n, ntabs, tabs, origin, 1);
}

/*
 * **GetTabbedTextExtent IS THE SAME WALK WITHOUT THE INK**, which is
 * why it is one function with a flag rather than a second copy of the
 * three tab conventions: a program measures a line with this and draws
 * it with TabbedTextOut, and the two must land the pen in the same
 * place. The Visual Basic 3 runtime imports it, and it is one of the
 * four entry points VBRUN300.DLL wanted that this kernel did not have.
 * The origin is the line's own start, as the SDK documents.
 */
DWORD W16GetTabbedTextExtent(WORD hdc, DWORD lpsz, int n, int ntabs,
                             DWORD lptabs)
{
    return tabbed_walk((HDC)hdc, 0, 0, (const char *)w16_ptr(lpsz), n,
                       ntabs,
                       ntabs > 0 ? (const int16_t *)w16_ptr(lptabs) : 0,
                       0, 0);
}

DWORD W16TabbedTextOut(WORD hdc, int x, int y, DWORD lpsz, int n,
                       int ntabs, DWORD lptabs, int origin)
{
    return tabbed_text_out((HDC)hdc, x, y, (const char *)w16_ptr(lpsz), n,
                           ntabs,
                           ntabs > 0 ? (const int16_t *)w16_ptr(lptabs) : 0,
                           origin);
}


/* ---- ChangeMenu, milestone 16.17 ------------------------------------ */

/*
 * **ONE CALL THAT IS FIVE**, and the only Windows 2.x survivor in this
 * kernel. ChangeMenu predates AppendMenu, InsertMenu, ModifyMenu,
 * DeleteMenu and RemoveMenu, which 3.0 split out of it; the ACTION is in
 * the flags rather than in the name.
 *
 * **MF_INSERT IS ZERO**, so a program naming no action means insert, and
 * code that tests the flags with `&` and has no default quietly appends.
 * That is the same shape as `BS_`, `SS_` and `CBS_` - a value hiding
 * among flags - for the fourth time in this project, and it is written
 * down here before rather than after.
 *
 * PIFEDIT.EXE is the reason it exists: it was one of the two entry
 * points standing between that application and running at all.
 */
WORD W16ChangeMenu(WORD menu, WORD idChange, DWORD lpnew, WORD idNew,
                   WORD flags)
{
    const char *text = menu_arg(flags, lpnew);
    UINT action = flags & (MF_CHANGE | MF_APPEND | MF_DELETE | MF_REMOVE);
    UINT rest = flags & ~(UINT)(MF_CHANGE | MF_APPEND | MF_DELETE
                                | MF_REMOVE);

    if (action == MF_APPEND)
        return (WORD)AppendMenu((HMENU)menu, rest, idNew, text);

    if (action == MF_DELETE || action == MF_REMOVE)
        return (WORD)DeleteMenu((HMENU)menu, idChange, rest);

    /*
     * **MF_INSERT IS ZERO, SO THIS IS THE DEFAULT ACTION**, and 16.19 is
     * where it stopped being a refusal: InsertMenu arrived in its own
     * right - seven of the twenty-four want it - and ChangeMenu's
     * insert is exactly that call.
     */
    if (action == MF_INSERT)
        return (WORD)InsertMenu((HMENU)menu, idChange, rest, idNew, text);

    /*
     * **AND MF_CHANGE IS ModifyMenu**, which exists now and replaces an
     * item's text and id IN PLACE - the reason this refused rather than
     * doing a delete and an insert, which moves the item. Excel 5
     * changes its menu items this way at every start, dozens of times.
     */
    if (action == MF_CHANGE)
        return (WORD)ModifyMenu((HMENU)menu, idChange, rest, idNew, text);

    kprintf("usr: ChangeMenu flags 0x%04x - more than one action\n",
            (unsigned)flags);
    return 0;
}


/* ---- the common dialogs, refused rather than faked ------------------ */

/*
 * **ChooseFont IS A REAL DIALOG NOW** - see fontdlg.c - and this is the
 * forty-six bytes of CHOOSEFONT between it and a 1993 program, laid out
 * as the vendor's commdlg.h declares it:
 *
 *    0 lStructSize   4 hwndOwner    6 hDC         8 lpLogFont (far)
 *   12 iPointSize   14 Flags       18 rgbColors  22 lCustData
 *   26 lpfnHook     30 lpTemplateName            34 hInstance
 *   36 lpszStyle    40 nFontType   42 nSizeMin   44 nSizeMax
 *
 * The LOGFONT is the PROGRAM's, through its far pointer, and is written
 * back only on OK - Cancel leaves every byte the program owns as it was,
 * which is what a program re-showing the dialog relies on.
 */
static uint16_t cf16(const uint8_t *p, int o) { return (uint16_t)(p[o] | (p[o + 1] << 8)); }
static uint32_t cf32(const uint8_t *p, int o) { return cf16(p, o) | ((uint32_t)cf16(p, o + 2) << 16); }
static void cfput16(uint8_t *p, int o, uint16_t v) { p[o] = (uint8_t)v; p[o + 1] = (uint8_t)(v >> 8); }

BOOL W16ChooseFont(DWORD lpcf)
{
    uint8_t *cf = (uint8_t *)w16_ptr(lpcf);
    struct font_choice fc;
    LOGFONT16 *lf;
    char *style;
    int i;

    if (!cf || cf32(cf, 0) < 46) return 0;
    lf = (LOGFONT16 *)w16_ptr(cf32(cf, 8));
    if (!lf) return 0;
    style = (char *)w16_ptr(cf32(cf, 36));

    for (i = 0; i < (int)sizeof(fc); i++) ((uint8_t *)&fc)[i] = 0;
    fc.lf       = *lf;
    fc.points10 = (int16_t)cf16(cf, 12);
    fc.flags    = cf32(cf, 14);
    fc.color    = cf32(cf, 18);
    fc.size_min = (int16_t)cf16(cf, 42);
    fc.size_max = (int16_t)cf16(cf, 44);

    if (!font_dialog((HWND)cf16(cf, 4), &fc)) return 0;

    *lf = fc.lf;
    cfput16(cf, 12, (uint16_t)fc.points10);
    if (fc.flags & CF_EFFECTS) {
        cfput16(cf, 18, (uint16_t)fc.color);
        cfput16(cf, 20, (uint16_t)(fc.color >> 16));
    }
    cfput16(cf, 40, (uint16_t)fc.font_type);
    if ((fc.flags & CF_USESTYLE) && style)
        for (i = 0; ; i++) { style[i] = fc.style[i]; if (!fc.style[i]) break; }
    return 1;
}

int W16ShellAbout(WORD hwnd, DWORD lpapp, DWORD lpother, WORD icon)
{
    const char *app = (const char *)w16_ptr(lpapp);

    (void)hwnd; (void)lpother; (void)icon;
    kprintf("dlg: ShellAbout(\"%s\") needs a dialog\n", app ? app : "");
    return 1;
}


/* ---- the rest of the rectangle family, milestone 16.13 ------------- */

/*
 * Wanted by more of the twenty-four than almost anything else that was
 * missing: PtInRect by twelve of them, CopyRect by nine, IntersectRect
 * and InvertRect by seven each. All of it is arithmetic on four 16-bit
 * fields, and the note above SetRect says why none of it has to be
 * careful about overflow.
 */

BOOL W16SetRectEmpty(DWORD lprc)
{
    RECT *rc = (RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    rc->left = rc->top = rc->right = rc->bottom = 0;
    return 1;
}

BOOL W16CopyRect(DWORD lpdst, DWORD lpsrc)
{
    RECT *d = (RECT *)w16_ptr(lpdst);
    const RECT *s = (const RECT *)w16_ptr(lpsrc);

    if (!d || !s) return 0;
    *d = *s;
    return 1;
}

BOOL W16EqualRect(DWORD lpa, DWORD lpb)
{
    const RECT *a = (const RECT *)w16_ptr(lpa);
    const RECT *b = (const RECT *)w16_ptr(lpb);

    if (!a || !b) return 0;
    return a->left == b->left && a->top == b->top
        && a->right == b->right && a->bottom == b->bottom;
}

/*
 * **EMPTY IS NOT THE SAME QUESTION AS ZERO.** A rectangle whose right
 * edge is at or left of its left edge encloses nothing whatever its
 * numbers are, which is what a caller is asking, and it is why
 * IntersectRect below can answer FALSE and still have written a result.
 */
BOOL W16IsRectEmpty(DWORD lprc)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);

    if (!rc) return 1;
    return rc->right <= rc->left || rc->bottom <= rc->top;
}

/*
 * **THE POINT ARRIVES AS ONE DWORD**, because a Win16 POINT is two
 * sixteen-bit fields and is passed by value - so it is on the stack as a
 * long with x in the low half. Reading it as two arguments would work
 * for exactly as long as nobody looked at the byte count.
 *
 * The right and bottom edges are OUTSIDE the rectangle, which is the
 * convention every other rectangle in this API keeps and the one that
 * makes two rectangles sharing an edge not overlap.
 */
BOOL W16PtInRect(DWORD lprc, DWORD pt)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);
    int x = (int)(int16_t)(pt & 0xFFFF);
    int y = (int)(int16_t)((pt >> 16) & 0xFFFF);

    if (!rc) return 0;
    return x >= rc->left && x < rc->right
        && y >= rc->top  && y < rc->bottom;
}

/*
 * **IT ANSWERS WHETHER THE RESULT IS EMPTY, AND WRITES IT EITHER WAY.**
 * A caller that takes FALSE to mean "nothing was written" and leaves its
 * own rectangle alone gets the previous intersection, which is a stale
 * answer rather than an obviously wrong one.
 */
BOOL W16IntersectRect(DWORD lpdst, DWORD lpa, DWORD lpb)
{
    RECT *d = (RECT *)w16_ptr(lpdst);
    const RECT *a = (const RECT *)w16_ptr(lpa);
    const RECT *b = (const RECT *)w16_ptr(lpb);

    if (!d || !a || !b) return 0;

    d->left   = (int16_t)(a->left   > b->left   ? a->left   : b->left);
    d->top    = (int16_t)(a->top    > b->top    ? a->top    : b->top);
    d->right  = (int16_t)(a->right  < b->right  ? a->right  : b->right);
    d->bottom = (int16_t)(a->bottom < b->bottom ? a->bottom : b->bottom);

    if (d->right <= d->left || d->bottom <= d->top) {
        d->left = d->top = d->right = d->bottom = 0;
        return 0;
    }
    return 1;
}

/*
 * The union is the smallest rectangle holding both, and an EMPTY source
 * contributes nothing rather than dragging a corner to the origin -
 * which is what taking the minimum blindly would do.
 */
BOOL W16UnionRect(DWORD lpdst, DWORD lpa, DWORD lpb)
{
    RECT *d = (RECT *)w16_ptr(lpdst);
    const RECT *a = (const RECT *)w16_ptr(lpa);
    const RECT *b = (const RECT *)w16_ptr(lpb);
    int ae, be;

    if (!d || !a || !b) return 0;

    ae = a->right <= a->left || a->bottom <= a->top;
    be = b->right <= b->left || b->bottom <= b->top;

    if (ae && be) {
        d->left = d->top = d->right = d->bottom = 0;
        return 0;
    }
    if (ae) { *d = *b; return 1; }
    if (be) { *d = *a; return 1; }

    d->left   = (int16_t)(a->left   < b->left   ? a->left   : b->left);
    d->top    = (int16_t)(a->top    < b->top    ? a->top    : b->top);
    d->right  = (int16_t)(a->right  > b->right  ? a->right  : b->right);
    d->bottom = (int16_t)(a->bottom > b->bottom ? a->bottom : b->bottom);
    return 1;
}

int W16InvertRect(WORD hdc, DWORD lprc)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    return InvertRect((HDC)hdc, rc);
}

int W16DrawFocusRect(WORD hdc, DWORD lprc)
{
    const RECT *rc = (const RECT *)w16_ptr(lprc);

    if (!rc) return 0;
    return DrawFocusRect((HDC)hdc, rc);
}

/* ---- and the questions about a window, milestone 16.13 ------------ */

WORD W16FindWindow(DWORD lpcls, DWORD lptitle)
{
    const char *cls = (const char *)w16_ptr(lpcls);
    const char *title = (const char *)w16_ptr(lptitle);

    return (WORD)FindWindow(cls, title);
}

/*
 * Milliseconds since the machine started, which is what a program times
 * a mouse double-press or an animation against. The same counter
 * `timer.c` keeps for the MSG time field, because two clocks that are
 * meant to be one clock drift.
 */
DWORD W16GetCurrentTime(void)
{
    return timer_ms();
}


/*
 * DoBeep is SOUND's ordinal 17 and USER.EXE itself is what imports it -
 * which is the whole reason it lives here rather than in voice.c. It is
 * the system beep, so it is the beep above and not a second tone nobody
 * could tell apart from it. The only difference from MessageBeep is that
 * it takes no argument, there being no [sounds] section to look a type
 * up in.
 */
int W16DoBeep(void)
{
    W16MessageBeep(0);
    return 0;
}


/* ---- what the measurement chose, milestone 16.15 ------------------- */

/*
 * **LoadBitmap IS THE DIB READER'S SECOND PAYMENT.** 16.4 said icons and
 * bitmaps "still answer with the predefined ones, because decoding one
 * is a DIB reader and that is its own piece of work"; 16.14 wrote the
 * reader for WINMINE, which loads its resources by hand through
 * FindResource and CreateDIBitmap. This is the one-line version every
 * other program uses, and it is the same two calls underneath.
 *
 * **AN RT_BITMAP RESOURCE IS A PACKED DIB AND NOTHING ELSE** - no file
 * header, because there is no file: the BITMAPINFOHEADER or
 * BITMAPCOREHEADER is the first byte of the resource, the colour table
 * follows it, and the bits follow that. So the bits pointer is the one
 * place they can be, which is the single case where computing it from
 * the header is right.
 *
 * The predefined bitmaps - OBM_CLOSE and its relatives, which is what a
 * zero instance asks for - are not here. They are the system's own
 * artwork, they would have to be drawn (decision 9), and nothing among
 * the twenty-four asks for one.
 */
WORD W16LoadBitmap(WORD inst, DWORD nameref)
{
    uint16_t id;
    const char *name = res_arg(nameref, &id);
    const uint8_t *res;
    uint32_t len = 0;
    struct dib d;
    HDC screen;
    WORD bm;

    /*
     * A NULL instance asks for one of USER's OWN bitmaps - the arrows,
     * the check marks, the size box - rather than for a resource, which
     * is a different question from the one LoadIcon answers with a
     * small integer. **Name which one**, on the `sysname.c` terms: "a
     * predefined bitmap" says a program wanted something and not what,
     * and the number is the only thing that says whether the missing
     * artwork is one glyph or a set.
     */
    if (!inst) {
        /*
         * **USER NAMES ITS OWN BITMAPS BY NUMBER AND NEVER BY NAME**, so
         * a string here is a program asking for a resource out of a
         * module it did not name - which is a different mistake from
         * asking for one that is not drawn, and says so differently.
         */
        if (name) {
            kprintf("usr: LoadBitmap wants predefined bitmap \"%s\", and "
                    "USER names its own by number only\n", name);
            return 0;
        }
        return obm_load(id);
    }

    res = ne_res_find(inst, RT_BITMAP, id, name, &len);
    if (!res) {
        kprintf("usr: no BITMAP resource %s%u in this module\n",
                name ? name : "#", (uint32_t)id);
        return 0;
    }

    if (!dib_parse_any(res, len, &d)) return 0;

    screen = GetDC(0);
    bm = (WORD)CreateDIBitmap((HDC)screen, res, CBM_INIT,
                              res + d.head_bytes, res, DIB_RGB_COLORS);
    ReleaseDC(0, screen);

    /*
     * **A TWO-COLOUR RESOURCE LOADS AS A MONOCHROME BITMAP**, which is
     * what 3.1's LoadBitmap made of one - and what decides how it blits:
     * WINHELP.EXE draws a popup's dotted underline from a 640 by 1 bitmap
     * of its own with the text colour set to green, and a bitmap that
     * forgot it was monochrome drew the dots black.
     */
    if (bm && d.bits == 1) {
        struct gdi_obj *o = obj_get((HGDIOBJ)bm, OBJ_BITMAP);
        if (o) o->u.bitmap.mono = 1;
    }

    kprintf("usr: bitmap %s%u, %dx%d, %d bits\n",
            name ? name : "#", (uint32_t)id, d.w, d.h, d.bits);
    return bm;
}

/*
 * The pointer is moved rather than warped: cursor.c owns where it is and
 * owns the save-under underneath it, so setting a position means telling
 * it, not writing a variable somebody else reads.
 */
int W16SetCursorPos(int x, int y)
{
    ps2_set_mouse_pos(x, y);
    cursor_move(x, y);
    return 1;
}

/*
 * **GetMessagePos IS WHERE THE MOUSE WAS WHEN THE MESSAGE WAS POSTED**,
 * which is the same distinction GetKeyState draws against
 * GetAsyncKeyState and is there for the same reason: a program handling
 * a click wants the place it was clicked, not the place the pointer has
 * drifted to since.
 *
 * The raw queue stamps every message with the position, so this is the
 * value the message carried rather than a second reading of the
 * hardware.
 */
DWORD W16GetMessagePos(void)
{
    POINT p = msgq_last_pos();

    return (DWORD)((uint16_t)p.x | ((uint32_t)(uint16_t)p.y << 16));
}

/*
 * A DC over the WHOLE window rather than its client area - the frame
 * included, which is what a program drawing its own non-client area
 * asks for. CHARMAP uses one to draw a border its class does not give
 * it.
 */
/* A screen DC handed to a program takes the pointer out of where it may
   draw - see cursor_exclude. A memory DC draws nowhere on the screen. */
static WORD exclude_for(HDC h)
{
    struct dc *d = dc_get(h);

    if (d && !d->is_memory) cursor_exclude(&d->clip);
    return (WORD)h;
}

/*
 * And at every drawing call, which is what a display driver excluded
 * for: a program may take a DC once and draw through it for the length
 * of its own mouse-tracking loop, and the pointer comes back at each
 * present inside that loop. The dispatcher hands over the FIRST argument
 * of every GDI and USER call - an HDC for nearly every one that draws -
 * and anything that is not a screen DC costs a lookup and nothing else.
 */
void w16_exclude_first_arg(WORD maybe_hdc)
{
    exclude_for((HDC)maybe_hdc);
}

WORD W16GetDC(WORD hwnd)
{
    return exclude_for(GetDC((HWND)hwnd));
}

WORD W16GetWindowDC(WORD hwnd)
{
    return exclude_for(GetWindowDC((HWND)hwnd));
}

/*
 * **AnsiNext AND AnsiPrev STEP A STRING, AND THEY EXIST BECAUSE A
 * CHARACTER WAS NOT ALWAYS A BYTE.** On a Japanese or Chinese Windows a
 * lead byte and its trail byte are one character, and `p++` walks into
 * the middle of one - so every program that had to work outside Latin-1
 * stepped with these instead.
 *
 * This system has one code page and it is single byte, so the answer is
 * the next byte and the previous one. **THE POINTERS ARE NOT CONVERTED**,
 * which is the whole trick: a far pointer arrives as selector:offset and
 * leaves as selector:offset, so adding one to the offset is the entire
 * operation and nothing is ever dereferenced. That also means a caller
 * stepping off the end of its own segment gets a pointer that faults
 * when it uses it, exactly as it would have in 1993.
 */
DWORD W16AnsiNext(DWORD p)
{
    const char *s = (const char *)w16_ptr(p);

    /* The one thing worth reading: the terminator does not advance,
       which is what lets a loop end on it rather than run away. */
    if (!s || !*s) return p;
    return p + 1;
}

DWORD W16AnsiPrev(DWORD start, DWORD p)
{
    if (p <= start) return start;
    return p - 1;
}

WORD W16RegisterWindowMessage(DWORD lpname)
{
    const char *n = (const char *)w16_ptr(lpname);

    if (!n) return 0;
    return (WORD)RegisterWindowMessage(n);
}

BOOL W16AdjustWindowRect(DWORD lprc, DWORD style, BOOL menu)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    if (!r) return 0;
    return AdjustWindowRect(r, style, menu);
}

BOOL W16GetUpdateRect(WORD hwnd, DWORD lprc, BOOL erase)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    /* The rectangle is OPTIONAL: a caller that only wants to know
       whether there is anything to paint passes NULL, and the answer is
       the return value. */
    return GetUpdateRect((HWND)hwnd, r, erase);
}

/*
 * **ScrollWindow MOVES PIXELS AND INVALIDATES WHAT IT UNCOVERED**, which
 * is the whole of it: a blit of the client area onto itself, and then the
 * strip that the blit could not fill marked for repaint. Wanted by nine
 * of the twenty-four, all of them for the same thing - a list or a text
 * area that scrolls without redrawing every line.
 *
 * **ITS TWO RECTANGLES ARE REAL AS OF 16.36**, and they had been refused
 * with a note since 16.15 saying they needed a second clipping rectangle.
 * They did not: they need ScrollDC, which is what the same milestone
 * wrote for WRITE.EXE, and which takes exactly those two and answers
 * with the rectangle to invalidate. So this is now a DC, a call and an
 * InvalidateRect - one implementation of the scroll rather than two that
 * would eventually disagree about the strip.
 */
int W16ScrollWindow(WORD hwnd, int dx, int dy, DWORD lprc, DWORD lpclip)
{
    HWND h = (HWND)hwnd;
    struct window *w = win_get(h);
    const RECT *rc   = lprc   ? (const RECT *)w16_ptr(lprc)   : NULL;
    const RECT *clip = lpclip ? (const RECT *)w16_ptr(lpclip) : NULL;
    RECT bad;
    HDC hdc;
    int ok;

    if (!w) return 0;

    hdc = GetDC(h);
    if (!hdc) return 0;

    /*
     * Client coordinates, because that is what GetDC gives since 16.14 -
     * and a NULL rectangle is the whole client area, which is what the
     * DC's own surface bound comes to once it has been clipped to the
     * visible part of the window.
     */
    ok = ScrollDC(hdc, dx, dy, rc, clip, 0, &bad);
    ReleaseDC(h, hdc);
    if (!ok) return 0;

    /*
     * Invalidated rather than erased, so the window's own WM_PAINT draws
     * it - which is the difference between scrolling a list and
     * scrolling a picture of one. The rectangle is in client coordinates
     * both coming out of ScrollDC and going into InvalidateRect, which
     * is the coordinate space 16.15 settled for the update rectangle.
     */
    if (bad.right > bad.left && bad.bottom > bad.top)
        InvalidateRect(h, &bad, TRUE);
    return 1;
}

/* ---- hooks, milestone 16.19 ---------------------------------------- */

/*
 * The three entry points USER exports for hooks. What they do is in
 * hook.c, and which hooks exist at all was measured there rather than
 * chosen - see hook.h.
 *
 * **SetWindowsHook RETURNS THE PROCEDURE THAT WAS THERE BEFORE IT**,
 * and that return value is load-bearing rather than informational: it
 * is how the chain is walked, because the program keeps it and hands
 * its address to DefHookProc. A program that drops it breaks every
 * hook below it in the chain and not only its own.
 */
DWORD W16SetWindowsHook(int id, DWORD proc)
{
    return hook_set(id, proc);
}

BOOL W16UnhookWindowsHook(int id, DWORD proc)
{
    return hook_unset(id, proc);
}

/*
 * **THE LAST ARGUMENT IS A POINTER TO THE VARIABLE, NOT THE VALUE.**
 * `lphook` is a far pointer to the program's own HHOOK, which holds
 * what SetWindowsHook returned - so this reads through it to find the
 * next procedure in the chain. Reading it as the procedure itself would
 * call whatever is at the address of the variable, which is data.
 */
LONG W16DefHookProc(int code, WORD wp, LONG lp, DWORD lphook)
{
    const DWORD *next = (const DWORD *)w16_ptr(lphook);

    if (!next) {
        kprintf("usr: DefHookProc with no chain pointer\n");
        return 0;
    }
    return hook_def(code, wp, lp, *next);
}

/* ---- what Control Panel goes looking for, milestone 16.19 ----------- */

/*
 * **THERE ARE NO INSTALLABLE DRIVERS HERE, AND THAT IS THE ANSWER.**
 *
 * `GetNextDriver` walks the list of drivers USER loaded from SYSTEM.INI
 * - a mouse driver, a keyboard driver, a sound driver, a printer driver -
 * and `GetDriverModuleHandle` turns one into a module handle. Control
 * Panel walks that list to find the applets that belong to hardware.
 *
 * This kernel's devices are its own: ps2.c IS the mouse and the
 * keyboard, ac97.c IS the sound card, and none of them is an NE module
 * with an entry point. So the list is empty, and zero - "no more
 * drivers" - is the true answer rather than a convenient one. A program
 * enumerating it gets nothing and carries on, which is what it does on
 * a machine with no installable drivers loaded.
 */
WORD W16GetNextDriver(WORD prev, DWORD flags)
{
    static int told;

    (void)prev; (void)flags;

    if (!told) {
        told = 1;
        kprintf("usr: GetNextDriver - this system's devices are not "
                "installable drivers, so the list is empty\n");
    }
    return 0;
}

WORD W16GetDriverModuleHandle(WORD driver)
{
    (void)driver;
    return 0;
}

/*
 * Where a window is, and whether it is an icon - in one structure,
 * because a program that saves its position between runs has to save
 * the RESTORED rectangle rather than the icon's. That distinction is
 * why the call exists and why GetWindowRect is not enough.
 *
 * WINDOWPLACEMENT is 22 bytes: length, flags, showCmd, then three
 * POINT/RECT fields. The minimised and maximised positions are answered
 * as the restored one, because nothing here remembers a separate
 * minimised position - `set_iconic` puts an icon where the window was
 * and Program Manager arranges it afterwards.
 */
BOOL W16GetWindowPlacement(WORD hwnd, DWORD lpwp)
{
    uint8_t *p = (uint8_t *)w16_ptr(lpwp);
    struct window *w = win_get((HWND)hwnd);
    RECT r;

    if (!p || !w) return 0;

    /*
     * **rcNormalPosition IS WHERE THE WINDOW IS WHEN IT IS NEITHER, IN ITS
     * PARENT'S CLIENT COORDINATES** - the terms SetWindowPlacement and
     * MoveWindow take it back in. This answered `restore`, which is only
     * kept while a window is minimised or maximised, and in SCREEN terms:
     * so the real WINFILE.EXE read its directory window at (10,20) of its
     * workspace and saved it as (114,163), and every session moved it
     * down and right by where the workspace is. Found in 20's leftovers
     * by seeding its WINFILE.INI and reading what it wrote back.
     */
    r = (IsIconic((HWND)hwnd) || IsZoomed((HWND)hwnd)) ? w->restore : w->rect;
    if ((w->style & WS_CHILD) && w->parent) {
        struct window *pw = win_get(w->parent);

        if (pw) {
            r.left   = (int16_t)(r.left   - pw->client.left);
            r.right  = (int16_t)(r.right  - pw->client.left);
            r.top    = (int16_t)(r.top    - pw->client.top);
            r.bottom = (int16_t)(r.bottom - pw->client.top);
        }
    }

    /* length(2) flags(2) showCmd(2) ptMin(4) ptMax(4) rcNormal(8) */
    cs_w(p, 0, 22);
    cs_w(p, 2, 0);
    cs_w(p, 4, (WORD)(IsIconic((HWND)hwnd) ? SW_SHOWMINIMIZED
                      : IsZoomed((HWND)hwnd) ? SW_SHOWMAXIMIZED
                                             : SW_SHOWNORMAL));
    cs_w(p, 6,  (WORD)r.left);
    cs_w(p, 8,  (WORD)r.top);
    cs_w(p, 10, (WORD)r.left);
    cs_w(p, 12, (WORD)r.top);
    cs_w(p, 14, (WORD)r.left);
    cs_w(p, 16, (WORD)r.top);
    cs_w(p, 18, (WORD)r.right);
    cs_w(p, 20, (WORD)r.bottom);
    return 1;
}

/*
 * **SystemParametersInfo IS A SECOND DOOR ONTO NUMBERS THIS KERNEL
 * ALREADY HAS**, which is the whole of what makes it tractable and the
 * whole of what makes it dangerous. Thirty-odd settings behind one call,
 * and the ones a 1993 program actually asks for are the icon grid, the
 * icon title font, the double-click time, the mouse button swap and the
 * desktop's working area - every one of which is a value this project
 * measured, or stores, or draws with somewhere else.
 *
 * So the rule is 16.6's, which `GetSystemMetrics` has followed since it
 * was written: **answer from the one place that already holds the
 * value, never from a second copy.** A table here repeating 75 and 72
 * and 500 would be two sources for one measurement, and the copy that is
 * not drawn with is the copy that drifts.
 *
 * Measured before any of it was written: **four of the twenty-four
 * import this** - CONTROL, MPLAYER, PROGMAN and WINTUTOR - and the three
 * that run here ask for SPI_GETICONTITLELOGFONT, SPI_GETBORDER and
 * SPI_SETBORDER. PROGMAN has seven call sites and does not run.
 *
 * Anything else is refused BY NUMBER rather than silently, because a
 * program that asked for a setting and got a stale buffer full of
 * whatever was there lays itself out against it.
 */
#define SPI_GETBEEP                1
#define SPI_SETBEEP                2
#define SPI_GETBORDER              5
#define SPI_SETBORDER              6
#define SPI_ICONHORIZONTALSPACING 13
#define SPI_ICONVERTICALSPACING   24
#define SPI_GETICONTITLELOGFONT   31
#define SPI_SETDOUBLECLICKTIME    32
#define SPI_SETMOUSEBUTTONSWAP    33
#define SPI_GETWORKAREA           48

/*
 * **THE BORDER WIDTH LIVES IN WIN.INI, WHICH IS WHERE 3.x KEPT IT**, and
 * `mkdisk.sh` has written `[windows] BorderWidth=3` since the volumes
 * were first generated - so this is 16.46's `sShortDate` finding again:
 * the value is already in a file this project writes, and answering from
 * anywhere else would be two answers to one question.
 *
 * **AND THE FRAME THIS KERNEL DRAWS DOES NOT FOLLOW IT**, which is a
 * stated deviation rather than an oversight. "Fidelity: measured"
 * settles the sizing border at four pixels - one black, two face, one
 * black - against a capture, and the relation between that count and
 * this setting's number is not documented in anything on hand. So the
 * setting is reported and stored faithfully and the chrome stays
 * measured, on the terms 16.25 set for `SetStretchBltMode`: remembered,
 * and honestly not honoured.
 */
#define BORDER_DEFAULT 3

BOOL W16SystemParametersInfo(WORD action, WORD param, DWORD lp, WORD ini)
{
    uint8_t *p = (uint8_t *)w16_ptr(lp);

    (void)ini;

    switch (action) {
    case SPI_GETWORKAREA:
        /* The screen minus anything the shell has reserved, and nothing
           here reserves any - which is true AND what 3.11 answered,
           there being no taskbar. */
        if (!p) break;
        cs_w(p, 0, 0);
        cs_w(p, 2, 0);
        cs_w(p, 4, (WORD)wm_metric(SM_CXSCREEN));
        cs_w(p, 6, (WORD)wm_metric(SM_CYSCREEN));
        return 1;

    case SPI_GETBORDER:
        if (!p) break;
        cs_w(p, 0, (WORD)profile_get_int(w16_win_ini(), "windows",
                                         "BorderWidth", BORDER_DEFAULT));
        return 1;

    case SPI_SETBORDER: {
        char v[8];
        int n = 0, i;
        WORD t = param;

        if (param < 1 || param > 50) break;
        do { v[n++] = (char)('0' + t % 10); t /= 10; } while (t);
        for (i = 0; i < n / 2; i++) {
            char c = v[i]; v[i] = v[n - 1 - i]; v[n - 1 - i] = c;
        }
        v[n] = 0;
        profile_write(w16_win_ini(), "windows", "BorderWidth", v);
        kprintf("usr: SPI_SETBORDER %u stored - the frame this kernel "
                "draws is the measured four pixels and does not follow "
                "it\n", (uint32_t)param);
        return 1;
    }

    /*
     * **THE ICON GRID IS THE ONE icon.h MEASURED**, 75 across and 72
     * down out of the 640x480 capture - so this is the same number the
     * shell lays its program items out on rather than a copy of it.
     *
     * The call is a GET when it is given somewhere to put the answer and
     * a SET otherwise, which is this entry point's own oddity rather
     * than a reading: `uParam` carries the new value and `lpvParam`
     * receives the old. A SET is refused, because the grid is measured
     * and a program must not be able to un-measure it.
     */
    case SPI_ICONHORIZONTALSPACING:
        if (!p) break;
        cs_w(p, 0, ICON_CELL_CX);
        return 1;

    case SPI_ICONVERTICALSPACING:
        if (!p) break;
        cs_w(p, 0, ICON_CELL_CY);
        return 1;

    /*
     * **ONE FONT, SO ONE ANSWER**, and every field of it comes from
     * `font.c` rather than from a table here. `lfHeight` is the cell the
     * icon captions are drawn in, which is the same cell everything else
     * uses - "Fidelity: still unverified" has the 8x13 cell as the one
     * thing about the font that is not measured, and a second copy of
     * 13 here would be a second thing to correct when it is.
     */
    case SPI_GETICONTITLELOGFONT: {
        LOGFONT16 lf;
        int i;

        if (!p) break;
        for (i = 0; i < (int)sizeof lf; i++) ((uint8_t *)&lf)[i] = 0;
        lf.lfHeight          = (int16_t)font_height();
        lf.lfWidth           = (int16_t)font_avg_width();
        lf.lfWeight          = 400;             /* FW_NORMAL */
        lf.lfPitchAndFamily  = FF_SWISS;
        for (i = 0; i < (int)sizeof FONT_FACE_NAME - 1; i++)
            lf.lfFaceName[i] = FONT_FACE_NAME[i];
        for (i = 0; i < (int)sizeof lf; i++)
            p[i] = ((uint8_t *)&lf)[i];
        return 1;
    }

    /* Both of these already have ONE home apiece, and this is a second
       door onto them rather than a second copy: `SetDoubleClickTime` is
       what `msgq.c`'s own hit test reads, and `SwapMouseButton` is what
       `ps2.c` reads on every packet. */
    case SPI_SETDOUBLECLICKTIME:
        SetDoubleClickTime(param);
        return 1;

    case SPI_SETMOUSEBUTTONSWAP:
        SwapMouseButton((BOOL)param);
        return 1;

    /* `[windows] Beep`, which is where 3.x kept it and where
       `mkdisk.sh` already writes one. */
    case SPI_GETBEEP: {
        char v[8];

        if (!p) break;
        profile_get(w16_win_ini(), "windows", "Beep", "yes",
                    v, (int)sizeof v);
        cs_w(p, 0, (WORD)(v[0] == 'y' || v[0] == 'Y'));
        return 1;
    }

    case SPI_SETBEEP:
        profile_write(w16_win_ini(), "windows", "Beep",
                      param ? "yes" : "no");
        return 1;

    default:
        break;
    }

    kprintf("usr: SystemParametersInfo(%u) - not here, the caller will "
            "do without\n", (unsigned)action);
    return 0;
}

/* ---- properties, the list, and MDI: milestone 16.21 ---------------- */

/*
 * **A PROPERTY NAME MAY BE AN ATOM**, which is the one thing about these
 * three that a signature does not show: a far pointer whose segment is
 * zero is a global atom rather than a string, exactly as CreateWindow's
 * class name may be. There are no global atoms here, so it is refused by
 * name rather than dereferenced - reading offset 0x1234 of segment 0 is
 * how a plausible wrong answer is produced.
 */
/*
 * **AND THERE HAVE BEEN GLOBAL ATOMS SINCE 16.25**, which the paragraph
 * above was written before. A property named by atom is named by that
 * atom's string - so SetProp(h, MAKEINTATOM(GlobalAddAtom("x"))) and
 * SetProp(h, "x") are the same property, as they were in Windows - and
 * an integer atom, below 0xC000, by its "#n" form. Office 4.2's
 * MSSETUP.DLL keeps its dialog state in properties named this way, and
 * every one of them was refused.
 */
static const char *prop_name(DWORD lpname, const char *who)
{
    static char buf[4][64];
    static int next;
    const char *s;

    if ((lpname >> 16) == 0) {
        WORD a = (WORD)(lpname & 0xFFFF);
        char *b = buf[next++ & 3];

        if (a >= 0xC000) {
            if (!atom_name(1, a, b, (int)sizeof(buf[0]))) {
                kprintf("usr: %s with atom %u, which is not a global atom\n",
                        who, (uint32_t)a);
                return NULL;
            }
        } else {
            int i = 0, k = 0;
            char d[6];
            WORD v = a;

            do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
            b[i++] = '#';
            while (k) b[i++] = d[--k];
            b[i] = 0;
        }
        return b;
    }
    s = (const char *)w16_ptr(lpname);
    if (!s) kprintf("usr: %s with an unreachable name\n", who);
    return s;
}

BOOL W16SetProp(WORD hwnd, DWORD lpname, WORD value)
{
    const char *name = prop_name(lpname, "SetProp");

    return name ? SetProp((HWND)hwnd, name, (HANDLE16)value) : 0;
}

WORD W16GetProp(WORD hwnd, DWORD lpname)
{
    const char *name = prop_name(lpname, "GetProp");

    return name ? GetProp((HWND)hwnd, name) : 0;
}

WORD W16RemoveProp(WORD hwnd, DWORD lpname)
{
    const char *name = prop_name(lpname, "RemoveProp");

    return name ? RemoveProp((HWND)hwnd, name) : 0;
}

/*
 * **TranslateMDISysAccel TAKES THE MSG A PROGRAM IS HOLDING**, not a
 * copy: it is called between GetMessage and TranslateMessage on the
 * caller's own MSG, so the far pointer is into the program's stack.
 * Eighteen bytes, and MSG is declared packed here precisely so that this
 * is a cast and not a conversion - 16.1's work, and the third thing to
 * take one in rather than hand one out.
 */
BOOL W16TranslateMDISysAccel(WORD client, DWORD lpmsg)
{
    const MSG *m = (const MSG *)w16_ptr(lpmsg);

    if (!m) return 0;
    return mdi_sys_accel((HWND)client, m);
}

int W16DlgDirList(WORD dlg, DWORD lpspec, int idList, int idPath, WORD ftype)
{
    char *spec = (char *)w16_ptr(lpspec);

    if (!spec) return 0;
    return DlgDirList((HWND)dlg, spec, idList, idPath, (UINT)ftype);
}

BOOL W16DlgDirSelect(WORD dlg, DWORD lpout, int idList)
{
    char *out = (char *)w16_ptr(lpout);

    if (!out) return 0;
    return DlgDirSelect((HWND)dlg, out, idList);
}

/* ---- milestone 16.22 ------------------------------------------------ */

void W16InvalidateRgn(WORD hwnd, WORD hrgn, BOOL erase)
{
    InvalidateRgn((HWND)hwnd, (HRGN)hrgn, erase);
}

void W16GetCursorPos(DWORD lppt)
{
    POINT *pt = (POINT *)w16_ptr(lppt);

    if (pt) GetCursorPos(pt);
}

void W16SetSysColors(int n, DWORD lpidx, DWORD lpval)
{
    SetSysColors(n, (const int *)w16_ptr(lpidx),
                 (const COLORREF *)w16_ptr(lpval));
}

BOOL W16UnregisterClass(DWORD lpname, WORD inst)
{
    const char *name = (const char *)w16_ptr(lpname);

    return name ? UnregisterClass(name, (HINSTANCE)inst) : 0;
}

/* ------------------------------------------------------------------ */
/* ENUMERATING WINDOWS, milestone 16.24                               */
/* ------------------------------------------------------------------ */

/*
 * **THE CALLBACK RUNS ON THE CALLER'S STACK, WITH THE CALLER'S DS**,
 * which is the rule 16.19 had to learn for a hook filter and 16.24 met
 * again twice in one milestone - once here and once for a library's
 * LibMain. An enumeration procedure is ordinary compiled code and its
 * first statement is usually a write to a static; called on the
 * kernel's scratch stack with a null DS it faults inside the program at
 * an address with nothing to do with enumerating anything.
 */
struct enum16 {
    DWORD proc;
    int   stopped;
};

static int enum16_one(HWND hwnd, LPARAM lp, void *ctx)
{
    struct enum16 *e = (struct enum16 *)ctx;
    struct win16_ctx c;
    WORD args[3];

    if (!win16_context(&c)) return 0;

    args[0] = (WORD)hwnd;
    /* A DWORD is pushed HIGH WORD FIRST so that its low half lands at
       the lower address - the packing win16_wndproc uses for an LPARAM,
       and the one LineDDA was written backwards in 16.15. */
    args[1] = (WORD)(((DWORD)lp >> 16) & 0xFFFF);
    args[2] = (WORD)((DWORD)lp & 0xFFFF);

    if ((WORD)win16_call_on(e->proc, c.ss, c.sp, c.ds, args, 3)) return 1;

    e->stopped = 1;
    return 0;
}

BOOL W16EnumWindows(DWORD proc, LONG lp)
{
    struct enum16 e;

    if (!proc) return 0;
    e.proc = proc;
    e.stopped = 0;
    win_enum(0, enum16_one, (LPARAM)lp, &e);

    /*
     * **TRUE MEANS THE WALK FINISHED, NOT THAT ANYTHING WAS FOUND.** A
     * program searching for one window answers FALSE from its callback
     * to stop, so a caller reading this as "found it" has the sense
     * exactly inverted - which is why the two are different values here
     * rather than one.
     */
    return e.stopped ? 0 : 1;
}

BOOL W16EnumChildWindows(WORD parent, DWORD proc, LONG lp)
{
    struct enum16 e;

    if (!proc) return 0;
    e.proc = proc;
    e.stopped = 0;
    win_enum((HWND)parent, enum16_one, (LPARAM)lp, &e);
    return e.stopped ? 0 : 1;
}

int W16GetClassName(WORD hwnd, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf) return 0;
    return GetClassName((HWND)hwnd, buf, max);
}

/* ------------------------------------------------------------------ */
/* Milestone 16.25: the tail WINHELP was waiting on                    */
/* ------------------------------------------------------------------ */

/*
 * **AnsiUpperBuff COUNTS RATHER THAN TERMINATES**, which is the whole
 * difference from AnsiUpper: a buffer with an embedded NUL in it is
 * uppercased right through, because the length is what bounds it. A
 * count of ZERO means 65536, which is the one thing about the call
 * nobody guesses and which a 1993 program relied on to mean "the whole
 * of this segment".
 */
UINT W16AnsiUpperBuff(DWORD lpsz, UINT n)
{
    char *s = (char *)w16_ptr(lpsz);
    UINT i, count = n ? n : 65536u;

    if (!s) return 0;
    for (i = 0; i < count; i++)
        if (s[i] >= 'a' && s[i] <= 'z') s[i] = (char)(s[i] - 'a' + 'A');
    return n;
}

/*
 * The message filter, which is the one hook the desktop installs - ten
 * of the thirteen call sites in the distribution, as 16.19 measured. A
 * program calls this from a modal loop OF ITS OWN, which is why the
 * entry point exists at all: the system calls the chain from its own
 * loops, and a program that writes one has to do it by hand.
 */
BOOL W16CallMsgFilter(DWORD lpmsg, int code)
{
    if (!hook_any(WH_MSGFILTER)) return 0;
    return hook_call(WH_MSGFILTER, code, 0, (LONG)lpmsg) ? 1 : 0;
}

/*
 * **CallWindowProc IS HOW SUBCLASSING WORKS**, and the procedure it is
 * handed is 16-bit code at a far address - which is the only kind a
 * 1993 program can hold, because that is what GetWindowLong(GWL_WNDPROC)
 * gave it and what it saved before putting its own in.
 *
 * A native window procedure cannot be one of these, because a 64-bit
 * function pointer does not fit in a LONG - so what a program gets back
 * from GetWindowLong is the marker `WNDPROC_NATIVE`, and what it has to
 * reach through it is **the CLASS's own procedure**.
 */
LONG W16CallWindowProc(DWORD proc, WORD hwnd, WORD msg, WORD wp, LONG lp)
{
    struct win16_ctx c;
    WORD args[5];

    if (!proc) return 0;

    /*
     * **THE MARKER MEANS THE CLASS'S OWN PROCEDURE**, and it has to be
     * checked here or a program that subclasses one of this kernel's own
     * controls hands the value straight back and 0xFFFF:0000 is entered
     * as a far address. That is a bogus selector loaded by an IRETQ,
     * which is a fault at ring 0 rather than in the program - the worst
     * place for a program's mistake to land.
     *
     * **IT MEANT DefWindowProc UNTIL 16.49, AND THAT WAS WRONG FOR
     * EVERY CLASS USER OWNS.** EDIT, BUTTON, LISTBOX, COMBOBOX and
     * STATIC each have a procedure of their own, and a program that
     * subclassed one and passed a message back - which is the only
     * reason to subclass anything - sent it to DefWindowProc instead,
     * so the control never saw it. CARDFILE subclasses its card's edit
     * and passes every key through, which is why not one keystroke had
     * ever reached a card.
     *
     * DefWindowProc is still the answer when the class has no procedure
     * of its own, which is what a window with no class at all is.
     */
    if (WNDPROC_IS_NATIVE(proc)) {
        WNDPROC p = win_native_proc(proc, (HWND)hwnd);

        if (p) return p((HWND)hwnd, msg, wp, lp);
        return DefWindowProc((HWND)hwnd, msg, wp, lp);
    }

    if (!win16_context(&c)) return DefWindowProc((HWND)hwnd, msg, wp, lp);

    args[0] = (WORD)hwnd;
    args[1] = (WORD)msg;
    args[2] = (WORD)wp;
    /* A DWORD is pushed HIGH WORD FIRST, which is the packing
       win16_wndproc uses and the one LineDDA had backwards in 16.15. */
    args[3] = (WORD)(((DWORD)lp >> 16) & 0xFFFF);
    args[4] = (WORD)((DWORD)lp & 0xFFFF);
    return (LONG)win16_call_on(proc, c.ss, c.sp, c.ds, args, 5);
}

/*
 * **TWO EXTENDED STYLES ARE HONOURED**, each by the field that already
 * holds it: WS_EX_ACCEPTFILES, which 16.17 made a field on the window,
 * and WS_EX_TOPMOST, which is what HWND_TOPMOST already sets. The second
 * was read and set aside until Excel 5's Quick Preview: it creates its
 * full-screen window topmost and then hides Excel, and with the style
 * ignored the activation that moved to Program Manager raised Program
 * Manager over the whole tutorial.
 */
#define WS_EX_TOPMOST_ 0x00000008ul

WORD W16CreateWindowEx(DWORD exstyle, DWORD cls, DWORD title, DWORD style,
                       int x, int y, int w, int h,
                       WORD parent, WORD menu, WORD inst, DWORD param)
{
    WORD hwnd = W16CreateWindow(cls, title, style, x, y, w, h,
                                parent, menu, inst, param);

    if (hwnd) {
        struct window *w = win_get((HWND)hwnd);

        if (w) w->exstyle = exstyle;
    }
    if (hwnd && (exstyle & WS_EX_ACCEPTFILES)) {
        struct window *w = win_get((HWND)hwnd);

        if (w) w->accept_files = 1;
    }
    if (hwnd && (exstyle & WS_EX_TOPMOST_) && !(style & WS_CHILD))
        win_set_topmost((HWND)hwnd, 1);
    return hwnd;
}

/*
 * The menu bar redrawn after a program has changed it. It is a
 * NON-CLIENT repaint, which is what makes it a call of its own rather
 * than an InvalidateRect: the bar is not in the client area, so
 * invalidating the client would never reach it.
 */
BOOL W16DrawMenuBar(WORD hwnd)
{
    if (!win_get((HWND)hwnd)) return 0;
    SendMessage((HWND)hwnd, WM_NCPAINT, 0, 0);
    return 1;
}

/*
 * **ONE TASK RUNS AT A TIME, SO EVERY WINDOW WITH A 16-BIT PROCEDURE IS
 * THE TASK'S.** That is the same set `win_task_ended` destroys, and the
 * same sentence 16.4 wrote about it - which 16.18 had to correct, because
 * a modeless dialog's window procedure is OURS and only its dialog
 * procedure belongs to the task.
 *
 * The correction does not bite here, and it is worth saying why: an
 * enumeration that misses a dialog window shows a program one window
 * fewer, where destroying one too few left a dead procedure to be
 * called four programs later.
 */
static int enumtask_one(HWND hwnd, LPARAM lp, void *ctx)
{
    struct window *w = win_get(hwnd);

    if (!w || !w->proc16) return 1;          /* not the task's */
    return enum16_one(hwnd, lp, ctx);
}

BOOL W16EnumTaskWindows(WORD task, DWORD proc, LONG lp)
{
    struct enum16 e;

    (void)task;
    if (!proc) return 0;
    e.proc = proc;
    e.stopped = 0;
    win_enum(0, enumtask_one, (LPARAM)lp, &e);
    return e.stopped ? 0 : 1;
}

/*
 * **A LOGICAL PALETTE IS USER'S RATHER THAN GDI'S**, which reads like a
 * filing mistake and is not: realizing one changed the SCREEN, so it
 * belonged to the module that owned the screen. Both are one line onto
 * the GDI object; see gdiobj.c for why neither moves a pixel here.
 */
WORD W16SelectPalette(WORD hdc, WORD pal, WORD background)
{
    return (WORD)SelectPalette((HDC)hdc, (HPALETTE)pal, background ? 1 : 0);
}

UINT W16RealizePalette(WORD hdc)
{
    return RealizePalette((HDC)hdc);
}

/*
 * **THE ICON HANDLER IS AN OLE-ERA THING AND THERE IS NONE.** A
 * container asked USER for a procedure that would draw an icon out of a
 * global block it had been handed; zero is what a system with no such
 * handler answered, and the caller draws the icon itself.
 */
DWORD W16LoadIconHandler(WORD hres, WORD newicon)
{
    (void)hres; (void)newicon;
    return 0;
}

/*
 * **THERE IS ONE MESSAGE QUEUE AND IT IS NOT PER TASK**, which "A
 * program somebody started" settled in 16.7: DispatchMessage routes by
 * window handle, so the running program's loop pumps everybody's. A
 * program asking for a bigger queue is asking for something it already
 * has, so the true answer is that it got it.
 */
BOOL W16SetMessageQueue(int size)
{
    (void)size;
    return 1;
}

/* GetNextWindow and GetTopWindow are GetWindow spelled two other ways,
   and 16.21 already answered the hard part: the order among siblings is
   the Z ORDER rather than the creation order. */
WORD W16GetNextWindow(WORD hwnd, WORD cmd)
{
    return (WORD)GetWindow((HWND)hwnd, cmd);
}

WORD W16GetTopWindow(WORD hwnd)
{
    return (WORD)GetWindow((HWND)hwnd, GW_CHILD);
}

/*
 * **GrayString WITH NO CALLBACK DRAWS THE STRING ITSELF**, which is the
 * form every one of the four applications that want it uses: a NULL
 * output function means "you draw it", and what makes it grey is the
 * colour rather than a pattern brushed over it.
 *
 * 3.x really did brush a 50% pattern over the text, which is why the
 * call takes a brush at all. Here it is drawn in COLOR_GRAYTEXT, which
 * is what `control.c` already does for a disabled control and what
 * CLAUDE.md records as 3.x's own look - the embossed grey with a white
 * shadow under it is 95. A callback is logged rather than performed,
 * because drawing into a bitmap the program fills and then greying it
 * is a piece of work nothing here has asked for.
 */
BOOL W16GrayString(WORD hdc, WORD hbr, DWORD outproc, DWORD data,
                   int len, int x, int y, int w, int h)
{
    const char *s;
    COLORREF prev;

    (void)hbr; (void)w; (void)h;

    if (outproc) {
        static int told;

        if (!told) {
            told = 1;
            kprintf("usr: GrayString with an output function, drawing the "
                    "string instead\n");
        }
    }

    s = (const char *)w16_ptr(data);
    if (!s) return 0;
    if (len <= 0) { int n; for (n = 0; s[n]; n++) ; len = n; }

    prev = SetTextColor((HDC)hdc, wm_syscolor(COLOR_GRAYTEXT));
    TextOut((HDC)hdc, x, y, s, len);
    SetTextColor((HDC)hdc, prev);
    return 1;
}

/*
 * The atoms, which are two tables and one implementation - see atom.c.
 * The GLOBAL half is USER's and the local half is KERNEL's, which is
 * not an accident of filing either: a global atom outlives the task
 * that made it, and USER is what outlived a task in 1993.
 */
WORD W16GlobalAddAtom(DWORD lpstr)
{
    const char *s = (const char *)w16_ptr(lpstr);

    if (!s) return 0;
    return atom_add(1, s);
}

WORD W16GlobalFindAtom(DWORD lpstr)
{
    const char *s = (const char *)w16_ptr(lpstr);

    if (!s) return 0;
    return atom_find(1, s);
}

WORD W16GlobalDeleteAtom(WORD a)
{
    return atom_delete(1, a);
}

UINT W16GlobalGetAtomName(WORD a, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf) return 0;
    return atom_name(1, a, buf, max);
}

/*
 * **A CLASS CAN HAVE EXTRA BYTES TOO**, and they are the class's rather
 * than the window's: every window of the class shares them, which is
 * what a program uses to keep one brush or one cached handle for all of
 * them. The negative indices name the class's own fields, exactly as
 * the negative window-word indices do in 16.5.
 */
WORD W16GetClassWord(WORD hwnd, int index)
{
    return win_class_word((HWND)hwnd, index);
}

WORD W16SetClassWord(WORD hwnd, int index, WORD value)
{
    return win_set_class_word((HWND)hwnd, index, value);
}

LONG W16GetClassLong(WORD hwnd, int index)
{
    return ((LONG)win_class_word((HWND)hwnd, index + 2) << 16)
           | (WORD)win_class_word((HWND)hwnd, index);
}

/*
 * **SetSysModalWindow IS A PROMISE NOBODY CAN KEEP HERE AND IT DOES NOT
 * MATTER.** A system-modal window took every input message in the
 * machine, which is what a fatal error box needed; this kernel runs one
 * Win16 task at a time and a modal dialog already owns the loop, so the
 * effect is present without the mechanism. What the call has to do is
 * hand back the previous one, which a program puts back.
 */
static HWND g_sysmodal;

WORD W16SetSysModalWindow(WORD hwnd)
{
    HWND prev = g_sysmodal;

    g_sysmodal = (HWND)hwnd;
    return (WORD)prev;
}

WORD W16GetSysModalWindow(void)
{
    return (WORD)g_sysmodal;
}

/* ---- the menu questions, milestone 16.25 --------------------------- */

BOOL W16ModifyMenu(WORD menu, WORD item, WORD flags, WORD id, DWORD lptext)
{
    const char *text = menu_arg(flags, lptext);

    return ModifyMenu((HMENU)menu, item, flags, id, text);
}

int W16GetMenuString(WORD menu, WORD item, DWORD lpbuf, int max, WORD flags)
{
    char *buf = (char *)w16_ptr(lpbuf);

    return GetMenuString((HMENU)menu, item, buf, max, flags);
}

/*
 * The last argument is a rectangle the mouse may stay inside without
 * dismissing the menu, and it is ignored here for the reason the
 * documentation gives for ignoring it: it was "reserved" in 3.0 and
 * every caller passes NULL.
 */
BOOL W16TrackPopupMenu(WORD menu, WORD flags, int x, int y, int reserved,
                       WORD owner, DWORD lprect)
{
    (void)lprect;
    return TrackPopupMenu((HMENU)menu, flags, x, y, reserved,
                          (HWND)owner, NULL);
}

BOOL W16ShowScrollBar(WORD hwnd, int bar, BOOL show)
{
    return ShowScrollBar((HWND)hwnd, bar, show);
}

/*
 * **IsCharAlpha ASKS THE CODE PAGE, AND THERE IS ONE CHARACTER SET
 * HERE.** The system font covers printable ASCII and nothing else, so
 * the accented letters an ANSI code page would call alphabetic are
 * characters this kernel cannot draw - which `OemToAnsi` already said
 * in 16.15 and which this is the same statement of.
 */
BOOL W16IsCharAlpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

BOOL W16IsCharAlphaNumeric(char c)
{
    return W16IsCharAlpha(c) || (c >= '0' && c <= '9');
}

/* ------------------------------------------------------------------ */
/* The COMM API.                                                       */
/*                                                                     */
/* Milestone 16.26. Sixteen are one contiguous run of ordinals,        */
/* USER.200 to USER.215, and EnableCommNotification is USER.245 - the  */
/* serial port went into USER as a unit rather than growing a call at  */
/* a time. The work is in comm.c and uart.c; what is here is the one   */
/* thing that cannot be there, which is turning a far pointer into a   */
/* pointer this kernel can follow.                                     */
/*                                                                     */
/* A DCB and a COMSTAT are declared in comm.h field for field as the   */
/* vendor's header compiles them - twenty-five bytes and five - so a   */
/* 1993 program's structure IS ours and there is nothing to copy in    */
/* and out. That is milestone 5's decision paying off for the fifth    */
/* structure, after RECT, PAINTSTRUCT, MSG and TEXTMETRIC.             */
/* ------------------------------------------------------------------ */

int W16OpenComm(DWORD lpszDevice, WORD cbInQueue, WORD cbOutQueue)
{
    const char *name = (const char *)w16_ptr(lpszDevice);

    if (!name) return IE_BADID;
    return comm_open(name, cbInQueue, cbOutQueue);
}

int W16CloseComm(int id)
{
    return comm_close(id);
}

int W16ReadComm(int id, DWORD lpvBuf, int cbRead)
{
    void *p = w16_ptr(lpvBuf);

    if (!p) return IE_DEFAULT;
    return comm_read(id, p, cbRead);
}

int W16WriteComm(int id, DWORD lpvBuf, int cbWrite)
{
    const void *p = (const void *)w16_ptr(lpvBuf);

    if (!p) return IE_DEFAULT;
    return comm_write(id, p, cbWrite);
}

int W16GetCommState(int id, DWORD lpdcb)
{
    DCB16 *d = (DCB16 *)w16_ptr(lpdcb);

    if (!d) return IE_DEFAULT;
    return comm_get_state(id, d);
}

/*
 * **THE ONE CALL IN THE SET THAT TAKES NO DEVICE ID.** It is in the
 * DCB's own `Id` field, so this thunk has ONE argument where its
 * neighbours have two - and a spec line written from the pattern
 * rather than from the header would clean two bytes too many off the
 * caller's stack.
 */
int W16SetCommState(DWORD lpdcb)
{
    const DCB16 *d = (const DCB16 *)w16_ptr(lpdcb);

    if (!d) return IE_DEFAULT;
    return comm_set_state(d);
}

int W16GetCommError(int id, DWORD lpStat)
{
    COMSTAT16 *s = (COMSTAT16 *)w16_ptr(lpStat);

    /* The pointer is optional: a program that only wants the error word
       may pass NULL, and three of the six that use this API do. */
    return comm_get_error(id, s);
}

int W16FlushComm(int id, int fnQueue)
{
    return comm_flush(id, fnQueue);
}

int W16SetCommBreak(int id)
{
    return comm_set_break(id);
}

int W16ClearCommBreak(int id)
{
    return comm_clear_break(id);
}

/* A char argument is pushed as a word by PASCAL, which is why the spec
   line says `w` and the C parameter is a WORD narrowed here. */
int W16TransmitCommChar(int id, WORD ch)
{
    return comm_transmit_char(id, (char)ch);
}

int W16UngetCommChar(int id, WORD ch)
{
    return comm_unget_char(id, (char)ch);
}

int W16BuildCommDCB(DWORD lpszDef, DWORD lpdcb)
{
    const char *def = (const char *)w16_ptr(lpszDef);
    DCB16 *d = (DCB16 *)w16_ptr(lpdcb);

    if (!def || !d) return IE_DEFAULT;
    return comm_build_dcb(def, d);
}

LONG W16EscapeCommFunction(int id, int fn)
{
    return comm_escape(id, fn);
}

WORD W16GetCommEventMask(int id, int fnEvtClear)
{
    return comm_get_event_mask(id, fnEvtClear);
}

/*
 * Answers a FAR POINTER to the event word, which is the only entry
 * point in the API that hands 16-bit code an address of ours. The
 * block behind it is a real Win16 global allocation made when the port
 * was opened - see comm.c, where its LAYOUT turns out to matter
 * because TERMINAL.EXE reads a byte 0x23 past the word it was
 * promised.
 */
DWORD W16SetCommEventMask(int id, WORD fuEvtMask)
{
    WORD sel = 0, off = 0;

    if (comm_set_event_mask(id, fuEvtMask, &sel, &off) < 0) return 0;
    return ((DWORD)sel << 16) | off;
}

BOOL W16EnableCommNotification(int id, WORD hwnd, int cbWriteNotify,
                               int cbOutQueue)
{
    return (BOOL)comm_enable_notify(id, hwnd, cbWriteNotify, cbOutQueue);
}

/* ------------------------------------------------------------------ */
/* The network, which is a non-goal and is refused rather than absent.  */
/*                                                                     */
/* WNetGetCaps is the single most-wanted entry point this kernel does   */
/* not answer - four of the twenty-four import it - and the twenty-     */
/* eight WNet calls together are the largest block left in USER. They   */
/* are also, all of them, WfW 3.11's own network redirector: shared     */
/* drives, shared printers and the print queues behind them, which      */
/* CLAUDE.md has listed as a non-goal since the first page.             */
/*                                                                     */
/* **SO THE BIGGEST THING LEFT IN USER COSTS REFUSALS RATHER THAN       */
/* WORK**, and that is the width-versus-depth distinction arriving      */
/* from the direction that flatters rather than the one that misleads.  */
/*                                                                     */
/* The refusal is the documented one: WN_NOT_SUPPORTED, which is what   */
/* a 1993 machine with no network installed answered. A program asks    */
/* WNetGetCaps first precisely so that it can grey its network menu,    */
/* so answering honestly is the path every one of them already has.     */
/* ------------------------------------------------------------------ */

#define WN_SUCCESS        0x0000
#define WN_NOT_SUPPORTED  0x0001
#define WN_NET_ERROR      0x0002
#define WN_NOT_CONNECTED  0x0030

WORD W16WNetGetCaps(WORD index)
{
    /*
     * Index 0 asks which of the other indices are answerable, and a
     * ZERO there says "none of them" - which is the whole of what a
     * machine with no network has to say, and is why this one call
     * satisfies four applications on its own.
     */
    (void)index;
    return 0;
}


/* ---- what Paintbrush asks USER, milestone 16.33 -------------------- */

/*
 * **ClipCursor CONFINES THE POINTER TO A RECTANGLE**, which is what a
 * program doing a drag needs so that the drag cannot be lost off the
 * edge of the window it belongs to - PBRUSH.EXE calls it from three
 * different segments, once per tool that drags.
 *
 * NULL releases it, and that is the case worth being careful about: a
 * program that confines the pointer and then ends without releasing it
 * would trap the pointer for the rest of the life of the machine, so
 * `win_task_ended` releases it too.
 */
void W16ClipCursor(DWORD lprc)
{
    const RECT *r = (const RECT *)w16_ptr(lprc);

    ps2_clip_cursor(r);
}

void W16GetClipCursor(DWORD lprc)
{
    RECT *r = (RECT *)w16_ptr(lprc);

    if (r) ps2_get_clip_cursor(r);
}

/*
 * **GetMessageExtraInfo ANSWERS ZERO, AND ZERO IS THE TRUE ANSWER.** It
 * reports device-specific information a driver attached to the message
 * just retrieved - a pen's pressure, a digitiser's proximity - and this
 * machine's input comes from an 8042 keyboard and a PS/2 mouse, neither
 * of which has any. A program reads it to decide whether the input came
 * from something other than a mouse; here it never did.
 */
LONG W16GetMessageExtraInfo(void)
{
    return 0;
}

/*
 * **ScrollDC's SEVENTH ARGUMENT IS THE ONE A CALLER CANNOT DO WITHOUT**,
 * so it is the one worth being careful about: a program that scrolls has
 * to know what to repaint, and `lprcUpdate` is how it finds out. WRITE
 * passes NULL for the update REGION and a stack rectangle for the box,
 * which is the ordinary shape - a region is only wanted by something
 * that means to paint the L exactly.
 *
 * RECT is declared field for field as the SDK declares it, which is
 * milestone 5's decision and is why the three rectangles are a pointer
 * conversion and nothing else.
 */
int W16ScrollDC(WORD hdc, int dx, int dy, DWORD lpscroll, DWORD lpclip,
                WORD hrgn, DWORD lpupdate)
{
    const RECT *scroll = lpscroll ? (const RECT *)w16_ptr(lpscroll) : NULL;
    const RECT *clip   = lpclip   ? (const RECT *)w16_ptr(lpclip)   : NULL;
    RECT *update       = lpupdate ? (RECT *)w16_ptr(lpupdate)       : NULL;

    return ScrollDC((HDC)hdc, dx, dy, scroll, clip, (HRGN)hrgn, update);
}

/* ------------------------------------------------------------------ */
/* Milestone 17.9: what ClipBook Viewer and its libraries asked for    */
/* ------------------------------------------------------------------ */

WORD W16SetClipboardViewer(WORD hwnd)
{
    return (WORD)SetClipboardViewer((HWND)hwnd);
}

WORD W16GetClipboardViewer(void)
{
    return (WORD)GetClipboardViewer();
}

BOOL W16ChangeClipboardChain(WORD remove, WORD next)
{
    return ChangeClipboardChain((HWND)remove, (HWND)next);
}

/*
 * **SetWindowPlacement IS GetWindowPlacement READ BACK**, and the
 * rectangle that matters is rcNormal: where the window goes when it is
 * neither minimised nor maximised, in the coordinates its own MoveWindow
 * takes. The show command is then applied as ShowWindow applies it, so
 * a program restoring a maximised window from its INI file is told
 * about the size twice in the order Windows told it.
 */
BOOL W16SetWindowPlacement(WORD hwnd, DWORD lpwp)
{
    const uint8_t *p = (const uint8_t *)w16_ptr(lpwp);
    struct window *w = win_get((HWND)hwnd);
    int l, t, r, b, show;

    if (!p || !w) return 0;
    show = (int)(int16_t)rd16at(p, 4);
    l = (int16_t)rd16at(p, 14);
    t = (int16_t)rd16at(p, 16);
    r = (int16_t)rd16at(p, 18);
    b = (int16_t)rd16at(p, 20);
    /* A window that is minimised or maximised keeps the rectangle for
       when it is restored, in screen terms, rather than moving now. */
    if (r > l && b > t && (IsIconic((HWND)hwnd) || IsZoomed((HWND)hwnd))) {
        struct window *pw = ((w->style & WS_CHILD) && w->parent)
                            ? win_get(w->parent) : NULL;
        int ox = pw ? pw->client.left : 0, oy = pw ? pw->client.top : 0;

        w->restore.left   = (int16_t)(l + ox);
        w->restore.top    = (int16_t)(t + oy);
        w->restore.right  = (int16_t)(r + ox);
        w->restore.bottom = (int16_t)(b + oy);
    } else if (r > l && b > t) {
        MoveWindow((HWND)hwnd, l, t, r - l, b - t, TRUE);
    }
    ShowWindow((HWND)hwnd, show);
    return 1;
}

/*
 * **ChildWindowFromPoint COUNTS HIDDEN AND DISABLED CHILDREN**, which is
 * the whole difference from WindowFromPoint: it is a question about
 * where the children ARE, asked by a program laying something out. The
 * point is in the parent's client terms, and a point in the parent but
 * on no child answers the parent; one outside it answers nothing. The
 * frontmost child wins.
 */
WORD W16ChildWindowFromPoint(WORD parent, DWORD packed)
{
    struct window *p = win_get((HWND)parent), *best = 0;
    HWND kids[MAX_WINDOWS];
    int n, i, x, y;

    if (!p) return 0;
    x = p->client.left + (int16_t)(packed & 0xFFFF);
    y = p->client.top  + (int16_t)((packed >> 16) & 0xFFFF);
    if (x < p->rect.left || x >= p->rect.right
        || y < p->rect.top || y >= p->rect.bottom) return 0;

    n = win_children((HWND)parent, kids, MAX_WINDOWS);
    for (i = 0; i < n; i++) {
        struct window *c = win_get(kids[i]);

        if (!c || x < c->rect.left || x >= c->rect.right
            || y < c->rect.top || y >= c->rect.bottom) continue;
        if (!best || c->z > best->z) best = c;
    }
    return best ? (WORD)best->handle : parent;
}

/*
 * **SubtractRect ANSWERS A RECTANGLE OR NOTHING**, so it removes the
 * second only where what is left is still one: the second has to span
 * the first completely along one axis and cover one end along the other.
 * Anywhere else the first comes back unchanged, which is the documented
 * answer rather than a shortcut - the true difference is not a RECT.
 */
BOOL W16SubtractRect(DWORD lpdst, DWORD lpa, DWORD lpb)
{
    RECT *d = (RECT *)w16_ptr(lpdst);
    const RECT *a = (const RECT *)w16_ptr(lpa);
    const RECT *b = (const RECT *)w16_ptr(lpb);
    RECT r;

    if (!d || !a || !b) return 0;
    r = *a;
    if (b->top <= r.top && b->bottom >= r.bottom) {
        if (b->left <= r.left && b->right > r.left && b->right < r.right)
            r.left = b->right;
        else if (b->right >= r.right && b->left > r.left
                 && b->left < r.right)
            r.right = b->left;
        else if (b->left <= r.left && b->right >= r.right)
            r.right = r.left;
    } else if (b->left <= r.left && b->right >= r.right) {
        if (b->top <= r.top && b->bottom > r.top && b->bottom < r.bottom)
            r.top = b->bottom;
        else if (b->bottom >= r.bottom && b->top > r.top
                 && b->top < r.bottom)
            r.bottom = b->top;
    }
    if (r.right <= r.left || r.bottom <= r.top) {
        d->left = d->top = d->right = d->bottom = 0;
        return 0;
    }
    *d = r;
    return 1;
}

/*
 * **GetClassInfo IS HOW A LIBRARY ASKS WHETHER IT HAS ALREADY REGISTERED
 * ITS CLASSES**, which is COMMCTRL's use of it: every program that loads
 * the library calls its initialiser, and the second must not register
 * twice. The name may be an atom, a far pointer whose selector is zero.
 * A class of ours answers its procedure as the marker GetWindowLong
 * gives, which CallWindowProc understands.
 */
BOOL W16GetClassInfo(WORD hinst, DWORD lpname, DWORD lpwc)
{
    uint8_t *wc = (uint8_t *)w16_ptr(lpwc);
    struct win_class_info ci;
    const char *name = 0;
    int atom = 0;

    (void)hinst;
    if (!wc) return 0;
    if ((lpname >> 16) == 0) atom = (int)(lpname & 0xFFFF);
    else if (!(name = (const char *)w16_ptr(lpname))) return 0;
    if (!win_class_query(name, atom, &ci)) return 0;

    cs_w(wc, WC_STYLE,      (WORD)ci.style);
    cs_w(wc, WC_WNDPROC,    (WORD)(ci.proc16 & 0xFFFF));
    cs_w(wc, WC_WNDPROC + 2, (WORD)(ci.proc16 >> 16));
    cs_w(wc, WC_CLSEXTRA,   (WORD)ci.cls_extra);
    cs_w(wc, WC_WNDEXTRA,   (WORD)ci.wnd_extra);
    cs_w(wc, WC_HINSTANCE,  ci.module);
    cs_w(wc, WC_HICON,      (WORD)ci.icon);
    cs_w(wc, WC_HCURSOR,    (WORD)ci.cursor);
    cs_w(wc, WC_BACKGROUND, (WORD)ci.background);
    cs_w(wc, WC_MENUNAME,   (WORD)(ci.menu16 & 0xFFFF));
    cs_w(wc, WC_MENUNAME + 2, (WORD)(ci.menu16 >> 16));
    cs_w(wc, WC_CLASSNAME,  (WORD)(lpname & 0xFFFF));
    cs_w(wc, WC_CLASSNAME + 2, (WORD)(lpname >> 16));
    return 1;
}

/*
 * **A WINDOW'S TASK IS ITS INSTANCE'S**, derived the way GetCurrentTask
 * derives the running one - so a program comparing the two to ask "is
 * that window mine" gets yes for its own and no for the shell's, whose
 * windows have no instance and so no task.
 */
/*
 * **GetParent, AS A 1993 PROGRAM READS IT: A CHILD'S PARENT AND A
 * POPUP'S OWNER.** 3.1's USER answered the owner for a popup, and a
 * dialog finds the window it belongs to that way: Acrobat 2.0's installer
 * asks GetParent of its own dialog, reads a window long of the answer and
 * copies a string out of it - and on a nought it copied from a null
 * pointer and reported the installation complete having installed
 * nothing. Native code keeps GetParent's narrower meaning, which its
 * callers were written against.
 *
 * **AND NOUGHT FOR AN OVERLAPPED WINDOW, OWNED OR NOT**, December 2026,
 * which is the rule Win32 kept for compatibility. A Visual Basic 3 form
 * is overlapped and owned by the runtime's hidden window, and VB places a
 * form by converting through GetParent's client area - so answered its
 * owner, every form landed offset by where that hidden window was.
 */
WORD W16GetParent(WORD hwnd)
{
    struct window *w = win_get(hwnd);

    if (!w) return 0;
    if (w->style & WS_CHILD) return (WORD)w->parent;
    return (WORD)((w->style & WS_POPUP) ? w->owner : 0);
}

WORD W16GetWindowTask(WORD hwnd)
{
    struct window *w = win_get((HWND)hwnd);

    if (!w || !w->instance) return 0;
    return w16_task_of(w->instance);
}

WORD W16SetParent(WORD hwnd, WORD parent)
{
    return (WORD)win_set_parent((HWND)hwnd, (HWND)parent);
}

/* ---- what Office 4.2's setup asks USER ------------------------------- */

/* The shape on the screen now, which a program saves before it puts up
   an hourglass and gives back after. */
WORD W16GetCursor(void)
{
    return (WORD)cursor_get();
}

/*
 * Takes the window's invalid area out of the DC's clip, so that what is
 * drawn now does not paint over what the next WM_PAINT will. Both are in
 * the window's client coordinates, which is what a DC from GetDC means.
 */
int W16ExcludeUpdateRgn(WORD hdc, WORD hwnd)
{
    RECT u;

    if (!GetUpdateRect((HWND)hwnd, &u, FALSE))
        return 2;                       /* SIMPLEREGION: the clip as it was */
    return ExcludeClipRect((HDC)hdc, u.left, u.top, u.right, u.bottom);
}

/*
 * **ExitWindowsExec LEAVES WINDOWS, RUNS A DOS PROGRAM AND COMES BACK**,
 * which is how a 1993 installer replaced a file Windows itself held
 * open. There is no DOS underneath this to leave to, so it is refused,
 * which is the answer the API gives when an application would not let
 * Windows close.
 */

/*
 * The three network calls Office's setup imports. WNetGetCaps has said
 * since 16.26 that this machine has no network services, so each answers
 * WN_NOT_SUPPORTED, which is what a program that skipped asking would
 * have been told by Windows with no network installed.
 */
#define WN_NOT_SUPPORTED 0x0001

WORD W16WNetGetConnection(DWORD local, DWORD remote, DWORD len)
{
    (void)local; (void)remote; (void)len;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetAddConnection(DWORD net, DWORD password, DWORD local)
{
    (void)net; (void)password; (void)local;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetCancelConnection(DWORD name, BOOL force)
{
    (void)name; (void)force;
    return WN_NOT_SUPPORTED;
}

/*
 * **AND THE EIGHT MORE THE REAL FILE MANAGER IMPORTS**, run here as a
 * reference instrument. Signatures are the 3.1 network driver interface's;
 * every one is a refusal on the terms above, and WNetErrorText says it has
 * no text, which is FALSE.
 */
BOOL W16WNetErrorText(WORD err, DWORD buf, WORD len)
{
    (void)err; (void)buf; (void)len;
    return 0;
}

WORD W16WNetBrowseDialog(WORD hwnd, WORD type, DWORD path)
{
    (void)hwnd; (void)type; (void)path;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetRestoreConnection(WORD hwnd, DWORD dev)
{
    (void)hwnd; (void)dev;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetDisconnectDialog(WORD hwnd, WORD type)
{
    (void)hwnd; (void)type;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetPropertyDialog(WORD hwnd, WORD button, WORD sel, DWORD name,
                           WORD type)
{
    (void)hwnd; (void)button; (void)sel; (void)name; (void)type;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetGetDirectoryType(DWORD name, DWORD type)
{
    (void)name; (void)type;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetDirectoryNotify(WORD hwnd, DWORD dir, WORD op)
{
    (void)hwnd; (void)dir; (void)op;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetGetPropertyText(WORD button, WORD sel, DWORD name, DWORD text,
                            WORD len, WORD type)
{
    (void)button; (void)sel; (void)name; (void)text; (void)len; (void)type;
    return WN_NOT_SUPPORTED;
}

/* An installable driver: none is installed, so nothing opens. */
WORD W16OpenDriver(DWORD name, DWORD section, LONG lp)
{
    (void)name; (void)section; (void)lp;
    return 0;
}

LONG W16CloseDriver(WORD drv, LONG lp1, LONG lp2)
{
    (void)drv; (void)lp1; (void)lp2;
    return 0;
}

/*
 * DragObject is 3.0's drag loop, which the real File Manager runs to drag
 * a file; answered nought, which is the drop that landed nowhere. Ours
 * does not drag through it.
 */
DWORD W16DragObject(WORD parent, WORD from, WORD fmt, DWORD data, WORD cur)
{
    (void)parent; (void)from; (void)fmt; (void)data; (void)cur;
    return 0;
}

/*
 * **AND THE TWELVE NETWORK QUEUE CALLS THE REAL PRINT MANAGER IMPORTS**,
 * run here as a reference instrument the way WINFILE.EXE was in 20. The
 * signatures are the 3.1 network driver interface's, and the argument
 * sizes were checked against PRINTMAN.EXE's own call sites. A network
 * queue is a WfW redirector's, so every one is WN_NOT_SUPPORTED.
 */
WORD W16WNetOpenJob(DWORD queue, DWORD title, WORD copies, DWORD pfh)
{
    (void)queue; (void)title; (void)copies; (void)pfh;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetCloseJob(WORD fh, DWORD pjob, DWORD queue)
{
    (void)fh; (void)pjob; (void)queue;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetHoldJob(DWORD queue, WORD job)
{
    (void)queue; (void)job;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetReleaseJob(DWORD queue, WORD job)
{
    (void)queue; (void)job;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetCancelJob(DWORD queue, WORD job)
{
    (void)queue; (void)job;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetWatchQueue(WORD hwnd, DWORD local, DWORD user, WORD n)
{
    (void)hwnd; (void)local; (void)user; (void)n;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetUnwatchQueue(DWORD queue)
{
    (void)queue;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetLockQueueData(DWORD queue, DWORD user, DWORD pq)
{
    (void)queue; (void)user; (void)pq;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetUnlockQueueData(DWORD queue)
{
    (void)queue;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetGetUser(DWORD user, DWORD pcb)
{
    (void)user; (void)pcb;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetGetError(DWORD perr)
{
    (void)perr;
    return WN_NOT_SUPPORTED;
}

WORD W16WNetGetErrorText(WORD err, DWORD buf, DWORD pcb)
{
    (void)err; (void)buf; (void)pcb;
    return WN_NOT_SUPPORTED;
}

/* AnsiUpperBuff's other half; PowerPoint's setup billboard wants it. */
UINT W16AnsiLowerBuff(DWORD lpsz, UINT n)
{
    char *s = (char *)w16_ptr(lpsz);
    UINT i, count = n ? n : 65536u;

    if (!s) return 0;
    for (i = 0; i < count; i++)
        if (s[i] >= 'A' && s[i] <= 'Z') s[i] = (char)(s[i] - 'A' + 'a');
    return n;
}

/* ---- the 3.1 hook forms, for Office 4.2's ODBCINST.DLL -------------- */

DWORD W16SetWindowsHookEx(int id, DWORD proc, WORD inst, WORD task)
{
    (void)inst; (void)task;
    return hook_set_ex(id, proc);
}

BOOL W16UnhookWindowsHookEx(DWORD hhook)
{
    return hook_unset_ex(hhook);
}

LONG W16CallNextHookEx(DWORD hhook, int code, WORD wp, LONG lp)
{
    return hook_next_ex(hhook, code, wp, lp);
}

/*
 * **EndMenu, AND THE TWO THAT PIN A BLOCK**, for the Visual Basic 3
 * runtime, December 2026: three of the four entry points VBRUN300.DLL
 * wanted that this kernel did not answer. EndMenu closes whatever menu
 * is being tracked, which is what menu_cancel already is.
 */
void W16EndMenu(void)
{
    menu_cancel();
}
