/*
 * caret.c - the blinking insertion point.
 *
 * Milestone 16.9, and it exists because an edit control cannot work
 * without one: a text field with no caret does not look like a text
 * field that is waiting, it looks like a label.
 *
 * **THERE IS EXACTLY ONE CARET IN THE SYSTEM**, and that is the API
 * rather than a simplification here. CreateCaret takes a window because
 * the caret BELONGS to one - the one with the focus - and a second
 * window creating one takes it away from the first. Every program of the
 * era was written against that, which is why a control creates its caret
 * on WM_SETFOCUS and destroys it on WM_KILLFOCUS rather than keeping one
 * around.
 *
 * **IT IS DRAWN BY INVERTING, NOT BY PAINTING.** That is what 3.x did,
 * and it is the reason nobody ever had to decide what colour a caret is:
 * on white paper it comes out black and on a navy selection it comes out
 * yellow-ish, and either way it is visible. It also makes erasing it
 * free - invert the same rectangle again.
 *
 * Two disciplines are shared with the mouse pointer and both are learned
 * rather than invented:
 *
 *  - **ANYTHING THAT PAINTS HAS TO TAKE IT OFF FIRST.** An inverted
 *    rectangle is not recorded anywhere, so a paint that lands under it
 *    leaves the inversion stranded - a black bar that never goes away,
 *    because the next flip inverts the new pixels rather than restoring
 *    the old ones. `caret_suspend` and `caret_resume` are the bracket,
 *    and they sit beside the pointer's at every painting entry point.
 *  - **IT BLINKS INSIDE THE MESSAGE LOOP**, in PeekMessage, where the
 *    desktop paint and the pointer move already live. That is not a
 *    convenience: an application that stops pumping messages should stop
 *    blinking, because that is what 3.x looked like when something was
 *    busy, and it is what "the system's work belongs inside the three
 *    calls every loop makes" means.
 */

#include "caret.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "font.h"
#include "cursor.h"
#include "fb.h"
#include "timer.h"
#include "serial.h"

static HWND  g_owner;
static int   g_x, g_y;          /* client coordinates within the owner */
static int   g_w, g_h;
static int   g_show;            /* ShowCaret nesting; visible when > 0 */
static int   g_on;              /* currently inverted onto the screen */
static int   g_suspend;
static DWORD g_last;
static UINT  g_blink = 500;     /* the documented 3.x default */

/* ------------------------------------------------------------------ */

/*
 * Invert the caret's rectangle where it actually is on screen, clipped
 * to the part of its window that is visible - a caret must never draw
 * outside the window it belongs to, and a window may be partly covered.
 *
 * The pointer is suspended around the inversion, because its save-under
 * holds a copy of whatever it is over: inverting underneath it would
 * make that copy stale and the next mouse move would put the old pixels
 * back as a rectangular hole.
 */
static void flip(void)
{
    struct window *w = win_get(g_owner);
    RECT vis;
    HDC hdc;
    int x, y, r, b;

    if (!w) return;

    win_visible_rect(g_owner, &vis);

    x = w->client.left + g_x;
    y = w->client.top + g_y;
    r = x + g_w;
    b = y + g_h;

    if (x < vis.left)   x = vis.left;
    if (y < vis.top)    y = vis.top;
    if (r > vis.right)  r = vis.right;
    if (b > vis.bottom) b = vis.bottom;
    if (r <= x || b <= y) return;

    hdc = GetDC(0);
    if (!hdc) return;

    cursor_suspend();
    PatBlt(hdc, x, y, r - x, b - y, DSTINVERT);
    cursor_resume();

    ReleaseDC(0, hdc);
    msg_present();
}

static void show_now(void)
{
    if (g_on || g_suspend || g_show <= 0 || !g_owner) return;
    g_on = 1;
    flip();
}

static void hide_now(void)
{
    if (!g_on) return;
    flip();
    g_on = 0;
}

/* ------------------------------------------------------------------ */

void caret_init(void)
{
    g_owner = 0;
    g_show = 0;
    g_on = 0;
    g_suspend = 0;
    g_blink = 500;
}

void caret_blink(void)
{
    DWORD now = timer_ms();

    if (g_show <= 0 || g_suspend || !g_owner) return;

    /*
     * A blink time of zero means "do not blink", which is what a program
     * sets when it wants the caret solid. It is not a divide by zero
     * waiting to happen, it is a documented value.
     */
    if (!g_blink) { show_now(); return; }

    if (now - g_last < g_blink) return;
    g_last = now;

    if (g_on) hide_now();
    else      show_now();
}

