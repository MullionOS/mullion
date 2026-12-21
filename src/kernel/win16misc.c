/*
 * win16misc.c - the KERNEL and USER entry points Office 4.2 asked for.
 *
 * Word 6, and the OLE 2 libraries it loads (COMPOBJ, STORAGE, OLE2),
 * import a set of 3.1 calls nothing on the shipped 3.11 desktop needed:
 * the IsBad*Ptr family, hmemcpy and the huge file calls, a few questions
 * about tasks, and WaitMessage and GetQueueStatus. They are measured -
 * `neimports.py` over the installed binaries named every one - and most
 * are a few lines over what this kernel already does, which is why they
 * share a file rather than each getting one.
 *
 * **THE IsBad*Ptr FAMILY ASKS THE DESCRIPTOR, NOT THE MEMORY.** 3.1
 * answered from the selector's type and limit; it did not touch the
 * bytes, and neither does this. TRUE means BAD, which is the opposite
 * sense from almost everything else in the API.
 */

#include "task.h"
#include "types.h"
#include "seg.h"
#include "ldt.h"
#include "idt.h"
#include "win16.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "dosfs.h"
#include "winexec.h"
#include "thread.h"
#include "user.h"
#include "clipboard.h"
#include "gdi.h"
#include "gdiobj.h"
#include "icon.h"
#include "serial.h"
#include "dialog.h"
#include "region.h"
#include "dib.h"
#include "timer.h"
#include "prdc.h"

extern WORD W16ScaleViewportExtEx(WORD hdc, int xn, int xd, int yn, int yd, DWORD lp);
extern WORD W16ScaleWindowExtEx(WORD hdc, int xn, int xd, int yn, int yd, DWORD lp);
extern WORD W16OffsetWindowOrgEx(WORD hdc, int dx, int dy, DWORD lp);
void mm_timer_deliver(void);

/* ---- pointers ------------------------------------------------------ */

/*
 * One far pointer, `len` bytes from it, inside its own selector. A huge
 * range is several of these, a tile at a time - __AHINCR is 8 here, as
 * win16kernel.c exports it.
 */
#define AHINCR 8u

static int range_ok(uint16_t sel, uint16_t off, uint32_t len,
                    int write, int code)
{
    uint32_t lim;

    if (!ldt_valid(sel)) return 0;
    if (code && !ldt_is_code(sel)) return 0;
    if (write && ldt_is_code(sel)) return 0;   /* code is never writable */
    if (!len) return 1;
    lim = ldt_limit(sel);
    return (uint32_t)off + len - 1 <= lim;
}

static int huge_ok(DWORD lp, uint32_t len, int write)
{
    uint16_t sel = (uint16_t)(lp >> 16), off = (uint16_t)lp;

    if (!lp) return 0;
    do {
        uint32_t here = 0x10000u - off;

        if (here > len) here = len;
        if (!range_ok(sel, off, here ? here : 0, write, 0)) return 0;
        len -= here;
        sel = (uint16_t)(sel + AHINCR);
        off = 0;
    } while (len);
    return 1;
}

BOOL W16IsBadReadPtr(DWORD lp, WORD cb)
{
    if (!lp) return TRUE;
    return !range_ok((uint16_t)(lp >> 16), (uint16_t)lp, cb, 0, 0);
}

BOOL W16IsBadWritePtr(DWORD lp, WORD cb)
{
    if (!lp) return TRUE;
    return !range_ok((uint16_t)(lp >> 16), (uint16_t)lp, cb, 1, 0);
}

BOOL W16IsBadCodePtr(DWORD lp)
{
    if (!lp) return TRUE;
    return !range_ok((uint16_t)(lp >> 16), (uint16_t)lp, 1, 0, 1);
}

BOOL W16IsBadHugeReadPtr(DWORD lp, DWORD cb)  { return !huge_ok(lp, cb, 0); }
BOOL W16IsBadHugeWritePtr(DWORD lp, DWORD cb) { return !huge_ok(lp, cb, 1); }

/* A string is readable up to its NUL or `max` bytes, whichever is first -
   so this is the one member of the family that does read the bytes. */
BOOL W16IsBadStringPtr(DWORD lp, WORD max)
{
    uint16_t sel = (uint16_t)(lp >> 16), off = (uint16_t)lp;
    const char *s;
    uint32_t lim, i;

    if (!lp || !ldt_valid(sel)) return TRUE;
    lim = ldt_limit(sel);
    if (off > lim) return TRUE;
    s = (const char *)w16_ptr(lp);
    if (!s) return TRUE;
    for (i = 0; i < max; i++) {
        if ((uint32_t)off + i > lim) return TRUE;
        if (!s[i]) return FALSE;
    }
    return FALSE;
}

/* ---- huge memory and files ----------------------------------------- */

/*
 * **A HUGE POINTER CROSSES A TILE BY ADDING __AHINCR TO THE SELECTOR**,
 * so a copy is taken in pieces that end at whichever of the two pointers
 * reaches a 64K boundary first. A piece whose pointer does not resolve
 * ends the copy, said once - writing on through it would be the wild
 * write a selector exists to prevent.
 */
static void huge_step(DWORD *lp, uint32_t n)
{
    uint32_t off = (*lp & 0xFFFF) + n;
    uint16_t sel = (uint16_t)(*lp >> 16);

    sel = (uint16_t)(sel + (off >> 16) * AHINCR);
    *lp = ((DWORD)sel << 16) | (off & 0xFFFF);
}

void W16hmemcpy(DWORD dst, DWORD src, LONG n)
{
    uint32_t left = n > 0 ? (uint32_t)n : 0;

    while (left) {
        uint32_t a = 0x10000u - (dst & 0xFFFF);
        uint32_t b = 0x10000u - (src & 0xFFFF);
        uint32_t k = left;
        uint8_t *d = (uint8_t *)w16_ptr(dst);
        const uint8_t *s = (const uint8_t *)w16_ptr(src);
        uint32_t i;

        if (k > a) k = a;
        if (k > b) k = b;
        if (!d || !s) {
            kprintf("w16: hmemcpy stopped at an unreachable pointer, "
                    "%u bytes short\n", left);
            return;
        }
        if (d < s || d >= s + k)
            for (i = 0; i < k; i++) d[i] = s[i];
        else
            for (i = k; i-- > 0; ) d[i] = s[i];
        left -= k;
        huge_step(&dst, k);
        huge_step(&src, k);
    }
}

/* _hread and _hwrite are _lread and _lwrite with a long count and a huge
   buffer: a piece per tile, and the total of what moved. */
static LONG huge_io(WORD h, DWORD buf, LONG n, int write)
{
    uint32_t left = n > 0 ? (uint32_t)n : 0;
    LONG done = 0;

    while (left) {
        uint32_t k = 0x10000u - (buf & 0xFFFF);
        void *p = w16_ptr(buf);
        int got;

        if (k > left) k = left;
        if (!p) return done ? done : -1;
        got = write ? dos_write(h, p, k) : dos_read(h, p, k);
        if (got < 0) return done ? done : -1;
        done += got;
        if ((uint32_t)got < k) break;
        left -= k;
        huge_step(&buf, k);
    }
    return done;
}

LONG W16_hread(WORD h, DWORD buf, LONG n)  { return huge_io(h, buf, n, 0); }
LONG W16_hwrite(WORD h, DWORD buf, LONG n) { return huge_io(h, buf, n, 1); }

/* ---- tasks --------------------------------------------------------- */

/*
 * A task handle here is derived from its instance - TASK_HANDLE0 plus
 * the selector's index, see W16GetCurrentTask - so the question "is this
 * a task" is whether the instance behind it names a module that is
 * running.
 */
BOOL W16IsTask(WORD task)
{
    WORD inst;

    inst = w16_instance_of_task(task);
    if (!inst) return FALSE;
    return ldt_valid(inst) && w16_module_path(inst) ? TRUE : FALSE;
}

/* Another task gets a turn, if one has anything to do - the handle is
   a preference 3.1 honoured and this does not need to. */
void W16DirectedYield(WORD task)
{
    (void)task;
    ctx_yield();
}

/*
 * NetBIOSCall is INT 5Ch for a protected-mode caller, and there is no
 * NetBIOS here - WfW's network is a non-goal. With nothing installed a
 * real-mode INT 5Ch reached an IRET and returned with every register as
 * it was and the NCB untouched, which is what COMPOBJ falls back from
 * when it asks an adapter for a node number to build a GUID out of. So
 * this changes nothing either.
 */
void Win16NetBIOSCall(struct regs *r)
{
    static int said;

    (void)r;
    if (!said++) kprintf("w16: NetBIOSCall - there is no NetBIOS here\n");
}

