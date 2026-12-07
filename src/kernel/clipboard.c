/*
 * clipboard.c - the clipboard.
 *
 * Milestone 16.10, and it is on CALC's list rather than being invented
 * here: a calculator that cannot paste a number into itself is a
 * calculator with a menu item that lies.
 *
 * **THE CLIPBOARD IS ONE TABLE, AND IT BELONGS TO THE SYSTEM.** Not to
 * the program that put something in it - which is the whole point of it
 * and the thing every rule below follows from. A program calls
 * SetClipboardData and then exits, and what it put there has to still be
 * there afterwards, so the memory cannot be the program's.
 *
 * That is why **SetClipboardData TAKES OWNERSHIP of the handle**: the
 * caller must not free it, must not lock it again, and must not look at
 * it. The same rule in the other direction is why GetClipboardData
 * returns a handle the caller may READ and must not free - the clipboard
 * still owns it, and the next EmptyClipboard is what releases it.
 *
 * **OPENING IT IS A LOCK, AND IT IS THE ONLY THING THAT SERIALISES
 * ANYTHING HERE.** One window has it open at a time; every call that
 * touches the contents requires it; and CloseClipboard is what lets
 * anybody else in. On a cooperatively scheduled system that is enough,
 * because nothing runs between a program's instructions - see "The
 * scheduling model" - so the lock exists to catch a program that forgot
 * rather than to prevent a race.
 *
 * What is NOT here, and each is a decision:
 *
 *  - **No rendering on demand.** A program may pass NULL to
 *    SetClipboardData to say "ask me for it later, through
 *    WM_RENDERFORMAT", which is how a large selection avoided being
 *    copied until somebody wanted it. It is refused rather than
 *    accepted-and-forgotten, because accepting it means a paste that
 *    silently produces nothing.
 *  - **No format conversion.** Windows synthesised CF_OEMTEXT from
 *    CF_TEXT and back. Asking for a format nobody put there answers
 *    zero, which is what a caller checks for anyway.
 *
 * **THE VIEWER CHAIN IS HERE AS OF 17.9**, which this list said it was
 * not: WM_DRAWCLIPBOARD and SetClipboardViewer are what CLIPBRD.EXE uses
 * to show the contents live, and ClipBook Viewer is the application that
 * asked. The chain is held HALF by the programs, which is its whole
 * shape: the system knows only the FIRST viewer, and each viewer keeps
 * the handle SetClipboardViewer handed back and passes the message on
 * itself. So the system's part is one handle and three moments - a
 * viewer joining, a viewer leaving, and the contents changing.
 */

#include "clipboard.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "win16kernel.h"
#include "serial.h"

#define CB_MAX      16          /* formats held at once */
/*
 * Registered format names. 16 was a limit chosen here, and Word 6 with
 * OLE 2 under it registers more than that before it opens a window - and
 * a refused "Link" is what it reported as not enough memory to run.
 * 3.1 kept these as atoms in a range of 16384; 256 is plenty below that.
 */
#define CB_NAMED    256
#define CB_NAMELEN  32

struct cb_entry {
    UINT     format;
    HANDLE16 data;
};

static struct cb_entry g_cb[CB_MAX];
static int             g_count;

static struct {
    UINT format;
    char name[CB_NAMELEN];
} g_named[CB_NAMED];
static int  g_nnamed;

static HWND g_open;             /* the window that has it open */
static HWND g_owner;            /* the window that last emptied it */
static int  g_is_open;
static HWND g_viewer;           /* the FIRST viewer; the rest is theirs */
static int  g_changed;          /* the contents changed while open */

/* ------------------------------------------------------------------ */

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (!src) { dst[0] = 0; return; }
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static int str_eq_nocase(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return 0;
    }
    return *a == *b;
}

void clipboard_init(void)
{
    g_count = 0;
    g_nnamed = 0;
    g_open = 0;
    g_owner = 0;
    g_is_open = 0;
    g_viewer = 0;
    g_changed = 0;
}

/*
 * **THE CONTENTS CHANGED, SO THE FIRST VIEWER IS TOLD AT THE CLOSE**,
 * which is when Windows told it: a program that empties the clipboard
 * and puts three formats on it is one change rather than four, and a
 * viewer redrawing between the second and the third would show half of
 * it. The viewer passes the message down its own chain.
 */
static void cb_notify(void)
{
    if (g_viewer && win_get(g_viewer))
        SendMessage(g_viewer, WM_DRAWCLIPBOARD, 0, 0);
}

HWND SetClipboardViewer(HWND hwnd)
{
    HWND prev = g_viewer;

    if (!hwnd || !win_get(hwnd)) return 0;
    g_viewer = hwnd;
    kprintf("clip: window %d is the clipboard viewer, before it %d\n",
            (int)hwnd, (int)prev);

    /* A viewer joining is told at once, which is how it draws what is
       already there rather than waiting for the next change. */
    SendMessage(hwnd, WM_DRAWCLIPBOARD, 0, 0);
    return prev;
}

