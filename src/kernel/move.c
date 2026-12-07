/*
 * move.c - dragging a window by its caption.
 *
 * 3.x did not move the window while the mouse was down. It drew an outline
 * the size of the window, in a 50% pattern inverted onto whatever was
 * underneath, moved that outline with the pointer, and only when the button
 * came up did the window itself go to the new place. On a 386 with no
 * acceleration that was the difference between a drag that kept up and one
 * that did not, and it is what the era looked like.
 *
 * Inverting means the same operation erases: the outline is drawn, and
 * drawn again at the same place to remove it, with nothing saved and
 * nothing repainted underneath. That is what PATINVERT is for, which is
 * why milestone 4 added it alongside the raster operations the brief
 * actually listed.
 *
 * The real DefWindowProc entered a modal message loop here, pumping
 * messages itself until the button came up. This is a state machine driven
 * by the ordinary message flow instead. The visible behaviour is the same;
 * the difference is that nothing re-enters GetMessage.
 */

#include "user.h"
#include "window.h"
#include "gdi.h"
#include "fb.h"
#include "cursor.h"
#include "ps2.h"
#include "vk.h"
#include "caret.h"
#include "serial.h"
#include "hook.h"

/* How thick the dragged outline is. */
#define OUTLINE 4

static HBRUSH g_gray;               /* the 50% pattern, inverted onto screen */
static HBITMAP g_gray_bits;

static int  g_moving;
static HWND g_move_wnd;
static int  g_grab_x, g_grab_y;     /* pointer offset within the window */
static RECT g_outline;              /* where the outline currently is */

/*
 * **A RESIZE IS THIS SAME STATE MACHINE MOVING ONE OR TWO EDGES**, which
 * is what made 16.42 cheap: 9.1 built the capture, the tracking and the
 * inverted outline for the caption drag, and 9.6 wrote down that the
 * scroll thumb would want "the same machinery window moving uses". So
 * would a resize, and it turns out to want it almost unchanged - a move
 * carries all four edges of the outline and a size carries the ones the
 * pointer grabbed, and `wm_move_end` needs no second version at all
 * because it has always handed `win_move_screen` a width and a height
 * rather than only a position.
 *
 * The edges are four flags rather than the hit test code, because the
 * code is a number to translate once and a set of edges is what every
 * line after that actually asks.
 */
static int  g_sizing;
static int  g_west, g_east, g_north, g_south;
static int  g_min_cx, g_min_cy;

/*
 * **AND THE KEYBOARD DRIVES THE SAME MACHINE**, which is what SC_MOVE and
 * SC_SIZE with no grab point mean - Move and Size chosen from the system
 * menu, by Alt+Space and a letter or by the pointer. 3.x then moved the
 * outline with the arrow keys, Enter put the window there and Escape put
 * it back, with the pointer a four-headed arrow in the middle of it.
 *
 * So the keys are a virtual pointer: an arrow moves `g_kx` and `g_ky` by
 * a step and hands them to `wm_move_track`, which clamps and draws
 * exactly as a mouse move does, and the real pointer is warped along with
 * them so that the mouse can take over at any moment. **The step is eight
 * pixels, chosen** - a character cell's width - and recorded as such.
 */
#define KEY_STEP 8

static int  g_keys;                 /* driven by the arrow keys */
static int  g_kx, g_ky;             /* the virtual pointer */

/*
 * The 50% pattern, built through the public API rather than poked into a
 * bitmap directly: an 8x8 compatible bitmap selected into a memory DC and
 * filled a pixel at a time. Black and white alternating is what inverts to
 * the dithered grey the era drew.
 */
static void make_gray_brush(void)
{
    HDC screen = GetDC(0);
    HDC mem;
    int x, y;

    if (!screen) return;

    g_gray_bits = CreateCompatibleBitmap(screen, 8, 8);
    mem = CreateCompatibleDC(screen);
    if (!g_gray_bits || !mem) {
        ReleaseDC(0, screen);
        return;
    }

    SelectObject(mem, g_gray_bits);
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++)
            SetPixel(mem, x, y, ((x + y) & 1) ? RGB(255, 255, 255)
                                              : RGB(0, 0, 0));

    DeleteDC(mem);
    ReleaseDC(0, screen);

    g_gray = CreatePatternBrush(g_gray_bits);
}

