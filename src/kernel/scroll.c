/*
 * scroll.c - both kinds of scroll bar, and the one tracker they share.
 *
 * A WINDOW scroll bar comes from WS_VSCROLL or WS_HSCROLL, belongs to
 * the frame and shrinks the client area. A SCROLLBAR CONTROL is a child
 * window an application places, and is the last of the three classes
 * 16.16 counted and did not write.
 *
 * **They are one piece of code, and that is the point.** The bevel, the
 * arrow glyph, the thumb arithmetic, the hit test and the drag are the
 * same for both; writing them twice is how the copy nobody looks at
 * drifts from the one that is drawn, which is the rule GetSystemMetrics
 * has followed since 16.6. `bar_rect` is the only function that knows
 * which kind it has - it answers a rectangle in SCREEN coordinates - and
 * everything above it is the same code for a frame and for a control.
 *
 * State lives here rather than in struct window because a scroll bar has
 * three numbers per axis and only some windows have any, and because
 * this is where the drawing already is. A table keyed by handle is the
 * same shortcut Program Manager was told off for in milestone 9.5, and
 * it is the right answer here for the opposite reason: this is USER's
 * own state, not an application's, so there is no cbWndExtra to put it
 * in.
 *
 * **BUT ITS SIZE IS A MEASUREMENT RATHER THAN A NUMBER.** It was
 * sixteen, on the reasoning above that only some windows have a bar -
 * and SOUNDREC.EXE calls SetScrollPos on every one of its fifteen
 * controls, which is legal and was a common way to keep a word of
 * per-window state in 1993. With the shell's four already there the
 * seventeenth was refused. A window cannot need more than one slot, so
 * one per window is the size that cannot be wrong, and it is 2.7KB on a
 * machine whose floor is four gigabytes.
 *
 * Seventh instance of the shape, after DLG_ITEM_MAX in 16.17, the window
 * text in 16.19, NE_MAX_SEGMENTS in 16.22 and MAX_CLASSES and GLOBAL_MAX
 * in 16.25: **a limit chosen here is not a measurement, and the way to
 * tell them apart is to run a shipped application.**
 */

#include "scroll.h"
#include "user.h"
#include "window.h"
#include "control.h"
#include "vk.h"
#include "serial.h"

#define MAX_BARS MAX_WINDOWS

#define CR_FACE     RGB(0xC0, 0xC0, 0xC0)
#define CR_SHADOW   RGB(0x80, 0x80, 0x80)
#define CR_HILIGHT  RGB(0xFF, 0xFF, 0xFF)
#define CR_FRAME    RGB(0x00, 0x00, 0x00)

struct bar {
    int min, max, pos;
    int hidden;          /* taken away by a range of nothing; see below */
    int disabled;        /* EnableScrollBar's ESB_DISABLE_LTUP and _RTDN */
};

#define ESB_DISABLE_LTUP 0x0001
#define ESB_DISABLE_RTDN 0x0002

struct sb_state {
    int         in_use;
    HWND        hwnd;
    struct bar  v, h;
};

static struct sb_state g_bars[MAX_BARS];

void scroll_init(void)
{
    int i;

    for (i = 0; i < MAX_BARS; i++) g_bars[i].in_use = 0;
}

/*
 * **A WINDOW'S SCROLL STATE HAS TO BE GIVEN BACK**, and it never was
 * until 16.17. Sixteen slots, one per window that ever had a bar, and
 * nothing that freed one - which is the FOURTH instance of the shape
 * CLAUDE.md states flatly: a fixed-size table with nothing that frees a
 * slot is not a limit, it is a countdown. The local heap table in 16.14,
 * the process slots in 12.16, the menus in 16.15, and this.
 *
 * It took PIFEDIT.EXE to reach it, because a scroll bar is asked for by
 * a window with WS_VSCROLL and the shell has four of those - so the
 * countdown only runs when programs start and stop. Starting PIF Editor
 * was the seventeenth.
 *
 * DestroyWindow calls this, which is the one place that knows a window
 * has stopped existing.
 */
void sb_window_gone(HWND hwnd)
{
    int i;

    for (i = 0; i < MAX_BARS; i++)
        if (g_bars[i].in_use && g_bars[i].hwnd == hwnd)
            g_bars[i].in_use = 0;
}

static struct sb_state *state_for(HWND hwnd, int create)
{
    int i;

    /*
     * **A WINDOW THAT DOES NOT EXIST HAS NO SCROLL STATE.** A program
     * asking for the range of a control it could not create passes the
     * zero `GetDlgItem` gave it, and without this that zero takes a slot
     * and keeps it - which is a leak with no window to free it. SOUNDREC
     * did exactly that with the SCROLLBAR this kernel had not got.
     */
    if (!IsWindow(hwnd)) return NULL;

    for (i = 0; i < MAX_BARS; i++)
        if (g_bars[i].in_use && g_bars[i].hwnd == hwnd) return &g_bars[i];

    if (!create) return NULL;

    for (i = 0; i < MAX_BARS; i++) {
        if (g_bars[i].in_use) continue;
        /* CLEARED rather than listed, on 16.43's rule: a slot is reused
           and a field added later is the one a list forgets - `hidden`
           was, the day it was added. */
        {
            uint8_t *p = (uint8_t *)&g_bars[i];
            unsigned k;

            for (k = 0; k < sizeof g_bars[i]; k++) p[k] = 0;
        }
        g_bars[i].in_use = 1;
        g_bars[i].hwnd   = hwnd;
        return &g_bars[i];
    }

