/*
 * window.c - window classes, the window list and invalidation.
 *
 * Windows form a tree. A window's rectangle is always in screen
 * coordinates, even for a child, so hit testing and painting need no
 * conversion; moving a parent offsets its descendants instead. The z order
 * is per-parent rather than global, which is what keeps a group of children
 * together with their parent when the top-level windows are shuffled: a
 * child can never come out in front of a window its parent is behind.
 *
 * Clipping is still one rectangle per DC, so a window cannot paint without
 * painting over anything above it. The interim answer is in invalidate():
 * invalidating a window also invalidates the windows above that overlap it,
 * and everything repaints back to front. That costs redundant painting and
 * is exactly the cost the y-sorted band list in CLAUDE.md would remove.
 */

#include "winsock16.h"
#include "task.h"
#include "mci.h"
#include "mmio.h"
#include "olesvr.h"
#include "olecli.h"
#include "mmsys.h"
#include "midi.h"
#include "comm.h"
#include "seg.h"
#include "kalloc.h"
#include "user.h"
#include "window.h"
#include "mdi.h"
#include "icon.h"
#include "fb.h"
#include "wintimer.h"
#include "wing.h"
#include "control.h"
#include "caret.h"
#include "scroll.h"
#include "clipboard.h"
#include "dialog.h"
#include "hook.h"
#include "ps2.h"
#include "registry.h"
#include "metafile.h"
#include "atom.h"
#include "nedll.h"
#include "gdiobj.h"
#include "win16.h"
#include "serial.h"
#include "win16kernel.h"

/* Office 4.2's Word and Excel register about sixty between them, and
   run at once since tasks do. */
#define MAX_CLASSES  256

/*
 * **A DIALOG IS A WINDOW PER CONTROL**, which is what raised this from
 * 32 in 16.8: the shell holds a handful of windows and one ordinary
 * template dialog holds a dozen more, all at once and all on top of
 * whatever raised it. Running out is a refusal rather than a crash, but
 * a refusal halfway through building a dialog produces one with some of
 * its controls missing and no indication why.
 */

struct wndclass {
    int       in_use;
    char      name[32];
    WNDPROC   proc;
    DWORD     proc16;         /* far address, when the procedure is 16-bit */
    HBRUSH    background;
    UINT      style;
    int       wnd_extra;        /* cbWndExtra, in bytes */

    /* cbClsExtra, and the words themselves. Shared by every window of
       the class, which is the whole difference from the window's own. */
    int       cls_extra;
    WORD      extra[CLS_EXTRA_WORDS];

    /*
     * All three are READ now, and this said they were not until 16.45 -
     * which is "a note is not a test" with nothing at stake but the
     * reader, because the note was written in 16.1 and each field
     * acquired its caller in a later milestone without the sentence
     * above being revisited. Who reads them, so that the next change
     * knows what it would break:
     *
     *   icon    DefWindowProc's WM_PAINT, which is what draws a
     *           minimised APPLICATION - the system draws that, where
     *           9.5 decided the shell's own iconic windows paint
     *           themselves. 16.27.
     *   cursor  WM_SETCURSOR, and of wParam's class rather than the
     *           handler's, which is the bug 16.34 found. For the
     *           applications that ship it is the only route onto the
     *           screen: PBRUSH calls SetCursor not once.
     *   module  a window's instance falls back to its class's, which is
     *           how an SS_ICON static finds an icon in its own
     *           program's resources. 16.27.
     */
    WORD      icon, cursor, module;
    int       task;             /* which task registered it */

    /*
     * **A CLASS CAN NAME A MENU, AND THAT IS HOW MOST PROGRAMS GOT
     * ONE.** `lpszMenuName` was read out of the WNDCLASS since 16.1 and
     * thrown away, so a program that never calls LoadMenu at all -
     * which is the ordinary case, SOL.EXE among them - got a window
     * with no menu bar and nothing said so.
     *
     * The far pointer is kept rather than the menu, because loading it
     * needs the instance a WINDOW is created with and not the one the
     * class was registered with. Zero for a native class, which names
     * its menu by building one.
     */
    DWORD     menu16;
};

static struct wndclass g_classes[MAX_CLASSES];
static struct window   g_windows[MAX_WINDOWS];

static int  g_next_z = 1;
/*
 * **A NEW CHILD GOES BENEATH ITS SIBLINGS**, counted down from here, and
 * a new top-level window in front of its own. That is Windows: a
 * dialog's tab order is its controls' z order with the first control
 * in the template on top, which can only be if each later one goes
 * under. It is invisible until two siblings overlap - and the
 * Multimedia Catalog's last button, a blank one made after Contents and
 * moved half over it, came out on top here as a white square through
 * the word.
 */
static int  g_low_z = 0;
static HWND g_active;

/*
 * **THE FOCUS IS NOT THE ACTIVATION**, and 16.8 is where that stopped
 * being a distinction without a difference. A window is ACTIVE when it
 * owns the caption bar; it has the FOCUS when it receives keystrokes. In
 * 3.x those were the same window until a dialog had controls in it - the
 * dialog is active and keeps its navy caption while the button inside it
 * takes the keys.
 *
 * SetFocus was a synonym for SetActiveWindow until now, with a note
 * saying the two were being kept apart so the assumption would not be
 * baked in. This is that note being collected.
 */
static HWND g_focus;
static HWND g_capture;

/* ------------------------------------------------------------------ */

/*
 * **A CLASS NAME IS COMPARED WITHOUT REGARD TO CASE**, and this file had
 * compared it byte for byte since milestone 5.
 *
 * Nothing could see it, because every class name that had ever been
 * looked up here was spelled by the same hand that registered it - USER's
 * own six are upper case in both places, and an application's own class
 * is matched against the string it passed to RegisterClass. NOTEPAD.EXE
 * is the first program to write one of ours differently from the way we
 * wrote it: it asks for `"Edit"`, was told `usr: no class "Edit"`, and
 * lost its entire text area to a control that could not be created.
 *
 * In Windows all three of the names compared here - a class, a window's
 * text and a registered message - are ATOMS, and the atom table has
 * never been case-sensitive. So this is one rule rather than three, and
 * the function is named for what it does rather than for what it looks
 * like.
 */
static int same_name(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        int ca = *a, cb = *b;

        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (!src) { dst[0] = 0; return; }
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/*
 * **A WINDOW'S TEXT GROWS**, because a multi-line edit control's text is
 * its window text - 16.9's rule, and what makes GetDlgItemText work
 * without knowing a control's class - and a multi-line edit holds a
 * file. 256 is what a caption or a field ever needs and is what every
 * window starts with; anything larger reallocates.
 *
 * The one thing that must not happen is a window left holding a pointer
 * to memory that has been freed, so this frees the old block only after
 * the new one exists.
 */


int win_set_text(struct window *w, const char *src)
{
    int need = 1, i;

    if (!w) return 0;
    if (src) { need = 0; while (src[need]) need++; need++; }

    if (need < WIN_TEXT_MIN) need = WIN_TEXT_MIN;

    if (need > w->text_max) {
        char *bigger = (char *)kalloc((uint32_t)need);

        if (!bigger) return 0;
        if (w->text) kfree(w->text);
        w->text = bigger;
        w->text_max = need;
    }

    if (!w->text) return 0;
    for (i = 0; src && src[i] && i < w->text_max - 1; i++) w->text[i] = src[i];
    w->text[i] = 0;

    /*
     * **AN EDIT CONTROL'S CASE STYLE APPLIES TO TEXT IT IS GIVEN, NOT
     * ONLY TO TEXT TYPED INTO IT.** ES_LOWERCASE and ES_UPPERCASE convert
     * whatever goes in, SetWindowText and SetDlgItemText included.
     * Acrobat 2.0's installer puts its source path into a lower-case
     * field and reads it back: its drive is the letter minus 60h, so
     * "H:" came back as drive E8h and it said the path did not exist.
     */
    if ((w->style & (ES_UPPERCASE | ES_LOWERCASE)) && w->cls >= 0
        && w->cls < MAX_CLASSES && g_classes[w->cls].in_use) {
        const char *n = g_classes[w->cls].name;

        if ((n[0] | 0x20) == 'e' && (n[1] | 0x20) == 'd'
            && (n[2] | 0x20) == 'i' && (n[3] | 0x20) == 't' && !n[4]) {
            for (i = 0; w->text[i]; i++) {
                char c = w->text[i];

                if ((w->style & ES_UPPERCASE) && c >= 'a' && c <= 'z')
                    w->text[i] = (char)(c - 32);
                else if ((w->style & ES_LOWERCASE) && c >= 'A' && c <= 'Z')
                    w->text[i] = (char)(c + 32);
            }
        }
    }
    return 1;
}

/*
 * Room for `need` bytes, keeping what is there. What a multi-line edit
 * control calls when the text it is holding outgrows its buffer.
 */
int win_grow_text(struct window *w, int need)
{
    char *bigger;
    int i;

    if (!w) return 0;
    if (need <= w->text_max) return 1;

    bigger = (char *)kalloc((uint32_t)need);
    if (!bigger) return 0;

    for (i = 0; w->text && w->text[i] && i < w->text_max - 1; i++)
        bigger[i] = w->text[i];
    bigger[i] = 0;

    if (w->text) kfree(w->text);
    w->text = bigger;
    w->text_max = need;
    return 1;
}

static void win_free_text(struct window *w)
{
    if (w->text) kfree(w->text);
    w->text = 0;
    w->text_max = 0;
}

/*
 * The context whose queue takes a window's messages and whose stack its
 * procedure runs on - its creating task's, or the system's when that
 * task has no context of its own. See task.h.
 */
int win_ctx(HWND h)
{
    struct window *w = win_get(h);

    return w ? task_ctx(w->task) : 0;
}

struct window *win_get(HWND h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= MAX_WINDOWS || !g_windows[i].in_use) return NULL;
    return &g_windows[i];
}

BOOL IsWindow(HWND h)
{
    return win_get(h) != NULL;
}

BOOL IsWindowVisible(HWND h)
{
    struct window *w = win_get(h);
    return w && (w->style & WS_VISIBLE) ? TRUE : FALSE;
}

/*
 * **A WINDOW THAT IS NOT ON THE SCREEN HAS NOTHING TO DRAW ON**, which
 * is what an empty visible region meant in 3.x: a program may GetDC a
 * hidden window and draw, and nothing appears. Here the DC was aimed at
 * the window's rectangle whatever its state, so drawing reached the
 * screen wherever a hidden window happened to be - and a combo box's
 * list is a hidden pop-up that has never been placed, so a Down arrow in
 * a closed combo drew the list's new selection at the screen's top left
 * corner. Character Map found it in 17.9, being the first program here
 * whose font combo is worked from the keyboard.
 *
 * The window AND every ancestor, because a child of a hidden parent is
 * no more on the screen than the parent is.
 *
 * **AND THE FRAME ASKS IT TOO.** GetDC was the first door and
 * wm_paint_nonclient the second, which paints the chrome on the whole
 * screen: the hidden list's scroll bar is redrawn through it when its
 * thumb moves, and it drew a sixteen-pixel bar at that same corner
 * after GetDC had been closed. One question with one home, because
 * two copies of "is this on the screen" are two answers.
 */
int win_on_screen(HWND hwnd)
{
    struct window *w = win_get(hwnd);

    while (w) {
        if (!(w->style & WS_VISIBLE)) return 0;
        if (!w->parent) return 1;
        w = win_get(w->parent);
        /*
         * **AND NOTHING INSIDE AN ICON IS ON THE SCREEN.** A minimised
         * window is its icon and nothing else, so its children are not
         * drawn and not hit - which is what 3.x did and this did not:
         * Recorder's main window is a list box filling its client area,
         * and minimised (it minimises itself to record, 17.9) the list
         * box went on painting a white block over the icon's caption.
         */
        if (w && (w->style & WS_MINIMIZE)) return 0;
    }
    return 0;
}

BOOL IsIconic(HWND h)
{
    struct window *w = win_get(h);
    return w && (w->style & WS_MINIMIZE) ? TRUE : FALSE;
}

/*
 * **FIVE OF THE TWENTY-FOUR IMPORT THIS AND FOUR OF THOSE FIVE RUN
 * HERE** - CLOCK, CONTROL, TERMINAL and WINHELP - which is the
 * measurement that chose 16.42 over the other things still on the
 * "still missing" list. A program that asks whether it is maximised is
 * a program for which maximising is not hypothetical.
 *
 * It answered a flat zero until now, with a note beside it saying that
 * was "a true answer rather than a stub, and it stops being one the
 * moment maximising works". This is that moment, and the note is what
 * made it cheap to find.
 */
BOOL IsZoomed(HWND h)
{
    struct window *w = win_get(h);
    return w && (w->style & WS_MAXIMIZE) ? TRUE : FALSE;
}

UINT win_class_style(HWND h)
{
    struct window *w = win_get(h);
    return w ? g_classes[w->cls].style : 0;
}

/* The name of the class a window was created from. The pointer is into
   the class table, which outlives every window. */
const char *win_class_of(HWND h)
{
    struct window *w = win_get(h);
    return w ? g_classes[w->cls].name : NULL;
}

/*
 * The extra bytes, and the window fields the negative indices name. An
 * index is a BYTE offset, as the SDK's is, so a class asking for four
 * bytes indexes them 0 and 2 rather than 0 and 1.
 */
static WORD *extra_word(struct window *w, int index)
{
    if (index < 0 || (index & 1) || index + 2 > w->extra_bytes) return NULL;
    return &w->extra[index / 2];
}

WORD GetWindowWord(HWND h, int index)
{
    struct window *w = win_get(h);
    WORD *p;

    if (!w) return 0;

    switch (index) {
    case GWW_HWNDPARENT: return (WORD)w->parent;
    case GWW_ID:         return (WORD)w->id;
    case GWW_HINSTANCE:  return w->instance;
    default: break;
    }

    p = extra_word(w, index);
    if (!p) {
        kprintf("usr: GetWindowWord %d on window %d, out of range\n",
                index, (int)h);
        return 0;
    }
    return *p;
}

WORD SetWindowWord(HWND h, int index, WORD value)
{
    struct window *w = win_get(h);
    WORD *p, prev;

    if (!w) return 0;

    p = extra_word(w, index);
    if (!p) {
        kprintf("usr: SetWindowWord %d on window %d, out of range\n",
                index, (int)h);
        return 0;
    }
    prev = *p;
    *p = value;
    return prev;
}

/*
 * The marker a native class's procedure is handed out as, carrying the
 * class - see WNDPROC_IS_NATIVE in user.h for why it has to.
 */
static DWORD native_marker(int cls)
{
    if (cls < 0 || cls >= MAX_CLASSES) return WNDPROC_NATIVE;
    return WNDPROC_NATIVE | (DWORD)(cls + 1);
}

/*
 * And back: the native procedure a marker stands for, or 0. A marker
 * with no class in it is the one handed out before the class was
 * carried, and means the window's own class, as it always did.
 */
WNDPROC win_native_proc(DWORD marker, HWND h)
{
    int cls = (int)(marker & 0xFFFF) - 1;

    if (!WNDPROC_IS_NATIVE(marker)) return 0;
    if (cls >= 0 && cls < MAX_CLASSES && g_classes[cls].in_use
        && g_classes[cls].proc)
        return g_classes[cls].proc;
    return win_class_proc(h);
}

LONG GetWindowLong(HWND h, int index)
{
    struct window *w = win_get(h);

    if (!w) return 0;
    if (index == GWL_STYLE) return (LONG)w->style;
    /* The extended style: CreateWindowEx's, or what was set here. The
       Visual Basic 3 runtime reads and writes it on every form. */
    if (index == GWL_EXSTYLE) return (LONG)w->exstyle;

    /*
     * **THE WINDOW PROCEDURE, WHICH IS WHAT SUBCLASSING READS.** A
     * 16-bit one is a far address and goes back as it is; a native one
     * has no sixteen-bit address at all, so what goes back is the
     * marker `WNDPROC_NATIVE` - see user.h, and W16CallWindowProc,
     * which turns it back into DefWindowProc.
     */
    if (index == GWL_WNDPROC)
        return (LONG)(w->proc16 ? w->proc16 : native_marker(w->cls));
    if (index == GWL_HWNDPARENT) return (LONG)w->parent;
    if (index == GWL_ID)         return (LONG)w->id;

    /* Two consecutive extra words, low first, the way a far pointer or a
       LONG is laid out in memory. */
    {
        WORD *lo = extra_word(w, index);
        WORD *hi = extra_word(w, index + 2);

        if (!lo || !hi) {
            kprintf("usr: GetWindowLong %d on window %d, out of range\n",
                    index, (int)h);
            return 0;
        }
        return (LONG)((DWORD)*lo | ((DWORD)*hi << 16));
    }
}

LONG SetWindowLong(HWND h, int index, LONG value)
{
    struct window *w = win_get(h);
    WORD *lo, *hi;
    LONG prev;

    if (!w) return 0;

    /* The extended style is kept as given; the one bit this kernel acts
       on after creation, accepting dropped files, follows it. */
    if (index == GWL_EXSTYLE) {
        prev = (LONG)w->exstyle;
        w->exstyle = (DWORD)value;
        w->accept_files = (value & WS_EX_ACCEPTFILES) ? 1 : 0;
        return prev;
    }

    /*
     * **SUBCLASSING A WINDOW IS REPLACING ITS PROCEDURE, WHICH IS WHAT
     * THIS DOES AND WHY IT HAS TO WORK IN BOTH DIRECTIONS.** A program
     * puts a 16-bit procedure on a window this kernel made - a BUTTON,
     * say - and the message path has to reach the new one, which it
     * does because it checks `proc16` first.
     *
     * Putting the marker back is how a program UNSUBCLASSES, and it has
     * to leave the window with its native procedure rather than with a
     * far address of 0xFFFF0000 that nothing can call.
     */
    if (index == GWL_WNDPROC) {
        prev = (LONG)(w->proc16 ? w->proc16 : native_marker(w->cls));
        if (WNDPROC_IS_NATIVE(value)) {
            WNDPROC p = win_native_proc((DWORD)value, h);

            w->proc16 = 0;
            if (p) w->proc = p;
        } else {
            w->proc16 = (DWORD)value;
        }
        return prev;
    }
    if (index == GWL_STYLE) {
        prev = (LONG)w->style;
        w->style = (DWORD)value;
        return prev;
    }

    lo = extra_word(w, index);
    hi = extra_word(w, index + 2);
    if (!lo || !hi) {
        kprintf("usr: SetWindowLong %d on window %d, out of range\n",
                index, (int)h);
        return 0;
    }

    prev = (LONG)((DWORD)*lo | ((DWORD)*hi << 16));
    *lo = (WORD)((DWORD)value & 0xFFFF);
    *hi = (WORD)(((DWORD)value >> 16) & 0xFFFF);
    return prev;
}

/* ------------------------------------------------------------------ */