/* Draw or erase: with PATINVERT they are the same operation. */
static void toggle_outline(const RECT *r)
{
    HDC hdc = GetDC(0);
    HBRUSH old;
    int w = r->right - r->left;
    int h = r->bottom - r->top;

    if (!hdc) return;
    if (!g_gray) { ReleaseDC(0, hdc); return; }

    old = (HBRUSH)SelectObject(hdc, g_gray);

    /* Four bars rather than a filled rectangle, so the middle is left
       alone and whatever is under the window stays visible. */
    PatBlt(hdc, r->left, r->top, w, OUTLINE, PATINVERT);
    PatBlt(hdc, r->left, r->bottom - OUTLINE, w, OUTLINE, PATINVERT);
    PatBlt(hdc, r->left, r->top + OUTLINE, OUTLINE, h - OUTLINE * 2, PATINVERT);
    PatBlt(hdc, r->right - OUTLINE, r->top + OUTLINE, OUTLINE,
           h - OUTLINE * 2, PATINVERT);

    SelectObject(hdc, old);
    ReleaseDC(0, hdc);
}

int wm_moving(void)
{
    return g_moving;
}

void wm_move_begin(HWND hwnd, int x, int y)
{
    struct window *w = win_get(hwnd);

    if (g_moving || !w) return;

    /*
     * **A MAXIMISED WINDOW DOES NOT MOVE**, which 3.x showed by greying
     * Move in its system menu - and until 16.42 there was no maximised
     * window for the question to be asked about. It is refused here
     * rather than in the hit test, because the caption of a maximised
     * window is still the caption: the restore box is on it and has to
     * stay clickable, so HTCAPTION is the right answer to where the
     * pointer is and the wrong answer to whether a drag may start.
     *
     * Dragging one would leave WS_MAXIMIZE set on a window that is no
     * longer where its parent is, so the next restore would put back a
     * rectangle relative to nothing and the state would be a lie.
     */
    if (w->style & WS_MAXIMIZE) return;
    if (!g_gray) make_gray_brush();

    g_move_wnd = hwnd;
    g_grab_x = x - w->rect.left;
    g_grab_y = y - w->rect.top;
    g_outline = w->rect;
    g_moving = 1;
    g_sizing = 0;

    SetCapture(hwnd);

    /* The pointer is left visible, as it was, but it must not be drawn on
       top of an outline it would then be restored over. */
    overlay_suspend();
    toggle_outline(&g_outline);
    overlay_resume();

    kprintf("wm: moving window %d, grabbed at %d,%d\n",
            (int)hwnd, g_grab_x, g_grab_y);
}

/*
 * **THE POINTER KEEPS THE OFFSET IT HAD FROM THE EDGE IT GRABBED**, which
 * is what stops a resize jumping the moment it starts: the border is four
 * pixels wide, so a press two pixels inside it must not move the edge two
 * pixels. That is the same reason `wm_move_begin` records a grab point
 * rather than centring the window on the pointer.
 */
/*
 * **WHICH EDGES AN HT CODE NAMES**, in one place because there are two
 * callers now: the drag, and `drag_ht` below, which turns them back. Two
 * copies of that is two answers to one question, and the one nobody
 * reads is the one that drifts - which is the rule `bar_rect`,
 * `just_step` and `size_kind` already follow.
 */
static void edges_from_ht(int ht, int *west, int *east,
                          int *north, int *south)
{
    *west  = (ht == HTLEFT  || ht == HTTOPLEFT  || ht == HTBOTTOMLEFT);
    *east  = (ht == HTRIGHT || ht == HTTOPRIGHT || ht == HTBOTTOMRIGHT);
    *north = (ht == HTTOP    || ht == HTTOPLEFT    || ht == HTTOPRIGHT);
    *south = (ht == HTBOTTOM || ht == HTBOTTOMLEFT || ht == HTBOTTOMRIGHT);
}

/*
 * And back again. **THE CORNERS HAVE TO BE TESTED BEFORE THE EDGES THEY
 * CONTAIN**, or a drag on a corner answers with one of its two edges -
 * which would put a straight double arrow where a diagonal one belongs
 * and is exactly the kind of wrong answer that still looks like a
 * cursor.
 */