HWND GetClipboardViewer(void)
{
    return g_viewer;
}

/*
 * **LEAVING IS ANNOUNCED TO THE HEAD OF THE CHAIN**, because only the
 * viewer just before the one leaving holds its handle - and nobody but
 * the chain itself knows which viewer that is. WM_CHANGECBCHAIN carries
 * the window leaving and the one after it; a viewer whose next is the
 * one leaving takes the next instead, and every other passes it on.
 */
BOOL ChangeClipboardChain(HWND remove, HWND next)
{
    BOOL r = FALSE;

    if (!g_viewer) return FALSE;
    if (win_get(g_viewer))
        r = (BOOL)SendMessage(g_viewer, WM_CHANGECBCHAIN, (WPARAM)remove,
                              (LPARAM)next);
    if (g_viewer == remove) g_viewer = next;
    return r;
}

/*
 * A viewer destroyed without leaving the chain takes the rest of the
 * chain with it, which is what Windows did too; what must not happen is
 * the handle outliving the window, because handles are reused and the
 * next window given this one would be told about every clipboard change.
 */
void clip_window_gone(HWND h)
{
    if (g_viewer == h) {
        kprintf("clip: viewer %d destroyed without leaving the chain\n",
                (int)h);
        g_viewer = 0;
    }
    if (g_owner == h) g_owner = 0;
    if (g_is_open && g_open == h) {
        g_is_open = 0;
        g_open = 0;
    }
}

/* ------------------------------------------------------------------ */

BOOL OpenClipboard(HWND hwnd)
{
    /*
     * **ALREADY OPEN IS A REFUSAL, EVEN TO THE SAME WINDOW.** Windows
     * answered FALSE, and a program that opens twice and closes once
     * leaves it locked for everybody - which is exactly the bug the
     * refusal exists to make visible rather than to absorb.
     */
    if (g_is_open) return FALSE;

    g_is_open = 1;
    g_open = hwnd;
    return TRUE;
}

BOOL CloseClipboard(void)
{
    if (!g_is_open) return FALSE;

    g_is_open = 0;
    g_open = 0;
    if (g_changed) {
        g_changed = 0;
        cb_notify();
    }
    return TRUE;
}

HWND GetOpenClipboardWindow(void)
{
    return g_is_open ? g_open : 0;
}

HWND GetClipboardOwner(void)
{
    return g_owner;
}

/*
 * **NOT EVERY FORMAT IS GLOBAL MEMORY.** CF_BITMAP and CF_PALETTE carry
 * a GDI OBJECT, which DeleteObject releases and GlobalFree does not
 * know - and freeing one as a block was what this file did for every
 * format until 17.7, when Paintbrush became the first program here to
 * put a bitmap on the clipboard. It has to be a bitmap rather than a
 * DIB for a reason of this kernel's own: a CF_DIB is one global block,
 * a global block is at most 64K here, and a cutout of 150 by 150 at
 * 24 bits is already more than that. A GDI object has no such ceiling.
 *
 * There is no sweep of a task's GDI objects when it ends, so a bitmap
 * handed over here outlives the program that made it - which is what
 * the clipboard is for.
 */
static void cb_release(UINT format, HANDLE16 data)
{
    if (!data) return;
    if (format == CF_BITMAP || format == CF_PALETTE)
        DeleteObject((HGDIOBJ)data);
    else
        W16GlobalFree(data);
}

/* ------------------------------------------------------------------ */

BOOL EmptyClipboard(void)
{
    int i;

    if (!g_is_open) return FALSE;

    /*
     * **THE MEMORY IS FREED HERE AND NOWHERE ELSE**, which is the other
     * half of SetClipboardData taking ownership. A program that emptied
     * the clipboard and then freed what it had put there would be
     * freeing the same block twice.
     */
    for (i = 0; i < g_count; i++)
        cb_release(g_cb[i].format, g_cb[i].data);

    g_count = 0;
    g_changed = 1;

    /* Emptying it is what makes the emptier the OWNER, which is how a
       program learns it is being asked to render something later. */
    g_owner = g_open;
    return TRUE;
}