    kprintf("sb: no room for scroll state on window %d, all %d in use\n",
            (int)hwnd, MAX_BARS);
    return NULL;
}

static DWORD style_of(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    return w ? w->style : 0;
}

/* A control is vertical when it says so, and that one bit is the whole
   of SBS_HORZ versus SBS_VERT. */
static int ctl_vertical(HWND hwnd)
{
    return (style_of(hwnd) & SBS_VERT) ? 1 : 0;
}

/*
 * **SB_CTL SAYS THE HANDLE IS THE BAR**, where SB_VERT and SB_HORZ say
 * the handle is a window that HAS one. A control has exactly one bar, so
 * which of the two fields holds it is an implementation detail - it is
 * chosen by the control's own orientation so that everything reading it
 * agrees without being told.
 */
static struct bar *bar_of(struct sb_state *s, HWND hwnd, int which)
{
    if (!s) return NULL;
    if (which == SB_CTL) return ctl_vertical(hwnd) ? &s->v : &s->h;
    return (which == SB_VERT) ? &s->v : &s->h;
}

/* ------------------------------------------------------------------ */

/*
 * **A SCROLL BAR CONTROL HAS NO SCROLL BARS OF ITS OWN**, whatever its
 * style says - and CARDFILE.EXE's says WS_HSCROLL. Its status strip
 * holds a 34 by 16 bar created as 0x50100000, which is SBS_HORZ with
 * the window bit set as well, measured off its own push of the style.
 * Taken literally, the frame took the bar's whole sixteen pixels and
 * left a client of nothing, so the two arrows that flip the cards came
 * out as a grey block. The bit is the control's by construction - it IS
 * a horizontal bar - so the frame never reads it. Asked of the class's
 * own procedure rather than the window's, because a program that
 * subclasses the control has not stopped it being one.
 */
static LRESULT scrollbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static int is_control(HWND hwnd)
{
    return win_class_proc(hwnd) == scrollbar_proc;
}

int scroll_width(HWND hwnd)
{
    DWORD st = style_of(hwnd);

    if ((st & WS_MINIMIZE) || is_control(hwnd)) return 0;
    return (st & WS_VSCROLL) ? SCROLL_SIZE : 0;
}

int scroll_height(HWND hwnd)
{
    DWORD st = style_of(hwnd);

    if ((st & WS_MINIMIZE) || is_control(hwnd)) return 0;
    return (st & WS_HSCROLL) ? SCROLL_SIZE : 0;
}

/*
 * The one function that knows there are two kinds. It answers where the
 * bar is IN SCREEN COORDINATES, which every window's rectangle already
 * is - milestone 5's decision, so that hit testing and painting need no
 * conversion.
 *
 * For a window bar the rectangle includes the one-pixel black rule that
 * separates it from the client area; `scroll_paint` draws that and hands
 * `paint_bar` what is left, because a CONTROL has no client area beside
 * it and therefore no rule.
 */
static int bar_rect(HWND hwnd, int which, RECT *r, int *vertical)
{
    struct window *w = win_get(hwnd);

    if (!w) return 0;

    if (which == SB_CTL) {
        *r = w->rect;
        *vertical = ctl_vertical(hwnd);
        return (r->right > r->left && r->bottom > r->top);
    }

    /*
     * **WITH BOTH BARS, EACH STOPS AT THE CLIENT AREA'S EDGE** and the
     * square where they would cross is neither's. Until November 2026
     * each ran to the sizing border, so the horizontal bar - painted
     * second - covered the vertical one's last sixteen pixels, which is
     * its down arrow: every Program Manager group had an up arrow and no
     * down one. Found on the EliteBook, by looking.
     */
    if (which == SB_VERT) {
        if (!scroll_width(hwnd)) return 0;
        r->left   = w->client.right;
        r->top    = w->client.top;
        r->right  = (int16_t)(w->client.right + SCROLL_SIZE);
        r->bottom = w->client.bottom;
        *vertical = 1;
    } else {
        if (!scroll_height(hwnd)) return 0;
        r->left   = w->client.left;
        r->top    = w->client.bottom;
        r->right  = w->client.right;
        r->bottom = (int16_t)(w->client.bottom + SCROLL_SIZE);
        *vertical = 0;
    }
    return (r->right > r->left && r->bottom > r->top);
}

/* ------------------------------------------------------------------ */

/* A control repaints as a window does; a window's own bar is part of the
   frame, so it repaints with the frame. One place knows which. */
static void repaint(HWND hwnd, int which)
{
    if (which == SB_CTL) InvalidateRect(hwnd, NULL, FALSE);
    else                 wm_paint_nonclient(hwnd);
}

/*
 * **A WINDOW BAR WHOSE RANGE IS NOTHING IS TAKEN AWAY**, and given back
 * when it is something again. That is the 3.x rule for WS_VSCROLL and
 * WS_HSCROLL - a minimum equal to the maximum removes the bar - and it
 * is how a program of the era said "nothing to scroll". **The evidence
 * is a program that has no other way**: PIFEDIT.EXE creates its main
 * window WS_VSCROLL, imports no ShowScrollBar, and calls
 * SetScrollRange(hwnd, SB_VERT, 0, 0, FALSE) whenever its form fits.
 * Until 17.9 the bar stayed, an empty grey track over sixteen pixels of
 * the form.
 *
 * **ONLY A BAR THIS TOOK AWAY IS GIVEN BACK**, because a program that
 * hid one itself with ShowScrollBar did not ask for it back by setting a
 * range. And a CONTROL is never hidden this way - an SB_CTL bar with no
 * range is a bar with no thumb, which is what Write and Paintbrush's
 * colour dialog show.
 *
 * `keep` is LBS_DISABLENOSCROLL's, which 24 of the shipped desktop's 59
 * list boxes ask for: the bar stays, disabled, rather than going.
 */