static int drag_ht(int west, int east, int north, int south)
{
    if (north && west) return HTTOPLEFT;
    if (north && east) return HTTOPRIGHT;
    if (south && west) return HTBOTTOMLEFT;
    if (south && east) return HTBOTTOMRIGHT;
    if (west)  return HTLEFT;
    if (east)  return HTRIGHT;
    if (north) return HTTOP;
    if (south) return HTBOTTOM;
    return 0;
}

void wm_size_begin(HWND hwnd, int ht, int x, int y)
{
    struct window *w = win_get(hwnd);

    if (g_moving || !w) return;
    if (!g_gray) make_gray_brush();

    edges_from_ht(ht, &g_west, &g_east, &g_north, &g_south);
    if (!g_west && !g_east && !g_north && !g_south) return;

    wm_min_size(hwnd, &g_min_cx, &g_min_cy);

    g_move_wnd = hwnd;
    g_grab_x = x - (g_west  ? w->rect.left : w->rect.right);
    g_grab_y = y - (g_north ? w->rect.top  : w->rect.bottom);
    g_outline = w->rect;
    g_moving = 1;
    g_sizing = 1;

    SetCapture(hwnd);

    overlay_suspend();
    toggle_outline(&g_outline);
    overlay_resume();

    kprintf("wm: sizing window %d by its %s, floor %dx%d\n",
            (int)hwnd, wm_hit_name(ht), g_min_cx, g_min_cy);
}

/*
 * **THE EDGES ARE THE TRUTH AND THE HT CODE IS DERIVED FROM THEM**,
 * rather than the code being stored alongside: `wm_size_begin` turns one
 * into four booleans and the tracking reads those, so a stored copy of
 * the code is a second answer to one question.
 */
int wm_drag_hittest(void)
{
    if (!g_moving || !g_sizing) return 0;
    return drag_ht(g_west, g_east, g_north, g_south);
}

/*
 * **THE ROUND TRIP, WHICH IS WHAT NOTHING ELSE CAN SEE.** A drag's
 * cursor is only on the screen while somebody is dragging, so no boot
 * check and no application can reach it - 16.47 found the bug it covers
 * by photographing a resize. The arithmetic underneath is reachable, and
 * it is where the mistake would be: the eight codes are not in the
 * obvious order, so a `drag_ht` that tested the edges before the corners
 * answers HTLEFT for a corner and puts a straight arrow on a diagonal.
 *
 * Eight bits, 255 when every code comes home.
 */
void wm_drag_selftest(void)
{
    static const int codes[] = {
        HTLEFT, HTRIGHT, HTTOP, HTTOPLEFT,
        HTTOPRIGHT, HTBOTTOM, HTBOTTOMLEFT, HTBOTTOMRIGHT
    };
    int score = 0, i;

    for (i = 0; i < 8; i++) {
        int w, e, n, s;

        edges_from_ht(codes[i], &w, &e, &n, &s);
        if (drag_ht(w, e, n, s) == codes[i]) score |= 1 << i;
    }

    if (score == 255)
        kprintf("wm: drag selftest OK, %d of 255\n", score);
    else
        kprintf("wm: DRAG SELFTEST WRONG, %d of 255\n", score);
}

/*
 * The edges the pointer grabbed follow it, and the ones it did not stay
 * where they were - so a drag on the left edge widens the window to the
 * left without moving its right, which is what a resize IS and is the
 * whole difference from a move.
 *
 * **AND THE MOVING EDGE STOPS AT THE FLOOR RATHER THAN CROSSING IT.**
 * Clamping the edge rather than refusing the whole step is what keeps the
 * drag continuous: a refusal would leave the outline behind the pointer
 * and then jump when it came back.
 */
static void size_track(int x, int y, RECT *next)
{
    *next = g_outline;

    if (g_west)  next->left   = (int16_t)(x - g_grab_x);
    if (g_east)  next->right  = (int16_t)(x - g_grab_x);
    if (g_north) next->top    = (int16_t)(y - g_grab_y);
    if (g_south) next->bottom = (int16_t)(y - g_grab_y);

    if (next->right - next->left < g_min_cx) {
        if (g_west) next->left  = (int16_t)(next->right - g_min_cx);
        else        next->right = (int16_t)(next->left + g_min_cx);
    }
    if (next->bottom - next->top < g_min_cy) {
        if (g_north) next->top    = (int16_t)(next->bottom - g_min_cy);
        else         next->bottom = (int16_t)(next->top + g_min_cy);
    }
}