HANDLE16 SetClipboardData(UINT format, HANDLE16 data)
{
    int i;

    if (!g_is_open) return 0;

    if (!data) {
        /* Delayed rendering - see the header. Refused rather than
           accepted, because accepting it is a paste that produces
           nothing and says nothing. */
        kprintf("clip: format %u offered for later rendering, refused\n",
                (uint32_t)format);
        return 0;
    }

    for (i = 0; i < g_count; i++) {
        if (g_cb[i].format != format) continue;
        cb_release(format, g_cb[i].data);
        g_cb[i].data = data;
        g_changed = 1;
        return data;
    }

    if (g_count >= CB_MAX) {
        kprintf("clip: %d formats already, format %u refused\n",
                CB_MAX, (uint32_t)format);
        return 0;
    }

    g_cb[g_count].format = format;
    g_cb[g_count].data = data;
    g_count++;
    g_changed = 1;
    return data;
}

HANDLE16 GetClipboardData(UINT format)
{
    int i;

    if (!g_is_open) return 0;

    for (i = 0; i < g_count; i++)
        if (g_cb[i].format == format) return g_cb[i].data;

    return 0;
}

BOOL IsClipboardFormatAvailable(UINT format)
{
    int i;

    /*
     * **THIS ONE DOES NOT NEED THE CLIPBOARD OPEN**, which is not an
     * oversight: it is how a program decides whether to grey its Paste
     * item, and it is called from WM_INITMENU where opening the
     * clipboard would be wrong.
     */
    for (i = 0; i < g_count; i++)
        if (g_cb[i].format == format) return TRUE;

    return FALSE;
}

int CountClipboardFormats(void)
{
    return g_count;
}

UINT EnumClipboardFormats(UINT after)
{
    int i;

    if (!g_is_open) return 0;
    if (!after) return g_count ? g_cb[0].format : 0;

    for (i = 0; i < g_count; i++)
        if (g_cb[i].format == after)
            return (i + 1 < g_count) ? g_cb[i + 1].format : 0;

    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * A registered format is a NAME two programs agree on, turned into a
 * number they can both use. Registering the same name twice gives the
 * same number, which is the whole mechanism: neither program has to
 * have run first.
 */
UINT RegisterClipboardFormat(const char *name)
{
    int i;

    if (!name || !name[0]) return 0;

    for (i = 0; i < g_nnamed; i++)
        if (str_eq_nocase(g_named[i].name, name))
            return g_named[i].format;

    if (g_nnamed >= CB_NAMED) {
        kprintf("clip: %d registered formats already, \"%s\" refused\n",
                CB_NAMED, name);
        return 0;
    }

    /* 0xC000 upwards is the range the SDK reserves for these. */
    g_named[g_nnamed].format = (UINT)(0xC000 + g_nnamed);
    str_copy(g_named[g_nnamed].name, name, CB_NAMELEN);
    g_nnamed++;
    return g_named[g_nnamed - 1].format;
}

int GetClipboardFormatName(UINT format, char *buf, int max)
{
    int i, n = 0;

    if (!buf || max <= 0) return 0;
    buf[0] = 0;

    for (i = 0; i < g_nnamed; i++) {
        if (g_named[i].format != format) continue;
        str_copy(buf, g_named[i].name, max);
        while (buf[n]) n++;
        return n;
    }

    /*
     * A predefined format has no name to return, which is documented
     * and is why this answers zero rather than inventing "CF_TEXT".
     */
    return 0;
}

/*
 * A bitmap and a block put on the clipboard and emptied away, each of
 * which has to go the way of its own kind. Nothing at boot puts a
 * bitmap on the clipboard - Paintbrush is the only caller - so without
 * this the release of one is checked by nobody.
 *
 * The control is the block: a check that the bitmap is gone would pass
 * on a clipboard that freed nothing and deleted everything, so the
 * block's going by GlobalFree is asserted beside it, and the bitmap
 * being READ BACK before the empty says the format was kept at all.
 */
int clip_selftest(void)
{
    HDC screen = GetDC(0);
    HBITMAP b = CreateCompatibleBitmap(screen, 4, 4);
    HANDLE16 g = W16GlobalAlloc(0, 16);
    int score = 0;

    ReleaseDC(0, screen);
    if (!b || !g || !OpenClipboard(0)) {
        kprintf("clip: SELFTEST WRONG, nothing to put on it\n");
        return 0;
    }
    EmptyClipboard();
    SetClipboardData(CF_BITMAP, b);
    SetClipboardData(CF_TEXT, g);

    /* 1. Both are there to be read back. */
    if (GetClipboardData(CF_BITMAP) == b &&
        GetClipboardData(CF_TEXT) == g) score |= 1 << 0;

    EmptyClipboard();
    CloseClipboard();

    /* 2. The bitmap went as a GDI object. */
    if (gdi_object_kind(b) == GDIK_NONE) score |= 1 << 1;

    /* 3. And the block as global memory. */
    if (W16GlobalSize(g) == 0) score |= 1 << 2;

    kprintf("clip: selftest %s, %d of 7\n", score == 7 ? "OK" : "WRONG",
            score);
    return score;
}