int scroll_set_range(HWND hwnd, int which, int min, int max, BOOL redraw,
                     int keep)
{
    struct bar *b = bar_of(state_for(hwnd, 1), hwnd, which);
    struct window *w = win_get(hwnd);
    DWORD bit = (which == SB_VERT) ? WS_VSCROLL : WS_HSCROLL;

    if (!b) return 0;
    if (max < min) max = min;

    b->min = min;
    b->max = max;
    if (b->pos < min) b->pos = min;
    if (b->pos > max) b->pos = max;

    if (which != SB_CTL && w && !keep) {
        if (min == max && (w->style & bit)) {
            b->hidden = 1;
            ShowScrollBar(hwnd, which, FALSE);
            return 1;
        }
        if (min != max && b->hidden) {
            b->hidden = 0;
            ShowScrollBar(hwnd, which, TRUE);
            return 1;
        }
    }

    if (redraw) repaint(hwnd, which);
    return 1;
}

int SetScrollRange(HWND hwnd, int which, int min, int max, BOOL redraw)
{
    return scroll_set_range(hwnd, which, min, max, redraw, 0);
}

int SetScrollPos(HWND hwnd, int which, int pos, BOOL redraw)
{
    struct bar *b = bar_of(state_for(hwnd, 1), hwnd, which);
    int prev;

    if (!b) return 0;

    prev = b->pos;
    if (pos < b->min) pos = b->min;
    if (pos > b->max) pos = b->max;
    b->pos = pos;

    if (redraw && pos != prev) repaint(hwnd, which);
    return prev;
}

int GetScrollPos(HWND hwnd, int which)
{
    struct bar *b = bar_of(state_for(hwnd, 0), hwnd, which);
    return b ? b->pos : 0;
}

void GetScrollRange(HWND hwnd, int which, int *min, int *max)
{
    struct bar *b = bar_of(state_for(hwnd, 0), hwnd, which);

    if (min) *min = b ? b->min : 0;
    if (max) *max = b ? b->max : 0;
}

/*
 * EnableScrollBar(hwnd, bar, arrows), 3.1's: either arrow of a bar made
 * one that cannot be pressed - drawn as the display driver's inactive
 * arrow, wm_arrow_inactive - or made live again. SB_BOTH is both bars;
 * the answer is whether anything changed, so asking twice for the same
 * state answers FALSE the second time. A disabled arrow is refused where
 * it is pressed, so the program is never told about it; the thumb and
 * the track still work, as they did.
 */
static int esb_apply(struct bar *b, int arrows)
{
    int was = b->disabled;

    b->disabled = arrows & (ESB_DISABLE_LTUP | ESB_DISABLE_RTDN);
    return b->disabled != was;
}

BOOL EnableScrollBar(HWND hwnd, int which, int arrows)
{
    struct sb_state *s = state_for(hwnd, 1);
    int changed = 0;

    if (!s) return FALSE;
    if (which == SB_BOTH) {
        changed |= esb_apply(&s->v, arrows);
        changed |= esb_apply(&s->h, arrows);
    } else {
        struct bar *b = bar_of(s, hwnd, which);

        if (!b) return FALSE;
        changed = esb_apply(b, arrows);
    }
    if (changed) {
        if (which == SB_BOTH) { repaint(hwnd, SB_VERT); repaint(hwnd, SB_HORZ); }
        else repaint(hwnd, which);
    }
    return changed ? TRUE : FALSE;
}

/* ------------------------------------------------------------------ */