void wm_move_track(int x, int y)
{
    RECT next;
    int w, h;

    if (!g_moving) return;
    if (g_keys) { g_kx = x; g_ky = y; }     /* the mouse took over */

    if (g_sizing) {
        size_track(x, y, &next);
        if (next.left == g_outline.left && next.top == g_outline.top &&
            next.right == g_outline.right && next.bottom == g_outline.bottom)
            return;
        overlay_suspend();
        toggle_outline(&g_outline);     /* erase */
        g_outline = next;
        toggle_outline(&g_outline);     /* draw */
        overlay_resume();
        return;
    }

    w = g_outline.right - g_outline.left;
    h = g_outline.bottom - g_outline.top;

    next.left   = (int16_t)(x - g_grab_x);
    next.top    = (int16_t)(y - g_grab_y);
    next.right  = (int16_t)(next.left + w);
    next.bottom = (int16_t)(next.top + h);

    if (next.left == g_outline.left && next.top == g_outline.top) return;

    overlay_suspend();
    toggle_outline(&g_outline);         /* erase */
    g_outline = next;
    toggle_outline(&g_outline);         /* draw */
    overlay_resume();
}

void wm_move_end(void)
{
    HWND hwnd = g_move_wnd;

    if (!g_moving) return;

    overlay_suspend();
    toggle_outline(&g_outline);
    overlay_resume();

    g_moving = 0;
    g_move_wnd = 0;
    ReleaseCapture();
    if (g_keys) {
        g_keys = 0;
        cursor_set(cursor_arrow());
    }

    /* A lesson may refuse it - see hook_cbt. */
    if (hook_cbt_movesize(hwnd, g_outline.left, g_outline.top,
                          g_outline.right, g_outline.bottom)) {
        kprintf("wm: window %d stays where it was, refused by a CBT hook\n",
                (int)hwnd);
        return;
    }

    /* Unchanged for a resize, which is the point: this has always passed a
       width and a height rather than only a position. */
    win_move_screen(hwnd, g_outline.left, g_outline.top,
               g_outline.right - g_outline.left,
               g_outline.bottom - g_outline.top, TRUE);

    if (g_sizing)
        kprintf("wm: window %d sized to %dx%d at %d,%d\n", (int)hwnd,
                g_outline.right - g_outline.left,
                g_outline.bottom - g_outline.top,
                g_outline.left, g_outline.top);
    else
        kprintf("wm: window %d moved to %d,%d\n",
                (int)hwnd, g_outline.left, g_outline.top);
    g_sizing = 0;
}

/*
 * **ESCAPE PUTS IT BACK**, for a drag by the mouse as well as by the
 * keys, which is what 3.x did: the outline is erased and the window has
 * not moved, because it never moves until the drag ends.
 */
static void move_cancel(void)
{
    HWND hwnd = g_move_wnd;

    overlay_suspend();
    toggle_outline(&g_outline);
    overlay_resume();

    g_moving = 0;
    g_move_wnd = 0;
    g_sizing = 0;
    ReleaseCapture();
    if (g_keys) {
        g_keys = 0;
        cursor_set(cursor_arrow());
    }
    kprintf("wm: drag of window %d cancelled\n", (int)hwnd);
}

/* The real pointer follows the virtual one, so the mouse can take over. */
static void key_warp(void)
{
    ps2_set_mouse_pos(g_kx, g_ky);
    cursor_move(g_kx, g_ky);
}

/*
 * **SC_MOVE OR SC_SIZE WITH NO GRAB POINT.** The outline goes up where the
 * window is and the pointer goes to its middle as the four-headed arrow,
 * IDC_SIZE - one of the four cursors 16.47 measured and 16.55 drew for
 * exactly this. A size starts holding no edge: the first arrow chooses
 * one, as 3.x did, and the pointer goes to it.
 */