/*
 * The body both RegisterClass and win_register_class16 share.
 *
 * Exactly one of `proc` and `proc16` is set: a class registered by our own
 * native code has a C function pointer, one registered by a 1993 program
 * has a far address. Everything else about a class is the same either way,
 * which is why the split is two callers rather than two tables.
 */
#define CS_GLOBALCLASS_ 0x4000      /* a class any module may use */

static ATOM register_class(const char *name, WNDPROC proc, DWORD proc16,
                           HBRUSH background, UINT style, int wnd_extra,
                           int cls_extra, DWORD menu16,
                           HICON icon, HCURSOR cursor, WORD module)
{
    int i;

    if (cls_extra < 0 || cls_extra > CLS_EXTRA_WORDS * 2) cls_extra = 0;

    if (!name || (!proc && !proc16)) return 0;

    /*
     * **A CLASS BELONGS TO THE MODULE THAT REGISTERED IT**, unless it is
     * global: two modules may each have their own class of one name, and
     * CreateWindow tells them apart by the instance it is given. Office
     * 4.2's setup libraries are what showed it - OFF42_BB.DLL and
     * PP4_BB.DLL both register "BBMPGNGK", and the second was refused,
     * so its LibMain answered 0. What is still refused is a name the
     * same module already has, and one of the system's own classes,
     * which are registered with no module at all.
     */
    for (i = 0; i < MAX_CLASSES; i++) {
        if (g_classes[i].in_use && same_name(g_classes[i].name, name)
            && (g_classes[i].module == module || !g_classes[i].module
                || !module || (g_classes[i].style & CS_GLOBALCLASS_))) {
            kprintf("usr: class \"%s\" already registered\n", name);
            return 0;
        }
    }

    if (wnd_extra < 0 || wnd_extra > WND_EXTRA_WORDS * 2) {
        kprintf("usr: class \"%s\" wants %d extra bytes, the limit is %d\n",
                name, wnd_extra, WND_EXTRA_WORDS * 2);
        return 0;
    }

    for (i = 0; i < MAX_CLASSES; i++) {
        if (g_classes[i].in_use) continue;

        g_classes[i].in_use     = 1;
        g_classes[i].proc       = proc;
        g_classes[i].proc16     = proc16;
        g_classes[i].background = background;
        g_classes[i].style      = style;
        g_classes[i].wnd_extra  = wnd_extra;
        g_classes[i].cls_extra  = cls_extra;
        /*
         * **THE CLASS ICON WAS READ AND THROWN AWAY UNTIL 16.27**, which
         * cost nothing while an HICON was an index into two drawn
         * pictures and nothing drew one. It is what a minimised window
         * shows, which is the whole reason a program registers one -
         * and a window that is told to become an icon and has none
         * leaves a hole in the desktop.
         */
        g_classes[i].icon       = icon;
        g_classes[i].cursor     = cursor;
        g_classes[i].module     = module;
        g_classes[i].task       = task_cur();
        g_classes[i].menu16     = menu16;
        {
            int k;
            for (k = 0; k < CLS_EXTRA_WORDS; k++) g_classes[i].extra[k] = 0;
        }
        str_copy(g_classes[i].name, name, (int)sizeof(g_classes[i].name));

        if (style & CS_CLASSDC)
            kprintf("usr: class \"%s\" asked for CS_CLASSDC, which is one "
                    "DC shared by every window of it - not here\n",
                    name);

        /*
         * The cursor is named because 16.34 is the first milestone in
         * which it does anything, and "which of a program's classes
         * carries one" is the first question asked of a program whose
         * pointer looks wrong. 16.30's rule: name the thing rather than
         * the fact that there is one.
         */
        kprintf("usr: class \"%s\" registered as atom %d%s%s%s\n",
                g_classes[i].name, i + 1,
                style & CS_DBLCLKS ? ", double clicks" : "",
                proc16 ? ", 16-bit window procedure" : "",
                menu16 ? ", a menu of its own" : "");
        if (cursor)
            kprintf("usr:   and a %dx%d cursor\n",
                    icon_width((HICON)cursor), icon_height((HICON)cursor));
        if (style & CS_OWNDC) kprintf("usr:   and a DC of its own\n");
        return (ATOM)(i + 1);
    }

    kprintf("usr: class table full\n");
    return 0;
}

/*
 * **THE CLASS'S OWN EXTRA BYTES, WHICH ARE NOT THE WINDOW'S.** Every
 * window of the class shares them, which is what a program keeps one
 * cached brush or one loaded bitmap in rather than one per window - and
 * it is why the two calls exist side by side and are so easy to
 * confuse.
 *
 * The negative indices name the class's own fields, exactly as the
 * negative window-word indices name the window's, and the rule that
 * made those cheap to get right applies here unchanged: **the index is
 * in BYTES and an odd one is refused rather than rounded**, because a
 * caller reading half of two fields is a bug that reports itself as
 * something else. See 16.8, where the SDK's own spelling invited it.
 */
WORD win_class_word(HWND h, int index)
{
    struct window *w = win_get(h);
    struct wndclass *c;

    if (!w || w->cls < 0) return 0;
    c = &g_classes[w->cls];

    switch (index) {
    case GCW_HBRBACKGROUND: return (WORD)c->background;
    case GCW_STYLE:         return (WORD)c->style;
    case GCW_CBWNDEXTRA:    return (WORD)c->wnd_extra;
    case GCW_CBCLSEXTRA:    return (WORD)c->cls_extra;

    /*
     * The class icon, cursor and module, which are remembered and
     * nothing here reads: a minimised window paints its own picture -
     * 9.5's decision - and there is one cursor. Remembering them is what
     * a program that sets one and reads it back requires, and it is
     * what stops a perfectly ordinary call printing "out of range".
     */
    case GCW_HICON:         return c->icon;
    case GCW_HCURSOR:       return c->cursor;
    case GCW_HMODULE:       return c->module;

    /*
     * **GCL_WNDPROC, -24, READ AS TWO WORDS** - -24 the low and -22 the
     * high - which is how Office 4.2's setup compares a dialog's class
     * procedure with the one it expects, and how it decided a perfectly
     * good dialog was "not CHILD of frame" while both answered "out of
     * range". A native class answers the marker GetClassInfo and
     * GetWindowLong already hand out, so the three agree.
     */
    case -24: return (WORD)(c->proc16 ? c->proc16 : native_marker(w->cls));
    case -22: return (WORD)((c->proc16 ? c->proc16 : native_marker(w->cls)) >> 16);
    default:
        break;
    }

    if (index < 0 || (index & 1) || index + 2 > c->cls_extra) {
        kprintf("usr: GetClassWord %d out of range\n", index);
        return 0;
    }
    return c->extra[index / 2];
}

WORD win_set_class_word(HWND h, int index, WORD value)
{
    struct window *w = win_get(h);
    struct wndclass *c;
    WORD prev;

    if (!w || w->cls < 0) return 0;
    c = &g_classes[w->cls];

    if (index == GCW_HBRBACKGROUND) {
        prev = (WORD)c->background;
        c->background = (HBRUSH)value;
        return prev;
    }
    if (index == GCW_HICON) {
        prev = c->icon;   c->icon   = value;  return prev;
    }
    if (index == GCW_HCURSOR) {
        prev = c->cursor; c->cursor = value;  return prev;
    }
    if (index == GCW_HMODULE) {
        prev = c->module; c->module = value;  return prev;
    }

    if (index < 0 || (index & 1) || index + 2 > c->cls_extra) {
        kprintf("usr: SetClassWord %d out of range\n", index);
        return 0;
    }
    prev = c->extra[index / 2];
    c->extra[index / 2] = value;
    return prev;
}

ATOM RegisterClass(const WNDCLASS *wc)
{
    if (!wc) return 0;
    return register_class(wc->lpszClassName, wc->lpfnWndProc, 0,
                          wc->hbrBackground, wc->style, wc->cbWndExtra,
                          wc->cbClsExtra, 0,
                          wc->hIcon, wc->hCursor, 0);
}

/*
 * The same, for a class a 1993 program registered. It arrives already
 * unpacked, because the WNDCLASS a Win16 caller passes is not this one:
 * ours holds 64-bit pointers where the program's holds far pointers, so
 * win16user.c reads its fields out and hands over the pieces.
 */
ATOM win_register_class16(const char *name, DWORD proc16, HBRUSH background,
                          UINT style, int wnd_extra, int cls_extra,
                          DWORD menu16, HICON icon, HCURSOR cursor,
                          WORD module)
{
    return register_class(name, NULL, proc16, background, style, wnd_extra,
                          cls_extra, menu16, icon, cursor, module);
}

DWORD win_class_menu16(const char *name)
{
    int i;

    if (!name) return 0;
    for (i = 0; i < MAX_CLASSES; i++)
        if (g_classes[i].in_use && same_name(g_classes[i].name, name))
            return g_classes[i].menu16;
    return 0;
}

/*
 * A 16-bit task has ended, so everything it owns goes with it.
 *
 * **A WINDOW CANNOT OUTLIVE THE CODE THAT ANSWERS FOR IT.** Its window
 * procedure is 16-bit code in a module that is no longer running, and
 * the message loop does not know that - so it goes on routing messages
 * to it, and every one reaches a procedure with no task to run on. The
 * first version of this printed a line each time and produced five
 * hundred thousand of them in one boot, which is how it was found.
 *
 * That is not a Win16 peculiarity. Windows destroyed a task's windows
 * and unregistered its classes when the task exited, for exactly this
 * reason: the window is a handle to code, and the code is gone.
 *
 * "Everything with a 16-bit procedure" was precisely the set for as long
 * as one task ran at a time. Since Office 4.2 several do - Office
 * Manager starts Word and is still there - so every table below records
 * the task that made an entry and gives back that task's alone. See
 * task.h.
 *
 * **AND IT WAS NOT PRECISELY THE SET EVEN WITH ONE TASK.** A modeless
 * dialog's class is `#32770`, whose window procedure is DefDlgProc and
 * is OURS; the task's code is one level further in, in the dialog
 * procedure DefDlgProc calls. So nothing here could see it, PIFEDIT
 * left thirty-six windows standing, and a later program was eventually
 * called at one of their procedures. `dlg_task_ended` is that half -
 * see dialog.c, where the whole failure is written down.
 */
/* The classes a library registered, released as it unloads - the other
   half of the rule in win_task_ended. Its windows went with the tasks
   that made them. */
void win_module_gone(WORD module)
{
    int i;

    if (!module) return;
    for (i = 0; i < MAX_CLASSES; i++) {
        if (!g_classes[i].in_use || !g_classes[i].proc16) continue;
        if (g_classes[i].module != module) continue;
        g_classes[i].in_use = 0;
        g_classes[i].proc16 = 0;
        g_classes[i].menu16 = 0;
    }
}

/* The same for a 32-bit library, whose classes carry no module: each one
   whose procedure `gone` says lies in the library. Win32s ran on 3.1's
   USER, which released a library's classes as it was freed - and a
   Photoshop plug-in registers its classes each time it runs, after
   Photoshop has loaded and freed it once to read what it is. */
int win_classes_gone(int (*gone)(DWORD proc16))
{
    int i, n = 0;

    for (i = 0; i < MAX_CLASSES; i++) {
        if (!g_classes[i].in_use || !g_classes[i].proc16) continue;
        if (!gone(g_classes[i].proc16)) continue;
        g_classes[i].in_use = 0;
        g_classes[i].proc16 = 0;
        g_classes[i].menu16 = 0;
        n++;
    }
    return n;
}

void win_task_ended(int task)
{
    int i, windows = 0, classes = 0, menus, dialogs, hooks, keys, accels, libs;

    /*
     * Timers first. A timer whose window is destroyed below would go on
     * being due and posting WM_TIMER to a handle nobody answers for -
     * the same shape of leak as the window procedure itself.
     */
    for (i = 0; i < MAX_WINDOWS; i++)
        if (g_windows[i].in_use && g_windows[i].task == task)
            win_kill_timers_of(g_windows[i].handle);
    win_kill_timers_of_task(task);

    /*
     * The hooks before anything else. Destroying a window sends
     * messages, and a message that reaches a filter procedure in a
     * module which has stopped is the same failure as a window
     * procedure that does - see hook.c, where the rule is stated for
     * the third time.
     */
    hooks = hook_task_ended(task);

    /* The dialogs next, because destroying one destroys its controls
       and there is no point counting those twice. */
    dialogs = dlg_task_ended(task);

    for (i = 0; i < MAX_WINDOWS; i++) {
        if (!g_windows[i].in_use) continue;
        if (!g_windows[i].proc16 || g_windows[i].task != task) continue;
        DestroyWindow(g_windows[i].handle);
        windows++;
    }

    /*
     * **WHAT IS LEFT IS NATIVE, AND IT BECOMES THE SYSTEM'S.** A window a
     * task's call created with a procedure of ours - Help's viewer, which
     * stays open beside its caller - outlives the task by design, and
     * the task's number is about to be given to the next one.
     */
    for (i = 0; i < MAX_WINDOWS; i++)
        if (g_windows[i].in_use && g_windows[i].task == task)
            g_windows[i].task = 0;

    for (i = 0; i < MAX_CLASSES; i++) {
        if (!g_classes[i].in_use) continue;
        if (!g_classes[i].proc16 || g_classes[i].task != task) continue;
        /*
         * **A CLASS A LIBRARY REGISTERED IS THE LIBRARY'S**, and goes when
         * the library does - see win_module_gone. Released with the task
         * that happened to be running, OLE 2's LrpcWndClass went with the
         * first program that loaded COMPOBJ, while COMPOBJ stayed loaded
         * for the next and never registered it again: Excel, started
         * after PowerPoint, found no such class and faulted.
         */
        if (ne_dll_is_inst(g_classes[i].module)) {
            g_classes[i].task = 0;
            continue;
        }
        g_classes[i].in_use = 0;
        g_classes[i].proc16 = 0;
        g_classes[i].menu16 = 0;
        classes++;
    }

    /* And the menus it loaded, AFTER its windows, because destroying a
       window can still repaint the frame the menu bar is part of. */
    menus = menu_release_task16(task);

    /*
     * And any registry key it left open. Unlike everything above it,
     * this cannot be called through - nothing dispatches on an HKEY -
     * so the only hazard is the table filling. It is here because that
     * is still a countdown, and because six found the hard way is
     * enough: see the note in registry.c.
     */
    keys = reg_task_ended(task);

    /*
     * And its accelerator tables, which are pointers INTO the module
     * image - so one kept past `ne_unload` is a dangling pointer as
     * well as a slot nobody can have.
     */
    accels = accel_release_task16(task);

    /*
     * And any metafile it was still recording into. The words are a
     * kalloc'd block as well as a slot, so this is a leak of memory
     * rather than only of a table entry - and the sweep went in beside
     * the table rather than after the bug, which 16.23 did first.
     */
    meta_task_ended(task);

    /* And the local atoms it made. The GLOBAL table is deliberately
       left alone: a global atom outliving its maker is what it is for,
       which is why atom.c has two tables and sweeps one. */
    atom_task_ended(task);

    /*
     * And any serial port it left open, which is worse than a leaked
     * slot: an open port is a live interrupt handler filling a ring
     * nothing will read, and a DTR still asserted at whatever is on the
     * other end of the wire.
     */
    comm_task_ended(task);

    /* And its sockets, which would otherwise hold a port and a connection
       for a program that is not there to read them. */
    winsock_task_ended(task);

    /* And its WinG bitmaps, whose pixels are behind a selector the
       program held - see wing.c. */
    wing_task_ended(task);

    /*
     * And any waveform device it opened. This one matters more than
     * most of the sweeps: a queued buffer is a POINTER INTO THE
     * PROGRAM'S memory, resolved when it was written, and the selector
     * behind it is freed when the task ends - so a device left open is
     * the timer reading a recycled descriptor a hundred times a second
     * for ever.
     */
    wave_task_ended(task);
    midi_task_ended(task);

    /* And the MCI devices over it, which hold a file image apiece as
       well as a wave device - so this one gives back memory rather than
       only a slot. */
    mci_task_ended(task);

    /*
     * And any MMIO file it left open, which is the same kind of leak
     * one step further: a disk file's buffer is a global block, and a
     * DIRTY one has not been written back - so this closes as well as
     * frees, because the alternative is a Save that silently did
     * nothing.
     */
    mmio_task_ended(task);

    /* And whatever it registered as an OLE server. Nothing can call
       through one of these - there is no client - so the only hazard
       is the table, which is why the sweep went in beside it. */
    olesvr_task_ended(task);

    /* And the OLE objects it made, which is the ninth table to have
       its sweep written beside it rather than after the bug - and the
       one where a leaked slot is memory as well as a countdown,
       because an object holds a global block and a selector. */
    olecli_task_ended(task);

    /*
     * And the icons it loaded. The pixels are copied out of the module
     * at load, so nothing here dangles the way an accelerator table
     * does - but the SLOT is the shape this project keeps recording,
     * and 16.23 settled that the sweep goes in beside the table.
     */
    icon_task_ended(task);

    /* And the MakeProcInstance thunks made for its instance. */
    w16_proc_task_ended(task_instance(task));

    /*
     * And the libraries its imports caused to be loaded. Last, because
     * unloading one frees the segments its exported code lives in, and
     * everything above may still have been calling into it.
     */
    libs = ne_dll_task_ended(task);

    if (windows || classes || menus || dialogs || hooks || keys || accels
        || libs)
        kprintf("usr: task ended, %d window(s), %d dialog(s), %d class(es), "
                "%d menu(s), %d hook(s), %d key(s), %d accelerator(s) and "
                "%d librar(ies) released\n",
                windows, dialogs, classes, menus, hooks, keys, accels, libs);

    /*
     * **AND THE POINTER IS ASKED AGAIN.** A program that put up the
     * hourglass while it closed - Excel does - leaves it on the screen,
     * because the shape changes only on a WM_SETCURSOR and that comes
     * with a mouse message. The window under the pointer has changed,
     * which is ReleaseCapture's reason for owing a move, so this owes
     * one too.
     */
    ps2_post_mouse_here();
}

/*
 * The name behind an atom, which is what RegisterClass handed back. A
 * Win16 caller may pass CreateWindow either form, so the atom has to be
 * turned back into the name the class table is keyed by. The pointer is
 * into the table, which outlives every caller.
 */
const char *win_class_name(ATOM a)
{
    int i = (int)a - 1;

    if (i < 0 || i >= MAX_CLASSES || !g_classes[i].in_use) return NULL;
    return g_classes[i].name;
}

/*
 * Whether a class has been registered, which is a question the dialog
 * manager has to ask before it can honour a template that names one:
 * a DIALOG whose header says CLASS "SciCalc" is a window of the
 * application's class, and the application registers it.
 */
static int find_class(const char *name);

/*
 * Whether a class has been registered, which is a question the dialog
 * manager has to ask before it can honour a template that names one:
 * a DIALOG whose header says CLASS "SciCalc" is a window of the
 * application's class, and the application registers it.
 */