static void fill(HDC hdc, int x, int y, int w, int h, COLORREF c)
{
    HBRUSH br = CreateSolidBrush(c);
    RECT r;

    r.left = (int16_t)x; r.top = (int16_t)y;
    r.right = (int16_t)(x + w); r.bottom = (int16_t)(y + h);
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

/*
 * The bevel and the arrow glyph both live in wm.c - see `wm_raised` in
 * user.h. They were written out here as well, which made two copies of
 * one measurement, and 16.16 was about to make a third for the combo
 * box's drop-down button.
 */

/*
 * The thumb's size and position. A bar with no range has no thumb at
 * all, which is what the reference capture shows on a group window
 * holding fewer items than fit: face grey from one arrow to the other.
 *
 * **IT ROUNDS RATHER THAN TRUNCATING**, and that is what makes it
 * invertible: `pos_at` below is its inverse, and a drag has to bring the
 * same position home the way `DPtoLP` does in 16.18. Truncating on the
 * way out and rounding on the way back loses a position at every second
 * pixel - not visibly, which is exactly why it is checked by arithmetic.
 */
static int thumb_at(const struct bar *b, int track, int *size)
{
    int span = b->max - b->min;
    int t;

    if (span <= 0 || track < SCROLL_SIZE) { *size = 0; return 0; }

    t = SCROLL_SIZE;
    if (t > track) t = track;
    *size = t;

    return ((b->pos - b->min) * (track - t) + span / 2) / span;
}

/*
 * And back: which position a thumb at `off` names. The round trip is
 * exact only while the range is no wider than the track - a bar with ten
 * thousand positions and a hundred and sixty pixels cannot name them all
 * and never could, which is arithmetic rather than a shortcoming.
 */
static int pos_at(const struct bar *b, int track, int size, int off)
{
    int span = b->max - b->min;
    int t    = track - size;

    if (span <= 0 || t <= 0) return b->min;
    if (off <= 0) return b->min;
    if (off >= t) return b->max;
    return b->min + (off * span + t / 2) / t;
}

static void paint_bar(HDC hdc, const struct bar *b, int x, int y,
                      int w, int h, int vertical)
{
    int track, off, size;

    if (w <= 0 || h <= 0) return;

    fill(hdc, x, y, w, h, CR_FACE);

    if (vertical) {
        if (h < SCROLL_SIZE * 2) return;
        wm_raised(hdc, x, y, w, SCROLL_SIZE);
        wm_raised(hdc, x, y + h - SCROLL_SIZE, w, SCROLL_SIZE);
        (b->disabled & ESB_DISABLE_LTUP ? wm_arrow_inactive : wm_arrow)
            (hdc, x + w / 2, y + 5, WM_TRI_UP);
        (b->disabled & ESB_DISABLE_RTDN ? wm_arrow_inactive : wm_arrow)
            (hdc, x + w / 2, y + h - SCROLL_SIZE + 8, WM_TRI_DOWN);
        track = h - SCROLL_SIZE * 2;
    } else {
        if (w < SCROLL_SIZE * 2) return;
        wm_raised(hdc, x, y, SCROLL_SIZE, h);
        wm_raised(hdc, x + w - SCROLL_SIZE, y, SCROLL_SIZE, h);
        (b->disabled & ESB_DISABLE_LTUP ? wm_arrow_inactive : wm_arrow)
            (hdc, x + 5, y + h / 2, WM_TRI_LEFT);
        (b->disabled & ESB_DISABLE_RTDN ? wm_arrow_inactive : wm_arrow)
            (hdc, x + w - SCROLL_SIZE + 8, y + h / 2, WM_TRI_RIGHT);
        track = w - SCROLL_SIZE * 2;
    }

    off = thumb_at(b, track, &size);
    if (!size) return;

    if (vertical) wm_raised(hdc, x, y + SCROLL_SIZE + off, w, size);
    else          wm_raised(hdc, x + SCROLL_SIZE + off, y, size, h);
}

void scroll_paint(HDC hdc, HWND hwnd)
{
    struct sb_state *s;
    RECT r;
    int vertical;

    /* Every window's frame comes through here, so the state is asked for
       only once there is a bar to keep it for. */
    if (!scroll_width(hwnd) && !scroll_height(hwnd)) return;
    s = state_for(hwnd, 1);
    if (!s) return;

    /* The black rule belongs to a WINDOW bar: it is what separates the
       bar from the client area, and it is measured. */
    if (bar_rect(hwnd, SB_VERT, &r, &vertical)) {
        fill(hdc, r.left, r.top, 1, r.bottom - r.top, CR_FRAME);
        paint_bar(hdc, &s->v, r.left + 1, r.top,
                  (r.right - r.left) - 1, r.bottom - r.top, 1);
    }
    if (bar_rect(hwnd, SB_HORZ, &r, &vertical)) {
        fill(hdc, r.left, r.top, r.right - r.left, 1, CR_FRAME);
        paint_bar(hdc, &s->h, r.left, r.top + 1,
                  r.right - r.left, (r.bottom - r.top) - 1, 0);
    }

    /* The square where the two would cross: face, with each bar's rule
       carried on along its side so it is closed against the client. */
    if (scroll_width(hwnd) && scroll_height(hwnd)) {
        struct window *w = win_get(hwnd);
        int x = w->client.right, y = w->client.bottom;
        int cw = SCROLL_SIZE, ch = SCROLL_SIZE;

        if (cw > 0 && ch > 0) {
            fill(hdc, x, y, cw, ch, CR_FACE);
            fill(hdc, x, y, 1, ch, CR_FRAME);
            fill(hdc, x, y, cw, 1, CR_FRAME);
        }
    }
}

/* Whether a point is in that square, which belongs to neither bar. */
int scroll_corner(HWND hwnd, int px, int py)
{
    struct window *w = win_get(hwnd);

    if (!w || !scroll_width(hwnd) || !scroll_height(hwnd)) return 0;
    return px >= w->client.right && px < w->client.right + SCROLL_SIZE &&
           py >= w->client.bottom && py < w->client.bottom + SCROLL_SIZE;
}

/* ------------------------------------------------------------------ */

int scroll_hit(HWND hwnd, int px, int py)
{
    RECT r;
    int vertical;

    if (bar_rect(hwnd, SB_VERT, &r, &vertical) &&
        px >= r.left && px < r.right && py >= r.top && py < r.bottom)
        return HTVSCROLL;

    if (bar_rect(hwnd, SB_HORZ, &r, &vertical) &&
        px >= r.left && px < r.right && py >= r.top && py < r.bottom)
        return HTHSCROLL;

    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * **THE TRACKER, AND THERE IS ONE OF IT** for both kinds of bar. That is
 * the machinery window moving uses, and it is what 9.6 said the thumb
 * was waiting for.
 *
 * **ONLY A DRAG TAKES THE CAPTURE**, and that is a deliberate narrowing
 * rather than an oversight. An arrow or a page press does not need it -
 * the release arrives at the same window anyway, because the pointer has
 * not moved - and holding the mouse for it would put a capture in the
 * hands of every window with a scroll bar, in a system where a program
 * that swallows WM_LBUTTONUP would then keep it. A dead window holding
 * the capture is what 16.23 spent a milestone on, and this is the one
 * shape of it that can be avoided by not taking it.
 */
static struct {
    int  active;
    int  dragging;      /* the press was on the thumb, and we captured */
    HWND hwnd;
    int  which;
    int  grab;          /* pixels from the thumb's leading edge */
} g_tr;

int scroll_tracking(HWND hwnd)
{
    return g_tr.active && g_tr.hwnd == hwnd;
}

/*
 * Where a bar's track begins and how long it is, along its own axis, in
 * screen coordinates. `start` is the first pixel AFTER the leading arrow
 * button, so a thumb offset is measured from there.
 */
static int track_of(HWND hwnd, int which, int *start, int *len)
{
    RECT r;
    int vertical, from, extent;

    if (!bar_rect(hwnd, which, &r, &vertical)) return 0;

    if (vertical) { from = r.top;  extent = r.bottom - r.top; }
    else          { from = r.left; extent = r.right - r.left; }

    if (extent < SCROLL_SIZE * 2) return 0;

    *start = from + SCROLL_SIZE;
    *len   = extent - SCROLL_SIZE * 2;
    return 1;
}

/*
 * **wParam IS THE CODE AND LOWORD(lParam) IS THE POSITION**, with the
 * control's handle in the high word - which is Win16's shape and not
 * Win32's, where the code and the position share wParam. Measured rather
 * than remembered: SOUNDREC.EXE's WM_HSCROLL handler reads `[bp+0xa]`
 * for the code, jumps through a table of the nine codes, and reads
 * `[bp+6]` - the low half of lParam - for the thumb position.
 *
 * A window bar notifies the window itself and a control notifies its
 * PARENT, which is what makes a control a control.
 */
static void notify(HWND hwnd, int which, int code, int pos)
{
    struct window *w = win_get(hwnd);
    HWND to = hwnd;
    LPARAM lp = 0;
    int vertical;

    if (which == SB_CTL) {
        if (!w || !w->parent) return;
        to = w->parent;
        lp = (LPARAM)MAKELONG((WORD)pos, (WORD)hwnd);
        vertical = ctl_vertical(hwnd);
    } else {
        lp = (LPARAM)MAKELONG((WORD)pos, 0);
        vertical = (which == SB_VERT);
    }

    SendMessage(to, vertical ? WM_VSCROLL : WM_HSCROLL, (WPARAM)code, lp);
}

static void press_bar(HWND hwnd, int which, int sx, int sy)
{
    struct sb_state *s = state_for(hwnd, 1);
    struct bar *b = bar_of(s, hwnd, which);
    RECT r;
    int vertical, start, len, at, off, size, code;

    if (!b || !bar_rect(hwnd, which, &r, &vertical)) return;
    if (!track_of(hwnd, which, &start, &len)) return;

    at = (vertical ? sy : sx);

    /* An arrow EnableScrollBar disabled does nothing when pressed. */
    if ((at < start && (b->disabled & ESB_DISABLE_LTUP)) ||
        (at >= start + len && (b->disabled & ESB_DISABLE_RTDN)))
        return;

    g_tr.active   = 1;
    g_tr.dragging = 0;
    g_tr.hwnd     = hwnd;
    g_tr.which    = which;
    g_tr.grab     = 0;

    if (at < start) {
        code = vertical ? SB_LINEUP : SB_LINELEFT;
    } else if (at >= start + len) {
        code = vertical ? SB_LINEDOWN : SB_LINERIGHT;
    } else {
        off = thumb_at(b, len, &size);
        at -= start;

        if (size && at >= off && at < off + size) {
            g_tr.dragging = 1;
            g_tr.grab     = at - off;
            SetCapture(hwnd);
            return;                     /* the drag sends its own codes */
        }
        code = (at < off) ? (vertical ? SB_PAGEUP : SB_PAGELEFT)
                          : (vertical ? SB_PAGEDOWN : SB_PAGERIGHT);
    }

    notify(hwnd, which, code, b->pos);
}

void scroll_press(HWND hwnd, int ht, int px, int py)
{
    press_bar(hwnd, (ht == HTVSCROLL) ? SB_VERT : SB_HORZ, px, py);
}

void scroll_track(int sx, int sy)
{
    struct sb_state *s;
    struct bar *b;
    RECT r;
    int vertical, start, len, size, want, pos;

    if (!g_tr.active || !g_tr.dragging) return;

    s = state_for(g_tr.hwnd, 0);
    b = bar_of(s, g_tr.hwnd, g_tr.which);
    if (!b || !bar_rect(g_tr.hwnd, g_tr.which, &r, &vertical)) return;
    if (!track_of(g_tr.hwnd, g_tr.which, &start, &len)) return;

    thumb_at(b, len, &size);
    if (!size) return;

    want = (vertical ? sy : sx) - start - g_tr.grab;
    pos  = pos_at(b, len, size, want);
    if (pos == b->pos) return;

    /*
     * **THE BAR MOVES ITSELF WHILE IT IS DRAGGED.** SB_THUMBTRACK is an
     * offer rather than an instruction - a program is free to wait for
     * SB_THUMBPOSITION - so the thumb has to follow the pointer whether
     * the program acts or not, or a drag looks like nothing happening.
     * A program that answers with SetScrollPos then sets what is already
     * set.
     */
    b->pos = pos;
    repaint(g_tr.hwnd, g_tr.which);

    notify(g_tr.hwnd, g_tr.which, SB_THUMBTRACK, pos);
}

void scroll_release(void)
{
    HWND hwnd  = g_tr.hwnd;
    int  which = g_tr.which;
    int  drag  = g_tr.dragging;
    struct bar *b;

    if (!g_tr.active) return;

    g_tr.active = g_tr.dragging = 0;
    if (drag && GetCapture() == hwnd) ReleaseCapture();

    b = bar_of(state_for(hwnd, 0), hwnd, which);
    if (!b) return;

    if (drag) notify(hwnd, which, SB_THUMBPOSITION, b->pos);
    notify(hwnd, which, SB_ENDSCROLL, b->pos);
}

/* ------------------------------------------------------------------ */

/*
 * **SHOWING A WINDOW SCROLL BAR IS CHANGING ITS STYLE**, because that
 * is where WS_VSCROLL and WS_HSCROLL live and what `wm_client_rect`
 * reads to decide how much of the window is client area. So this is not
 * a visibility flag beside the bar: taking one away GIVES BACK sixteen
 * pixels, which is why the window has to be told its size again
 * afterwards.
 *
 * That is the 16.15 rule arriving in a new place - a window is told its
 * size when the size changes, and a scroll bar appearing changes it.
 *
 * SB_CTL hides the CONTROL, which is ShowWindow and nothing else: a
 * control is a window, so there is no style to rewrite and no client
 * area to give back.
 */
BOOL ShowScrollBar(HWND hwnd, int bar, BOOL show)
{
    struct window *w = win_get(hwnd);
    DWORD want = 0, before;

    if (!w) return FALSE;

    if (bar == SB_CTL) {
        ShowWindow(hwnd, show ? SW_SHOW : SW_HIDE);
        return TRUE;
    }

    if (bar == SB_HORZ || bar == SB_BOTH) want |= WS_HSCROLL;
    if (bar == SB_VERT || bar == SB_BOTH) want |= WS_VSCROLL;
    if (!want) return FALSE;

    before = w->style;
    if (show) w->style |= want;
    else      w->style &= ~want;
    if (w->style == before) return TRUE;

    /*
     * **AND THE CLIENT RECTANGLE IS RECOMPUTED BEFORE ANYBODY IS TOLD**,
     * because `w->client` is a cache of what the style implies and the
     * style is what just changed. Until 17.9 it was not, so the WM_SIZE
     * below carried the size the window had WITH the bar it had just
     * lost - and CARDFILE.EXE, which hides its card window's bars from
     * inside its own WM_SIZE and lays the cards out from what it is
     * told, anchored its front card sixteen pixels too high. SetMenu has
     * done this since 9.2; this is the same line one change along.
     */
    wm_client_rect(hwnd, &w->rect, &w->client);

    /* The client area has changed, so the window is told - and the
       whole window is repainted, because the band that was the bar is
       now client and neither of them has been drawn. */
    win_send_size(hwnd, SIZENORMAL, 0, 1);
    InvalidateRect(hwnd, NULL, TRUE);
    SendMessage(hwnd, WM_NCPAINT, 0, 0);
    return TRUE;
}

/* ------------------------------------------------------------------ */

/*
 * The SCROLLBAR control.
 *
 * **THE ALIGNMENT STYLES ARE A RESIZE, NOT A PLACEMENT.** SBS_TOPALIGN
 * on a horizontal bar means "put it at the top of the rectangle I gave
 * you and make it the standard height", which is how a program asks for
 * a bar of the right thickness without knowing what the thickness is.
 * SOUNDREC.EXE's position slider is one of the two controls in the whole
 * distribution that set it, and its template asks for nine dialog units
 * of height - which through our own base units is fourteen pixels rather
 * than the sixteen the metric says. Honouring the style is what makes it
 * come out the height the shell's own bars are.
 *
 * SBS_SIZEBOX is refused by name. Not one of the thirty-three SCROLLBAR
 * controls in the shipped distribution asks for one, and a size box is a
 * grip for resizing a window rather than a bar at all.
 */
static void align_control(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    DWORD st;
    int x, y, cx, cy;

    if (!w) return;
    st = w->style;

    if (st & SBS_SIZEBOX) {
        static int told;

        if (!told) {
            told = 1;
            kprintf("sb: SCROLLBAR %d asked for SBS_SIZEBOX, which is a "
                    "sizing grip rather than a bar and is not here\n",
                    (int)hwnd);
        }
        return;
    }
    if (!(st & (SBS_TOPALIGN | SBS_BOTTOMALIGN))) return;

    x  = w->rect.left;
    y  = w->rect.top;
    cx = w->rect.right - w->rect.left;
    cy = w->rect.bottom - w->rect.top;

    if (st & SBS_VERT) {
        if (st & SBS_RIGHTALIGN) x = w->rect.right - SCROLL_SIZE;
        cx = SCROLL_SIZE;
    } else {
        if (st & SBS_BOTTOMALIGN) y = w->rect.bottom - SCROLL_SIZE;
        cy = SCROLL_SIZE;
    }

    win_move_screen(hwnd, x, y, cx, cy, FALSE);
}

/* A key on a focused bar means what the matching click means. The four
   arrows, the two page keys and the two ends: eight codes, and the bar
   already knows what to do with every one of them. */
static int key_code(HWND hwnd, WORD vk)
{
    int vertical = ctl_vertical(hwnd);

    switch (vk) {
    case VK_LEFT:  case VK_UP:    return vertical ? SB_LINEUP : SB_LINELEFT;
    case VK_RIGHT: case VK_DOWN:  return vertical ? SB_LINEDOWN : SB_LINERIGHT;
    case VK_PRIOR: return vertical ? SB_PAGEUP : SB_PAGELEFT;
    case VK_NEXT:  return vertical ? SB_PAGEDOWN : SB_PAGERIGHT;
    case VK_HOME:  return SB_TOP;
    case VK_END:   return SB_BOTTOM;
    }
    return -1;
}

static LRESULT scrollbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct window *w = win_get(hwnd);

    switch (msg) {
    case WM_CREATE:
        align_control(hwnd);
        return 0;

    case WM_ERASEBKGND:
        /* paint_bar covers every pixel, so erasing first is a flicker
           and nothing else. */
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        struct sb_state *s = state_for(hwnd, 1);
        struct bar *b = bar_of(s, hwnd, SB_CTL);
        RECT c;

        GetClientRect(hwnd, &c);
        if (b) paint_bar(hdc, b, 0, 0, c.right, c.bottom, ctl_vertical(hwnd));
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
        if (!w) return 0;
        SetFocus(hwnd);
        press_bar(hwnd, SB_CTL,
                  (int)(int16_t)LOWORD(lp) + w->client.left,
                  (int)(int16_t)HIWORD(lp) + w->client.top);
        return 0;

    case WM_MOUSEMOVE:
        if (!w) return 0;
        if (scroll_tracking(hwnd))
            scroll_track((int)(int16_t)LOWORD(lp) + w->client.left,
                         (int)(int16_t)HIWORD(lp) + w->client.top);
        return 0;

    case WM_LBUTTONUP:
        if (scroll_tracking(hwnd)) scroll_release();
        return 0;

    case WM_KEYDOWN: {
        struct sb_state *s = state_for(hwnd, 0);
        struct bar *b = bar_of(s, hwnd, SB_CTL);
        int code = key_code(hwnd, (WORD)wp);

        if (code < 0 || !b) break;
        notify(hwnd, SB_CTL, code, b->pos);
        notify(hwnd, SB_CTL, SB_ENDSCROLL, b->pos);
        return 0;
    }

    case WM_GETDLGCODE:
        /* The arrow keys are the bar's, or a dialog moves the focus to
           the next control instead of scrolling. */
        return DLGC_WANTARROWS;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

void scrollbar_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = scrollbar_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    wc.hbrBackground = 0;
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "ScrollBar";
    RegisterClass(&wc);
}

/* ------------------------------------------------------------------ */

/*
 * **THE THUMB ARITHMETIC IS THE ONE PART OF THIS NOTHING ELSE ANSWERS
 * FOR.** Where the thumb is drawn is checked by looking at it; which
 * position a drag names is checked by nobody, because a wrong answer is
 * still a plausible position. So it is checked here, against numbers
 * anyone can work out on paper.
 *
 * Fourteen bits, 16383 when every one holds.
 */
void scroll_selftest(void)
{
    struct bar b;
    int size, off, score = 0, i;

    /* 1. No range, no thumb. A group window holding fewer items than fit
          shows face grey from one arrow to the other. */
    b.min = b.max = b.pos = 0;
    thumb_at(&b, 100, &size);
    if (size == 0) score |= 1 << 0;

    /* 2. A track too short for one thumb has none either. */
    b.min = 0; b.max = 10; b.pos = 5;
    thumb_at(&b, SCROLL_SIZE - 1, &size);
    if (size == 0) score |= 1 << 1;

    /* 3. The thumb is SCROLL_SIZE long when there is room for it. */
    off = thumb_at(&b, 100, &size);
    if (size == SCROLL_SIZE) score |= 1 << 2;

    /* 4. At the minimum it sits against the leading arrow. */
    b.pos = b.min;
    off = thumb_at(&b, 100, &size);
    if (off == 0) score |= 1 << 3;

    /* 5. At the maximum it sits against the trailing one - exactly, so
          that a full bar has no sliver of track showing past it. */
    b.pos = b.max;
    off = thumb_at(&b, 100, &size);
    if (off == 100 - size) score |= 1 << 4;

    /* 6. And halfway is halfway, to the pixel. */
    b.min = 0; b.max = 10; b.pos = 5;
    off = thumb_at(&b, 100, &size);
    if (off == (100 - size) / 2) score |= 1 << 5;

    /*
     * 7. **THE ROUND TRIP**, which is what a drag depends on and what
     *    truncating on the way out quietly breaks: every position has to
     *    come home from the offset it produced. 16.18 asked exactly this
     *    of DPtoLP, and for the same reason - two directions that are
     *    both plausible are not necessarily inverses.
     */
    {
        int ok = 1;

        b.min = -20; b.max = 40;            /* 60 positions, 84 of track */
        for (i = b.min; i <= b.max; i++) {
            b.pos = i;
            off = thumb_at(&b, 100, &size);
            if (pos_at(&b, 100, size, off) != i) ok = 0;
        }
        if (ok) score |= 1 << 6;
    }

    /*
     * 8. A range wider than the track cannot round-trip and must not
     *    pretend to: SOUNDREC asks for ten thousand positions on a bar a
     *    hundred and sixty pixels wide, so its thumb names one position
     *    in seventy. What must still hold is that the ENDS are exact.
     */
    b.min = 0; b.max = 10000; b.pos = 0;
    off = thumb_at(&b, 100, &size);
    if (pos_at(&b, 100, size, off) == 0) {
        b.pos = 10000;
        off = thumb_at(&b, 100, &size);
        if (pos_at(&b, 100, size, off) == 10000) score |= 1 << 7;
    }

    /* 9. A drag past either end is clamped rather than wrapped. */
    b.min = 3; b.max = 9; b.pos = 5;
    thumb_at(&b, 100, &size);
    if (pos_at(&b, 100, size, -50) == 3 && pos_at(&b, 100, size, 5000) == 9)
        score |= 1 << 8;

    /* 10. And a bar with no range names its minimum whatever is dragged,
           rather than dividing by a span of zero. */
    b.min = b.max = b.pos = 7;
    if (pos_at(&b, 100, SCROLL_SIZE, 40) == 7) score |= 1 << 9;

    /* 14. EnableScrollBar's state - a change is answered TRUE, the same
           state asked again FALSE, and the flags are the arrows asked
           for. Acrobat Exchange disables an arrow it cannot scroll by. */
    {
        struct bar e = { 0, 100, 0, 0, 0 };
        int ok = esb_apply(&e, ESB_DISABLE_LTUP | ESB_DISABLE_RTDN) == 1 &&
                 esb_apply(&e, ESB_DISABLE_LTUP | ESB_DISABLE_RTDN) == 0 &&
                 e.disabled == (ESB_DISABLE_LTUP | ESB_DISABLE_RTDN) &&
                 esb_apply(&e, ESB_DISABLE_RTDN) == 1 &&
                 e.disabled == ESB_DISABLE_RTDN &&
                 esb_apply(&e, 0) == 1 && e.disabled == 0;

        if (ok) score |= 1 << 13;
    }

    /* 11. Hiding a window's bars gives their sixteen pixels back to the
           client AT ONCE, so that the WM_SIZE it sends - read off the
           same rectangle - carries the size the window now has. That is
           CARDFILE.EXE's card window, laid out from inside its own
           WM_SIZE; with the cache stale its front card sat a bar's
           height too high. */
    {
        HWND h = CreateWindow("STATIC", "", WS_POPUP | WS_BORDER |
                              WS_HSCROLL | WS_VSCROLL,
                              10, 10, 100, 100, 0, 0, 0, NULL);
        RECT a, c;

        if (h) {
            GetClientRect(h, &a);
            ShowScrollBar(h, SB_BOTH, FALSE);
            GetClientRect(h, &c);
            if (c.right - c.left == a.right - a.left + SCROLL_SIZE &&
                c.bottom - c.top == a.bottom - a.top + SCROLL_SIZE)
                score |= 1 << 10;
            DestroyWindow(h);
        }
    }

    /* 12. And a scroll bar CONTROL has no bar of its own whatever its
           style says. CARDFILE's status strip arrows are SBS_HORZ with
           WS_HSCROLL set as well, sixteen pixels tall; read as a window
           bar, the frame took all sixteen and the arrows were never
           drawn. The client must be the whole of the control. */
    {
        HWND h = CreateWindow("SCROLLBAR", "", WS_POPUP | WS_HSCROLL |
                              SBS_HORZ, 10, 10, 34, 16, 0, 0, 0, NULL);
        RECT c;

        if (h) {
            GetClientRect(h, &c);
            if (c.right - c.left == 34 && c.bottom - c.top == 16)
                score |= 1 << 11;
            DestroyWindow(h);
        }
    }

    /* 13. A window bar whose range is set to nothing goes, giving its
           sixteen pixels to the client; set to something again it comes
           back; and `keep` - LBS_DISABLENOSCROLL's - leaves it standing.
           PIFEDIT.EXE's main window is the caller, and it has no other
           way to lose a bar it was created with. */
    {
        HWND h = CreateWindow("STATIC", "", WS_POPUP | WS_BORDER |
                              WS_VSCROLL, 10, 10, 100, 100, 0, 0, 0, NULL);
        RECT a, c, d, e;

        if (h) {
            GetClientRect(h, &a);
            SetScrollRange(h, SB_VERT, 0, 0, FALSE);
            GetClientRect(h, &c);
            SetScrollRange(h, SB_VERT, 0, 5, FALSE);
            GetClientRect(h, &d);
            scroll_set_range(h, SB_VERT, 0, 0, FALSE, 1);
            GetClientRect(h, &e);
            if (c.right == a.right + SCROLL_SIZE && d.right == a.right &&
                e.right == a.right)
                score |= 1 << 12;
            DestroyWindow(h);
        }
    }

    if (score == 16383)
        kprintf("sb: selftest OK, %d of 16383\n", score);
    else
        kprintf("sb: SELFTEST WRONG, %d of 16383\n", score);
}