/*
 * LoadModule is WinExec with the command line in a parameter block:
 * an environment segment, then a far pointer to a DOS command tail - a
 * length byte and the text.
 */
WORD W16LoadModule(DWORD lpname, DWORD lpparams)
{
    const char *name = (const char *)w16_ptr(lpname);
    const uint8_t *pb = (const uint8_t *)w16_ptr(lpparams);
    char cmd[260];
    int n = 0, i;

    if (!name) return 2;
    while (name[n] && n < (int)sizeof(cmd) - 2) { cmd[n] = name[n]; n++; }
    if (pb) {
        DWORD tail = (DWORD)pb[2] | ((DWORD)pb[3] << 8)
                   | ((DWORD)pb[4] << 16) | ((DWORD)pb[5] << 24);
        const uint8_t *t = (const uint8_t *)w16_ptr(tail);

        if (t && t[0]) {
            cmd[n++] = ' ';
            for (i = 0; i < t[0] && n < (int)sizeof(cmd) - 1; i++)
                cmd[n++] = (char)t[1 + i];
        }
    }
    cmd[n] = 0;
    kprintf("w16: LoadModule(\"%s\")\n", cmd);
    return (WORD)WinExec(cmd, 1);
}

/* ---- the queue ----------------------------------------------------- */

/*
 * WaitMessage is GetMessage without taking the message: it returns when
 * there is something to take. It gives the processor away in the same
 * place GetMessage does, which is the one yield point 3.x had.
 */
void W16WaitMessage(void)
{
    MSG m;

    while (!PeekMessage(&m, 0, 0, 0, PM_NOREMOVE))
        ctx_idle();
}

/*
 * GetQueueStatus answers which kinds of message are waiting, in the
 * high word, and which arrived since it was last asked, in the low. A
 * look at the head of the queue says the first of those; this kernel
 * keeps no "since last asked", so the low word repeats the high one,
 * which errs towards a program checking its queue once more than it
 * needed to.
 */
#define QS_KEY          0x0001
#define QS_MOUSEMOVE    0x0002
#define QS_MOUSEBUTTON  0x0004
#define QS_POSTMESSAGE  0x0008
#define QS_TIMER        0x0010
#define QS_PAINT        0x0020

DWORD W16GetQueueStatus(WORD flags)
{
    MSG m;
    WORD qs = 0;

    if (PeekMessage(&m, 0, 0, 0, PM_NOREMOVE)) {
        UINT w = m.message;

        if (w >= 0x0100 && w <= 0x0108)      qs = QS_KEY;
        else if (w == 0x0200)                qs = QS_MOUSEMOVE;
        else if (w >= 0x0201 && w <= 0x0209) qs = QS_MOUSEBUTTON;
        else if (w == 0x0113)                qs = QS_TIMER;
        else if (w == 0x000F)                qs = QS_PAINT;
        else                                 qs = QS_POSTMESSAGE;
    }
    qs &= flags;
    return ((DWORD)qs << 16) | qs;
}

/*
 * GetFreeSystemResources is a PERCENTAGE of the 64K heaps USER and GDI
 * kept their objects in - the number 3.1's About boxes showed. Those
 * heaps are tables of fixed size here and not one of them is the 64K it
 * measured, so the answer is a constant, and a generous one: a program
 * asks so as to refuse to open another window below some threshold.
 */
WORD W16GetFreeSystemResources(WORD which)
{
    (void)which;
    return 90;
}

/* Every SendMessage here is answered before it returns, so there is
   never a sender waiting to be released early. */
void W16ReplyMessage(LONG result)
{
    (void)result;
}

/* ---- Word 6's own ------------------------------------------------- */

/*
 * The rest of what WINWORD.EXE imports directly, once its libraries
 * loaded: thirty-eight entry points, and as with the rest of this file
 * almost every one is a line over something this kernel already does.
 */

extern BOOL W16InvalidateRect(WORD hwnd, DWORD lprc, WORD erase);
extern void W16InvalidateRgn(WORD hwnd, WORD hrgn, BOOL erase);
extern BOOL W16ValidateRect(WORD hwnd, DWORD lprc);
extern BOOL W16ClientToScreen(WORD hwnd, DWORD lppt);
extern BOOL W16ScreenToClient(WORD hwnd, DWORD lppt);
extern BOOL W16SetWindowPos(WORD hwnd, WORD after, int x, int y,
                            int cx, int cy, WORD flags);
extern int  W16ScrollWindow(WORD hwnd, int dx, int dy, DWORD lprc,
                            DWORD lpclip);
extern BOOL W16GetUpdateRect(WORD hwnd, DWORD lprc, BOOL erase);
extern BOOL W16DestroyIcon(HICON icon);
extern void W16FreeLibrary(WORD lib);
extern WORD w16_task_of(WORD instance);

/*
 * **A DEFERRED WINDOW POSITION IS APPLIED AT ONCE.** 3.1 collected the
 * moves and made them together at EndDeferWindowPos, so that a dialog
 * rearranging its controls repainted once. The difference is how many
 * repaints, not where anything ends up, and this kernel's repaints
 * collapse anyway - milestone 5 marks a window dirty rather than queuing
 * a paint. The handle is a token nothing reads.
 */
#define HDWP_TOKEN 0x0DF7

WORD W16BeginDeferWindowPos(int n)
{
    (void)n;
    return HDWP_TOKEN;
}

WORD W16DeferWindowPos(WORD hdwp, WORD hwnd, WORD after, int x, int y,
                       int cx, int cy, WORD flags)
{
    if (!hdwp) return 0;
    W16SetWindowPos(hwnd, after, x, y, cx, cy, flags);
    return hdwp;
}

BOOL W16EndDeferWindowPos(WORD hdwp)
{
    return hdwp ? TRUE : FALSE;
}

/* Program Manager arranges its own icons - see progman.c's Arrange
   Icons - and an application's iconic children are laid out where they
   were put. The answer is the height of a row, which is none. */
WORD W16ArrangeIconicWindows(WORD hwnd)
{
    (void)hwnd;
    return 0;
}

/* Points from one window's client area to another's; zero is the screen
   at either end. */
void W16MapWindowPoints(WORD from, WORD to, DWORD lppt, WORD n)
{
    WORD i;

    for (i = 0; i < n; i++) {
        DWORD p = lppt + (DWORD)i * 4;

        if (from) W16ClientToScreen(from, p);
        if (to)   W16ScreenToClient(to, p);
    }
}

/* The update area as a region - a rectangle, because that is what this
   kernel keeps; see "Still missing in USER" for why it is one. */
int W16GetUpdateRgn(WORD hwnd, WORD hrgn, BOOL erase)
{
    RECT r;

    if (!GetUpdateRect((HWND)hwnd, &r, erase)) {
        SetRectRgn((HRGN)hrgn, 0, 0, 0, 0);
        return 1;                       /* NULLREGION */
    }
    SetRectRgn((HRGN)hrgn, r.left, r.top, r.right, r.bottom);
    return 2;                           /* SIMPLEREGION */
}

/* RedrawWindow is InvalidateRect, ValidateRect and UpdateWindow behind
   one call and a word of flags. */
#define RDW_INVALIDATE  0x0001
#define RDW_ERASE       0x0004
#define RDW_VALIDATE    0x0008
#define RDW_UPDATENOW   0x0100
#define RDW_ERASENOW    0x0200

BOOL W16RedrawWindow(WORD hwnd, DWORD lprc, WORD hrgn, WORD flags)
{
    if (flags & RDW_INVALIDATE) {
        if (hrgn) W16InvalidateRgn(hwnd, hrgn, (flags & RDW_ERASE) != 0);
        else      W16InvalidateRect(hwnd, lprc, (flags & RDW_ERASE) != 0);
    }
    if (flags & RDW_VALIDATE) W16ValidateRect(hwnd, lprc);
    if (flags & (RDW_UPDATENOW | RDW_ERASENOW)) UpdateWindow((HWND)hwnd);
    return TRUE;
}

BOOL W16OpenIcon(WORD hwnd)
{
    ShowWindow((HWND)hwnd, SW_RESTORE);
    return TRUE;
}

/* CLOSEWINDOW MINIMISES; it does not close. The name is 1985's, from
   when an iconic window was a "closed" one, and DestroyWindow is what
   closes. */
void W16CloseWindow(WORD hwnd)
{
    ShowWindow((HWND)hwnd, SW_MINIMIZE);
}

/* Whether a key or a button is waiting, which a long operation polls to
   know when to stop and let the user in. */