BOOL win_class_exists(const char *name)
{
    return name && name[0] && find_class(name) >= 0;
}

/*
 * The same question as `win_class_word` asked of a class that may have
 * no window yet, which is what a check about INIT ORDER needs: a class
 * stores the HCURSOR it was handed, so one registered before the shapes
 * were built carries nothing and the only way to find out is to ask the
 * class rather than a window of it.
 */
WORD win_class_word_by_name(const char *name, int index)
{
    int i = name && name[0] ? find_class(name) : -1;

    if (i < 0) return 0;
    switch (index) {
    case GCW_HCURSOR:       return (WORD)g_classes[i].cursor;
    case GCW_HICON:         return (WORD)g_classes[i].icon;
    case GCW_HBRBACKGROUND: return (WORD)g_classes[i].background;
    case GCW_STYLE:         return (WORD)g_classes[i].style;
    default:                return 0;
    }
}

/*
 * **THE CLASS'S OWN WINDOW PROCEDURE**, which is what a program that
 * SUBCLASSES one of this kernel's controls has to be able to call back
 * into. `GetWindowLong(GWL_WNDPROC)` hands such a program the marker
 * `WNDPROC_NATIVE`, because a 64-bit function pointer does not fit in a
 * LONG - and until 16.49 `CallWindowProc` turned that marker into
 * `DefWindowProc`, on the stated grounds that it "is what USER did for
 * a class it owned".
 *
 * **That was wrong, and it was wrong for every class USER owns**: EDIT,
 * BUTTON, LISTBOX, COMBOBOX, STATIC and the rest each have a procedure
 * of their own, and DefWindowProc is not it. A program that subclassed
 * one and passed a message on - which is the ONLY reason to subclass -
 * sent it to DefWindowProc, so the control never saw it. CARDFILE
 * subclasses its card's edit and passes every key through, which is why
 * not one keystroke had ever reached a card.
 *
 * It is the CLASS's rather than the window's on purpose: the window's
 * is the subclass, and handing that back is a loop.
 */
WNDPROC win_class_proc(HWND h)
{
    struct window *w = win_get(h);

    if (!w || w->cls < 0) return 0;
    return g_classes[w->cls].proc;
}

static int find_class(const char *name)
{
    int i;

    for (i = 0; i < MAX_CLASSES; i++)
        if (g_classes[i].in_use && same_name(g_classes[i].name, name))
            return i;
    return -1;
}

/*
 * The class a window of `inst` means by that name: the instance's own
 * first, then one any module may use - the system's, or CS_GLOBALCLASS -
 * and only then any class of the name, for a caller whose instance is
 * not one that registered anything.
 */
static int find_class_inst(const char *name, WORD inst)
{
    int i, shared = -1, any = -1;

    if (!inst) return find_class(name);
    for (i = 0; i < MAX_CLASSES; i++) {
        if (!g_classes[i].in_use || !same_name(g_classes[i].name, name))
            continue;
        if (g_classes[i].module == inst) return i;
        if (!g_classes[i].module || (g_classes[i].style & CS_GLOBALCLASS_)) {
            if (shared < 0) shared = i;
        } else if (any < 0) {
            any = i;
        }
    }
    return shared >= 0 ? shared : any;
}

/*
 * What GetClassInfo answers, by name or by the atom RegisterClass
 * returned - which is the class's index plus one. A NATIVE class's
 * procedure cannot be written into a far pointer, so it comes back as
 * the marker GetWindowLong already hands out for one; 17.9.
 */
int win_class_query(const char *name, int atom, struct win_class_info *out)
{
    int i = name ? find_class(name) : atom - 1;
    struct wndclass *c;

    if (i < 0 || i >= MAX_CLASSES || !g_classes[i].in_use) return 0;
    c = &g_classes[i];
    out->proc16     = c->proc16 ? c->proc16 : native_marker(i);
    out->style      = c->style;
    out->wnd_extra  = c->wnd_extra;
    out->cls_extra  = c->cls_extra;
    out->module     = c->module;
    out->icon       = c->icon;
    out->cursor     = c->cursor;
    out->background = c->background;
    out->menu16     = c->menu16;
    return 1;
}

/*
 * **THE DESKTOP IS NOT A WINDOW HERE, AND ZERO IS WHAT SAYS SO.**
 *
 * Windows made it one, and a program that asks for it usually wants a DC
 * covering the whole screen or a parent for something that belongs to
 * nobody. Both of those are what zero already means in this kernel -
 * `GetDC(0)` is the screen and a window created with no parent is
 * top-level - so answering zero is the truth rather than a placeholder,
 * and every use a 1993 program has for the handle keeps working.
 *
 * What a program CANNOT do with it is send it a message, which is right:
 * `wm.c` paints the desktop and there is nothing to send to.
 */
HWND GetDesktopWindow(void)
{
    return 0;
}

HWND GetParent(HWND hwnd)
{
    struct window *w = win_get(hwnd);

    return w ? w->parent : 0;
}

BOOL IsWindowEnabled(HWND hwnd)
{
    struct window *w = win_get(hwnd);

    return w ? ((w->style & WS_DISABLED) == 0) : FALSE;
}

int GetWindowTextLength(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    int n = 0;

    if (!w) return 0;
    while (w->text[n]) n++;
    return n;
}

/*
 * **FINDWINDOW IS HOW A PROGRAM ASKS WHETHER IT IS ALREADY RUNNING**,
 * which is most of what it was ever used for: register a class, look for
 * a window of it, and if one is there raise it and exit instead of
 * starting twice. WINMINE and SOL both do exactly that.
 *
 * Either argument may be NULL and means "any", which is the whole
 * flexibility of the call - a class with no title, a title with no
 * class, or the first window of all.
 */