void wm_move_keys_begin(HWND hwnd, int sizing)
{
    struct window *w = win_get(hwnd);
    HCURSOR four = cursor_predefined(IDC_SIZE);

    if (g_moving || !w) return;
    if ((w->style & WS_MAXIMIZE) || (w->style & WS_MINIMIZE)) return;
    if (!g_gray) make_gray_brush();

    g_kx = (w->rect.left + w->rect.right) / 2;
    g_ky = (w->rect.top + w->rect.bottom) / 2;
    g_move_wnd = hwnd;
    g_outline = w->rect;
    g_grab_x = g_kx - w->rect.left;
    g_grab_y = g_ky - w->rect.top;
    g_west = g_east = g_north = g_south = 0;
    g_sizing = sizing;
    if (sizing) wm_min_size(hwnd, &g_min_cx, &g_min_cy);
    g_moving = 1;
    g_keys = 1;

    SetCapture(hwnd);
    key_warp();
    if (four) cursor_set(four);

    overlay_suspend();
    toggle_outline(&g_outline);
    overlay_resume();
    msg_present();

    kprintf("wm: %s window %d from the keyboard\n",
            sizing ? "sizing" : "moving", (int)hwnd);
}

int wm_move_by_keys(void)
{
    return g_moving && g_keys;
}

/*
 * One keystroke while a drag is up, or zero if it is not the drag's.
 *
 * **A DRAG BY THE KEYS OWNS THE KEYBOARD**, the way an open menu does, so
 * every key is eaten while it lasts - a letter typed into the window
 * underneath a moving outline would be a key the person did not mean for
 * it. A drag by the MOUSE owns only Escape, which cancels it.
 *
 * For a size, the first arrow on an axis CHOOSES that edge and does not
 * move it, and an arrow on the other axis then adds the second edge of a
 * corner. After that the arrows move what is held. The cursor becomes
 * the double arrow `wm_drag_hittest` names, which is the mouse's own.
 *
 * **AND WHAT IT DRAWS HAS TO BE PRESENTED**, because the screen is a
 * backbuffer and a mouse drag is presented on WM_MOUSEMOVE - which a key
 * the drag has eaten never reaches. The first photographs of a keyboard
 * move showed the window moved and no outline on the way.
 */
static int move_key_body(UINT msg, WORD vk);

int wm_move_key(UINT msg, WORD vk)
{
    int r = move_key_body(msg, vk);

    if (r) msg_present();
    return r;
}

static int move_key_body(UINT msg, WORD vk)
{
    int horiz, dir;

    if (!g_moving) return 0;
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN && msg != WM_KEYUP &&
        msg != WM_SYSKEYUP && msg != WM_CHAR)
        return 0;
    if (!g_keys) {
        if (msg == WM_KEYDOWN && vk == VK_ESCAPE) { move_cancel(); return 1; }
        return 0;
    }
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return 1;

    switch (vk) {
    case VK_ESCAPE: move_cancel(); return 1;
    case VK_RETURN: wm_move_end(); return 1;
    case VK_LEFT:  horiz = 1; dir = -1; break;
    case VK_RIGHT: horiz = 1; dir =  1; break;
    case VK_UP:    horiz = 0; dir = -1; break;
    case VK_DOWN:  horiz = 0; dir =  1; break;
    default: return 1;
    }

    if (g_sizing && horiz && !g_west && !g_east) {
        if (dir < 0) g_west = 1; else g_east = 1;
        g_kx = dir < 0 ? g_outline.left : g_outline.right;
        g_grab_x = 0;
    } else if (g_sizing && !horiz && !g_north && !g_south) {
        if (dir < 0) g_north = 1; else g_south = 1;
        g_ky = dir < 0 ? g_outline.top : g_outline.bottom;
        g_grab_y = 0;
    } else {
        if (horiz) g_kx += dir * KEY_STEP; else g_ky += dir * KEY_STEP;
        wm_move_track(g_kx, g_ky);
        key_warp();
        return 1;
    }

    /* An edge was chosen: the pointer goes to it, and becomes its arrow. */
    {
        int ht = drag_ht(g_west, g_east, g_north, g_south);
        HCURSOR s;

        if (!g_west && !g_east) g_kx = (g_outline.left + g_outline.right) / 2;
        if (!g_north && !g_south) g_ky = (g_outline.top + g_outline.bottom) / 2;
        key_warp();
        s = cursor_for_hit(ht);
        if (s) cursor_set(s);
        kprintf("wm: sizing by the %s from the keyboard\n", wm_hit_name(ht));
    }
    return 1;
}