BOOL W16GetInputState(void)
{
    return (W16GetQueueStatus(QS_KEY | QS_MOUSEBUTTON) >> 16) ? TRUE : FALSE;
}

/* Windows-1252 rather than ASCII, because a character here is what a
   Win16 string holds: the Latin-1 letters are cased too. */
BOOL W16IsCharUpper(WORD ch)
{
    uint8_t c = (uint8_t)ch;

    return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7);
}

BOOL W16IsCharLower(WORD ch)
{
    uint8_t c = (uint8_t)ch;

    return (c >= 'a' && c <= 'z') || (c >= 0xDF && c != 0xF7);
}

/* An owned popup is hidden with its owner by the window manager already;
   this is the program asking for it explicitly, and changes nothing. */
void W16ShowOwnedPopups(WORD hwnd, BOOL show)
{
    (void)hwnd; (void)show;
}

/* When the message last taken from the queue was posted, which is
   GetMessagePos's question asked of the clock. */
LONG W16GetMessageTime(void)
{
    return (LONG)msgq_last_time();
}

/* A cursor is an icon object here - see icon.c - so it goes the same way. */
BOOL W16DestroyCursor(WORD hcur)
{
    return W16DestroyIcon((HICON)hcur);
}

/*
 * The check mark's cell. Chosen rather than measured, on the terms
 * "Fidelity: still unverified" records for the check mark itself: the
 * glyph is drawn here in the system font's 13-pixel cell.
 */
DWORD W16GetMenuCheckMarkDimensions(void)
{
    return ((DWORD)13 << 16) | 13;
}

/* A program's own check-mark bitmaps are accepted and not drawn: the
   painter draws the one tick, and says so here once. */
BOOL W16SetMenuItemBitmaps(WORD hmenu, WORD pos, WORD flags,
                           WORD unchecked, WORD checked)
{
    static int said;

    (void)hmenu; (void)pos; (void)flags; (void)unchecked; (void)checked;
    if (!said++)
        kprintf("usr: SetMenuItemBitmaps - a program's own check marks "
                "are not drawn\n");
    return TRUE;
}

/* WfW's redirector is a non-goal; these are its two dialogs, and the
   answer is the one the other WNet calls give. */
WORD W16WNetConnectDialog(WORD hwnd, WORD type)
{
    (void)hwnd; (void)type;
    return 1;                           /* WN_NOT_SUPPORTED */
}

WORD W16WNetConnectionDialog(WORD hwnd, WORD type)
{
    (void)hwnd; (void)type;
    return 1;
}

/*
 * ScrollWindowEx is ScrollWindow that hands back what it uncovered. This
 * kernel's ScrollWindow invalidates the uncovered strip itself, which is
 * SW_INVALIDATE; the strip is then the update rectangle, which is what
 * goes back through both of the optional outputs.
 */
int W16ScrollWindowEx(WORD hwnd, int dx, int dy, DWORD lprc, DWORD lpclip,
                      WORD hrgn, DWORD lpupdate, WORD flags)
{
    (void)flags;
    W16ScrollWindow(hwnd, dx, dy, lprc, lpclip);
    if (lpupdate) W16GetUpdateRect(hwnd, lpupdate, FALSE);
    if (hrgn) W16GetUpdateRgn(hwnd, hrgn, FALSE);
    return 2;                           /* SIMPLEREGION */
}

/* ---- KERNEL, the last of them -------------------------------------- */

/* There is no limit on file handles to raise here beyond the table's
   own, so a program asking for more is told it has them. */
WORD W16SetHandleCount(WORD n)
{
    return n;
}

BOOL W16FreeModule(WORD module)
{
    W16FreeLibrary(module);
    return TRUE;
}

/* A code segment's handle IS its selector here - segments never move,
   see "Movable entries, and segments that never move". */
WORD W16GetCodeHandle(DWORD lpfn)
{
    return (WORD)(lpfn >> 16);
}

/* ---- TOOLHELP ------------------------------------------------------ */

WORD W16GetModuleHandle(DWORD lpname);
WORD W16GetModuleUsage(WORD module);
int  W16GetModuleFileName(WORD inst, DWORD lpbuf, int max);

/*
 * ModuleFindName fills a MODULEENTRY - a DWORD size the caller sets, a
 * ten-byte name, hModule, wcUsage, a 256-byte path and wNext: 276 bytes,
 * the vendor's toolhelp.h measured - for a module that is there, which
 * is GetModuleHandle's question asked through a debugger's library.
 * Acrobat 2.0's Setup asks it before it starts.
 */