HWND FindWindow(const char *cls, const char *title)
{
    int want = (cls && cls[0]) ? find_class(cls) : -1;
    int i;

    if (cls && cls[0] && want < 0) return 0;   /* no such class, no window */

    for (i = 0; i < MAX_WINDOWS; i++) {
        struct window *w = &g_windows[i];

        if (!w->in_use) continue;
        if (want >= 0 && w->cls != want) continue;
        if (title && title[0] && !same_name(w->text, title)) continue;
        return w->handle;
    }
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * Paint order: every visible window back to front, each parent immediately
 * followed by its own children in their order. Built by walking siblings
 * lowest z first and recursing, which is what keeps a child group with its
 * parent however the top-level windows are shuffled.
 */
static int order_children(HWND parent, HWND *out, int at, int max)
{
    int last = -0x7FFFFFFF - 1;  /* z of the sibling emitted before;
                                    a child's z may be negative */

    /*
     * Repeatedly take the lowest z above the one just taken. The z values
     * are unique because they come from a counter that never repeats, so a
     * watermark is enough and nothing has to be marked or restored. An
     * earlier version negated z to mark a window as emitted and put it back
     * before the loop continued, which meant the same window was chosen
     * forever.
     */
    for (;;) {
        struct window *best = NULL;
        int i;

        for (i = 0; i < MAX_WINDOWS; i++) {
            struct window *w = &g_windows[i];

            if (!w->in_use || w->parent != parent) continue;
            if (!(w->style & WS_VISIBLE)) continue;
            if (w->z <= last) continue;
            if (!best || w->z < best->z) best = w;
        }
        if (!best) return at;

        last = best->z;
        if (at < max) out[at++] = best->handle;
        /* An icon is the whole of an iconic window: its children are not
           on the screen until it is restored. See win_on_screen. */
        if (!(best->style & WS_MINIMIZE))
            at = order_children(best->handle, out, at, max);
    }
}

int win_paint_order(HWND *out, int max)
{
    return order_children(0, out, 0, max);
}

/*
 * A parent's children in the order they were CREATED, which is a
 * different question from the order they are painted in and is the one a
 * dialog asks.
 *
 * **CREATION ORDER IS WHAT MAKES WS_GROUP MEAN ANYTHING**: a template
 * lists its controls in order and marks the first of each group, so a
 * group is a RUN through that list. Paint order is z order, which the
 * user changes by clicking, and a radio button whose group depended on
 * that would change what it turns off when it was last pressed.
 *
 * The array index is the creation order, because a slot is taken at the
 * first free index and never reordered.
 */
int win_children(HWND parent, HWND *out, int max)
{
    int i, n = 0;

    for (i = 0; i < MAX_WINDOWS && n < max; i++) {
        if (!g_windows[i].in_use) continue;
        if (g_windows[i].parent != parent) continue;
        out[n++] = g_windows[i].handle;
    }

    return n;
}

/*
 * **GetWindow IS THE ONLY WAY A PROGRAM CAN WALK THE WINDOW LIST**, and
 * it is what the twenty-four use where a modern program would enumerate:
 * GW_CHILD then GW_HWNDNEXT is how an MDI frame finds its documents, and
 * five of the shipped applications ask for it.
 *
 * **THE ORDER IS THE Z ORDER, NOT THE CREATION ORDER**, which is the one
 * thing here that cannot be guessed from the names: GW_HWNDFIRST is the
 * window nearest the front among its siblings. `win_children` answers in
 * creation order and is therefore the wrong list, which is worth saying
 * out loud because it sits ten lines above this one - the Window menu
 * wants creation order and GetWindow wants z, and using either for the
 * other produces an answer that is plausible and unstable.
 */
static int siblings_by_z(HWND h, HWND *out, int max)
{
    struct window *w = win_get(h);
    HWND parent;
    int i, n = 0, a, b;

    if (!w) return 0;
    parent = w->parent;

    for (i = 0; i < MAX_WINDOWS && n < max; i++) {
        if (!g_windows[i].in_use) continue;
        if (g_windows[i].parent != parent) continue;
        out[n++] = g_windows[i].handle;
    }

    /* Nearest the front first, which is what GW_HWNDFIRST means. */
    for (a = 0; a < n; a++)
        for (b = a + 1; b < n; b++) {
            struct window *x = win_get(out[a]), *y = win_get(out[b]);

            if (x && y && y->z > x->z) {
                HWND t = out[a]; out[a] = out[b]; out[b] = t;
            }
        }

    return n;
}

HWND GetWindow(HWND h, UINT cmd)
{
    HWND sibs[MAX_WINDOWS];
    struct window *w = win_get(h);
    int n, i;

    if (!w) return 0;

    /*
     * **GW_OWNER IS NOT GW_HWNDPARENT.** An owner is the window a popup
     * or dialog belongs to and a parent is what a child is clipped to;
     * Windows kept them in one field and told them apart by WS_CHILD,
     * and so does this. A child has no owner, which is why SYSEDIT can
     * ask a document window for its owner and get zero.
     */
    if (cmd == GW_OWNER)
        return (w->style & WS_CHILD) ? 0 : w->owner;

    if (cmd == GW_CHILD) {
        n = 0;
        for (i = 0; i < MAX_WINDOWS; i++)
            if (g_windows[i].in_use && g_windows[i].parent == h)
                sibs[n++] = g_windows[i].handle;
        if (!n) return 0;
        /* The topmost child, for the same reason as above. */
        {
            HWND best = sibs[0];
            struct window *bw = win_get(best);

            for (i = 1; i < n; i++) {
                struct window *cw = win_get(sibs[i]);
                if (cw && bw && cw->z > bw->z) { best = sibs[i]; bw = cw; }
            }
            return best;
        }
    }

    n = siblings_by_z(h, sibs, MAX_WINDOWS);
    if (!n) return 0;

    switch (cmd) {
    case GW_HWNDFIRST: return sibs[0];
    case GW_HWNDLAST:  return sibs[n - 1];
    case GW_HWNDNEXT:
    case GW_HWNDPREV:
        for (i = 0; i < n; i++) {
            if (sibs[i] != h) continue;
            if (cmd == GW_HWNDNEXT)
                return (i + 1 < n) ? sibs[i + 1] : 0;
            return i ? sibs[i - 1] : 0;
        }
        return 0;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Window properties                                                   */
/* ------------------------------------------------------------------ */

/*
 * SetProp, GetProp and RemoveProp: a name and a handle, hung on a
 * window. It is what a program used before there was any other way to
 * associate its own data with somebody else's window - a subclassed
 * control, a dialog whose class it does not own - and it is how SYSEDIT
 * remembers which file each of its document windows holds.
 *
 * **THE LIST IS IN THE WINDOW, NOT IN A TABLE.** A global table keyed by
 * handle would be the fifth countdown in this file's history and would
 * need a story about freeing; four slots per window need neither,
 * because they go when the window does. Four is a limit and it is
 * announced rather than silent: a fifth property is refused with the
 * name in the log, which is what a caller of SetProp checks for.
 *
 * Windows made the name an ATOM and let a caller pass one directly; a
 * string is the form every program actually used, and an atom passed
 * here is refused rather than read as a pointer - see W16SetProp.
 */
#define PROP_MAX   4
#define PROP_NAME  16

struct prop {
    char   name[PROP_NAME];
    HANDLE16 value;
};

static struct prop g_props[MAX_WINDOWS][PROP_MAX];

static int prop_slot(HWND h)
{
    struct window *w = win_get(h);

    return w ? (int)(w - g_windows) : -1;
}

static int prop_same(const char *a, const char *b)
{
    int i;

    for (i = 0; i < PROP_NAME; i++) {
        char x = a[i], y = b[i];

        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
    return 1;
}

static void prop_clear(HWND h)
{
    int s = prop_slot(h), i;

    if (s < 0) return;
    for (i = 0; i < PROP_MAX; i++) g_props[s][i].name[0] = 0;
}

BOOL SetProp(HWND h, LPCSTR name, HANDLE16 value)
{
    int s = prop_slot(h), i, free_at = -1;

    if (s < 0 || !name) return FALSE;

    for (i = 0; i < PROP_MAX; i++) {
        if (!g_props[s][i].name[0]) {
            if (free_at < 0) free_at = i;
            continue;
        }
        if (prop_same(g_props[s][i].name, name)) {
            g_props[s][i].value = value;
            return TRUE;
        }
    }

    if (free_at < 0) {
        kprintf("usr: window %d has no room for property \"%s\"\n",
                (int)h, name);
        return FALSE;
    }

    for (i = 0; i < PROP_NAME - 1 && name[i]; i++)
        g_props[s][free_at].name[i] = name[i];
    g_props[s][free_at].name[i] = 0;
    g_props[s][free_at].value = value;
    return TRUE;
}

HANDLE16 GetProp(HWND h, LPCSTR name)
{
    int s = prop_slot(h), i;

    if (s < 0 || !name) return 0;
    for (i = 0; i < PROP_MAX; i++)
        if (g_props[s][i].name[0] && prop_same(g_props[s][i].name, name))
            return g_props[s][i].value;
    return 0;
}

/*
 * **RemoveProp RETURNS THE HANDLE, AND THAT IS THE WHOLE CONTRACT.**
 * The system never owned what a property points at, so a program that
 * put a global handle there has to get it back in order to free it -
 * which is why DestroyWindow dropping the list silently would be a leak
 * in the PROGRAM rather than here, and why the documentation told
 * everybody to remove their properties in WM_DESTROY.
 */
HANDLE16 RemoveProp(HWND h, LPCSTR name)
{
    int s = prop_slot(h), i;

    if (s < 0 || !name) return 0;
    for (i = 0; i < PROP_MAX; i++)
        if (g_props[s][i].name[0] && prop_same(g_props[s][i].name, name)) {
            HANDLE16 v = g_props[s][i].value;

            g_props[s][i].name[0] = 0;
            return v;
        }
    return 0;
}

void win_visible_rect(HWND h, RECT *out)
{
    struct window *w = win_get(h);
    HWND p;

    if (!w) { out->left = out->top = out->right = out->bottom = 0; return; }
    *out = w->rect;

    /* A child is confined to its parent's client area, and its parent to
       its own parent's, all the way up. */
    for (p = w->parent; p; ) {
        struct window *pw = win_get(p);
        if (!pw) break;
        if (pw->client.left   > out->left)   out->left   = pw->client.left;
        if (pw->client.top    > out->top)    out->top    = pw->client.top;
        if (pw->client.right  < out->right)  out->right  = pw->client.right;
        if (pw->client.bottom < out->bottom) out->bottom = pw->client.bottom;
        p = pw->parent;
    }
    if (out->right < out->left) out->right = out->left;
    if (out->bottom < out->top) out->bottom = out->top;
}

/* Whether h is anywhere up the parent chain from child. */
int win_is_ancestor(HWND h, HWND child)
{
    struct window *w = win_get(child);

    while (w && w->parent) {
        if (w->parent == h) return 1;
        w = win_get(w->parent);
    }
    return 0;
}

HWND win_top(HWND h)
{
    struct window *w = win_get(h);

    while (w && w->parent && win_get(w->parent)) {
        h = w->parent;
        w = win_get(h);
    }
    return h;
}

/*
 * **A TOPMOST WINDOW STAYS IN FRONT OF ITS SIBLINGS**, which is all 3.1's
 * HWND_TOPMOST meant: whenever an ordinary window is raised or made, the
 * topmost ones are put back above it, in the order they had.
 */
static void keep_topmost(HWND parent)
{
    struct window *list[16];
    int i, j, n = 0;

    for (i = 0; i < MAX_WINDOWS && n < 16; i++) {
        struct window *t = &g_windows[i];

        if (t->in_use && t->topmost && t->parent == parent) list[n++] = t;
    }
    /* Their existing order, lowest first, then each raised in turn. */
    for (i = 1; i < n; i++)
        for (j = i; j > 0 && list[j - 1]->z > list[j]->z; j--) {
            struct window *x = list[j];
            list[j] = list[j - 1];
            list[j - 1] = x;
        }
    for (i = 0; i < n; i++) list[i]->z = g_next_z++;
}

void win_set_topmost(HWND h, int on)
{
    struct window *w = win_get(h);

    if (!w || w->topmost == (on != 0)) return;
    w->topmost = on != 0;
    if (on) {
        w->z = g_next_z++;
        InvalidateRect(0, NULL, TRUE);
    }
}

/*
 * **AN OWNED WINDOW STAYS IN FRONT OF ITS OWNER**, which is Windows' rule
 * for a popup a top-level window owns: raising the owner raises what it
 * owns above it, in the order they had. Photoshop 3's toolbox is owned by
 * its frame, so activating the frame put it beneath and it was never seen.
 */
static void keep_owned(HWND owner, int depth)
{
    struct window *list[32];
    int i, j, n = 0;

    if (depth > 4) return;
    for (i = 0; i < MAX_WINDOWS && n < 32; i++) {
        struct window *t = &g_windows[i];

        if (t->in_use && !(t->style & WS_CHILD) && t->owner == owner
            && t->parent == 0)
            list[n++] = t;
    }
    for (i = 1; i < n; i++)
        for (j = i; j > 0 && list[j - 1]->z > list[j]->z; j--) {
            struct window *x = list[j];
            list[j] = list[j - 1];
            list[j - 1] = x;
        }
    for (i = 0; i < n; i++) {
        list[i]->z = g_next_z++;
        keep_owned((HWND)(list[i] - g_windows + 1), depth + 1);
    }
}

BOOL BringWindowToTop(HWND h)
{
    struct window *w = win_get(h);
    int i;

    if (!w) return FALSE;

    /*
     * **A WINDOW THAT IS ALREADY IN FRONT IS NOT RAISED**, and returning
     * early is not an optimisation - it is the difference between a
     * correct screen and a wrong one.
     *
     * Raising invalidates EVERYTHING, because there is one clip rectangle
     * and the cheapest honest answer to "what did that uncover" is the
     * whole screen. So a redundant raise queues a full repaint, and
     * anything drawn between that moment and the next trip round the
     * message loop is wiped.
     *
     * That is exactly what happened to menus, and it had been happening
     * since 9.2 without being noticed: a click on the menu bar calls
     * BringWindowToTop and then opens the drop-down, the drop-down is
     * painted straight onto the screen because a drop-down is not a
     * window, and the repaint that the raise had just asked for painted
     * over it a few microseconds later. The menu was there - a pixel read
     * back after painting it proved that - and it never survived to be
     * looked at.
     *
     * Raising affects only the sibling order. A child cannot come out in
     * front of a window its parent is behind, which is what an MDI group
     * window does and why the z is per-parent rather than global - so
     * "already in front" is a question about SIBLINGS.
     */
    for (i = 0; i < MAX_WINDOWS; i++) {
        struct window *s = &g_windows[i];

        if (!s->in_use || s == w) continue;
        if (s->parent != w->parent) continue;
        /* A topmost sibling is meant to be in front of an ordinary
           window, so it does not count against "already frontmost". */
        if (s->topmost && !w->topmost) continue;
        /* nor does a popup it owns, which is meant to be in front of it */
        if (!(s->style & WS_CHILD) && s->owner == h) continue;
        if (s->z > w->z) break;                 /* something is in front */
    }
    if (i == MAX_WINDOWS) return TRUE;          /* already frontmost */

    w->z = g_next_z++;
    if (!(w->style & WS_CHILD)) keep_owned(h, 0);
    if (!w->topmost) keep_topmost(w->parent);

    InvalidateRect(0, NULL, TRUE);
    return TRUE;
}

/*
 * **SetWindowPos's INSERT-AFTER**: HWND_TOP is BringWindowToTop, and
 * HWND_BOTTOM and "beneath this sibling" reorder the siblings, said once
 * and nothing done when the window is already where it was asked to go -
 * Photoshop 3 sends its view to the bottom on every paint, and a reorder
 * that invalidated each time would never stop painting. A topmost window
 * stays above the ordinary ones either way.
 */
void win_set_after(HWND h, HWND after)
{
    struct window *w = win_get(h), *list[MAX_WINDOWS];
    int i, j, n = 0, at = -1, me = -1;

    if (!w) return;
    if (after == 0) { BringWindowToTop(h); return; }
    if (after != 1) {
        struct window *a = win_get(after);

        if (!a || a == w || a->parent != w->parent) return;
    }
    for (i = 0; i < MAX_WINDOWS; i++) {
        struct window *s = &g_windows[i];

        if (s->in_use && s->parent == w->parent) list[n++] = s;
    }
    for (i = 1; i < n; i++)                         /* lowest first */
        for (j = i; j > 0 && list[j - 1]->z > list[j]->z; j--) {
            struct window *x = list[j];
            list[j] = list[j - 1];
            list[j - 1] = x;
        }
    for (i = 0; i < n; i++) {
        if (list[i] == w) me = i;
        if (after != 1 && list[i] == win_get(after)) at = i;
    }
    if (me < 0) return;
    if (after == 1) at = -1;                        /* below everything */
    else if (at < 0) return;
    /* already there: directly beneath AFTER, or at the bottom */
    if ((after == 1 && me == 0) || (after != 1 && me == at - 1)) return;
    /* out of the list, and back in directly beneath AFTER - at its
       index, pushing it up one - or at the very bottom */
    for (i = me; i < n - 1; i++) list[i] = list[i + 1];
    n--;
    if (at > me) at--;
    if (after == 1) at = 0;
    for (i = n; i > at; i--) list[i] = list[i - 1];
    list[at] = w;
    n++;
    for (i = 0; i < n; i++) list[i]->z = g_next_z++;
    keep_topmost(w->parent);
    InvalidateRect(0, NULL, TRUE);
}

/* ------------------------------------------------------------------ */

/*
 * **WM_MOVE AND WM_SIZE, WHICH NOTHING HAD EVER SENT.** Both were cases
 * in DefWindowProc from milestone 5 onwards and no code in this kernel
 * produced either, which is why the omission survived four shipped
 * applications: CLOCK, CALC, WINVER and WINMINE all ask GetClientRect
 * when they want the answer. SOL.EXE does not - it lays its table out
 * when it is told its size, and was never told.
 *
 * **BOTH CARRY THE CLIENT AREA, NOT THE WINDOW.** WM_SIZE's lParam is
 * the client width and height, and WM_MOVE's is where the CLIENT's top
 * left corner is - in screen coordinates for a top-level window and in
 * the parent's client coordinates for a child, which is the one place
 * the two differ.
 *
 * **AND THEY ARE TWO SEPARATE QUESTIONS.** 16.15 sent both whenever
 * either had changed, which is invisible until a program lays itself
 * out on WM_SIZE and its layout touches the window that moved it -
 * then a move produces a resize that produces a move, and the two
 * window procedures call each other until the nesting limit stops
 * them. REGEDIT.EXE is that program: its frame and its child bounce
 * WM_MOVE and WM_SIZE off each other twelve deep.
 *
 * **A CHILD CARRIED BY ITS PARENT HAS MOVED AND HAS NOT BEEN RESIZED**,
 * which is the case that makes the distinction load-bearing rather
 * than pedantic - it is exactly what `win_move_screen`'s loop over the
 * children does, on every drag of every window.
 */
/*
 * **WHY A SIZE CHANGED IS A FACT ABOUT THE WINDOW, NOT ABOUT THE
 * CALLER**, which is why it is worked out here rather than passed in by
 * everything that moves one. Before 16.42 the only sender that knew the
 * difference was ShowWindow, and `win_move_screen` - which is what
 * actually carries a minimise or a maximise out - sent SIZENORMAL. So a
 * program was told twice and the first time was a lie: a handler that
 * lays a window out differently when it is an icon did it wrongly, then
 * again correctly, and nothing said so. It had been true since 16.15,
 * because nothing could be maximised and only the shell ever minimised.
 */
static WPARAM size_kind(const struct window *w)
{
    if (w->style & WS_MINIMIZE) return SIZEICONIC;
    if (w->style & WS_MAXIMIZE) return SIZEFULLSCREEN;
    return SIZENORMAL;
}

void win_send_size(HWND h, WPARAM how, int moved, int resized)
{
    struct window *w = win_get(h);
    struct window *p;
    int cx, cy;

    if (!w) return;

    cx = w->client.left;
    cy = w->client.top;
    if (w->parent && (p = win_get(w->parent)) != NULL) {
        cx -= p->client.left;
        cy -= p->client.top;
    }

    if (moved)
        SendMessage(h, WM_MOVE, 0, (LPARAM)MAKELONG(cx, cy));
    if (resized)
        SendMessage(h, WM_SIZE, how,
                    (LPARAM)MAKELONG(w->client.right - w->client.left,
                                     w->client.bottom - w->client.top));
}

static void set_iconic(struct window *w, int iconic);
static void set_zoomed(struct window *w, int zoomed);

HWND CreateWindow(LPCSTR className, LPCSTR windowName, DWORD style,
                  int x, int y, int w, int h,
                  HWND parent, HMENU menu, HINSTANCE inst, void *param)
{
    struct window *win = NULL;
    int cls, i, desktop_child = 0;
    HWND handle = 0;
    HWND owner = 0;

    cls = find_class_inst(className, (WORD)inst);
    if (cls < 0) {
        kprintf("usr: no class \"%s\"\n", className ? className : "(null)");
        return 0;
    }

    for (i = 0; i < MAX_WINDOWS; i++) {
        if (g_windows[i].in_use) continue;
        win = &g_windows[i];
        handle = (HWND)(i + 1);
        break;
    }
    if (!win) {
        kprintf("usr: window table full\n");
        return 0;
    }

    /*
     * **CW_USEDEFAULT IN x IGNORES y, AND IN cx IGNORES cy.** That is
     * not a convenience, it is the documented behaviour, and it is what
     * every program of the era wrote:
     *
     *      CreateWindow(..., CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, ...)
     *
     * NOTEPAD.EXE is the first program here to use that idiom, and taken
     * literally it asks for a window 400 wide and ZERO high - a title
     * bar with nothing under it, which is exactly what appeared. The
     * zero is not a request; it is the argument the caller knows will
     * not be read.
     *
     * A CHILD is the other half of the same rule and gets zero rather
     * than a default, because a child with no position is at its
     * parent's origin and a child with no size has none.
     */
    if (style & WS_CHILD) {
        if (x == CW_USEDEFAULT) { x = 0; y = 0; }
        if (w == CW_USEDEFAULT) { w = 0; h = 0; }
    } else {
        if (x == CW_USEDEFAULT) { x = 40; y = 40; }
        if (w == CW_USEDEFAULT) { w = 400; h = 280; }
    }
    if (y == CW_USEDEFAULT) y = 40;
    if (h == CW_USEDEFAULT) h = 280;

    /*
     * A child is positioned against its parent's client area, which is
     * what every caller assumes. Everything is kept in screen coordinates
     * from here, so that hit testing and painting need no conversion.
     */
    /*
     * **A CHILD OF THE DESKTOP IS A TOP-LEVEL WINDOW.** WS_CHILD with no
     * parent is what `GetDesktopWindow()` hands a program as a parent
     * here, and in 3.1 it is how a combo box's drop-down list was made:
     * a window in screen coordinates, above everything, that never takes
     * the activation. Excel 5's own XLCOMBO builds its "ComboLBox" that
     * way. Kept as a child of nothing it was neither painted nor clipped
     * like anything else, and the toolbar it dropped from vanished; as a
     * popup it is exactly what it was, and keeps its control ID.
     */
    if ((style & WS_CHILD) && !parent) {
        style = (style & ~WS_CHILD) | WS_POPUP;
        desktop_child = 1;
    }

    if ((style & WS_CHILD) && parent) {
        struct window *pw = win_get(parent);

        if (!pw) {
            kprintf("usr: child of window %d, which does not exist\n",
                    (int)parent);
            return 0;
        }
        x += pw->client.left;
        y += pw->client.top;
        owner = 0;
    } else {
        /* A non-child's "parent" is its OWNER: kept as that, and not as
           a parent, which would clip it and put it in somebody's z
           order. An owner that does not exist is no owner. */
        owner = (parent && win_get(parent)) ? parent : 0;
        parent = 0;
    }

    /*
     * **A REUSED SLOT IS CLEARED RATHER THAN OVERWRITTEN FIELD BY
     * FIELD**, which is the structural answer to a bug this project has
     * now met three times: 12.16's `rsp0` on a reused thread slot,
     * 16.18's dialog slots found by a handle that had been reissued, and
     * 16.43's own - a window's system menu, added to this structure and
     * not added to the list below, so Program Manager inherited the one
     * CLOCK had appended "Always on Top" to.
     *
     * The list is correct today and goes stale the next time somebody
     * adds a field, which is what makes it the wrong shape. Nothing in a
     * freed slot is live: `win_free_text` has already released the text
     * and zeroed both its pointer and its size, which is what makes this
     * safe rather than merely tidy.
     */
    {
        int b;
        char *p = (char *)win;
        for (b = 0; b < (int)sizeof(*win); b++) p[b] = 0;
    }

    win->in_use     = 1;
    win->task       = task_cur();
    win->handle     = handle;
    win->cls        = cls;
    win->proc       = g_classes[cls].proc;
    win->proc16     = g_classes[cls].proc16;
    win->background = g_classes[cls].background;
    win->style      = style & ~WS_VISIBLE;

    /*
     * The module this window belongs to, so that a control can find its
     * own program's resources. A window created by native code with no
     * instance falls back to its CLASS's, which is what a dialog's
     * controls need: `dlg_build` creates them with the instance it was
     * given, and the shell's own windows have none to give.
     */
    win->instance   = (WORD)inst ? (WORD)inst : g_classes[cls].module;

    /*
     * A child's ninth argument is its control ID, not a menu. See the
     * note on `id` in window.h; a child that kept it as a menu would
     * reserve a menu bar row inside itself and draw whatever HMENU that
     * number happened to name.
     */
    if ((style & WS_CHILD) || desktop_child) {
        win->id   = (UINT)menu;
        win->menu = 0;
    } else {
        win->id   = 0;
        win->menu = menu;
    }
    win->rect.left   = (int16_t)x;
    win->rect.top    = (int16_t)y;
    win->rect.right  = (int16_t)(x + w);
    win->rect.bottom = (int16_t)(y + h);
    win->parent      = parent;
    win->owner       = owner;
    win->active_child = 0;
    win->z           = (style & WS_CHILD) ? g_low_z-- : g_next_z++;
    win->topmost     = 0;
    keep_topmost(parent);
    win->needs_paint = 0;
    win->own_dc      = 0;
    win->erase       = 0;
    win->restore     = win->rect;
    win->extra_bytes = g_classes[cls].wnd_extra;
    for (i = 0; i < WND_EXTRA_WORDS; i++) win->extra[i] = 0;
    if (!win_set_text(win, windowName)) {
        win->in_use = 0;
        kprintf("usr: no memory for window text\n");
        return 0;
    }

    wm_client_rect(handle, &win->rect, &win->client);

    /*
     * The frame bits are named rather than left to a hex dump, on the
     * terms 16.34 kept the cursor's size in the class log: what a window
     * ASKED FOR is the measurement, and a box that is drawn and does
     * nothing is only visible beside the style that asked for it.
     *
     * **AND THE TWO BOX BITS ARE THE TWO DIALOG BITS**, which is what
     * the first version of this line got wrong and read 113 controls as
     * carrying caption boxes: `WS_MINIMIZEBOX` IS `WS_GROUP` and
     * `WS_MAXIMIZEBOX` IS `WS_TABSTOP`, so the same value means one
     * thing on a window with a caption and another on a control - the
     * overload 16.8 recorded for CreateWindow's ninth argument, which is
     * an HMENU for an overlapped window and a control id for a child.
     *
     * The test is A CAPTION rather than WS_CHILD, because an MDI child is
     * a child WITH one and its boxes are real - and because that is the
     * test `caption_boxes`'s own callers make, so the log and the paint
     * cannot disagree about which windows have a box.
     */
    {
        int cap = (win->style & WS_CAPTION) == WS_CAPTION;

        kprintf("usr: window %d \"%s\" class \"%s\" at %d,%d %dx%d%s%s%s%s\n",
                (int)handle, win->text, g_classes[cls].name, x, y, w, h,
                (win->style & WS_THICKFRAME)        ? ", sizeable" : "",
                (cap && (win->style & WS_MAXIMIZEBOX)) ? ", maxbox" : "",
                (cap && (win->style & WS_MINIMIZEBOX)) ? ", minbox" : "",
                win->menu ? ", menu" : "");
    }

    /*
     * **WM_CREATE's lParam IS A FAR POINTER WHEN THE PROCEDURE IS
     * 16-BIT**, and a flat address when it is ours. They are different
     * things and there is no single value that serves both: see
     * win16user.c, where the CREATESTRUCT is built, and 16.1's note
     * saying this was the change it was waiting for.
     */
    {
        DWORD cs = 0;
        LONG  r;

        /*
         * **BUILT FOR ANY 16-BIT PROCEDURE, NOT ONLY ONE THE PROGRAM
         * CREATED THE WINDOW FOR.** This used to be published by
         * `W16CreateWindow`, so a control in a DIALOG - created by
         * `dlg_build` calling this function - reached its own
         * program's window procedure with lParam zero. MPLAYER.EXE's
         * `SButton` reads `es:[di+0x10]` out of it on WM_CREATE, which
         * is a page fault at offset 16 with ES null, inside a window
         * procedure, four calls from anything named create.
         */
        if (win->proc16)
            cs = w16_createstruct(win->instance, (WORD)menu, (WORD)parent,
                                  h, w, y, x, style,
                                  win->text, g_classes[cls].name);

        /*
         * **WM_NCCREATE COMES FIRST, WITH THE SAME CREATESTRUCT**, and
         * it was never sent. A program keeps its per-window pointer
         * where Windows let it put one earliest: Excel 5 stores the
         * lpCreateParams of its EXCEL6 window there with SetWindowLong,
         * and then - still inside CreateWindowEx - walks its windows,
         * finds that one and dereferences what it stored. Never told,
         * it read a zero and faulted. A 16-bit procedure answering
         * FALSE fails the creation, which is what the message means;
         * DefWindowProc answers TRUE.
         */
        r = SendMessage(handle, WM_NCCREATE, 0,
                        win->proc16 ? (LPARAM)cs
                                    : (LPARAM)seg_linear(param));
        if (win_get(handle) && win->proc16 && r == 0) {
            kprintf("usr: window %d refused WM_NCCREATE\n", (int)handle);
            w16_createstruct_free(cs);
            DestroyWindow(handle);
            return 0;
        }
        if (!win_get(handle)) { w16_createstruct_free(cs); return 0; }

        r = SendMessage(handle, WM_CREATE, 0,
                        win->proc16 ? (LPARAM)cs
                                    : (LPARAM)seg_linear(param));

        /* Freed here, which is the documented lifetime: a program that
           keeps the pointer past WM_CREATE was reading freed memory in
           1993 too. */
        w16_createstruct_free(cs);

        if (r < 0) {
            DestroyWindow(handle);
            return 0;
        }
    }

    /*
     * **A WINDOW CREATED MINIMISED IS MINIMISED, NOT ONLY MARKED SO.**
     * The style carried the bit and the rectangle stayed the size it
     * was asked for, so set_iconic - which returns at once for a window
     * already marked - never placed it and never recorded what to
     * restore it to. ClipBook Viewer creates its Clipboard window this
     * way, and it sat full size at the top of the workspace drawn as an
     * icon. Carried out here, after WM_CREATE, as a minimise.
     */
    {
        struct window *nw = win_get(handle);

        if (nw && (nw->style & WS_MINIMIZE)) {
            nw->style &= ~WS_MINIMIZE;
            set_iconic(nw, 1);
        }
        /* **AND ONE CREATED MAXIMISED IS MAXIMISED**, for the same reason
           and with the same symptom one bit along: Excel 5 creates its
           frame with WS_MAXIMIZE when EXCEL5.INI says Maximized=3, then
           asks ShowWindow(SW_MAXIMIZE) - which found the bit already set
           and left a 400 by 280 window carrying a restore box. */
        if (nw && (nw->style & WS_MAXIMIZE)) {
            nw->style &= ~WS_MAXIMIZE;
            set_zoomed(nw, 1);
        }
    }

    if (style & WS_VISIBLE) ShowWindow(handle, SW_SHOW);
    return handle;
}

BOOL DestroyWindow(HWND h)
{
    struct window *w = win_get(h);
    int was_active, shown;
    HWND parent;
    struct window *pw;

    if (!w) return FALSE;
    g_win_gen++;
    parent = (w->style & WS_CHILD) ? w->parent : 0;
    pw = parent ? win_get(parent) : NULL;
    /* Gone with its parent, which repaints for both of them. */
    shown = win_on_screen(h) && !(pw && pw->dying);
    w->dying = 1;

    SendMessage(h, WM_DESTROY, 0, 0);

    /* A maximised MDI child's boxes come off its frame's menu bar before
       its system menu, which one of them is, is given back. */
    mdi_window_gone(h);

    /* Children go with the parent, as they must: a window whose parent is
       gone has nothing to be clipped to. */
    {
        int i;
        for (i = 0; i < MAX_WINDOWS; i++)
            if (g_windows[i].in_use && g_windows[i].parent == h)
                DestroyWindow(g_windows[i].handle);
    }

    /*
     * **WM_NCDESTROY IS THE LAST THING A WINDOW IS TOLD**, after its
     * children have gone, and this never sent it. A program that keeps
     * its own table from window handle to object takes the entry out
     * there, because nothing reaches the window afterwards - and handles
     * are reused, so an entry left behind is found again for the next
     * window given the number. Acrobat Exchange's file dialog was such a
     * window: the dialog before it had been window 11 too, the lookup
     * found the old object, freed, and the call through it faulted.
     * Before the properties are cleared, so a program can still read
     * its own there.
     */
    SendMessage(h, WM_NCDESTROY, 0, 0);

    /*
     * The properties go before the slot does, because prop_clear finds
     * them BY the window rather than by its handle. Doing it afterwards
     * would clear nothing and leave a name behind for the next window to
     * be given this slot - which is the same shape of bug the dialog
     * slot had in 16.18, one field along.
     */
    prop_clear(h);

    /* And the DC it owned, if its class asked for one. A DC slot is
       reused, so one left behind draws into somebody else's window. */
    if (w->own_dc) { DeleteDC(w->own_dc); w->own_dc = 0; }

    w->in_use = 0;
    w->z = 0;
    win_free_text(w);
    was_active = (g_active == h);
    if (g_active == h) g_active = 0;
    if (g_focus == h)  g_focus = 0;

    /*
     * **AND THE MOUSE CAPTURE, WHICH IS THE WORST OF THESE TO LEAVE
     * BEHIND.** Capture wins over position in `msgq.c` - that is what it
     * is for - so a dead window holding it receives EVERY mouse message
     * in the system, as a CLIENT message, because a window with capture
     * is not hit tested. Nothing is reported: the frame, the caption,
     * the menu bar and the scroll bars simply stop answering, and a
     * click that happens to land inside a window whose handle has since
     * been recycled still does something, which is what makes it look
     * like a hit-testing bug rather than a lifetime one.
     *
     * The fourth thing DestroyWindow has to give back, after the
     * properties, the caret and the scroll state - and the only one of
     * the four that can disable the whole machine.
     */
    if (g_capture == h) {
        kprintf("usr: window %d destroyed holding the capture\n", (int)h);
        g_capture = 0;
    }

    /*
     * And the caret, which belongs to whichever window has the focus. It
     * is an inversion on the screen rather than anything owned, so a
     * window destroyed while it holds one would leave a black bar behind
     * that nothing could remove.
     */
    caret_window_gone(h);

    /* And its scroll state, for the same reason one level along: the
       table is sixteen slots and nothing else ever frees one. */
    sb_window_gone(h);

    /* And its dialog, if it was one. A slot left behind is not only a
       slot: a dialog is found BY ITS HANDLE, and handles are reused. */
    dlg_window_gone(h);

    /* And its system menu, which is built on demand and is the window's
       own - sixteen menu slots, and a program that opens a window per
       document would otherwise spend one per window for ever. */
    menu_sys_window_gone(h);

    /* And its undo record, which is one for the system and names the
       control it belongs to - 17.2. A handle is reused, so a record
       left behind would offer the NEXT control somebody else's text to
       put back. Tenth thing a destroyed window gives up. */
    ed_window_gone(h);

    /* And whatever was posted to it and not yet read: a handle is
       reused, and the next window given this one would receive it. */
    msgq_window_gone(h);

    /* And the clipboard's hold on it - its viewer, its owner, an open
       clipboard - for the reason above: a handle is reused. 17.9. */
    clip_window_gone(h);

    /* A parent must not be left pointing at a child that is gone, or the
       caption chain walks into a freed slot. */
    {
        int i;
        for (i = 0; i < MAX_WINDOWS; i++)
            if (g_windows[i].in_use && g_windows[i].active_child == h)
                g_windows[i].active_child = 0;
    }

    kprintf("usr: window %d destroyed\n", (int)h);

    /*
     * **A DESTROYED ACTIVE WINDOW HANDS THE ACTIVATION TO ITS OWNER**,
     * which is what 3.x did and what nothing here had done: the slot
     * gave it to nobody, so the keyboard went nowhere until somebody
     * clicked. 16.21 met it for a modal dialog and fixed it in the
     * dialog's loop; a MODELESS one has no loop to fix it in, and PIF
     * Editor's Advanced Options is one - 17.9 found that every Alt+F
     * after closing it reached no window at all. The owner is what
     * CreateWindow now keeps, and a disabled or hidden one is not given
     * anything, because a window that cannot take input must not hold
     * the keyboard.
     */
    if (was_active && !(w->style & WS_CHILD) && w->owner) {
        struct window *o = win_get(w->owner);

        if (o && (o->style & WS_VISIBLE) && !(o->style & WS_DISABLED))
            SetActiveWindow(w->owner);
    }

    /*
     * **AND WITH NO OWNER TO TAKE IT, THE NEXT WINDOW DOWN DOES**, which
     * is what 3.1 did: the activation passes to the top-level window
     * nearest the top of the z order that is visible and enabled. Left
     * with nobody, a closed Word left the desktop with no active window
     * and Program Manager drawn inactive until it was clicked. A
     * topmost window is passed over - a toolbar kept above everything
     * is not where the keyboard should land.
     */
    if (was_active && !(w->style & WS_CHILD) && !g_active) {
        HWND order[MAX_WINDOWS];
        int n = win_paint_order(order, MAX_WINDOWS), i;

        for (i = n - 1; i >= 0; i--) {
            struct window *c = win_get(order[i]);

            if (!c || order[i] == h || (c->style & WS_CHILD)) continue;
            if (!(c->style & WS_VISIBLE) || (c->style & WS_DISABLED)) continue;
            if (c->topmost || c->dying) continue;
            if (c->rect.right <= c->rect.left || c->rect.bottom <= c->rect.top)
                continue;
            SetActiveWindow(order[i]);
            break;
        }
    }

    /*
     * **AND A FOCUS THAT DIED WITH IT GOES BACK TO THE ACTIVE WINDOW**,
     * where it last was. A window can hold the focus without holding the
     * activation: Word 6 puts the focus in its Tip of the Day and shows
     * it with SWP_NOACTIVATE, so destroying it left the keyboard with
     * nobody and every keystroke after it went to the frame, which drops
     * them.
     */
    if (!(w->style & WS_CHILD) && !g_focus && g_active
        && g_active != h) {
        struct window *a = win_get(g_active);

        if (a && a->last_focus && IsChild(g_active, a->last_focus)
            && IsWindowVisible(a->last_focus))
            SetFocus(a->last_focus);
        else if (a)
            SetFocus(g_active);
    }

    /*
     * **WHAT IT UNCOVERED, AND ONLY ONCE.** Every window destroyed
     * invalidated the whole screen, children included, so a dialog of
     * six controls closing asked for seven full repaints - collapsed to
     * one, but one of the whole desktop - and a program destroying a
     * child it no longer needed repainted every window there is. A
     * window's children go inside its own destruction and uncover
     * nothing of their own; a hidden window uncovers nothing at all; a
     * child uncovers only its parent. The desktop paint is one fill of
     * the screen, so a top-level window still costs everything.
     */
    if (shown) {
        if (parent && win_get(parent))
            InvalidateRect(parent, NULL, TRUE);
        else
            InvalidateRect(0, NULL, TRUE);
    }
    return TRUE;
}

/*
 * **MAXIMISING IS set_iconic WITH A DIFFERENT TARGET RECTANGLE**, and
 * that is the whole of it: 9.5 built the shape change, the `restore`
 * field and the "invalidate everything, because one clip rectangle
 * cannot say what a frame uncovered" rule, and a zoom needs none of them
 * again. What it needs is where to grow TO, and that is the parent's
 * client area for a child and the screen for a top-level window - which
 * is the same distinction `win_send_size` already draws when it decides
 * whose coordinates a WM_MOVE carries.
 *
 * **AN ICONIC WINDOW IS RESTORED FIRST RATHER THAN REFUSED.** 3.x let a
 * minimised window be maximised straight from its icon, and doing it in
 * two steps is what keeps `restore` meaning one thing: the rectangle the
 * window had when it was neither. Zooming an icon directly would
 * overwrite it with the icon's own cell and lose the window's real size
 * for good.
 */
static void set_iconic(struct window *w, int iconic);

/*
 * Where a maximised window goes, and it is DERIVED rather than
 * remembered - which is what lets `restore` keep meaning exactly one
 * thing. See below.
 */
static int zoom_rect(struct window *w, RECT *r)
{
    if (w->parent) {
        struct window *p = win_get(w->parent);

        if (!p) return 0;
        *r = p->client;

        /*
         * **A MAXIMISED MDI CHILD'S FRAME AND CAPTION LIE OUTSIDE THE
         * WORKSPACE**, which is how 3.1 put only its client area on the
         * screen: the window is grown by its own non-client bands, and
         * being clipped to its parent's client area does the rest. Its
         * system box and restore box move to the frame's menu bar - see
         * mdi.c. The scroll bars stay, being inside the client edge.
         */
        if (mdi_is_client(w->parent)) {
            RECT c;

            wm_frame_rect(r, w->style & ~(WS_VSCROLL | WS_HSCROLL), 0, &c);
            r->left   = (int16_t)(r->left - (c.left - r->left));
            r->top    = (int16_t)(r->top - (c.top - r->top));
            r->right  = (int16_t)(r->right + (r->right - c.right));
            r->bottom = (int16_t)(r->bottom + (r->bottom - c.bottom));
        }
        return 1;
    }
    r->left   = 0;
    r->top    = 0;
    r->right  = (int16_t)fb_width();
    r->bottom = (int16_t)fb_height();
    return 1;
}

/*
 * **`restore` HOLDS THE RECTANGLE THE WINDOW HAD WHEN IT WAS NEITHER**,
 * and keeping that true through every pair of the three states is the
 * only fiddly thing in here. 3.x kept two rectangles - WINDOWPLACEMENT
 * carries a normal position AND a maximised one - and one is enough here
 * because the maximised rectangle is COMPUTED from the parent rather than
 * stored, so it can always be worked out again.
 *
 * What that costs is one condition in each direction: minimising a
 * MAXIMISED window must not overwrite `restore` with the maximised
 * rectangle, and restoring it from its icon has to go back to maximised
 * rather than to normal - which is what 3.x did and what a user expects,
 * because the zoom is a state the window is still in while it sits as an
 * icon. Without both, maximise-minimise-restore loses the window's real
 * size for good and there is nothing left to recover it from.
 */
static void set_zoomed(struct window *w, int zoomed)
{
    RECT r;

    if (zoomed) {
        if (w->style & WS_MAXIMIZE) return;
        if (!zoom_rect(w, &r)) return;
        if (w->style & WS_MINIMIZE) set_iconic(w, 0);

        w->restore = w->rect;
        w->style |= WS_MAXIMIZE;
    } else {
        if (!(w->style & WS_MAXIMIZE)) return;
        w->style &= ~WS_MAXIMIZE;
        r = w->restore;
    }

    win_move_screen(w->handle, r.left, r.top,
                    r.right - r.left, r.bottom - r.top, TRUE);

    /* The same reason set_iconic does it: a frame that was there has to be
       painted over, and with one clip rectangle the cheapest honest answer
       is everything. */
    InvalidateRect(0, NULL, TRUE);
    if (w->parent && mdi_is_client(w->parent)) mdi_child_state(w->handle);
}

/* A maximised window put back where a maximised window goes, which is
   what an MDI client does when the frame round it changes size. */
void win_rezoom(HWND h)
{
    struct window *w = win_get(h);
    RECT r;

    if (!w || !(w->style & WS_MAXIMIZE) || (w->style & WS_MINIMIZE)) return;
    if (!zoom_rect(w, &r)) return;
    win_move_screen(h, r.left, r.top, r.right - r.left, r.bottom - r.top,
                    TRUE);
}

/*
 * Becoming an icon is a change of shape, not a change of visibility: the
 * window is still a window, still in the z order, still clickable and
 * still the thing that paints itself. All that changes is that it has no
 * frame and no caption, so its whole rectangle is client area and its own
 * WM_PAINT draws the picture. That is how 3.x did it, and it is why
 * restoring is just a matter of putting the rectangle back.
 */
/*
 * **A TOP-LEVEL WINDOW'S ICON GOES ALONG THE BOTTOM OF THE SCREEN**, in
 * the first slot no other icon holds, left to right on the icon grid -
 * and back to that slot every time after, which is the rule Program
 * Manager has followed for its groups since 9.5 one level up. It sat at
 * the window's own top left corner, so a program that minimises itself
 * - Recorder does, the moment it starts recording (17.9) - left its
 * icon over whatever was there, Program Manager's caption included. A
 * child keeps its place: its frame arranges it, as MDI does.
 */
/*
 * Where a window goes when it is minimised: the first free cell along
 * the bottom of the screen, or for a program's child window along the
 * bottom of its parent's client area - which is where 3.1 lined up an
 * MDI frame's iconic children. A child's cell is not remembered,
 * because its parent moves and every rectangle here is the screen's.
 */
static void icon_place(struct window *w, RECT *r)
{
    struct window *p = w->parent ? win_get(w->parent) : NULL;
    int slot, i, bx = 0, y = (int)fb_height() - icon_item_height();

    if (p) {
        bx = p->client.left;
        y = p->client.bottom - icon_item_height();
    } else if (w->icon_set) {
        r->left = w->icon_x;
        r->top = w->icon_y;
        return;
    }
    for (slot = 0; slot < MAX_WINDOWS; slot++) {
        int x = bx + slot * ICON_CELL_CX, taken = 0;

        for (i = 0; i < MAX_WINDOWS; i++) {
            struct window *o = &g_windows[i];

            if (!o->in_use || o == w || o->parent != w->parent) continue;
            if (!p && o->icon_set && o->icon_x == x && o->icon_y == y)
                taken = 1;
            if ((o->style & WS_MINIMIZE) && o->rect.left == x
                && o->rect.top == y) taken = 1;
        }
        if (!taken) break;
    }
    r->left = (int16_t)(bx + slot * ICON_CELL_CX);
    r->top = (int16_t)y;
    if (!p) {
        w->icon_x = r->left;
        w->icon_y = r->top;
        w->icon_set = 1;
    }
}

/*
 * The Task List's Arrange Icons, milestone 41: every minimised top-level
 * window put in a row along the bottom of the screen, left to right in
 * window order, in the cells icon_place uses - which also forgets where
 * each had been dragged, as 3.1's ArrangeIconicWindows did.
 */
int win_arrange_desktop_icons(void)
{
    int i, slot = 0, y = (int)fb_height() - icon_item_height();

    for (i = 0; i < MAX_WINDOWS; i++) {
        struct window *w = &g_windows[i];
        HWND h;

        if (!w->in_use || w->parent || (w->style & WS_CHILD) ||
            !(w->style & WS_MINIMIZE) || !(w->style & WS_VISIBLE))
            continue;
        h = w->handle;
        w->icon_x = (int16_t)(slot * ICON_CELL_CX);
        w->icon_y = (int16_t)y;
        w->icon_set = 1;
        MoveWindow(h, w->icon_x, w->icon_y, w->rect.right - w->rect.left,
                   w->rect.bottom - w->rect.top, TRUE);
        slot++;
    }
    return slot;
}

static void set_iconic(struct window *w, int iconic)
{
    RECT r;

    if (iconic) {
        if (w->style & WS_MINIMIZE) return;
        /* Not while maximised: `restore` is the rectangle the window had
           when it was NEITHER, and the maximised one is recomputed. */
        if (!(w->style & WS_MAXIMIZE)) w->restore = w->rect;
        w->style |= WS_MINIMIZE;

        r.left   = w->rect.left;
        r.top    = w->rect.top;
        if (!w->parent || w->proc16) icon_place(w, &r);
        r.right  = (int16_t)(r.left + ICON_CELL_CX);
        r.bottom = (int16_t)(r.top + icon_item_height());
    } else {
        if (!(w->style & WS_MINIMIZE)) return;
        w->style &= ~WS_MINIMIZE;
        /* Back to maximised if that is still the state, which is what 3.x
           did: the zoom is something the window IS while it sits as an
           icon rather than something the icon replaced. */
        if (!(w->style & WS_MAXIMIZE) || !zoom_rect(w, &r))
            r = w->restore;
    }

    win_move_screen(w->handle, r.left, r.top,
               r.right - r.left, r.bottom - r.top, TRUE);

    /* The frame that was there has to be painted over, and with one clip
       rectangle the cheapest honest answer is everything. */
    InvalidateRect(0, NULL, TRUE);
    if (w->parent && mdi_is_client(w->parent)) mdi_child_state(w->handle);
}

/*
 * **A CHILD WITH A CAPTION IS TOLD WHEN IT IS ACTIVATED**, which is
 * WM_CHILDACTIVATE and which this kernel had never sent. Showing one
 * without SW_SHOWNA, or SetWindowPos without SWP_NOACTIVATE, is what
 * activates it in 3.1, and a program that runs its own MDI hears about
 * it no other way: Excel 5's workbook windows are children of its own
 * XLDESK rather than of an MDICLIENT, and its workbook takes the focus
 * on this message. Without it every keystroke went to the frame, which
 * drops them, until a click put the focus on the grid.
 *
 * Only a child with a caption, because the message is about the kind
 * of window that has a title bar to light; a control in a dialog is
 * activated by nothing and is not told about it.
 */
void win_child_activate(HWND h)
{
    struct window *w = win_get(h);

    if (!w || !(w->style & WS_CHILD)) return;
    if ((w->style & WS_CAPTION) != WS_CAPTION) return;
    if (!(w->style & WS_VISIBLE)) return;
    SendMessage(h, WM_CHILDACTIVATE, 0, 0);
}

BOOL ShowWindow(HWND h, int cmd)
{
    struct window *w = win_get(h);
    RECT before;
    BOOL was;
    DWORD state;
    int same;

    if (!w) return FALSE;

    was    = (w->style & WS_VISIBLE) ? TRUE : FALSE;
    before = w->rect;
    state  = w->style & (WS_MINIMIZE | WS_MAXIMIZE);

    /* A lesson may refuse a minimise, a maximise or a restore - see
       hook_cbt. */
    if ((cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED
         || cmd == SW_SHOWMAXIMIZED || cmd == SW_RESTORE)
        && hook_cbt(HCBT_MINMAX, (WORD)h, (LONG)cmd))
        return was;

    switch (cmd) {
    case SW_MINIMIZE:
    case SW_SHOWMINIMIZED:
    case SW_SHOWMINNOACTIVE:        /* an icon that takes nothing */
        set_iconic(w, 1);
        break;
    case SW_SHOWMAXIMIZED:          /* which is SW_MAXIMIZE, one value */
        set_zoomed(w, 1);
        break;
    /*
     * **SW_RESTORE UNDOES ONE STATE AND SW_SHOWNORMAL UNDOES BOTH**, and
     * that is a DECISION rather than a reading: the era's documentation
     * gives the two flags word-for-word identical descriptions - each
     * "restores it to its original size and position" - so nothing on
     * paper distinguishes them and no capture on hand settles it.
     *
     * What settles it here is what the restore button on a minimised
     * window has to do. A window that was maximised and is now an icon is
     * still maximised - `set_iconic` is careful not to overwrite what it
     * is holding for exactly that reason - so bringing it back has to
     * bring back the maximised size, or the zoom was remembered for
     * nothing and the size the user chose is the one thing it cannot
     * return to. SW_SHOWNORMAL is then the one that means "normal",
     * which is also what a program displaying a window for the first time
     * asks for and wants.
     *
     * The order matters in the second case and not the first: un-maximising
     * before un-iconising would put the normal rectangle back and then
     * have the un-iconise put it back again from a `restore` that had
     * just been read.
     */
    case SW_RESTORE:
        if (w->style & WS_MINIMIZE) set_iconic(w, 0);
        else                        set_zoomed(w, 0);
        break;
    case SW_SHOWNORMAL:
        if (w->style & WS_MINIMIZE) {
            /* Clearing the zoom FIRST is what makes this one move rather
               than two: the un-iconise then reads `restore` directly
               instead of recomputing a maximised rectangle it is about to
               undo - and a program told its size twice for one call lays
               itself out twice. */
            w->style &= ~WS_MAXIMIZE;
            set_iconic(w, 0);
        } else {
            set_zoomed(w, 0);
        }
        break;
    default:
        break;
    }

    /*
     * **A WINDOW ALREADY AS ASKED IS LEFT ALONE.** Shown again in the
     * state it is in, or hidden again, 3.1 sent it nothing and painted
     * nothing. SimCity 2000's control bar shows its GoTo button from
     * inside its own WM_PAINT, every time, and the WM_SHOWWINDOW, WM_SIZE
     * and repaint that answered it made the bar dirty again - so it
     * painted for ever and no other window of the game was ever drawn.
     * Showing still activates a top-level window, below.
     */
    same = (cmd == SW_HIDE) ? !was
         : was && state == (w->style & (WS_MINIMIZE | WS_MAXIMIZE))
           && before.left == w->rect.left && before.top == w->rect.top
           && before.right == w->rect.right
           && before.bottom == w->rect.bottom;

    if (cmd == SW_HIDE) w->style &= ~WS_VISIBLE;
    else                w->style |= WS_VISIBLE;
    if (!same) g_win_gen++;

    if (!same) SendMessage(h, WM_SHOWWINDOW, (WPARAM)(cmd != SW_HIDE), 0);

    /*
     * **AND HERE IT IS TOLD WHERE IT IS AND HOW BIG IT IS.** WM_MOVE and
     * WM_SIZE were cases in DefWindowProc from milestone 5 onwards and
     * NOTHING IN THIS KERNEL HAD EVER SENT EITHER - which cost nothing
     * for as long as every program that ran asked GetClientRect when it
     * wanted the answer, and cost SOL.EXE its entire table the moment
     * one did not. Solitaire lays its thirteen piles out on WM_SIZE, so
     * it laid them out at zero by zero, blitted every card to the top
     * left corner one on top of another, and then intersected thirteen
     * empty rectangles with its update area and redrew nothing. The
     * window was green because the erase was the only thing that
     * happened, and nothing anywhere said why.
     *
     * **HERE RATHER THAN IN CreateWindow**, which was tried first and
     * faulted inside SOL's own handler: a window created without
     * WS_VISIBLE is not sized until it is shown, and a program is
     * entitled to finish between the two calls before being asked to
     * lay itself out. Sending it early asks a handler to run against
     * half-built state - which is exactly what Solitaire's did.
     */
    /*
     * SIZEFULLSCREEN is the third of the three codes and had never been
     * sent, because nothing could be maximised. It is how a program is
     * told WHY its size changed - which is a different question from what
     * the size now is, and is why the code is a parameter rather than
     * something a handler works out from the numbers.
     *
     * **AND ONLY WHEN THE MOVE HAS NOT ALREADY SAID SO**, which is the
     * whole reason the rectangle is remembered above. A minimise or a
     * maximise is carried out by `win_move_screen`, which sends its own
     * WM_SIZE with the flag `size_kind` derives - so sending a second one
     * here tells the program twice about one change, and the file's own
     * rule two hundred lines up is that a program told it was resized
     * lays itself out again for no reason.
     *
     * Comparing the rectangle rather than watching the switch is what
     * covers the case a mode flag would get wrong: a transition whose
     * rectangle happens not to change - maximising a window already
     * exactly filling its parent - moves nothing, so nothing was sent and
     * this is the only thing that will tell the program its state is now
     * different.
     */
    if (cmd != SW_HIDE && !same
        && before.left == w->rect.left && before.top == w->rect.top
        && before.right == w->rect.right && before.bottom == w->rect.bottom)
        win_send_size(h, size_kind(w), 1, 1);

    /*
     * **A HIDDEN CHILD UNCOVERS ITS PARENT AND NOTHING ELSE.** The whole
     * screen used to be repainted for every hide, which is right for a
     * top-level window - the desktop may be behind it, and the desktop
     * is painted whole - and far too much for a child, which lies inside
     * its parent's client area by construction. Excel 5 hides its
     * in-cell editor at the end of every edit, so each Enter repainted
     * Program Manager, its groups and all of Excel, and a screen caught
     * between two of those paints showed a group window over the
     * toolbars.
     */
    if (cmd == SW_HIDE) {
        struct window *pw = (w->style & WS_CHILD) && w->parent
                            ? win_get(w->parent) : NULL;

        if (pw && was) {
            RECT r;

            r.left   = (int16_t)(w->rect.left   - pw->client.left);
            r.top    = (int16_t)(w->rect.top    - pw->client.top);
            r.right  = (int16_t)(w->rect.right  - pw->client.left);
            r.bottom = (int16_t)(w->rect.bottom - pw->client.top);
            InvalidateRect(w->parent, &r, TRUE);
        } else if (was) {
            InvalidateRect(0, NULL, TRUE);
        }
    } else if (!same) {
        InvalidateRect(h, NULL, TRUE);
    }

    /*
     * **SHOWING A TOP-LEVEL WINDOW ACTIVATES IT**, which is what the
     * SDK's own wording says - SW_SHOWNORMAL is "activates and displays"
     * and SW_SHOWNOACTIVATE exists for precisely the case where a caller
     * does not want that. This used to activate only when NOTHING was
     * active, which is a different rule and a much weaker one: a program
     * started from Program Manager put its window on the screen and left
     * the shell holding the activation, so the first click on it was
     * read by the program as the click that activates rather than as a
     * move in the game. WINMINE.EXE drew a perfect board that could not
     * be played, which is how this was found in 16.14.
     *
     * Only a top-level window, because activation is a top-level idea:
     * a child takes the focus instead, and the group windows inside
     * Program Manager would otherwise fight over it as the shell shows
     * them one after another at startup.
     */
    switch (cmd) {
    case SW_SHOWNORMAL:
    case SW_SHOWMINIMIZED:
    case SW_SHOWMAXIMIZED:
    case SW_SHOW:
    case SW_RESTORE:
        if (!w->parent) SetActiveWindow(h);
        else            win_child_activate(h);
        break;
    /*
     * **SW_MINIMIZE GIVES THE ACTIVATION AWAY**: "minimizes the window
     * and activates the top-level window in the window manager's list",
     * which is the one thing SW_SHOWMINIMIZED does not do. The window
     * kept it here, so Recorder - which minimises itself with this to
     * record - recorded every event as aimed at its own icon and threw
     * them all away (17.9). The frontmost other top-level window that
     * is shown, not an icon and not disabled takes it.
     */
    case SW_MINIMIZE:
        if (!w->parent && (g_active == h || win_is_ancestor(h, g_active))) {
            HWND order[MAX_WINDOWS];
            int n = win_paint_order(order, MAX_WINDOWS), i;

            for (i = n - 1; i >= 0; i--) {
                struct window *o = win_get(order[i]);

                if (!o || o->parent || order[i] == h) continue;
                if (o->style & (WS_MINIMIZE | WS_DISABLED)) continue;
                SetActiveWindow(order[i]);
                break;
            }
        }
        break;
    default:
        if (cmd != SW_HIDE && !g_active) SetActiveWindow(h);
        break;
    }
    return was;
}

/* ------------------------------------------------------------------ */

/*
 * **WINDOW ZERO IS THE DESKTOP, AND THE DESKTOP IS THE SCREEN.**
 *
 * `GetDesktopWindow` answers zero here, which 16.13 recorded as the true
 * answer rather than a placeholder: the desktop is not a window in this
 * kernel, and zero is already what every call means by the screen -
 * `GetDC(0)` has been the whole screen since milestone 4.
 *
 * These two did not honour it, so a program asking how big the screen
 * is - which is what `GetWindowRect(GetDesktopWindow(), &rc)` is FOR,
 * and the ordinary way to ask before `SystemParametersInfo` existed -
 * was handed FALSE and its own uninitialised rectangle back.
 *
 * REGEDIT.EXE is what found it, and the failure had nothing in it to
 * say so: it lays its window out against the screen, computed a
 * dialog 46 pixels wide and none tall out of somebody's stack, and
 * shrank itself until its window procedure and its dialog's had
 * recursed twelve deep. A refusal that leaves the caller's buffer
 * alone is worse than a wrong answer, because the caller reads
 * whatever was there.
 */
static int desktop_rect(HWND h, RECT *r)
{
    if (h || !r) return 0;
    r->left   = 0;
    r->top    = 0;
    r->right  = (int16_t)fb_width();
    r->bottom = (int16_t)fb_height();
    return 1;
}

BOOL GetWindowRect(HWND h, RECT *r)
{
    struct window *w;

    if (desktop_rect(h, r)) return TRUE;

    w = win_get(h);
    if (!w || !r) return FALSE;
    *r = w->rect;
    return TRUE;
}

BOOL GetClientRect(HWND h, RECT *r)
{
    struct window *w;

    /* The desktop has no frame, so its client area is all of it. */
    if (desktop_rect(h, r)) return TRUE;

    w = win_get(h);
    if (!w || !r) return FALSE;
    /* Client coordinates: the origin is the top left of the client area. */
    r->left   = 0;
    r->top    = 0;
    r->right  = (int16_t)(w->client.right - w->client.left);
    r->bottom = (int16_t)(w->client.bottom - w->client.top);
    return TRUE;
}

BOOL ClientToScreen(HWND h, POINT *pt)
{
    struct window *w = win_get(h);

    if (!w || !pt) return FALSE;
    pt->x = (int16_t)(pt->x + w->client.left);
    pt->y = (int16_t)(pt->y + w->client.top);
    return TRUE;
}

BOOL ScreenToClient(HWND h, POINT *pt)
{
    struct window *w = win_get(h);

    if (!w || !pt) return FALSE;
    pt->x = (int16_t)(pt->x - w->client.left);
    pt->y = (int16_t)(pt->y - w->client.top);
    return TRUE;
}

int GetWindowText(HWND h, LPSTR buf, int max)
{
    struct window *w = win_get(h);
    int i = 0;

    if (!w || !buf || max <= 0) return 0;
    for (; i < max - 1 && w->text[i]; i++) buf[i] = w->text[i];
    buf[i] = 0;
    return i;
}

BOOL SetWindowText(HWND h, LPCSTR text)
{
    struct window *w = win_get(h);

    if (!w) return FALSE;
    if (!win_set_text(w, text)) return FALSE;

    /*
     * **A CAPTION IS NON-CLIENT, SO ONLY THE FRAME IS REPAINTED**, as
     * DefWindowProc's WM_SETTEXT did in 3.1 - drawn at once, the way
     * WM_NCACTIVATE draws it, with what it covers marked. Andromeda's 3-D
     * filter sets its dialog's title in every WM_PAINT, and with the
     * whole window invalidated each paint asked for the next, for ever.
     * A window with no caption shows its text in its client area - a
     * control - and that is what is repainted.
     */
    if ((w->style & WS_CAPTION) == WS_CAPTION) {
        wm_paint_nonclient(h);
        win_invalidate_covering(h);
    } else
        InvalidateRect(h, NULL, TRUE);

    /* A maximised MDI child's title is shown in its frame's caption. */
    if ((w->style & WS_MAXIMIZE) && w->parent && mdi_is_client(w->parent))
        mdi_child_state(h);
    return TRUE;
}

/* ------------------------------------------------------------------ */

static int pt_in_rect(const RECT *r, int x, int y)
{
    return x >= r->left && x < r->right && y >= r->top && y < r->bottom;
}

HWND WindowFromPoint(POINT pt)
{
    HWND order[MAX_WINDOWS];
    int n = win_paint_order(order, MAX_WINDOWS);
    int i;

    /*
     * Paint order runs back to front, so hit testing runs through it
     * backwards and finds the deepest child on top first. Clipping matters
     * here: a child hanging outside its parent's client area is not
     * visible there and must not be hit there either.
     */
    for (i = n - 1; i >= 0; i--) {
        struct window *w = win_get(order[i]);
        RECT vis;

        if (!w) continue;
        win_visible_rect(order[i], &vis);
        if (!pt_in_rect(&vis, pt.x, pt.y)) continue;
        /* A label or a group box lets the pointer through to what is
           beneath it - see ctl_hit_transparent. */
        if (w->parent && ctl_hit_transparent(order[i])) continue;

        /*
         * **A DISABLED CHILD IS NOT WHERE THE POINTER IS**: the SDK says
         * WindowFromPoint does not retrieve a disabled window, and what
         * the mouse is over is then its parent. Microsoft's Recorder is
         * built on it (17.9) - its macro list is a list box created
         * WS_DISABLED, style 0x58A30181, so that every click and double
         * click on a line reaches the main window, which selects and
         * runs. A disabled TOP-LEVEL window is still returned: that is a
         * window behind a modal dialog, and a click on it must not fall
         * through to whatever is beneath.
         */
        while (w->parent && (w->style & WS_DISABLED)) {
            struct window *p = win_get(w->parent);

            if (!p) break;
            w = p;
        }
        return w->handle;
    }
    return 0;
}

HWND SetCapture(HWND h)
{
    HWND prev = g_capture;

    if (h && !win_get(h)) return prev;
    g_capture = h;
    return prev;
}

/*
 * **LETTING GO OF THE MOUSE IS FOLLOWED BY A MOUSE MOVE**, where the
 * pointer already is, because the window that hears the mouse has just
 * changed and it may want to set its cursor or its status line. Excel 5
 * depends on it: its idle routine sets the capture and releases it at
 * once, then takes the WM_MOUSEMOVE that should follow - which is how
 * its status bar goes back to "Ready" and its name box is redrawn after
 * a toolbar list is used. With nothing posted it found nothing, and the
 * status line said "Applies font size" for good.
 */
void ReleaseCapture(void)
{
    int had = g_capture != 0;

    g_capture = 0;
    if (had) ps2_post_mouse_here();
}

HWND GetCapture(void)
{
    return g_capture;
}

/*
 * Moving a window means the desktop and everything that overlapped either
 * the old rectangle or the new one has to be repainted, which with one
 * clipping rectangle is simplest to express as "all of it".
 */
/*
 * **MoveWindow's COORDINATES ARE THE PARENT'S FOR A CHILD**, which is
 * what the API says and what this did not do until 16.20. Everything in
 * this kernel keeps a window's rectangle in SCREEN coordinates - which
 * is the decision milestone 5 made so that hit testing and painting
 * need no conversion - and CreateWindow has converted a child's
 * position since 9.3. MoveWindow never did.
 *
 * Nothing native could see it, because every native caller had screen
 * coordinates to hand and passing them through worked. NOTEPAD.EXE is
 * the first program to move a child of its own: it puts its edit
 * control at 0,0 of its client area, which this read as the top left
 * corner of the SCREEN - so the file was drawn correctly and ninety
 * pixels above the window it belonged to.
 *
 * So the public call converts and `win_move_screen` is what the code
 * that already thinks in screen coordinates uses. Two names rather than
 * one flag, because a flag at a call site is a thing to get wrong.
 */
BOOL win_move_screen(HWND h, int x, int y, int w, int h_, BOOL repaint);

BOOL MoveWindow(HWND h, int x, int y, int w, int h_, BOOL repaint)
{
    struct window *win = win_get(h);

    if (win && (win->style & WS_CHILD) && win->parent) {
        struct window *pw = win_get(win->parent);

        if (pw) {
            x += pw->client.left;
            y += pw->client.top;
        }
    }

    return win_move_screen(h, x, y, w, h_, repaint);
}

/*
 * **SetParent KEEPS THE CHILD WHERE IT WAS IN ITS PARENT'S TERMS**, not
 * on the screen: a child at (10,10) of one client area is at (10,10) of
 * the next, which is what makes reparenting a hidden window into a
 * visible one put it somewhere sensible. Rectangles here are screen
 * coordinates, so the move is the difference between the two client
 * origins, and win_move_screen carries the descendants. It goes in
 * front of its new siblings, as a newly created child would.
 *
 * A window that is not a child has no parent to change, and 3.x set
 * its OWNER - which is what DDEML's hidden windows are reparented for,
 * 17.9's ClipBook Viewer being the first program here to load it.
 */
HWND win_set_parent(HWND h, HWND np)
{
    struct window *w = win_get(h), *op, *nw;
    HWND old;
    int ox = 0, oy = 0, nx = 0, ny = 0;

    if (!w || h == np) return 0;
    if (np && (!(nw = win_get(np)) || win_is_ancestor(h, np))) return 0;

    if (!(w->style & WS_CHILD)) {
        old = w->owner;
        w->owner = np;
        return old;
    }

    old = w->parent;
    if ((op = win_get(old)) != 0) {
        ox = op->client.left;
        oy = op->client.top;
        InvalidateRect(old, NULL, TRUE);
    }
    if (np) {
        nw = win_get(np);
        nx = nw->client.left;
        ny = nw->client.top;
    }
    w->parent = np;
    w->z = g_next_z++;
    if (!w->topmost) keep_topmost(np);

    /* A child moved onto the desktop is a top-level window from now on,
       on the terms CreateWindow gives one made there - see the note on
       `desktop_child` - and keeps its control ID. */
    if (!np) w->style = (w->style & ~WS_CHILD) | WS_POPUP;
    win_move_screen(h, w->rect.left - ox + nx, w->rect.top - oy + ny,
                    w->rect.right - w->rect.left,
                    w->rect.bottom - w->rect.top, FALSE);
    InvalidateRect(h, NULL, TRUE);
    return old;
}

BOOL win_move_screen(HWND h, int x, int y, int w, int h_, BOOL repaint)
{
    struct window *win = win_get(h);
    int moved, resized;

    if (!win) return FALSE;

    /*
     * **A WINDOW HAS NO NEGATIVE SIZE.** The API takes signed ints
     * because every coordinate here does, and a caller that computes
     * one by subtraction can arrive at a negative width the same way it
     * can arrive at a negative position - but a position may legally be
     * negative and a size may not.
     *
     * Left alone it does not merely look wrong, it fails to converge: a
     * rectangle that keeps getting smaller is a rectangle that keeps
     * being a CHANGE, so WM_SIZE goes out every time and a program
     * which sizes itself from its own child recurses until the nesting
     * limit stops it. REGEDIT.EXE is that program.
     */
    if (w < 0)  w = 0;
    if (h_ < 0) h_ = 0;

    /* An icon that is moved - dragged by its caption - is remembered
       where it was put, so that minimising again goes back there. */
    if ((win->style & WS_MINIMIZE) && !win->parent && win->icon_set) {
        win->icon_x = (int16_t)x;
        win->icon_y = (int16_t)y;
    }

    moved   = (win->rect.left != x || win->rect.top != y);
    resized = (win->rect.right - win->rect.left != w
               || win->rect.bottom - win->rect.top != h_);

    {
        /* Children are held in screen coordinates, so moving a parent has
           to carry them with it rather than leaving them behind. */
        int dx = x - win->rect.left, dy = y - win->rect.top;
        int i;

        win->rect.left   = (int16_t)x;
        win->rect.top    = (int16_t)y;
        win->rect.right  = (int16_t)(x + w);
        win->rect.bottom = (int16_t)(y + h_);
        {
            int cx0 = win->client.left, cy0 = win->client.top;

            wm_client_rect(h, &win->rect, &win->client);
            g_win_gen++;
            if (win->own_dc)
                dc_window_moved(h, win->client.left - cx0,
                                win->client.top - cy0);
        }

        for (i = 0; i < MAX_WINDOWS; i++) {
            struct window *c = &g_windows[i];
            if (!c->in_use || c->parent != h) continue;

            /*
             * A child being carried takes its restore rectangle with it.
             * That rectangle is absolute like everything else, so leaving
             * it behind means an icon opened after its parent moved jumps
             * back to where the parent used to be.
             */
            c->restore.left   = (int16_t)(c->restore.left + dx);
            c->restore.top    = (int16_t)(c->restore.top + dy);
            c->restore.right  = (int16_t)(c->restore.right + dx);
            c->restore.bottom = (int16_t)(c->restore.bottom + dy);

            win_move_screen(c->handle,
                       c->rect.left + dx, c->rect.top + dy,
                       c->rect.right - c->rect.left,
                       c->rect.bottom - c->rect.top, FALSE);
        }
    }

    /* Only when something actually changed, because a MoveWindow that
       moves nothing is how several callers here say "recompute", and a
       program told it was resized when it was not lays itself out
       again for no reason. */
    if (moved || resized) win_send_size(h, size_kind(win), moved, resized);

    if (repaint) InvalidateRect(0, NULL, TRUE);
    return TRUE;
}

HWND GetActiveWindow(void)
{
    return g_active;
}

int win_draws_active(HWND h)
{
    HWND p;

    if (!g_active || !h) return 0;
    if (g_active == h) return 1;

    /* Upwards: an MDI frame is lit while one of its children is active. */
    if (win_is_ancestor(h, g_active)) return 1;

    /* Downwards: and the child stays lit while the frame itself is the
       active window, which is the other half of the same rule. */
    for (p = g_active; p; ) {
        struct window *w = win_get(p);

        if (!w || !w->active_child) return 0;
        p = w->active_child;
        if (p == h) return 1;
    }
    return 0;
}

/*
 * **THE APPLICATION IS TOLD WHEN IT GAINS AND LOSES THE ACTIVATION**,
 * which is WM_ACTIVATEAPP and which this kernel had never sent. It goes
 * to every top-level window of the task losing it and of the task
 * gaining it, with the other task in lParam, whenever the activation
 * crosses from one program to another.
 *
 * Excel 5 is what needed it. Its frame keeps a flag from this message
 * and gives a new workbook the focus only when it believes it is the
 * active application - so with nothing ever saying so, every keystroke
 * went to the frame until a click put the focus on the grid.
 *
 * A window's task is its instance's, and a window with no instance is
 * the system's - the shell, and every native window - which is task
 * nought here.
 */
static WORD task_of_window(HWND h)
{
    struct window *w = win_get(h);

    while (w && (w->style & WS_CHILD) && w->parent)
        w = win_get(w->parent);
    if (!w || !w->instance) return 0;
    return w16_task_of(w->instance);
}

static void tell_app(WORD task, BOOL active, WORD other)
{
    HWND list[MAX_WINDOWS];
    int i, n = 0;

    if (!task) return;
    for (i = 0; i < MAX_WINDOWS; i++) {
        struct window *w = &g_windows[i];

        if (!w->in_use || (w->style & WS_CHILD)) continue;
        if (task_of_window(w->handle) == task) list[n++] = w->handle;
    }
    for (i = 0; i < n; i++)
        if (win_get(list[i]))
            SendMessage(list[i], WM_ACTIVATEAPP, (WPARAM)active,
                        (LPARAM)other);
}

HWND SetActiveWindow(HWND h)
{
    HWND prev = g_active;

    if (h == g_active) return prev;
    if (h && !win_get(h)) return prev;

    /* Where the focus is in the window being deactivated, kept for when
       it is activated again - see the end of this function. */
    if (prev) {
        struct window *pw = win_get(prev);
        HWND f = GetFocus();

        if (pw && f && f != prev && IsChild(prev, f)) pw->last_focus = f;
        else if (pw) pw->last_focus = 0;
    }

    /*
     * The activation changes before anything is told about it, because
     * WM_NCACTIVATE repaints from the current state rather than from the
     * flag it is handed. Telling the old window first and only then
     * switching left it painting itself active on the way out.
     */
    g_active = h;

    if (h) {
        struct window *w = win_get(h);

        /*
         * Every ancestor remembers which way the activation went, not
         * only the parent: an MDI child's parent is the MDICLIENT, and the
         * walk in win_draws_active starts at the FRAME - so a click on the
         * frame's menu bar, which activates the frame, put the child's
         * caption out until 20's maximised child made it a thing done
         * every time the restore box was pressed.
         */
        {
            HWND c = h;
            struct window *cw = w;

            while (cw && cw->parent) {
                struct window *pw = win_get(cw->parent);

                if (!pw) break;
                pw->active_child = c;
                if (!(pw->style & WS_CHILD)) break;
                c = cw->parent;
                cw = pw;
            }
        }

        /*
         * **ACTIVATING A WINDOW BRINGS ITS TOP-LEVEL WINDOW TO THE
         * FRONT**, as 3.1's activation always did. Callers raise the
         * window they activate among its siblings, which for a top-level
         * window is the whole job - and for an MDI child is not: a click
         * on a Program Manager group behind another program lit the
         * group and left Program Manager under the program, so the group
         * painted its frame over a window that was in front of it.
         * BringWindowToTop does nothing to a window already in front.
         */
        if (w) {
            HWND top = h;
            struct window *t;

            while ((t = win_get(top)) && (t->style & WS_CHILD) && t->parent)
                top = t->parent;
            if (top != h || !(w->style & WS_CHILD)) BringWindowToTop(top);
        }
    }

    {
        WORD ta = task_of_window(prev), tb = task_of_window(h);

        if (prev) {
            struct window *pw = win_get(prev);
            HWND a;

            SendMessage(prev, WM_NCACTIVATE, FALSE, 0);
            SendMessage(prev, WM_ACTIVATE, 0, 0);
            /*
             * **AND THE PARENTS IT WAS LIGHTING.** A window draws active
             * while anything below it holds the activation, so Program
             * Manager is navy while one of its groups is active - and
             * when the activation left the group for another program,
             * only the group was repainted, and the shell went on
             * looking active beside the program that was. The parents
             * the new window does not share are told too.
             */
            for (a = pw ? pw->parent : 0; a; ) {
                struct window *aw = win_get(a);

                if (!aw) break;
                if (a != h && !(h && win_is_ancestor(a, h)))
                    SendMessage(a, WM_NCACTIVATE, FALSE, 0);
                a = aw->parent;
            }
        }
        if (ta != tb) {
            tell_app(ta, FALSE, tb);
            tell_app(tb, TRUE, ta);
        }
        if (h) {
            SendMessage(h, WM_NCACTIVATE, TRUE, 0);
            SendMessage(h, WM_ACTIVATE, 1, 0);
        }
    }

    /*
     * Activating a window gives it the focus as well, which is what
     * makes the two look like one thing in the ordinary case. A dialog
     * hands it straight on to its first control from WM_INITDIALOG.
     *
     * **BUT A WINDOW ACTIVATED AGAIN GETS ITS FOCUS BACK WHERE IT WAS**,
     * which is what Windows did and what this did not. WRITE.EXE puts
     * the focus on its document window and lets its frame pass every
     * key to DefWindowProc - so the first time its frame was activated
     * again, by a dialog closing among other things, the focus landed
     * on the frame and every keystroke after that went nowhere. Nothing
     * written here could see it: every program of ours keeps the focus
     * in a window that answers the keys itself.
     */
    {
        struct window *w = h ? win_get(h) : NULL;
        HWND to = h, f = GetFocus();

        /* And a focus that is already inside the window stays where it
           is - measured on WRITE.EXE, whose document child is shown, and
           so activated, after it has taken the focus, so that the frame's
           own activation afterwards found the focus inside and took it. */
        if (h && f && IsChild(h, f))
            to = f;
        else if (w && w->last_focus && IsChild(h, w->last_focus) &&
                 IsWindowVisible(w->last_focus))
            to = w->last_focus;
        SetFocus(to);
    }
    return prev;
}

/* ------------------------------------------------------------------ */

static int rects_overlap(const RECT *a, const RECT *b)
{
    return !(a->right <= b->left || b->right <= a->left ||
             a->bottom <= b->top || b->bottom <= a->top);
}

static void rect_union(RECT *dst, const RECT *src)
{
    if (dst->right <= dst->left || dst->bottom <= dst->top) {
        *dst = *src;
        return;
    }
    if (src->left   < dst->left)   dst->left   = src->left;
    if (src->top    < dst->top)    dst->top    = src->top;
    if (src->right  > dst->right)  dst->right  = src->right;
    if (src->bottom > dst->bottom) dst->bottom = src->bottom;
}

static void invalidate_one(struct window *w, const RECT *r, BOOL erase)
{
    RECT whole;

    /*
     * **THE UPDATE RECTANGLE IS IN CLIENT COORDINATES**, because that is
     * what a caller passes and what PAINTSTRUCT.rcPaint and GetUpdateRect
     * hand back. It was kept in WINDOW coordinates here, which is the
     * same thing for a window with no frame and wrong by the caption and
     * the border for every other one - so a program invalidating one of
     * its own rectangles had it moved up by the height of its own title
     * bar.
     *
     * It had never shown, because everything in this kernel invalidates
     * with a null rectangle, and a null rectangle was filled in as the
     * whole window and then clamped to the client area by BeginPaint -
     * arriving at the right answer along the wrong road.
     */
    if (!r) {
        whole.left   = 0;
        whole.top    = 0;
        whole.right  = (int16_t)(w->client.right - w->client.left);
        whole.bottom = (int16_t)(w->client.bottom - w->client.top);
        r = &whole;
    }

    if (w->needs_paint) rect_union(&w->update, r);
    else                w->update = *r;

    w->needs_paint = 1;
    if (erase) w->erase = 1;
}

/*
 * A null hwnd invalidates the desktop and every window, which is what
 * anything that changes the z-order needs.
 */
BOOL InvalidateRect(HWND h, const RECT *r, BOOL erase)
{
    struct window *w;
    int i;

    HWND order[MAX_WINDOWS];
    int n = win_paint_order(order, MAX_WINDOWS), self = -1;

    if (!h) {
        g_desktop_dirty = 1;
        for (i = 0; i < n; i++) {
            w = win_get(order[i]);
            if (w) invalidate_one(w, NULL, erase);
        }
        return TRUE;
    }

    w = win_get(h);
    if (!w) return FALSE;

    /* **AN EMPTY RECTANGLE INVALIDATES NOTHING**: the update region gains
       no area, so there is no paint to send. PowerPoint 4 passes one on
       every click into a placeholder, and it had been a WM_PAINT here. */
    if (r && (r->right <= r->left || r->bottom <= r->top)) return TRUE;

    invalidate_one(w, r, erase);

    /*
     * Anything painted after this window that overlaps it has to be
     * repainted too, because painting is clipped to a rectangle and cannot
     * avoid what is in front. That now includes this window's own children,
     * which are painted after it and would otherwise be erased by it. The
     * band list would make all of this unnecessary.
     *
     * **A WINDOW THAT IS NOT ON THE SCREEN HAS NOTHING ABOVE IT.**
     * `win_paint_order` lists the VISIBLE windows and nothing else, so a
     * hidden one is not in that array at all and `self` stays -1 - and
     * `self + 1` is then 0, which is a perfectly ordinary index. So the
     * loop began at the very back and invalidated every window that
     * overlapped the hidden one, which for anything the size of a
     * control is most of the desktop.
     *
     * The `i >= 0` guard that used to be in the condition is what makes
     * this worth a paragraph: it reads exactly as though the not-found
     * case had been thought about, and it can never be false.
     * `win_invalidate_above` has the right form ten lines below - it
     * returns when `self` is negative - and the two were written at
     * different times.
     *
     * **MPLAYER.EXE is what found it, and the symptom was a screen that
     * never settled.** It hides the "Scale: Time" static until a device
     * is open and invalidates it once per pass of its message loop, so
     * every pass marked Program Manager, its three groups, Media Player
     * and Media Player's own track bar dirty. Each of them then painted,
     * in back-to-front order, and the shell's workspace erased the group
     * windows a moment after they had drawn themselves. Nothing was
     * faulting, every window was painting correctly and repeatedly, and
     * the picture was a snapshot of a repaint that was never finished.
     */
    for (i = 0; i < n; i++) if (order[i] == h) { self = i; break; }
    if (self < 0) return TRUE;
    {
        RECT kept_r[DC_ABOVE];
        int kept = win_rects_above(h, 1, kept_r) >= 0;

        for (i = self + 1; i < n; i++) {
            struct window *above = win_get(order[i]);

            if (kept && win_top(order[i]) != win_top(h)) continue;
            if (above && rects_overlap(&above->rect, &w->rect))
                invalidate_one(above, NULL, erase);
        }
    }

    return TRUE;
}

/*
 * **ONLY THE ONES ITS PAINT CAN REACH**, since December 2026: those
 * inside its own top-level window - its children, which a parent draws
 * across, and its siblings, which 3.1 let a control draw over unless it
 * asked for WS_CLIPSIBLINGS - and, on a crowded screen, any window
 * beyond the eight in front that a DC keeps its drawing out of. The
 * windows of other top-level windows are kept out of its client and its
 * frame alike (see win_rects_above), so they need no repaint, and
 * repainting them was
 * worse than waste: Filter Factory draws its preview through GetDC when
 * its WM_PAINT arrives and leaves the message to DefDlgProc, whose
 * BeginPaint then erased it - because Photoshop had repainted its picture
 * behind the dialog and marked the dialog to repaint after it.
 *
 * **THE WINDOWS ABOVE HAVE TO BE MARKED WHEN THE PAINT HAPPENS, NOT ONLY
 * WHEN IT WAS ASKED FOR.**
 *
 * InvalidateRect above walks the z order as it stands AT THAT MOMENT,
 * which is right for everything that already exists and blind to
 * anything that arrives afterwards. 16.14 found the gap: Program Manager
 * invalidates itself and its groups when a group is opened, then starts
 * a program INSIDE that dispatch - so by the time those repaints are
 * serviced there is a new window on top of them that was not there to be
 * marked. WINMINE.EXE painted itself through UpdateWindow, correctly and
 * completely, and was then painted over by four repaints that had been
 * queued before it existed. Nothing was wrong with any of them and the
 * window simply never appeared.
 *
 * So the rule is applied where the paint is actually handed out, where
 * the z order is the one that will be used. A snapshot taken earlier can
 * go stale; this one cannot.
 */
void win_invalidate_above(HWND h)
{
    HWND order[MAX_WINDOWS];
    RECT kept_r[DC_ABOVE];
    int n = win_paint_order(order, MAX_WINDOWS), self = -1, i, kept;
    struct window *w = win_get(h);

    if (!w) return;

    for (i = 0; i < n; i++) if (order[i] == h) { self = i; break; }
    if (self < 0) return;
    kept = win_rects_above(h, 1, kept_r) >= 0;

    for (i = self + 1; i < n; i++) {
        struct window *above = win_get(order[i]);

        if (kept && win_top(order[i]) != win_top(h)) continue;
        if (above && rects_overlap(&above->rect, &w->rect))
            invalidate_one(above, NULL, TRUE);
    }
}

/*
 * **A FRAME PAINTED OUT OF ORDER COVERS WHAT IS IN FRONT OF IT**, so the
 * windows above it that overlap it are marked to paint again. That is
 * WM_NCACTIVATE: the caption is redrawn the moment the activation moves,
 * not back to front with everything else, and a window being deactivated
 * is often behind the one taking its place. Its own children are left
 * alone, because a frame does not touch the client area they sit in.
 */
void win_invalidate_covering(HWND h)
{
    HWND order[MAX_WINDOWS];
    int n = win_paint_order(order, MAX_WINDOWS), self = -1, i;
    struct window *w = win_get(h);

    if (!w) return;
    for (i = 0; i < n; i++) if (order[i] == h) { self = i; break; }
    if (self < 0) return;

    for (i = self + 1; i < n; i++) {
        struct window *above = win_get(order[i]);

        if (above && !win_is_ancestor(h, order[i])
            && rects_overlap(&above->rect, &w->rect))
            invalidate_one(above, NULL, TRUE);
    }
}

BOOL ValidateRect(HWND h, const RECT *r)
{
    struct window *w = win_get(h);

    /* One rectangle cannot describe "all but this part", so a partial
       validate clears the whole thing. Over-painting is safe; leaving a
       window believing it is clean when it is not, is not. */
    (void)r;
    if (!w) return FALSE;
    w->needs_paint = 0;
    w->erase = 0;
    return TRUE;
}

int g_desktop_dirty = 1;

/*
 * **UnregisterClass REFUSES WHILE A WINDOW OF THE CLASS IS ALIVE**, and
 * that is the contract rather than caution: a window's procedure and its
 * cbWndExtra come from the class, so a class taken away underneath one
 * leaves a window whose procedure is nobody's - which is exactly the
 * shape 16.18 spent a milestone on, arriving from the other side.
 *
 * The instance says WHICH class of that name, since two modules may each
 * have one; an instance that registered none of them takes the first.
 */
BOOL UnregisterClass(LPCSTR name, HINSTANCE inst)
{
    int i, want;

    if (!name) return FALSE;
    want = find_class_inst(name, (WORD)inst);

    for (i = 0; i < MAX_CLASSES; i++) {
        if (!g_classes[i].in_use) continue;
        if (!same_name(g_classes[i].name, name)) continue;
        if (want >= 0 && i != want) continue;

        {
            int w;
            for (w = 0; w < MAX_WINDOWS; w++)
                if (g_windows[w].in_use && g_windows[w].cls == i) {
                    kprintf("usr: UnregisterClass(\"%s\") while a window "
                            "of it is alive\n", name);
                    return FALSE;
                }
        }

        g_classes[i].in_use = 0;
        g_classes[i].proc16 = 0;
        g_classes[i].menu16 = 0;
        return TRUE;
    }

    return FALSE;
}

/*
 * **InvalidateRgn INVALIDATES THE REGION'S BOX**, which is a stated
 * degradation rather than an oversight: a window's update area is one
 * rectangle here - milestone 5's decision, and the thing 16.22 gave GDI
 * regions without giving USER them - so the honest answer is the
 * smallest rectangle containing what was asked for.
 *
 * It repaints more than it was told to and never less, which is the safe
 * direction: the caller's own WM_PAINT is handed the same rectangle and
 * draws what it likes inside it.
 */
void InvalidateRgn(HWND hwnd, HRGN hrgn, BOOL erase)
{
    struct region *rg = hrgn ? gdi_region_of(hrgn) : NULL;

    if (!rg || !rg->count) { InvalidateRect(hwnd, NULL, erase); return; }
    InvalidateRect(hwnd, &rg->box, erase);
}

void user_init(void)
{
    int i;

    for (i = 0; i < MAX_CLASSES; i++) g_classes[i].in_use = 0;
    for (i = 0; i < MAX_WINDOWS; i++) {
        g_windows[i].in_use = 0;
        g_windows[i].z = 0;
    }
    g_next_z = 1;
    g_low_z = 0;
    g_active = 0;
    g_focus = 0;
    g_capture = 0;
    g_desktop_dirty = 1;

    kprintf("usr: %u classes, %u windows\n",
            (uint32_t)MAX_CLASSES, (uint32_t)MAX_WINDOWS);

    /*
     * **THE CONTROL CLASSES ARE USER'S, NOT THE SHELL'S.** They were
     * registered by shell_init until 16.8, which is late enough to be
     * wrong: the Win16 modules run BEFORE the shell starts, so the first
     * program whose dialog wanted a BUTTON was told there was no such
     * class - and the report read like a missing control rather than
     * like a missing registration.
     *
     * This is where "a class registered by USER before any program runs"
     * actually means it.
     */
    control_init();
    /*
     * MDICLIENT with them, and for the same reason: it is a class USER
     * registers before any program runs, and the first thing to want it
     * is a 1993 binary rather than anything here.
     */
    mdi_init();
    caret_init();
    clipboard_init();
}

/*
 * The focus, which is not the activation.
 *
 * A window is ACTIVE when it owns the caption bar; it has the FOCUS when
 * it receives keystrokes. In 3.x those were usually the same window and
 * became different the moment a dialog had controls in it - the dialog
 * is active and the edit control inside it has the focus. Nothing here
 * has controls yet, so the two travel together, and keeping them as
 * separate calls now is what stops that assumption being baked in.
 */
HWND SetFocus(HWND hwnd)
{
    HWND prev = g_focus, cur;

    if (hwnd && !win_get(hwnd)) return 0;
    if (hwnd == g_focus) return prev;

    /*
     * **THE FOCUS GOING INTO AN INACTIVE TOP-LEVEL WINDOW ACTIVATES
     * IT**, which is 3.x's rule and was missing here. A control taking
     * the focus inside the window that is ALREADY active changes
     * nothing - its dialog's caption stays lit, which is what this
     * function was rewritten for - but focus handed to a different
     * top-level window moves the activation with it.
     *
     * What needed it is PIF Editor's Advanced Options (17.9), a
     * MODELESS dialog that closes by putting the focus back in its main
     * window and only then destroying itself: the trace shows
     * `SetFocus(main)` and then `DestroyWindow(dialog)`. With the
     * activation left on the dialog, DestroyWindow gave it to nobody,
     * and every Alt+F afterwards reached no menu bar at all.
     *
     * **A HIDDEN ONE IS ACTIVATED TOO**, which this exempted until Word
     * 6: its Tip of the Day is a dialog class of its own that takes the
     * focus while hidden and is then shown with SW_SHOWNA, so the show
     * activates nothing and the activation has to have come with the
     * focus - as it did in 3.1, which never asked whether the window was
     * visible. The exemption's reason, a dialog procedure focusing a
     * control during WM_INITDIALOG, only activates early a dialog its
     * show was about to activate anyway.
     *
     * The one window not activated this way is a combo box's DROPPED
     * LIST, a top-level popup that takes the focus while it is open and
     * must never take the activation: that is what 16.16 showed it with
     * SW_SHOWNA for.
     */
    if (hwnd) {
        HWND top = hwnd;
        struct window *t;

        while ((t = win_get(top)) && (t->style & WS_CHILD) && t->parent)
            top = t->parent;
        t = win_get(top);
        if (t && top != g_active
            && !(g_active && win_is_ancestor(top, g_active))
            && !combo_is_list(top))
            SetActiveWindow(top);
        if (hwnd == g_focus) return prev;
    }

    /*
     * The focus changes before anything is told about it, for the reason
     * the activation does: a window handling WM_SETFOCUS may ask who has
     * the focus, and the honest answer is itself.
     */
    cur = g_focus;
    g_focus = hwnd;

    if (cur) SendMessage(cur, WM_KILLFOCUS, (WPARAM)hwnd, 0);
    if (hwnd) SendMessage(hwnd, WM_SETFOCUS, (WPARAM)cur, 0);
    return prev;
}

HWND GetFocus(void)
{
    return g_focus;
}

/*
 * A disabled window takes no mouse or keyboard input, which is how a
 * program greys out what cannot be used while something else is open.
 * WS_DISABLED is a style bit, so this is a style change and a repaint.
 */
BOOL EnableWindow(HWND hwnd, BOOL enable)
{
    struct window *w = win_get(hwnd);
    BOOL was;

    if (!w) return 0;

    was = (w->style & WS_DISABLED) ? 1 : 0;

    if (enable) w->style &= ~WS_DISABLED;
    else        w->style |= WS_DISABLED;

    if (was == (enable ? 1 : 0)) {
        SendMessage(hwnd, WM_ENABLE, (WPARAM)(enable != 0), 0);
        InvalidateRect(hwnd, NULL, 1);
    }
    return was;
}


/* ---- what a program asks about a window, milestone 16.15 ----------- */

/*
 * **AdjustWindowRect RUNS wm_client_rect BACKWARDS**, and that is the
 * only way to write it that cannot drift: the forward direction is what
 * every paint and hit test already uses, so working out the inverse by
 * repeating its constants here would be a second copy of the chrome
 * metrics - which is exactly the mistake "Fidelity: measured" warns
 * about in GetSystemMetrics.
 *
 * So it asks. A rectangle of the size wanted is put through the real
 * client-rect calculation and the shortfall on each side is added back,
 * which is the same trick the dialog manager has used since 16.8 to size
 * a dialog from the client area a template describes.
 *
 * A program calls this before CreateWindow, when there is no window to
 * ask about, so the styles are passed rather than looked up.
 */
BOOL AdjustWindowRect(RECT *r, DWORD style, BOOL has_menu)
{
    RECT probe, client;

    if (!r) return FALSE;

    probe.left   = 0;
    probe.top    = 0;
    probe.right  = (int16_t)(r->right - r->left);
    probe.bottom = (int16_t)(r->bottom - r->top);

    wm_frame_rect(&probe, style, has_menu, &client);

    r->left   = (int16_t)(r->left   - (client.left - probe.left));
    r->top    = (int16_t)(r->top    - (client.top - probe.top));
    r->right  = (int16_t)(r->right  + (probe.right - client.right));
    r->bottom = (int16_t)(r->bottom + (probe.bottom - client.bottom));
    return TRUE;
}

/*
 * **RegisterWindowMessage IS AN ATOM TABLE WITH A DIFFERENT RANGE.** A
 * program that wants to talk to another program it did not write agrees
 * on a STRING and asks the system for a number; anybody asking for the
 * same string gets the same number, and the number is guaranteed not to
 * collide with WM_USER or with anything the system defines.
 *
 * 0xC000 upwards, which is the range the documentation names, and the
 * same string twice gives the same answer - which is the entire
 * contract and the only thing a caller can check.
 *
 * Nine of the twenty-four want it and none of them has anybody to talk
 * to here, which is the honest note to attach: the message is
 * registered, it is unique, and nothing will ever send it. SOL.EXE
 * registers one so that a second copy of itself could find the first.
 */
#define RWM_FIRST  0xC000
#define RWM_MAX    32

static char g_rwm[RWM_MAX][32];
static int  g_nrwm;

UINT RegisterWindowMessage(const char *name)
{
    int i;

    if (!name || !name[0]) return 0;

    for (i = 0; i < g_nrwm; i++)
        if (same_name(g_rwm[i], name)) return (UINT)(RWM_FIRST + i);

    if (g_nrwm >= RWM_MAX) {
        kprintf("usr: no room to register another window message\n");
        return 0;
    }

    str_copy(g_rwm[g_nrwm], name, (int)sizeof(g_rwm[0]));
    kprintf("usr: window message \"%s\" registered as 0x%04x\n",
            name, (uint32_t)(RWM_FIRST + g_nrwm));
    return (UINT)(RWM_FIRST + g_nrwm++);
}

/*
 * The update rectangle, and whether there is one. **THE RETURN VALUE IS
 * THE QUESTION**: a program calls this to decide whether to paint at
 * all, so FALSE with an empty rectangle is a real answer rather than a
 * failure. `erase` asks for the background to be erased as well, which
 * here means marking it so that the next BeginPaint says so.
 */
BOOL GetUpdateRect(HWND h, RECT *r, BOOL erase)
{
    struct window *w = win_get(h);

    if (!w) return FALSE;

    if (r) {
        if (w->needs_paint) {
            *r = w->update;
        } else {
            r->left = r->top = r->right = r->bottom = 0;
        }
    }

    if (erase && w->needs_paint) w->erase = 1;
    return w->needs_paint ? TRUE : FALSE;
}

/* ------------------------------------------------------------------ */
/* WHAT ONE WINDOW IS TO ANOTHER, milestone 16.24                     */
/* ------------------------------------------------------------------ */

/*
 * **IsChild ASKS ABOUT DESCENT, NOT ABOUT PARENTAGE.** A window two
 * levels down is still a child of the frame, which is what makes this a
 * walk rather than a comparison - and it is what a program uses to
 * decide whether a click or a focus change happened INSIDE it, where
 * "inside" means anywhere in the tree it owns.
 *
 * A window is not its own child, which is the one case the walk has to
 * be started past rather than including.
 */
BOOL IsChild(HWND parent, HWND child)
{
    struct window *w = win_get(child);
    int guard = MAX_WINDOWS;

    if (!parent || !w) return FALSE;

    while (w && w->parent && guard--) {
        if (w->parent == parent) return TRUE;
        w = win_get(w->parent);
    }
    return FALSE;
}

/*
 * The class a window was created from, copied into the caller's buffer.
 *
 * **THE COUNT IS CHARACTERS WRITTEN AND EXCLUDES THE TERMINATOR**, which
 * is the opposite of what RegQueryValue answers with in 16.23 and is why
 * the two are worth having side by side: a caller that guesses either
 * convention is wrong half the time. A name too long is TRUNCATED rather
 * than refused, because that is what the caller has room for.
 */
int GetClassName(HWND h, char *buf, int max)
{
    const char *name = win_class_of(h);
    int n = 0;

    if (!buf || max <= 0) return 0;
    buf[0] = 0;
    if (!name) return 0;

    while (name[n] && n < max - 1) { buf[n] = name[n]; n++; }
    buf[n] = 0;
    return n;
}

/*
 * **FlashWindow INVERTS THE CAPTION AND NOTHING ELSE**, which is what
 * made it cheap in 1993 and is why a program called it in a timer to
 * make a window demand attention. It is the ACTIVE caption drawn on an
 * inactive window and the other way round, so the flag is remembered
 * rather than the pixels: anything that repaints the frame afterwards
 * has to draw the same thing, or a flash would survive one repaint and
 * vanish on the next.
 *
 * The answer is what the state was BEFORE, which is how a program that
 * flashes until it is answered knows to stop.
 */
BOOL FlashWindow(HWND h, BOOL invert)
{
    struct window *w = win_get(h);
    int was;

    if (!w) return FALSE;

    was = w->flashing;
    w->flashing = invert ? 1 : 0;

    /*
     * A window that is already active has nothing to demand, so Windows
     * flashed it once and left it alone - and repainting a frame that
     * did not change is the redundant invalidation 16.9 found queueing a
     * repaint over an open menu.
     */
    if (was != w->flashing) wm_paint_nonclient(h);
    return was ? TRUE : FALSE;
}

/*
 * **EVERY TOP-LEVEL WINDOW, HANDED TO A CALLBACK UNTIL IT SAYS STOP.**
 *
 * The list is taken as a SNAPSHOT before the first call, which is not
 * tidiness: the callback is a program's own code and may create or
 * destroy windows, and walking the live table while it does would skip
 * one or visit a slot that has been reused. That is the same hazard
 * 16.14 found in `win_invalidate_above`, where a snapshot of an ordering
 * went stale - the answer there was to stop snapshotting and the answer
 * here is the opposite, because what a caller is promised is the set
 * that existed when it asked.
 *
 * A callback answering FALSE stops the walk, and that is the whole of
 * the return value: a program searching for one window says so by
 * refusing to continue.
 */
int win_enum(HWND parent, int (*fn)(HWND, LPARAM, void *), LPARAM lp,
             void *ctx)
{
    HWND list[MAX_WINDOWS];
    int n = 0, i;

    if (!fn) return 0;

    for (i = 0; i < MAX_WINDOWS; i++) {
        if (!g_windows[i].in_use) continue;
        if (parent) {
            if (g_windows[i].parent != parent) continue;
        } else {
            if (g_windows[i].parent) continue;   /* top-level only */
        }
        if (n < MAX_WINDOWS) list[n++] = g_windows[i].handle;
    }

    for (i = 0; i < n; i++) {
        /* It may have gone since the snapshot, which is legal and is
           why this is checked rather than assumed. */
        if (!win_get(list[i])) continue;
        if (!fn(list[i], lp, ctx)) return 0;
    }
    return 1;
}

/*
 * **WHERE THE ACTIVATION GOES WHEN NOBODY SETS IT**, checked on windows
 * made for the purpose - 17.9's two rules, each of which PIF Editor's
 * modeless Advanced Options needed and neither of which anything at
 * boot reaches:
 *
 *   1. focus put in a control of an inactive top-level window activates
 *      that window,
 *   2. and lands in the control;
 *   3. focus moving within the active window changes nothing;
 *   4. focus put in a HIDDEN top-level window activates it too, which
 *      is what Word 6's Tip of the Day depends on - see SetFocus;
 *   5. an active owned popup that is destroyed gives the activation to
 *      its owner;
 *   6. and one with no owner leaves nothing active, which is the
 *      behaviour this does not change.
 *
 * STATIC is the class because it is USER's and paints nothing it is not
 * asked to; the windows are top-level popups so that activating them is
 * meaningful, and are destroyed before the line is printed.
 */
void focus_selftest(void)
{
    HWND keep_a = g_active, keep_f = g_focus;
    HWND a, b, b1, b2, hid, pop, lone;
    int bits = 0;

    a = CreateWindow("STATIC", "", WS_POPUP | WS_VISIBLE,
                     0, 0, 8, 8, 0, 0, 0, NULL);
    b = CreateWindow("STATIC", "", WS_POPUP | WS_VISIBLE,
                     10, 0, 8, 8, 0, 0, 0, NULL);
    b1 = b ? CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE,
                          0, 0, 4, 4, b, 0, 0, NULL) : 0;
    b2 = b ? CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE,
                          4, 0, 4, 4, b, 0, 0, NULL) : 0;
    hid = CreateWindow("STATIC", "", WS_POPUP, 20, 0, 8, 8, 0, 0, 0, NULL);
    if (!a || !b || !b1 || !b2 || !hid) {
        kprintf("usr: focus selftest WRONG, no windows\n");
        goto out;
    }

    SetActiveWindow(a);
    SetFocus(b1);
    if (g_active == b) bits |= 1;
    if (g_focus == b1) bits |= 2;
    SetFocus(b2);
    if (g_active == b && g_focus == b2) bits |= 4;
    SetFocus(hid);
    if (g_active == hid) bits |= 8;

    /* An owned popup: a non-child created with a parent, which is how
       GW_OWNER is recorded here. */
    pop = CreateWindow("STATIC", "", WS_POPUP | WS_VISIBLE,
                       30, 0, 8, 8, a, 0, 0, NULL);
    if (pop) {
        SetActiveWindow(pop);
        DestroyWindow(pop);
        if (g_active == a) bits |= 16;
    }
    lone = CreateWindow("STATIC", "", WS_POPUP | WS_VISIBLE,
                        40, 0, 8, 8, 0, 0, 0, NULL);
    if (lone) {
        SetActiveWindow(lone);
        DestroyWindow(lone);
        /* With no owner, the next top-level window down takes it - and
           there are three visible ones beneath, so it is never nobody. */
        if (g_active && g_active != lone && win_get(g_active)
            && !(win_get(g_active)->style & WS_CHILD)) bits |= 32;
    }

out:
    if (hid) DestroyWindow(hid);
    if (b) DestroyWindow(b);
    if (a) DestroyWindow(a);
    if (keep_a && win_get(keep_a)) SetActiveWindow(keep_a);
    else SetActiveWindow(0);
    if (keep_f && win_get(keep_f)) SetFocus(keep_f);
    else g_focus = 0;
    kprintf("usr: focus selftest %s, %d of 63\n",
            bits == 63 ? "OK" : "WRONG", bits);
}