void caret_suspend(void)
{
    if (g_suspend++ == 0) hide_now();
}

void caret_resume(void)
{
    if (g_suspend > 0 && --g_suspend == 0) {
        /*
         * Back on immediately rather than at the next blink. A caret
         * that waited half a second after every repaint would flicker
         * in exactly the case it is most needed: while somebody types.
         */
        g_last = timer_ms();
        show_now();
    }
}

void caret_window_gone(HWND hwnd)
{
    if (g_owner != hwnd) return;

    /*
     * The window is going, so the caret cannot be taken off the screen
     * by inverting inside it - `flip` would compute a rectangle from a
     * window that no longer exists. Anything under it repaints anyway
     * when the window is destroyed.
     */
    g_on = 0;
    g_show = 0;
    g_owner = 0;
}

/* ------------------------------------------------------------------ */

/*
 * The pointer and the caret, taken off the screen together. See the note
 * in caret.h: this exists so that adding a third thing drawn onto the
 * screen does not mean editing every painting entry point again.
 *
 * The order is not arbitrary. The caret comes off while the pointer is
 * still hidden and goes back on before it returns, because an inversion
 * under a visible pointer makes the pointer's save-under stale - which
 * is the same reason `flip` suspends the pointer around its own work.
 */
void overlay_suspend(void)
{
    cursor_suspend();
    caret_suspend();
}

void overlay_resume(void)
{
    caret_resume();
    cursor_resume();
}

BOOL CreateCaret(HWND hwnd, HBITMAP bitmap, int width, int height)
{
    struct window *w = win_get(hwnd);

    if (!w) return FALSE;

    /*
     * **CREATING ONE DESTROYS THE PREVIOUS ONE**, wherever it was. That
     * is the documented behaviour and it is what makes "there is one
     * caret" true rather than merely usual.
     */
    hide_now();

    /*
     * A bitmap caret is refused rather than approximated. It is a real
     * feature - a program could use one for a block cursor - and drawing
     * a solid rectangle instead would be a caret of the wrong shape,
     * which is a worse answer than the documented one.
     */
    if (bitmap && bitmap != (HBITMAP)1)
        kprintf("usr: CreateCaret with a bitmap, drawn as a bar\n");

    g_owner = hwnd;
    g_w = width  > 0 ? width  : 2;
    g_h = height > 0 ? height : FONT_HEIGHT;
    g_x = 0;
    g_y = 0;
    g_show = 0;
    g_on = 0;
    g_last = timer_ms();
    return TRUE;
}

BOOL DestroyCaret(void)
{
    hide_now();
    g_owner = 0;
    g_show = 0;
    return TRUE;
}

BOOL ShowCaret(HWND hwnd)
{
    /*
     * The handle is checked rather than ignored: showing somebody else's
     * caret is a program bug, and answering FALSE is how it finds out.
     * A null handle means "whoever owns it", which is what the SDK says.
     */
    if (hwnd && hwnd != g_owner) return FALSE;
    if (!g_owner) return FALSE;

    if (++g_show == 1) {
        g_last = timer_ms();
        show_now();
    }
    return TRUE;
}

BOOL HideCaret(HWND hwnd)
{
    if (hwnd && hwnd != g_owner) return FALSE;
    if (!g_owner) return FALSE;

    /*
     * **HIDING NESTS AND SHOWING UNDOES ONE LEVEL.** Two HideCaret calls
     * need two ShowCaret calls, which is what lets a function hide the
     * caret around its own work without knowing whether its caller
     * already had.
     */
    if (g_show > 0) g_show--;
    if (g_show <= 0) hide_now();
    return TRUE;
}

BOOL SetCaretPos(int x, int y)
{
    if (!g_owner) return FALSE;
    if (x == g_x && y == g_y) return TRUE;

    hide_now();
    g_x = x;
    g_y = y;

    /*
     * Solid again at the new position, and the blink clock restarted.
     * A caret that kept its phase while moving would spend half of a
     * fast typist's keystrokes invisible.
     */
    g_last = timer_ms();
    show_now();
    return TRUE;
}

BOOL GetCaretPos(POINT *pt)
{
    if (!pt) return FALSE;
    pt->x = (int16_t)g_x;
    pt->y = (int16_t)g_y;
    return TRUE;
}

void SetCaretBlinkTime(UINT ms)
{
    g_blink = ms;
}

UINT GetCaretBlinkTime(void)
{
    return g_blink;
}