WORD W16ModuleFindName(DWORD lpme, DWORD lpname)
{
    uint8_t *me = (uint8_t *)w16_ptr(lpme);
    const char *n = (const char *)w16_ptr(lpname);
    WORD h;
    int i, j, k;

    if (!me || !n) return 0;
    if ((me[0] | (me[1] << 8) | (me[2] << 16) | ((uint32_t)me[3] << 24)) < 276)
        return 0;
    h = W16GetModuleHandle(lpname);
    if (!h) return 0;
    for (i = 4; i < 276; i++) me[i] = 0;
    /* the name as the caller spelled it, without a path or extension */
    for (i = j = 0; n[i]; i++) if (n[i] == '\\' || n[i] == ':') j = i + 1;
    for (k = 0; k < 9 && n[j + k] && n[j + k] != '.'; k++) {
        char c = n[j + k];
        me[4 + k] = (uint8_t)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    me[14] = (uint8_t)h; me[15] = (uint8_t)(h >> 8);
    {
        WORD u = W16GetModuleUsage(h);
        if (!u) u = 1;
        me[16] = (uint8_t)u; me[17] = (uint8_t)(u >> 8);
    }
    W16GetModuleFileName(h, lpme + 18, 256);
    return h;
}

/*
 * TaskFindHandle fills a TASKENTRY: a DWORD size, then hTask,
 * hTaskParent, hInst, hModule, five stack words, wcEvents, hQueue, a
 * ten-byte module name, wPSPOffset and hNext. What this kernel can say
 * is the task, its instance - which is also its module handle here -
 * and the name; the stack words are left zero, as the API documents for
 * a task that is not running.
 */
BOOL W16TaskFindHandle(DWORD lpte, WORD task)
{
    uint8_t *te = (uint8_t *)w16_ptr(lpte);
    WORD inst;
    const char *path, *base;
    int i, j;

    if (!te || !W16IsTask(task)) return FALSE;
    inst = w16_instance_of_task(task);
    for (i = 4; i < 38; i++) te[i] = 0;
    te[4] = (uint8_t)task;  te[5] = (uint8_t)(task >> 8);
    te[8] = (uint8_t)inst;  te[9] = (uint8_t)(inst >> 8);
    te[10] = (uint8_t)inst; te[11] = (uint8_t)(inst >> 8);

    path = w16_module_path(inst);
    base = path;
    for (i = 0; path && path[i]; i++)
        if (path[i] == '\\' || path[i] == ':') base = path + i + 1;
    for (j = 0; base && base[j] && base[j] != '.' && j < 9; j++)
        te[26 + j] = (uint8_t)((base[j] >= 'a' && base[j] <= 'z')
                               ? base[j] - 32 : base[j]);
    return TRUE;
}

/* ---- GDI ----------------------------------------------------------- */

WORD W16GetBkMode(WORD hdc)
{
    return (WORD)GetBkMode((HDC)hdc);
}

DWORD W16OffsetViewportOrg(WORD hdc, int dx, int dy)
{
    DWORD o = GetViewportOrg((HDC)hdc);

    SetViewportOrg((HDC)hdc, (int16_t)(o & 0xFFFF) + dx,
                   (int16_t)(o >> 16) + dy);
    return o;
}

/* LOGPEN: a style, a POINT whose x is the width, and a COLORREF. */
WORD W16CreatePenIndirect(DWORD lp)
{
    const uint8_t *p = (const uint8_t *)w16_ptr(lp);
    COLORREF c;

    if (!p) return 0;
    c = (COLORREF)p[6] | ((COLORREF)p[7] << 8) | ((COLORREF)p[8] << 16)
      | ((COLORREF)p[9] << 24);
    return (WORD)CreatePen((int16_t)(p[0] | (p[1] << 8)),
                           (int16_t)(p[2] | (p[3] << 8)), c);
}

/*
 * **ARC AND PIE, IN INTEGERS.** The kernel touches no floating point, so
 * the ellipse is sixty-four points off a quarter-sine table, and the two
 * radial ends are exact: where the ray from the centre through the
 * caller's point meets the ellipse, by an integer square root. A table
 * point is on the arc when it is counter-clockwise of the start and
 * clockwise of the end, which is two cross products and no angle.
 *
 * Counter-clockwise is as the screen shows it, with y running down, so
 * every y is negated into the arithmetic and back out again. Sixty-four
 * steps is a line every 5.6 degrees, which the ends being exact keeps
 * from showing as a gap - and both of these are chosen, on the terms
 * the Clock's face is.
 */
static const int16_t QSIN[17] = {
    0, 1606, 3196, 4756, 6270, 7723, 9102, 10394, 11585,
    12665, 13623, 14449, 15137, 15679, 16069, 16305, 16384
};

static int isin64(int k)
{
    k &= 63;
    if (k <= 16) return QSIN[k];
    if (k <= 32) return QSIN[32 - k];
    if (k <= 48) return -QSIN[k - 32];
    return -QSIN[64 - k];
}

static uint64_t isqrt64(uint64_t v)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;

    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

static long cross(long ax, long ay, long bx, long by)
{
    return ax * by - ay * bx;
}

/* The point on the ellipse along the ray (vx, vy), in arc space. */
static void on_ray(long rx, long ry, long vx, long vy, long *ox, long *oy)
{
    uint64_t a = (uint64_t)(vx * ry < 0 ? -(vx * ry) : vx * ry);
    uint64_t b = (uint64_t)(vy * rx < 0 ? -(vy * rx) : vy * rx);
    uint64_t d = isqrt64(a * a + b * b);

    if (!d) { *ox = rx; *oy = 0; return; }
    *ox = (long)((vx * rx * ry) / (long)d);
    *oy = (long)((vy * rx * ry) / (long)d);
}

#define ARC_PTS 64

static int arc_points(int l, int t, int r, int b, int x1, int y1,
                      int x2, int y2, POINT *out)
{
    long cx = (l + r) / 2, cy = (t + b) / 2;
    long rx = (r - l) / 2, ry = (b - t) / 2;
    long sx = x1 - cx, sy = -(y1 - cy), ex = x2 - cx, ey = -(y2 - cy);
    long px, py, se;
    int in[ARC_PTS], k, n = 0, start = -1, full;

    if (rx < 0) rx = -rx;
    if (ry < 0) ry = -ry;
    if (!rx || !ry) return 0;

    se = cross(sx, sy, ex, ey);
    full = se == 0 && sx * ex + sy * ey >= 0;

    for (k = 0; k < ARC_PTS; k++) {
        px = rx * isin64(k + 16) / 16384;
        py = ry * isin64(k) / 16384;
        if (full) in[k] = 1;
        else if (se > 0)
            in[k] = cross(sx, sy, px, py) >= 0 && cross(px, py, ex, ey) >= 0;
        else
            in[k] = !(cross(ex, ey, px, py) > 0 && cross(px, py, sx, sy) > 0);
    }

    if (full) {
        for (k = 0; k <= ARC_PTS; k++) {
            out[n].x = (int16_t)(cx + rx * isin64(k + 16) / 16384);
            out[n].y = (int16_t)(cy - ry * isin64(k) / 16384);
            n++;
        }
        return n;
    }

    on_ray(rx, ry, sx, sy, &px, &py);
    out[n].x = (int16_t)(cx + px); out[n].y = (int16_t)(cy - py); n++;

    for (k = 0; k < ARC_PTS; k++)
        if (in[k] && !in[(k + ARC_PTS - 1) % ARC_PTS]) { start = k; break; }
    if (start >= 0)
        for (k = 0; k < ARC_PTS; k++) {
            int i = (start + k) % ARC_PTS;

            if (!in[i]) break;
            out[n].x = (int16_t)(cx + rx * isin64(i + 16) / 16384);
            out[n].y = (int16_t)(cy - ry * isin64(i) / 16384);
            n++;
        }

    on_ray(rx, ry, ex, ey, &px, &py);
    out[n].x = (int16_t)(cx + px); out[n].y = (int16_t)(cy - py); n++;
    return n;
}

BOOL W16Arc(WORD hdc, int l, int t, int r, int b, int x1, int y1,
            int x2, int y2)
{
    POINT pts[ARC_PTS + 3];
    DWORD was = GetCurrentPosition((HDC)hdc);
    int n = arc_points(l, t, r, b, x1, y1, x2, y2, pts), i;

    if (n < 2) return FALSE;
    MoveTo((HDC)hdc, pts[0].x, pts[0].y);
    for (i = 1; i < n; i++) LineTo((HDC)hdc, pts[i].x, pts[i].y);
    MoveTo((HDC)hdc, (int16_t)(was & 0xFFFF), (int16_t)(was >> 16));
    return TRUE;
}

/* A pie is the arc closed through the centre, filled with the brush and
   outlined with the pen - which is what Polygon does with those points. */
BOOL W16Pie(WORD hdc, int l, int t, int r, int b, int x1, int y1,
            int x2, int y2)
{
    POINT pts[ARC_PTS + 4];
    int n = arc_points(l, t, r, b, x1, y1, x2, y2, pts);

    if (n < 2) return FALSE;
    pts[n].x = (int16_t)((l + r) / 2);
    pts[n].y = (int16_t)((t + b) / 2);
    return Polygon((HDC)hdc, pts, n + 1);
}

/* A chord is the arc closed by a straight line from its end back to its
   start - the same points as a pie without the centre. Excel's tutorial
   player draws with one. */
BOOL W16Chord(WORD hdc, int l, int t, int r, int b, int x1, int y1,
              int x2, int y2)
{
    POINT pts[ARC_PTS + 3];
    int n = arc_points(l, t, r, b, x1, y1, x2, y2, pts);

    if (n < 2) return FALSE;
    return Polygon((HDC)hdc, pts, n);
}

/*
 * PostAppMessage: a message with no window, to a task's own queue. Zero
 * is the caller's task; a handle that names no running task is FALSE,
 * which is what 3.1 answered for a task that had gone.
 */
BOOL W16PostAppMessage(WORD htask, WORD msg, WORD wp, DWORD lp)
{
    WORD inst;
    int id;

    if (!htask) htask = W16GetCurrentTask();
    inst = w16_instance_of_task(htask);
    if (!inst) return FALSE;
    for (id = 1; id <= TASK_MAX; id++)
        if (task_instance(id) == inst)
            return msgq_post_app(task_ctx(id), msg, wp, lp);
    return FALSE;
}

/* No kerning pairs are offered: the TrueType path kerns nothing it is
   asked to draw through GDI, so a list would describe text that is not
   what appears. */
int W16GetKerningPairs(WORD hdc, int n, DWORD lp)
{
    (void)hdc; (void)n; (void)lp;
    return 0;
}

/*
 * OUTLINETEXTMETRIC and a glyph's outline are refused: they are how a
 * program asks for the TrueType machinery itself, and what comes back
 * from a refusal is what 3.1 gave for a raster font - which is the font
 * a program then treats this as.
 */
WORD W16GetOutlineTextMetrics(WORD hdc, WORD cb, DWORD lp)
{
    static int told;
    (void)hdc; (void)lp;
    if (!told++) kprintf("gdi: GetOutlineTextMetrics(%u bytes) refused\n", cb);
    return 0;
}

DWORD W16GetGlyphOutline(WORD hdc, WORD ch, WORD fmt, DWORD lpgm,
                         DWORD cb, DWORD lpbuf, DWORD lpmat)
{
    (void)hdc; (void)ch; (void)fmt; (void)lpgm; (void)cb; (void)lpbuf;
    (void)lpmat;
    {
        static int told;
        if (!told++) kprintf("gdi: GetGlyphOutline(%u, format %u) refused\n", ch, fmt);
    }
    return 0xFFFFFFFFul;                /* GDI_ERROR */
}

/*
 * **PRINTING IS A NON-GOAL, AND THESE ARE ITS 3.1 SPELLING.** 16.18
 * answered CreateDC on a printer and Escape with refusals so that a
 * program could start; StartDoc and its five neighbours are the same
 * calls in the form 3.1 added. SP_ERROR is what a print job that failed
 * to begin returned.
 */
#define SP_ERROR (-1)

/*
 * **AND NOW THERE IS A PRINTER**, the PDF one - see prdc.c - so these
 * answer for a printer DC and refuse anything else as before. DOCINFO
 * is a size word and two far pointers, the document's name and an
 * output file that overrides the port.
 */
int W16StartDoc(WORD hdc, DWORD lpdi)
{
    const uint8_t *di = (const uint8_t *)w16_ptr(lpdi);
    DWORD name = 0, out = 0;

    if (di) {
        name = (DWORD)di[2] | (DWORD)di[3] << 8 | (DWORD)di[4] << 16 |
               (DWORD)di[5] << 24;
        out  = (DWORD)di[6] | (DWORD)di[7] << 8 | (DWORD)di[8] << 16 |
               (DWORD)di[9] << 24;
    }
    return prdc_start_doc((HDC)hdc, (const char *)w16_ptr(name),
                          (const char *)w16_ptr(out));
}
int W16EndDoc(WORD hdc)               { return prdc_end_doc((HDC)hdc); }
int W16StartPage(WORD hdc)            { return prdc_start_page((HDC)hdc); }
int W16EndPage(WORD hdc)              { return prdc_end_page((HDC)hdc); }
int W16AbortDoc(WORD hdc)             { return prdc_abort_doc((HDC)hdc); }
int W16SetAbortProc(WORD hdc, DWORD p){ return prdc_set_abort_proc((HDC)hdc, p); }
WORD W16ResetDC(WORD hdc, DWORD lpdm) { (void)hdc; (void)lpdm; return 0; }

/* ==== Excel 5 ======================================================= */

/*
 * What EXCEL.EXE and VBA.DLL import that nothing before them did, named
 * by `neimports.py` over the installed binaries.
 */

/* ---- dialogs from memory ------------------------------------------- */

/*
 * The Indirect pair names its template by a GLOBAL HANDLE, which is the
 * selector here (16.5); the CreateDialog pair by a far pointer. Either
 * way the template is bounded by the selector's limit, which is all the
 * reader below is allowed to see.
 */
static const uint8_t *tmpl_at(DWORD fp, uint32_t *len)
{
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t lim = ldt_limit(sel);

    if (!ldt_valid(sel) || off > lim) return NULL;
    *len = lim - off + 1;
    return (const uint8_t *)w16_ptr(fp);
}

int W16DialogBoxIndirectParam(WORD inst, WORD htmpl, WORD owner, DWORD proc,
                              LONG param)
{
    uint32_t len = 0;
    const uint8_t *t = tmpl_at((DWORD)htmpl << 16, &len);

    return dlg_box16_mem(inst, t, len, (HWND)owner, proc, (LPARAM)param);
}

int W16DialogBoxIndirect(WORD inst, WORD htmpl, WORD owner, DWORD proc)
{
    return W16DialogBoxIndirectParam(inst, htmpl, owner, proc, 0);
}

WORD W16CreateDialogIndirectParam(WORD inst, DWORD lptmpl, WORD owner,
                                  DWORD proc, LONG param)
{
    uint32_t len = 0;
    const uint8_t *t = tmpl_at(lptmpl, &len);

    return (WORD)dlg_create16_mem(inst, t, len, (HWND)owner, proc,
                                  (LPARAM)param);
}

WORD W16CreateDialogIndirect(WORD inst, DWORD lptmpl, WORD owner, DWORD proc)
{
    return W16CreateDialogIndirectParam(inst, lptmpl, owner, proc, 0);
}

/* The update area here is one rectangle, so validating any part of it
   validates the whole - ValidateRect's rule, one call along. */
void W16ValidateRgn(WORD hwnd, WORD hrgn)
{
    (void)hrgn;
    ValidateRect((HWND)hwnd, NULL);
}

/* ---- GDI ----------------------------------------------------------- */

DWORD W16ScaleViewportExt(WORD hdc, int xn, int xd, int yn, int yd)
{
    DWORD e = GetViewportExt((HDC)hdc);

    W16ScaleViewportExtEx(hdc, xn, xd, yn, yd, 0);
    return e;
}

DWORD W16ScaleWindowExt(WORD hdc, int xn, int xd, int yn, int yd)
{
    DWORD e = GetWindowExt((HDC)hdc);

    W16ScaleWindowExtEx(hdc, xn, xd, yn, yd, 0);
    return e;
}

/* The font mapper's aspect-ratio preference; there is one mapping here,
   so the flag changes nothing and the previous value is nought. */
DWORD W16SetMapperFlags(WORD hdc, DWORD flags)
{
    (void)hdc; (void)flags;
    return 0;
}

/* An ellipse as a polygon, sixty-four points off the table Arc uses, so
   a region and an outline of the same shape agree. */
static int ellipse_pts(int l, int t, int r, int b, POINT *out)
{
    long cx = (l + r) / 2, cy = (t + b) / 2;
    long rx = (r - l) / 2, ry = (b - t) / 2;
    int k;

    for (k = 0; k < ARC_PTS; k++) {
        out[k].x = (int16_t)(cx + rx * isin64(k + 16) / 16384);
        out[k].y = (int16_t)(cy - ry * isin64(k) / 16384);
    }
    return ARC_PTS;
}

WORD W16CreateEllipticRgn(int l, int t, int r, int b)
{
    POINT p[ARC_PTS];

    return (WORD)CreatePolygonRgn(p, ellipse_pts(l, t, r, b, p), ALTERNATE);
}

WORD W16CreateEllipticRgnIndirect(DWORD lprc)
{
    const int16_t *rc = (const int16_t *)w16_ptr(lprc);

    if (!rc) return 0;
    return W16CreateEllipticRgn(rc[0], rc[1], rc[2], rc[3]);
}

/* A rectangle whose corners are quarters of a w by h ellipse - sixteen
   points each, the four quarters of the same table. */
WORD W16CreateRoundRectRgn(int l, int t, int r, int b, int w, int h)
{
    POINT p[4 * 17];
    long rx = w / 2, ry = h / 2;
    long ccx[4], ccy[4];
    int q, k, n = 0;

    if (rx > (r - l) / 2) rx = (r - l) / 2;
    if (ry > (b - t) / 2) ry = (b - t) / 2;
    ccx[0] = r - rx; ccy[0] = t + ry;       /* top right, 0 to 90 degrees */
    ccx[1] = l + rx; ccy[1] = t + ry;       /* top left */
    ccx[2] = l + rx; ccy[2] = b - ry;       /* bottom left */
    ccx[3] = r - rx; ccy[3] = b - ry;       /* bottom right */
    for (q = 0; q < 4; q++)
        for (k = 0; k <= 16; k++) {
            int a = q * 16 + k;

            p[n].x = (int16_t)(ccx[q] + rx * isin64(a + 16) / 16384);
            p[n].y = (int16_t)(ccy[q] - ry * isin64(a) / 16384);
            n++;
        }
    return (WORD)CreatePolygonRgn(p, n, ALTERNATE);
}

/*
 * LOGBRUSH: a style, a COLORREF and a word that is a hatch style, a
 * bitmap handle or a DIB's global handle depending on the style.
 */
WORD W16CreateDIBPatternBrush(WORD hdib, WORD usage);

WORD W16CreateBrushIndirect(DWORD lp)
{
    const uint8_t *b = (const uint8_t *)w16_ptr(lp);
    WORD style, hatch;
    COLORREF c;

    if (!b) return 0;
    style = (WORD)(b[0] | (b[1] << 8));
    c = (COLORREF)b[2] | ((COLORREF)b[3] << 8) | ((COLORREF)b[4] << 16);
    hatch = (WORD)(b[6] | (b[7] << 8));
    switch (style) {
    case 0:  return (WORD)CreateSolidBrush(c);                  /* BS_SOLID */
    case 1:  return (WORD)GetStockObject(NULL_BRUSH);           /* BS_NULL */
    case 2:  return (WORD)CreateHatchBrush((int)hatch, c);      /* BS_HATCHED */
    case 3:  return (WORD)CreatePatternBrush((HBITMAP)hatch);   /* BS_PATTERN */
    case 5:  return W16CreateDIBPatternBrush(hatch, (WORD)c);   /* BS_DIBPATTERN */
    default:
        kprintf("gdi: CreateBrushIndirect style %u, made solid\n",
                (uint32_t)style);
        return (WORD)CreateSolidBrush(c);
    }
}

/*
 * A pattern brush from a packed DIB in a global block: the header, its
 * colour table and the bits after them. Made into a bitmap the way
 * CreateDIBitmap makes one, and then the brush the bitmap gives.
 */
WORD W16CreateDIBPatternBrush(WORD hdib, WORD usage)
{
    uint32_t len = 0;
    const uint8_t *p = tmpl_at((DWORD)hdib << 16, &len);
    struct dib d;
    HBITMAP bm;
    WORD br;

    if (!p) {
        kprintf("gdi: CreateDIBPatternBrush(0x%04x) - not a global block\n",
                (uint32_t)hdib);
        return 0;
    }
    if (!dib_parse(p, len, &d) || d.head_bytes >= len) {
        kprintf("gdi: CreateDIBPatternBrush(0x%04x) - %u bytes, header "
                "%u %u %u %u not a DIB\n", (uint32_t)hdib, len,
                p[0], p[1], p[2], p[3]);
        return 0;
    }
    bm = CreateDIBitmap(0, p, CBM_INIT, p + d.head_bytes, p, usage);
    if (!bm) {
        kprintf("gdi: CreateDIBPatternBrush(0x%04x) - no bitmap from it\n",
                (uint32_t)hdib);
        return 0;
    }
    br = (WORD)CreatePatternBrush(bm);

    /* The brush has taken a copy of its own, so this one has done its
       work either way. */
    DeleteObject(bm);
    return br;
}

/* ---- KERNEL: Catch, Throw and a selector turned inside out --------- */

/*
 * **CATCH AND THROW ARE setjmp AND longjmp FOR A 16-BIT PROGRAM**, and
 * they are register-convention entries because they are about registers.
 * A CATCHBUF is nine words and its layout is the system's business, so
 * this one is: the return IP and CS, the SP the caller will have once the
 * thunk's `lret 4` has run, BP, SI, DI, DS, SS - and the depth of the
 * kernel's calls into 16-bit code, so that a Throw out of a callback into
 * a Catch outside it, which would abandon kernel frames, is said rather
 * than silently done.
 *
 * Throw does not return through its thunk at all: it rewrites the frame
 * so the interrupt return lands where Catch's caller resumes, with AX the
 * value Catch is now seen to return.
 */
void Win16Catch(struct regs *r)
{
    uint16_t ss = (uint16_t)r->ss3, sp = (uint16_t)r->rsp3;
    const uint16_t *st = (const uint16_t *)w16_ptr(((DWORD)ss << 16) | sp);
    uint16_t *cb;

    if (!st) { r->rax &= ~0xFFFFull; return; }
    cb = (uint16_t *)w16_ptr(((DWORD)st[3] << 16) | st[2]);
    if (cb) {
        cb[0] = st[0];                          /* return IP */
        cb[1] = st[1];                          /* return CS */
        cb[2] = (uint16_t)(sp + 8);             /* SP after lret 4 */
        cb[3] = (uint16_t)r->rbp;
        cb[4] = (uint16_t)r->rsi;
        cb[5] = (uint16_t)r->rdi;
        cb[6] = (uint16_t)r->ds;
        cb[7] = ss;
        cb[8] = (uint16_t)win16_depth();
    }
    r->rax &= ~0xFFFFull;                       /* Catch returns nought */
}

void Win16Throw(struct regs *r)
{
    uint16_t ss = (uint16_t)r->ss3, sp = (uint16_t)r->rsp3;
    const uint16_t *st = (const uint16_t *)w16_ptr(((DWORD)ss << 16) | sp);
    const uint16_t *cb;
    uint16_t back;

    if (!st) return;
    back = st[2];                               /* nThrowBack, pushed last */
    cb = (const uint16_t *)w16_ptr(((DWORD)st[4] << 16) | st[3]);
    if (!cb || !cb[1]) {
        kprintf("w16: Throw to a CATCHBUF that was never caught\n");
        return;
    }
    if (cb[8] != (uint16_t)win16_depth())
        kprintf("w16: Throw across %d level(s) of callback - the kernel's "
                "frames between are abandoned\n",
                win16_depth() - (int)cb[8]);
    r->rip  = cb[0];
    r->cs   = cb[1];
    r->rsp3 = cb[2];
    r->rbp  = (r->rbp & ~0xFFFFull) | cb[3];
    r->rsi  = (r->rsi & ~0xFFFFull) | cb[4];
    r->rdi  = (r->rdi & ~0xFFFFull) | cb[5];
    r->ds   = cb[6];
    r->ss3  = cb[7];
    r->rax  = (r->rax & ~0xFFFFull) | back;
}

/*
 * PrestoChangoSelector makes `dst` describe what `src` does with the
 * type turned over - code becomes data and data code - which is how a
 * program writes into code it is about to run. VBA.DLL generates code.
 */
WORD W16PrestoChangoSelector(WORD src, WORD dst)
{
    if (!ldt_valid(src) || !ldt_valid(dst)) return 0;
    if (ldt_set_desc(dst, ldt_base(src), ldt_limit(src) + 1,
                     !ldt_is_code(src)) != 0)
        return 0;
    return dst;
}

/*
 * SelectorAccessRights(selector, op, rights): op 0 answers the access
 * byte, op 1 sets it. What a caller sets is read for the one thing this
 * kernel's descriptors vary in, code or data - present, ring 3 and a
 * readable code or writable data segment are the only kinds there are.
 * OptLink's loader turns a code segment into data while it unpacks it
 * and back afterwards, which is all of what it asks.
 */
WORD W16SelectorAccessRights(WORD sel, WORD op, WORD rights)
{
    if (!ldt_valid(sel)) return 0;
    if (op == 0) return ldt_is_code(sel) ? 0x00FA : 0x00F2;
    if (!ldt_set16(sel, ldt_base(sel), ldt_limit(sel) + 1,
                   (rights & 0x08) ? 1 : 0))
        return 0;
    return ldt_is_code(sel) ? 0x00FA : 0x00F2;
}

/* ---- MMSYSTEM: the multimedia timer -------------------------------- */

/*
 * **A MULTIMEDIA TIMER'S CALLBACK RUNS FROM THE MESSAGE LOOP HERE**, not
 * from the interrupt: a 16-bit procedure cannot be entered at interrupt
 * time on this kernel, which is wave.c's reason for handing its buffers
 * back the same way. A program asking for a millisecond is answered on
 * its next PeekMessage after the time is due, which a program waiting
 * for an event in a message loop - VBA's - does not see the difference
 * in. One-shot timers go away after their call; periodic ones re-arm.
 */
#define MMT_MAX       16
#define TIME_PERIODIC 1

static struct {
    WORD  id;               /* 0 when free */
    DWORD proc;             /* the 16-bit TimeProc */
    DWORD user;
    DWORD period;           /* ms */
    DWORD due;
    int   periodic;
} g_mmt[MMT_MAX];
static WORD g_mmt_next = 1;

WORD W16timeSetEvent(WORD delay, WORD res, DWORD proc, DWORD user, WORD flags)
{
    int i;

    (void)res;
    if (!proc) return 0;
    for (i = 0; i < MMT_MAX; i++) if (!g_mmt[i].id) break;
    if (i == MMT_MAX) {
        kprintf("mm: all %d multimedia timers are in use\n", MMT_MAX);
        return 0;
    }
    g_mmt[i].id = g_mmt_next++;
    if (!g_mmt_next) g_mmt_next = 1;
    g_mmt[i].proc = proc;
    g_mmt[i].user = user;
    g_mmt[i].period = delay ? delay : 1;
    g_mmt[i].due = timer_ms() + g_mmt[i].period;
    g_mmt[i].periodic = (flags & TIME_PERIODIC) != 0;
    return g_mmt[i].id;
}

WORD W16timeKillEvent(WORD id)
{
    int i;

    for (i = 0; i < MMT_MAX; i++)
        if (g_mmt[i].id && g_mmt[i].id == id) { g_mmt[i].id = 0; return 0; }
    return 97;                                  /* TIMERR_NOCANDO */
}

/* TIMECAPS: the shortest and longest period, one millisecond and a
   minute - the clock under this is the 1 kHz PIT. */
WORD W16timeGetDevCaps(DWORD lp, WORD size)
{
    uint16_t *tc = (uint16_t *)w16_ptr(lp);

    if (!tc || size < 4) return 97;
    tc[0] = 1;
    tc[1] = 60000;
    return 0;
}

WORD W16timeBeginPeriod(WORD period) { return period ? 0 : 97; }
WORD W16timeEndPeriod(WORD period)   { return period ? 0 : 97; }

void mm_timer_deliver(void)
{
    struct win16_ctx c;
    DWORD now = timer_ms();
    int i;

    if (!win16_context(&c)) return;
    for (i = 0; i < MMT_MAX; i++) {
        WORD args[8];
        WORD id = g_mmt[i].id;

        if (!id || (int32_t)(now - g_mmt[i].due) < 0) continue;
        if (g_mmt[i].periodic) g_mmt[i].due = now + g_mmt[i].period;
        else                   g_mmt[i].id = 0;
        args[0] = id;
        args[1] = 0;
        args[2] = (WORD)(g_mmt[i].user >> 16);
        args[3] = (WORD)g_mmt[i].user;
        args[4] = 0; args[5] = 0; args[6] = 0; args[7] = 0;
        win16_call_on(g_mmt[i].proc, c.ss, c.sp, c.ds, args, 8);
    }
}

/* ==== PowerPoint 4 ================================================== */

/*
 * RASTERIZER_STATUS: its size, then the flags - TrueType is available
 * and enabled, which is true here since October 2026 - and a language.
 */
BOOL W16GetRasterizerCaps(DWORD lp, WORD cb)
{
    uint16_t *rs = (uint16_t *)w16_ptr(lp);

    if (!rs || cb < 6) return FALSE;
    rs[0] = 6;
    rs[1] = 0x0003;                             /* TT_AVAILABLE | TT_ENABLED */
    rs[2] = 0;
    return TRUE;
}

/* There is nothing to realise a palette into - 16.25 - so resizing one
   and animating its entries both succeed and change nothing anybody can
   see, which is what a period SVGA driver at 256 colours did too. */
BOOL W16ResizePalette(WORD hpal, WORD n)    { (void)hpal; (void)n; return TRUE; }
void W16AnimatePalette(WORD hpal, WORD start, WORD n, DWORD lp)
{
    (void)hpal; (void)start; (void)n; (void)lp;
}

DWORD W16OffsetWindowOrg(WORD hdc, int dx, int dy)
{
    DWORD o = GetWindowOrg((HDC)hdc);

    W16OffsetWindowOrgEx(hdc, dx, dy, 0);
    return o;
}

/* A TrueType table's raw bytes. Refused: a program asks so as to embed
   the font in what it saves, and saying GDI_ERROR is the answer 3.1 gave
   for a raster font, which a program copes with. */
DWORD W16GetFontData(WORD hdc, DWORD table, DWORD off, DWORD buf, DWORD cb)
{
    static int told;
    (void)hdc; (void)off; (void)buf;
    if (!told++) kprintf("gdi: GetFontData(table 0x%x, %u bytes) refused\n",
                         (uint32_t)table, (uint32_t)cb);
    return 0xFFFFFFFFul;
}

/* A monochrome icon from its two planes, rows padded to a word as a
   device-dependent bitmap's are. A colour XOR plane is drawn as its
   AND mask alone, and said once. */
WORD W16CreateIcon(WORD inst, int w, int h, WORD planes, WORD bpp,
                   DWORD lpand, DWORD lpxor)
{
    const uint8_t *a = (const uint8_t *)w16_ptr(lpand);
    const uint8_t *x = (const uint8_t *)w16_ptr(lpxor);
    static const uint8_t zero[64 * 8];
    static int said;

    (void)inst;
    if (!a || w <= 0 || h <= 0 || w > 64 || h > 64) return 0;
    if (planes != 1 || bpp != 1) {
        if (!said++) kprintf("usr: CreateIcon in colour, drawn from its mask\n");
        x = zero;
    }
    return (WORD)icon_from_planes(w, h, 0, 0, a, x ? x : zero,
                                  ((w + 15) / 16) * 2, 0);
}

/* The object was registered with a server nothing can call - 16.31 - so
   revoking it is done the moment it is asked. */
WORD W16OleRevokeObject(DWORD lpclient)
{
    (void)lpclient;
    return 0;                                   /* OLE_OK */
}

/* ---- for the real File Manager, as an instrument -------------------- */

/*
 * **WINFILE.EXE IS RUN HERE AS A REFERENCE, NOT AS A TARGET**: our File
 * Manager is native and stays so, and these are what Microsoft's asked
 * for that nothing else had. Each is small, and each answers on terms an
 * earlier milestone already set.
 *
 * AllocSelector copies a descriptor, or makes a blank data one, which is
 * what a program then aims with SetSelectorBase or PrestoChangoSelector.
 */
WORD W16AllocSelector(WORD sel)
{
    if (sel && ldt_valid(sel))
        return ldt_alloc_raw(ldt_base(sel), ldt_limit(sel) + 1,
                             ldt_is_code(sel));
    sel = ldt_alloc_desc();
    return sel;
}

/*
 * **AN ALIAS IS A SECOND SELECTOR OVER THE SAME MEMORY, AS THE OTHER
 * KIND**: AllocDStoCSAlias makes code out of data - how a program runs
 * instructions it wrote, Office 4.3's ACMSETUP among them, which faulted
 * on the zero its stub answered - and AllocCStoDSAlias data out of code,
 * how one patches itself. One descriptor, freed with FreeSelector.
 */
static WORD alias_of(WORD sel, int code)
{
    WORD a;

    if (!ldt_valid(sel)) return 0;
    a = ldt_alloc_desc();
    if (!a) return 0;
    ldt_set16(a, ldt_base(sel), ldt_limit(sel) + 1, code);
    return a;
}

WORD W16AllocDStoCSAlias(WORD sel)
{
    return alias_of(sel, 1);
}

WORD W16AllocCStoDSAlias(WORD sel)
{
    return alias_of(sel, 0);
}

DWORD W16GetSelectorBase(WORD sel)
{
    return ldt_valid(sel) ? ldt_base(sel) : 0;
}

/* The selector back, or nought when it is not one. */
WORD W16SetSelectorBase(WORD sel, DWORD base)
{
    if (!ldt_valid(sel)) return 0;
    ldt_set16(sel, base, ldt_limit(sel) + 1, -1);
    return sel;
}

DWORD W16GetSelectorLimit(WORD sel)
{
    return ldt_valid(sel) ? ldt_limit(sel) : 0;
}

/* Nought, which is what 3.1 answered whatever happened. */
WORD W16SetSelectorLimit(WORD sel, DWORD limit)
{
    if (ldt_valid(sel)) ldt_set16(sel, ldt_base(sel), limit + 1, -1);
    return 0;
}

/* Nought on success, the selector back on failure, as 3.1 answered. */
WORD W16FreeSelector(WORD sel)
{
    if (!ldt_valid(sel)) return sel;
    ldt_free(sel);
    return 0;
}

/* ---- DPMI, for a Win16 program --------------------------------------- */

/*
 * **386 ENHANCED WINDOWS WAS A DPMI HOST TO EVERY WIN16 PROGRAM**, and a
 * program could call INT 31h directly for what KERNEL's selector calls
 * did not offer. MSVIDEO.DLL does - Video for Windows' DrawDib, which
 * Gallery Effects draws its previews with - reading its own code
 * descriptor with 000Bh, setting the D bit and writing it back with
 * 000Ch, so that the blitters it compiles run as 32-bit code. Until
 * December 2026 isr49 took every INT 31h from 16-bit code as a callback
 * coming back, so MSVIDEO's first one unwound its caller mid-way.
 *
 * What is answered is the descriptor half of DPMI 0.9, on the LDT this
 * kernel keeps; memory, real mode and interrupt vectors are refused with
 * 8001h, "unsupported function", which is what a host says.
 */
static uint32_t raw_base(const uint8_t *d)
{
    return (uint32_t)d[2] | (uint32_t)d[3] << 8 | (uint32_t)d[4] << 16
         | (uint32_t)d[7] << 24;
}

static void raw_set_base(uint8_t *d, uint32_t b)
{
    d[2] = (uint8_t)b; d[3] = (uint8_t)(b >> 8);
    d[4] = (uint8_t)(b >> 16); d[7] = (uint8_t)(b >> 24);
}

/* DPMI's rule: past a megabyte the limit is in pages, so its low twelve
   bits must all be set. */
static int raw_set_limit(uint8_t *d, uint32_t lim)
{
    if (lim > 0xFFFFFu) {
        if ((lim & 0xFFFu) != 0xFFFu) return 0;
        lim >>= 12;
        d[6] |= 0x80;
    } else
        d[6] &= (uint8_t)~0x80;
    d[0] = (uint8_t)lim; d[1] = (uint8_t)(lim >> 8);
    d[6] = (uint8_t)((d[6] & 0xF0) | ((lim >> 16) & 0x0F));
    return 1;
}

static uint8_t *dpmi_buf(struct regs *r)
{
    uint16_t es = (uint16_t)r->es, di = (uint16_t)r->rdi;

    if (!ldt_valid(es) || (uint32_t)di + 8 > ldt_limit(es) + 1) return NULL;
    return (uint8_t *)(uint64_t)(ldt_base(es) + di);
}

#define R16(x)    ((uint16_t)(x))
#define SET16(x, v) ((x) = ((x) & ~0xFFFFull) | (uint16_t)(v))

void win16_dpmi(struct regs *r)
{
    uint16_t fn = R16(r->rax), bx = R16(r->rbx);
    uint8_t d[8], *buf;
    int ok = 1;
    static int said[16];

    switch (fn) {
    case 0x0000: {                      /* allocate CX descriptors */
        uint16_t n = R16(r->rcx), sel, i;

        sel = n ? ldt_alloc_raw(0, (uint32_t)n * TILE_SIZE, 0) : 0;
        if (!sel) { ok = 0; break; }
        for (i = 0; i < n; i++)
            ldt_set16((uint16_t)(sel + 8 * i), 0, 1, 0);
        SET16(r->rax, sel);
        break;
    }
    case 0x0001:                        /* free a descriptor */
        if (!ldt_valid(bx)) ok = 0;
        else ldt_free(bx);
        break;
    case 0x0003:                        /* the selector increment */
        SET16(r->rax, 8);
        break;
    case 0x0006:                        /* get the base: CX:DX */
        if (!ldt_get_raw(bx, d)) { ok = 0; break; }
        SET16(r->rcx, raw_base(d) >> 16);
        SET16(r->rdx, raw_base(d));
        break;
    case 0x0007:                        /* set the base from CX:DX */
        if (!ldt_get_raw(bx, d)) { ok = 0; break; }
        raw_set_base(d, (uint32_t)R16(r->rcx) << 16 | R16(r->rdx));
        ok = ldt_set_raw(bx, d);
        break;
    case 0x0008:                        /* set the limit from CX:DX */
        if (!ldt_get_raw(bx, d)) { ok = 0; break; }
        ok = raw_set_limit(d, (uint32_t)R16(r->rcx) << 16 | R16(r->rdx))
             && ldt_set_raw(bx, d);
        break;
    case 0x0009:                        /* access rights: CL, and CH's top */
        if (!ldt_get_raw(bx, d)) { ok = 0; break; }
        d[5] = (uint8_t)r->rcx;
        d[6] = (uint8_t)((d[6] & 0x0F) | ((r->rcx >> 8) & 0xF0));
        ok = ldt_set_raw(bx, d);
        break;
    case 0x000A: {                      /* a data alias of a code selector */
        uint16_t a;

        if (!ldt_get_raw(bx, d) || !(a = ldt_alloc_desc())) { ok = 0; break; }
        d[5] = (uint8_t)((d[5] & 0xF0) | 0x02);     /* data, writable */
        if (!ldt_set_raw(a, d)) { ldt_free(a); ok = 0; break; }
        SET16(r->rax, a);
        break;
    }
    case 0x000B:                        /* the descriptor, to ES:DI */
        buf = dpmi_buf(r);
        if (!buf || !ldt_get_raw(bx, d)) { ok = 0; break; }
        for (fn = 0; fn < 8; fn++) buf[fn] = d[fn];
        break;
    case 0x000C:                        /* the descriptor, from ES:DI */
        buf = dpmi_buf(r);
        if (!buf) { ok = 0; break; }
        for (fn = 0; fn < 8; fn++) d[fn] = buf[fn];
        ok = ldt_set_raw(bx, d);
        break;
    case 0x0400:                        /* version 0.90, a 386 */
        SET16(r->rax, 0x005A);
        SET16(r->rbx, 0x0005);          /* 32-bit host, virtual memory */
        SET16(r->rcx, 0x0003);
        SET16(r->rdx, 0x0870);          /* the real-mode PIC bases */
        break;
    default:
        if (!said[fn & 15]++)
            kprintf("w16: DPMI function %04x from %04x:%04x - not here\n",
                    (uint32_t)fn, (uint32_t)R16(r->cs),
                    (uint32_t)R16(r->rip));
        SET16(r->rax, 0x8001);
        r->rflags |= 1;
        return;
    }
    if (ok) r->rflags &= ~1ull;
    else {
        SET16(r->rax, 0x8022);          /* invalid selector */
        r->rflags |= 1;
    }
}

/* Moves the BASE of the pointer's selector on by `add`, in place: the
   offset is untouched, which is what makes it the opposite of adding to
   the pointer. */
void W16LongPtrAdd(DWORD lp, DWORD add)
{
    WORD sel = (WORD)(lp >> 16);

    if (!ldt_valid(sel)) return;
    ldt_move(sel, ldt_base(sel) + add, ldt_limit(sel) + 1);
}

/*
 * **THERE IS NO CONVENTIONAL MEMORY TO GIVE**: a DOS block's paragraph is
 * for a real-mode call, and nothing here runs one on a program's behalf.
 * The block is an ordinary global one, so the selector half works, and
 * the paragraph is its base over sixteen only when that is below 1MB -
 * otherwise nought, which a caller reads as "no real-mode address".
 */
DWORD W16GlobalDosAlloc(DWORD bytes)
{
    WORD h = W16GlobalAlloc(0x40, bytes);
    uint32_t base;

    if (!h) return 0;
    base = ldt_base(h);
    return ((DWORD)(base < 0x100000 ? (base >> 4) : 0) << 16) | h;
}

WORD W16GlobalDosFree(WORD sel)
{
    return W16GlobalFree(sel);
}

/*
 * FileCDR registers a procedure to be told when a file changes - 3.1's
 * KERNEL called it from the INT 21h path. TRUE, and it is never called:
 * the same bookkeeping 16.31 settled for an OLE server, said once.
 */
BOOL W16FileCDR(DWORD proc)
{
    static int said;

    if (!said++) kprintf("w16: FileCDR(%x) accepted; no change is reported\n",
                         (uint32_t)proc);
    return 1;
}

/*
 * Two the real Print Manager imports, for running it as an instrument.
 * DeletePathname deletes a file by name, and what PRINTMAN deletes with
 * it is a spool file of GDI's - which this kernel never writes, so there
 * is nothing to delete and the answer is that it went. GetSpoolJob reads
 * GDI's own spool queue, which nothing here keeps: no job is waiting.
 */
WORD W16DeletePathname(DWORD path)
{
    (void)path;
    return 0;
}

DWORD W16GetSpoolJob(int option, DWORD param)
{
    static int said;

    if (!said++) kprintf("w16: GetSpoolJob(%d) - GDI keeps no spool queue\n",
                         option);
    (void)param;
    return 0;
}

/*
 * __ROMBIOS: a selector over the 64K at F0000, where the BIOS is. And
 * the rest of 3.1's real-mode windows, on the same terms: a selector a
 * program imports by name to read the BIOS data area, video memory or
 * the ROMs as DOS laid them out. Office 4.3's MSSETUP.DLL imports
 * __0000H, and a library one import short is refused whole.
 */
void w16_export_rombios(void)
{
    static const struct { int ord; const char *name; uint32_t base; } seg[] = {
        { 183, "__0000H", 0x00000u }, { 193, "__0040H", 0x00400u },
        { 174, "__A000H", 0xA0000u }, { 181, "__B000H", 0xB0000u },
        { 182, "__B800H", 0xB8000u }, { 195, "__C000H", 0xC0000u },
        { 179, "__D000H", 0xD0000u }, { 190, "__E000H", 0xE0000u },
        { 194, "__F000H", 0xF0000u },
    };
    uint16_t sel = ldt_alloc(0xF0000u, 0x10000u, 0);
    unsigned i;

    if (sel) win16_export_data("KERNEL", 173, "__ROMBIOS", sel);
    for (i = 0; i < sizeof seg / sizeof seg[0]; i++) {
        sel = ldt_alloc(seg[i].base, 0x10000u, 0);
        if (sel) win16_export_data("KERNEL", seg[i].ord, seg[i].name, sel);
    }
}

/*
 * **THE GENERIC THUNKS, ANSWERED AS 3.1 WOULD HAVE IF IT HAD THEM**:
 * there is no 32-bit DLL a 16-bit program can load here, so the load
 * fails and everything after it has nothing to act on. A Setup that
 * probes with LoadLibraryEx32W reads the zero as "not Windows NT" and
 * goes on as on 3.1. CallProc32W is variadic - its caller pushes a
 * count and the callee pops that many - so its fixed signature is only
 * safe because nothing can reach it without a module this never gives.
 */
DWORD W16LoadLibraryEx32W(DWORD lpname, DWORD hfile, DWORD flags)
{
    const char *n = (const char *)w16_ptr(lpname);

    (void)hfile; (void)flags;
    kprintf("w16: LoadLibraryEx32W(\"%s\") - no 32-bit library loads here\n",
            n ? n : "?");
    return 0;
}

DWORD W16FreeLibrary32W(DWORD hmod)
{
    (void)hmod;
    return 0;
}

DWORD W16GetProcAddress32W(DWORD hmod, DWORD lpname)
{
    (void)hmod; (void)lpname;
    return 0;
}

DWORD W16GetVDMPointer32W(DWORD lp, WORD mode)
{
    (void)lp; (void)mode;
    return 0;
}

DWORD W16CallProc32W(DWORD a, DWORD b, DWORD c)
{
    (void)a; (void)b; (void)c;
    kprintf("w16: CallProc32W reached with no 32-bit module - its stack "
            "is now wrong\n");
    return 0;
}
