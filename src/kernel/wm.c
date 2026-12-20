/*
 * wm.c - the window manager's painting: the desktop, and one window's
 * non-client area.
 *
 * DefWindowProc calls wm_paint_nonclient on WM_NCPAINT, so the chrome is
 * now drawn per window rather than once for a hardcoded rectangle, and the
 * geometry comes from the window's style: no caption means no caption bar,
 * no thick frame means a thin border.
 *
 * The look is Windows 3.11, not 95. The flat frame, the solid triangles and
 * the black rule under the menu bar are all load-bearing; see the "Looking
 * like 1993, not 1995" section of CLAUDE.md before changing any of them.
 */

#include "user.h"
#include "window.h"
#include "gdi.h"
#include "fb.h"
#include "font.h"
#include "cursor.h"
#include "caret.h"
#include "scroll.h"
#include "icon.h"
#include "gdiobj.h"
#include "serial.h"

#define THICK    4          /* sizing border */
#define THIN     1          /* WS_BORDER only */
#define CAPTION  18
#define MENUBAR  18
#define BTN      18   /* caption button, square */


/*
 * The 3.x palette entries, in COLORREF order, sampled from a native
 * 16-colour capture. An earlier 8-bit capture gave C3C7CB, 0000AA and
 * 868A8E instead; those were that emulator's DAC scaling, not Windows.
 * A 4-bit paletted image is the 16-colour VGA mode 3.x actually ran in,
 * so its palette is the one to trust. Geometry agreed between the two.
 */
#define CR_DESKTOP  RGB(0xC0, 0xC0, 0xC0)
#define CR_FACE     RGB(0xC0, 0xC0, 0xC0)
#define CR_SHADOW   RGB(0x80, 0x80, 0x80)
#define CR_HILIGHT  RGB(0xFF, 0xFF, 0xFF)
#define CR_FRAME    RGB(0x00, 0x00, 0x00)
#define CR_CAPTION  RGB(0x00, 0x00, 0x80)
#define CR_CAPTXT   RGB(0xFF, 0xFF, 0xFF)
/*
 * The inactive caption: white with black text, measured. It is the only
 * thing that changes when a window loses focus. The frame, the buttons and
 * everything else are byte-identical between the two states.
 */
#define CR_INACTIVE  RGB(0xFF, 0xFF, 0xFF)
#define CR_INACTTXT  RGB(0x00, 0x00, 0x00)

/*
 * COLOR_MENU. White in 3.x, with black text. The grey menu bar is a 95
 * convention and drifting into it was the same mistake as the bevelled
 * frame and the underscore minimise box: 95's habits are the ones muscle
 * memory supplies. Dropdowns share these, so they are named rather than
 * written out at each use.
 */
#define CR_MENU      RGB(0xFF, 0xFF, 0xFF)
#define CR_MENUTXT   RGB(0x00, 0x00, 0x00)

static HBRUSH g_desktop_brush;
static HBRUSH g_face_brush;
static HBRUSH g_caption_brush;
static HBRUSH g_inactive_brush;
static HBRUSH g_menu_brush;
static HBRUSH g_shadow_brush;
static HBRUSH g_hilight_brush;

static void set_rect(RECT *r, int l, int t, int rt, int b)
{
    r->left   = (int16_t)l;
    r->top    = (int16_t)t;
    r->right  = (int16_t)rt;
    r->bottom = (int16_t)b;
}

static void fill(HDC hdc, int x, int y, int w, int h, HBRUSH brush)
{
    RECT r;
    set_rect(&r, x, y, x + w, y + h);
    FillRect(hdc, &r, brush);
}

static void frame(HDC hdc, int x, int y, int w, int h, HBRUSH brush)
{
    RECT r;
    set_rect(&r, x, y, x + w, y + h);
    FrameRect(hdc, &r, brush);
}

/* What this window's frame is made of, from its style. */
/*
 * An icon has no frame and no caption: the whole rectangle is client area
 * and the window paints the picture itself. Everything else about it is
 * still a window, which is the point - it keeps its place in the z order,
 * it is still hit tested, and restoring it only puts the rectangle back.
 */
static int border_of(DWORD style)
{
    if (style & WS_MINIMIZE) return 0;
    if (style & WS_THICKFRAME) return THICK;
    if (style & (WS_BORDER | WS_CAPTION)) return THIN;
    return 0;
}

static int caption_of(DWORD style)
{
    if (style & WS_MINIMIZE) return 0;
    return (style & WS_CAPTION) == WS_CAPTION ? CAPTION : 0;
}

/*
 * Where the client area sits inside a window rectangle. This is the whole
 * of WM_NCCALCSIZE's job, kept in one place because every hit test, paint
 * and coordinate conversion has to agree with it exactly.
 */
void wm_client_rect(HWND hwnd, const RECT *win, RECT *client)
{
    struct window *w = win_get(hwnd);
    DWORD style = w ? w->style : WS_OVERLAPPEDWINDOW;
    int menu = (w && w->menu && !(style & WS_MINIMIZE));

    wm_frame_rect(win, style, menu, client);

    /*
     * **A PROGRAM'S ICON IS A 32 BY 32 CLIENT AREA AND ITS TITLE IS NOT
     * ITS OWN.** 3.1 made an iconic window SM_CXICON square and drew the
     * name under it in a title window the system owned; a program whose
     * class names no icon paints its own picture into those 32 pixels -
     * the real Clock its face, ClipBook Viewer whichever of its pictures
     * fits the child. Here the iconic window is the whole grid cell, so
     * the square is its client area, centred at the top, and the rest is
     * non-client: the background and the title, which wm_paint_nonclient
     * draws. Program Manager's own iconic groups keep the whole cell,
     * since 9.5, because they paint their caption themselves.
     */
    if (w && (style & WS_MINIMIZE) && w->proc16) {
        int cw = win->right - win->left;

        client->left   = (int16_t)(win->left + (cw - ICON_W) / 2);
        client->top    = win->top;
        client->right  = (int16_t)(client->left + ICON_W);
        client->bottom = (int16_t)(win->top + ICON_H);
        if (client->right > win->right)   client->right  = win->right;
        if (client->bottom > win->bottom) client->bottom = win->bottom;
        return;
    }

    /* The scroll bars are the one part that depends on the WINDOW rather
       than on its style alone, because whether a bar is showing is a
       question about its range. */
    client->right  = (int16_t)(client->right - scroll_width(hwnd));
    client->bottom = (int16_t)(client->bottom - scroll_height(hwnd));

    /*
     * **A CLIENT AREA IS NEVER NEGATIVE.** A window smaller than its own
     * chrome has no room left for one, and the arithmetic above will
     * happily say so with an inverted rectangle - which GetClientRect
     * then reports as a negative width or height.
     *
     * That is not a cosmetic difference. REGEDIT.EXE sizes its frame
     * around its child and its child around its frame, so a negative
     * height handed to one of them came back smaller on every round and
     * the two window procedures recursed until the nesting limit stopped
     * them: -329, -411, -493, each step exactly the client's own top
     * offset. Clamping is what makes that converge rather than run, and
     * it is what Windows reported too.
     */
    if (client->right  < client->left) client->right  = client->left;
    if (client->bottom < client->top)  client->bottom = client->top;
}

/*
 * The same arithmetic with the style handed over rather than looked up,
 * because AdjustWindowRect is asked about a window that does not exist
 * yet: a program sizes its frame BEFORE CreateWindow, from the client
 * area it wants. One copy of the chrome metrics, which is the rule
 * GetSystemMetrics already follows for the same reason.
 */
void wm_frame_rect(const RECT *win, DWORD style, int has_menu, RECT *client)
{
    int b    = border_of(style);
    int cap  = caption_of(style);
    int menu = has_menu ? MENUBAR + 1 : 0;

    /* Each of the caption and the menu bar is followed by a one-pixel black
       rule, and both were measured as part of the non-client area. */
    client->left   = (int16_t)(win->left + b);
    client->top    = (int16_t)(win->top + b + (cap ? cap + 1 : 0) + menu);
    client->right  = (int16_t)(win->right - b);
    client->bottom = (int16_t)(win->bottom - b);
}

/*
 * **THE FLOOR IS WHAT THE CHROME NEEDS, WHICH IS ARITHMETIC RATHER THAN A
 * CHOICE.** 3.x had SM_CXMIN and SM_CYMIN and this project has no capture
 * that settles either, so the honest answer is not to name a number: a
 * window has to be at least as wide as two borders and as tall as its
 * caption, its menu bar and the rules under them, because below that
 * `wm_frame_rect` produces an INVERTED client rectangle - which 16.23
 * already had to clamp once, for a program that computed a size by
 * subtraction and arrived at a negative one.
 *
 * One pixel of client area is added on each axis so that a window dragged
 * to its floor still HAS a client area rather than exactly none. That is
 * a choice, and it is the only one in here.
 */
void wm_min_size(HWND hwnd, int *cx, int *cy)
{
    struct window *w = win_get(hwnd);
    DWORD style = w ? w->style : (WS_THICKFRAME | WS_CAPTION);
    RECT zero, client;

    /*
     * Run the real arithmetic on a zero-sized rectangle: what comes back
     * is how far the chrome has eaten past the edges, so the negative of
     * it is what the chrome costs.
     *
     * **`wm_frame_rect` RATHER THAN `wm_client_rect`, AND THE DIFFERENCE
     * IS THE WHOLE OF IT.** The second one CLAMPS - it has had to since
     * 16.23, because a window smaller than its own chrome produces an
     * inverted client rectangle and REGEDIT recursed on one - so asking
     * it about a zero rectangle gets the clamp rather than the answer,
     * and every floor came out as one pixel by one. The unclamped
     * version is the one that exists precisely to be asked about a
     * window that is not there, which is what AdjustWindowRect needs.
     *
     * Found by the drag's own log line saying `floor 1x1`, and NOT by
     * the check, which asked about a null window and therefore took the
     * same road as the fallback it was comparing against. The fallback
     * is gone: with no window this answers for a sizeable captioned one,
     * which is the only style a sizing border can be on, so there is one
     * path and the check is on it.
     */
    zero.left = zero.top = zero.right = zero.bottom = 0;
    wm_frame_rect(&zero, style, w && w->menu, &client);

    /* The scroll bars are the one part that needs the window rather than
       the style, because whether a bar is showing is a question about its
       range - which is the same reason `wm_client_rect` asks separately. */
    if (cx) *cx = (client.left - client.right)
                  + (w ? scroll_width(hwnd) : 0) + 1;
    if (cy) *cy = (client.top - client.bottom)
                  + (w ? scroll_height(hwnd) : 0) + 1;
}

void wm_paint_desktop(void)
{
    HDC hdc = GetDC(0);

    if (!hdc) return;
    overlay_suspend();
    /* 3.11 had no taskbar. Minimised applications became icons sitting on
       the desktop itself, which is Program Manager's job in milestone 9. */
    fill(hdc, 0, 0, (int)fb_width(), (int)fb_height(), g_desktop_brush);
    ReleaseDC(0, hdc);
    overlay_resume();
}

/*
 * The caption glyphs. 3.x used solid triangles pointing down to minimise
 * and up to maximise; the underscore-and-square pair everyone remembers is
 * Windows 95 and must not appear here.
 */
static void draw_triangle(HDC hdc, int cx, int top, int half, int down)
{
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    int i;

    for (i = 0; i <= half; i++) {
        int run = (down ? half - i : i) * 2 + 1;
        fill(hdc, cx - run / 2, top + i, run, 1, black);
    }
}

/*
 * **THE TWO MEASURED SHAPES, IN ONE PLACE.** Both of these were written
 * out again in `scroll.c` and were about to be written out a third time
 * for the combo box's drop-down button, which is how a measured value
 * becomes four values that disagree - the thing "Fidelity: measured"
 * exists to stop. They live here because this file is where the capture
 * was compared against, and they are exported through user.h.
 *
 * The bevel, measured off a native 3.11 capture of a caption button:
 * face grey, one pixel of white along the top and left, two pixels of
 * shadow along the bottom and right, shadow winning at the corners. It
 * is RAISED, which is not the bevelled window frame 95 introduced and
 * this project removed: 3.x bevelled its controls and left its frames
 * flat.
 */
void wm_raised(HDC hdc, int x, int y, int w, int h)
{
    fill(hdc, x, y, w, h, g_face_brush);

    fill(hdc, x, y, w, 1, g_hilight_brush);
    fill(hdc, x, y, 1, h, g_hilight_brush);

    /* Shadow last, so it wins at the top-right and bottom-left corners,
       which is what the capture shows. */
    fill(hdc, x, y + h - 2, w, 2, g_shadow_brush);
    fill(hdc, x + w - 2, y, 2, h, g_shadow_brush);
}

/*
 * **AND PRESSED, WHICH IS CHOSEN RATHER THAN MEASURED**: no capture on
 * hand shows a caption button held down. Face grey with one pixel of
 * shadow along the top and left and no highlight, which is the 3.x
 * push button's pressed state - the glyph is moved down and right by
 * one by whoever draws it. The display driver's OBM_ZOOMD, OBM_REDUCED
 * and OBM_RESTORED are these, at the sizes 16.47 measured.
 */
void wm_pressed(HDC hdc, int x, int y, int w, int h)
{
    fill(hdc, x, y, w, h, g_face_brush);
    fill(hdc, x, y, w, 1, g_shadow_brush);
    fill(hdc, x, y, 1, h, g_shadow_brush);
}

/*
 * And the glyph on it: 7 across, 4 tall, solid black, pointing whichever
 * way the caller needs. `cx` and `cy` are its centre.
 */
static void triangle_in(HDC hdc, int cx, int cy, int dir, HBRUSH black);
static void arrow_in(HDC hdc, int cx, int cy, int dir, HBRUSH black);

void wm_triangle(HDC hdc, int cx, int cy, int dir)
{
    triangle_in(hdc, cx, cy, dir, (HBRUSH)GetStockObject(BLACK_BRUSH));
}

static void triangle_in(HDC hdc, int cx, int cy, int dir, HBRUSH black)
{
    int i;

    for (i = 0; i < 4; i++) {
        int span = 7 - i * 2;
        int half = span / 2;

        switch (dir) {
        case WM_TRI_UP:
            fill(hdc, cx - half, cy + 3 - i, span, 1, black); break;
        case WM_TRI_DOWN:
            fill(hdc, cx - half, cy + i, span, 1, black); break;
        case WM_TRI_LEFT:
            fill(hdc, cx + 3 - i, cy - half, 1, span, black); break;
        default:
            fill(hdc, cx + i, cy - half, 1, span, black); break;
        }
    }
}

/*
 * **AND A SCROLL BAR'S ARROW IS NOT THAT TRIANGLE**, which is 16.50's
 * correction to a value "Fidelity: measured" had carried since 9.2: it
 * said "the arrow glyph is the same 7 by 4 triangle the caption buttons
 * use", and the display driver's own artwork says otherwise.
 *
 * `OBM_UPARROW` in VGA.DRV, SUPERVGA.DRV and SVGA256.DRV - byte for
 * byte the same in all three - carries a glyph whose rows are
 *
 *     1 3 5 7   3 3 3
 *
 * which is the 7 by 4 triangle with a **3 by 3 STEM** under it, seven
 * tall in all. `OBM_DNARROW` is its exact mirror, 3 3 3 then 7 5 3 1,
 * and the left and right pair are the same shape transposed. The three
 * high-resolution drivers - 8514, XGA, V7VGA - carry the same shape
 * scaled up in a 21 by 22 button, which is what says it is the SHAPE
 * rather than one driver's accident.
 *
 * **The caption glyphs genuinely are the bare triangle**, which the
 * same measurement confirms exactly: `OBM_ZOOM`'s rows are 1 3 5 7 and
 * nothing else. So the capture was read correctly about the caption and
 * the reading was GENERALISED to the scroll bar, where it does not
 * hold - which is why the two shapes have separate names here.
 *
 * **The POSITION is not taken from the driver and could not be.** Its
 * button is seventeen pixels tall and ours is sixteen - 16.47 settled
 * why: the bitmap carries both black rules and our bar draws one of
 * them itself - so a row number cannot be copied across. And the glyph
 * changing from four rows to seven moves it whatever happens, because
 * seven cannot sit where four did. The callers centre it in their own
 * sixteen, which leaves five clear above and four below, and that is
 * arithmetic rather than a second measured claim.
 */
void wm_arrow(HDC hdc, int cx, int cy, int dir)
{
    arrow_in(hdc, cx, cy, dir, (HBRUSH)GetStockObject(BLACK_BRUSH));
}

/*
 * **AN ARROW THAT CANNOT BE PRESSED**, which EnableScrollBar asks for:
 * the same arrow in shadow grey, with white where the arrow would be one
 * pixel right and one down and is not - an arrow cut into the button.
 * Measured rather than chosen: the display driver's OBM_DNARROWI,
 * OBM_RGARROWI and OBM_LFARROWI are exactly that, and 3.1's arrows at
 * rest are its OBM_ bitmaps. OBM_UPARROWI is that with one white pixel
 * moved, to the foot of the triangle's left side from beside the stem
 * on its right, and it is drawn so here, as the driver draws it. 3.x
 * engraved its inactive ARROWS; its disabled TEXT is plain grey - see
 * "Looking like 1993, not 1995".
 */
void wm_arrow_inactive(HDC hdc, int cx, int cy, int dir)
{
    HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);

    arrow_in(hdc, cx + 1, cy + 1, dir, white);
    arrow_in(hdc, cx, cy, dir, g_shadow_brush);
    if (dir == WM_TRI_UP) {
        fill(hdc, cx + 2, cy + 4, 1, 1, g_face_brush);
        fill(hdc, cx - 3, cy + 4, 1, 1, white);
    }
}

static void arrow_in(HDC hdc, int cx, int cy, int dir, HBRUSH black)
{
    int i;

    triangle_in(hdc, cx, cy, dir, black);

    for (i = 0; i < 3; i++) {
        switch (dir) {
        case WM_TRI_UP:
            fill(hdc, cx - 1, cy + 4 + i, 3, 1, black); break;
        case WM_TRI_DOWN:
            fill(hdc, cx - 1, cy - 3 + i, 3, 1, black); break;
        case WM_TRI_LEFT:
            fill(hdc, cx + 4 + i, cy - 1, 1, 3, black); break;
        default:
            fill(hdc, cx - 3 + i, cy - 1, 1, 3, black); break;
        }
    }
}

static void draw_caption_button(HDC hdc, int x, int y)
{
    wm_raised(hdc, x, y, BTN, BTN);
}

/*
 * **THE CAPTION BOXES PACK FROM THE RIGHT EDGE**, which is measured
 * rather than remembered - and the first version of this was neither.
 * It gave each box a FIXED slot, minimise two button widths in and
 * maximise one, which is right for a window that has both and leaves
 * nineteen pixels of empty caption on a window that has only a minimise
 * box.
 *
 * That is not a rare shape. Of the 517 captioned DIALOG templates in the
 * shipped distribution, six ask for a minimise box and NONE asks for a
 * maximise box - CALC, CHARMAP, MPLAYER, SOUNDREC, WINPOPUP and WINSETUP
 * - and four of the six run here. **The reason is the window, not the
 * caption**: all six carry WS_DLGFRAME rather than WS_THICKFRAME, so
 * they have no sizing border, and a window that cannot be resized has
 * nothing to maximise.
 *
 * The 640x480 capture "Fidelity: measured" was taken from could not
 * settle this, because every window in it has both boxes - so fixed
 * slots and packing produce the same picture. A second capture settled
 * it, and all three of its windows agree:
 *
 *     Sound Recorder   min only    box 387..404   frame at 405
 *     Media Player     min only    box 579..596   frame at 597
 *     Program Manager  min + max   539..556, 558..575   frame at 576
 *
 * Each box is 18 wide with one black separator to its left, and the
 * outermost sits flush against the frame whichever box it is.
 *
 * Answers the LEFT edge of each box, or -1 for one the window has not
 * asked for. `cx` and `cw` are the caption band's own. Both the paint and
 * the hit test read it, because two copies of a layout is how the one
 * nobody clicks drifts from the one that is drawn.
 */
static void caption_boxes(DWORD style, int cx, int cw, int *minx, int *maxx)
{
    int slot = cx + cw - BTN;           /* the outermost box */

    *minx = *maxx = -1;

    if (style & WS_MAXIMIZEBOX) {
        *maxx = slot;
        slot -= BTN + 1;                /* the next box, and its separator */
    }
    if (style & WS_MINIMIZEBOX)
        *minx = slot;
}

/*
 * The system menu glyph: a 13 by 3 bar with a black outline, a white
 * interior and a shadow below and right, two pixels in from the button's
 * left edge and seven down. It reads as a spacebar key, which is what it
 * is meant to be. The solid black bar this used to draw was nothing like
 * it, and is what prompted the measurement.
 */
void wm_sysmenu_bar(HDC hdc, int bx, int by)
{
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);

    frame(hdc, bx + 2, by + 7, 13, 3, black);
    fill(hdc, bx + 3, by + 8, 11, 1, g_hilight_brush);
    fill(hdc, bx + 3, by + 10, 13, 1, g_shadow_brush);
    fill(hdc, bx + 15, by + 8, 1, 2, g_shadow_brush);
}

/*
 * The non-client part of a program's icon: what is behind the cell, and
 * the window's title centred under the picture, highlighted while the
 * window is the active one - which is what 3.1's icon title did.
 */
static void paint_icon_title(struct window *w)
{
    struct window *p = w->parent ? win_get(w->parent) : NULL;
    const RECT *c = &w->client;
    HBRUSH bg, made = 0;
    HDC hdc;
    RECT vis;
    char cap[64];
    int x = w->rect.left, y = w->rect.top;
    int ww = w->rect.right - w->rect.left, wh = w->rect.bottom - w->rect.top;

    hdc = GetDC(0);
    if (!hdc) return;
    overlay_suspend();
    win_visible_rect(w->handle, &vis);
    SetClipRect(hdc, vis.left, vis.top, vis.right, vis.bottom);

    if (!p) {
        bg = g_desktop_brush;
    } else {
        HBRUSH b = p->background;

        if (b && (b & H_OBJ_TAG) == 0) b = made =
            CreateSolidBrush(wm_syscolor((int)b - 1));
        bg = b ? b : (HBRUSH)GetStockObject(WHITE_BRUSH);
    }

    fill(hdc, x, y, c->left - x, c->bottom - y, bg);
    fill(hdc, c->right, y, (x + ww) - c->right, c->bottom - y, bg);
    fill(hdc, x, c->bottom, ww, (y + wh) - c->bottom, bg);

    GetWindowText(w->handle, cap, sizeof cap);
    icon_draw_label(hdc, x + ww / 2, y, cap,
                    win_draws_active(w->handle) ? TRUE : FALSE, ww);

    if (made) DeleteObject(made);
    overlay_resume();
    ReleaseDC(0, hdc);
}

void wm_paint_nonclient(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    HBRUSH black;
    HDC hdc;
    int x, y, ww, wh, b, cap, cx, cy, cw, active;

    if (!w) return;

    /* An icon of the shell's own has no non-client area: its whole
       rectangle is client and its own WM_PAINT draws picture and name.
       A program's has its title, which is the system's. */
    if (w->style & WS_MINIMIZE) {
        if (w->proc16 && win_on_screen(hwnd)) paint_icon_title(w);
        return;
    }

    /* Nor has a window that is not on the screen - and this paints on
       the screen itself, so nothing below would clip it. See
       win_on_screen. */
    if (!win_on_screen(hwnd)) return;

    /* The non-client area is everything the client DC deliberately
       excludes, so this is the screen - kept out of the windows in front,
       as the client area is, so that a frame painted out of order does
       not have to have them repainted after it. */
    hdc = GetDC(0);
    if (!hdc) return;
    dc_exclude_above(hdc, hwnd);

    /*
     * The pointer comes off the screen for the duration, exactly as it does
     * for BeginPaint and for the same reason: its save-under holds a copy of
     * what was underneath, and painting the chrome around a visible pointer
     * leaves that copy stale. The next time it moves it puts the old pixels
     * back, which looks like a coloured hole travelling with the mouse.
     *
     * This was latent until windows could be dragged, because nothing
     * repainted a frame while the pointer was sitting on it.
     */
    overlay_suspend();

    black  = (HBRUSH)GetStockObject(BLACK_BRUSH);
    /*
     * A window draws active if it holds the activation, if anything below
     * it in the tree does, or if it is the active child of a window that
     * does. Program Manager and its active group are both navy at the same
     * time in the reference capture, and they stay that way whichever of
     * the two was clicked last.
     */
    active = win_draws_active(hwnd);

    /*
     * And a flashing window draws as the state it is NOT in, which is
     * the whole of what FlashWindow does. It is here rather than in
     * `FlashWindow` itself because every repaint of the frame has to
     * agree - one that painted the flash once would lose it the next
     * time anything uncovered the caption.
     */
    if (w->flashing) active = !active;

    x  = w->rect.left;
    y  = w->rect.top;
    ww = w->rect.right - w->rect.left;
    wh = w->rect.bottom - w->rect.top;
    b   = border_of(w->style);
    cap = caption_of(w->style);

    /*
     * Confined to the part of this window actually on screen: its own
     * rectangle, clipped by every ancestor's client area. For a top-level
     * window that is just the rectangle; for a child it is what stops a
     * group window painting its frame across its parent's menu bar.
     */
    {
        RECT vis;
        win_visible_rect(hwnd, &vis);
        SetClipRect(hdc, vis.left, vis.top, vis.right, vis.bottom);
    }

    if (b > 0) {
        /*
         * The frame body, and only the frame body: the four bands around
         * the client area rather than the whole interior. Filling the
         * interior worked while a WM_PAINT always followed a WM_NCPAINT,
         * and stopped working the moment something repainted a frame
         * without one, which a menu opening does. Non-client means
         * non-client.
         */
        const RECT *c = &w->client;

        fill(hdc, x + 1, y + 1, ww - 2, c->top - (y + 1), g_face_brush);
        fill(hdc, x + 1, c->bottom, ww - 2, (y + wh - 1) - c->bottom,
             g_face_brush);
        fill(hdc, x + 1, c->top, c->left - (x + 1), c->bottom - c->top,
             g_face_brush);
        fill(hdc, c->right, c->top, (x + ww - 1) - c->right,
             c->bottom - c->top, g_face_brush);

        frame(hdc, x, y, ww, wh, black);
    }

    /*
     * The inner black line, one pixel in from the frame body. There are no
     * corner ticks: earlier versions of this drew short black marks
     * dividing the sizing border into corner and edge regions, from memory
     * of the era. A native capture shows an unbroken frame, so they were
     * invented and are gone.
     */
    if (b >= THICK)
        frame(hdc, x + b - 1, y + b - 1, ww - (b - 1) * 2, wh - (b - 1) * 2,
              black);

    cx = x + b;
    cy = y + b;
    cw = ww - b * 2;

    if (cap) {
        fill(hdc, cx, cy, cw, cap,
             active ? g_caption_brush : g_inactive_brush);

        /*
         * 3.x centred the caption text over the whole bar and let the boxes
         * sit on top of it. Painting the text first and the boxes after
         * gives that for free, and means an over-long title is covered by
         * the boxes rather than drawn through them.
         */
        {
            HFONT oldfont = (HFONT)SelectObject(hdc, gdi_system_font_bold());
            int tw = (int)LOWORD(GetTextExtent(hdc, w->text, -1));
            int tx = cx + (cw - tw) / 2;
            int ty = cy + (cap - FONT_HEIGHT) / 2;

            if (tx < cx + BTN + 2) tx = cx + BTN + 2;

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, active ? CR_CAPTXT : CR_INACTTXT);
            TextOut(hdc, tx, ty, w->text, -1);
            SelectObject(hdc, oldfont);
        }

        /*
         * The buttons are flush with the caption and as tall as it is, each
         * separated from the caption by a single black line. Measured: the
         * system menu sits at the left edge, and the two on the right end
         * against the frame.
         */
        if (w->style & WS_SYSMENU) {
            /*
             * Flat, unlike the other two. The capture is unambiguous: the
             * system menu box has no highlight along its top and no shadow
             * down its right, while minimise and maximise have both. The
             * glyph carries the only relief on it.
             */
            fill(hdc, cx, cy, BTN, cap, g_face_brush);
            wm_sysmenu_bar(hdc, cx, cy);
            fill(hdc, cx + BTN, cy, 1, cap, black);
        }
        {
            int minx, maxx;

            caption_boxes(w->style, cx, cw, &minx, &maxx);

            if (maxx >= 0) {
                draw_caption_button(hdc, maxx, cy);
                /*
                 * **THE RESTORE GLYPH IS THE TWO TRIANGLES TOGETHER**,
                 * up over down, which is what 3.x put in the same box
                 * while a window was maximised - the box does not move
                 * and there is no separate hit test code for it.
                 *
                 * Its exact pixels are a CHOICE and belong under
                 * "Fidelity: still unverified": the up and down triangles
                 * are measured at 7 by 4 and their positions in their own
                 * boxes are measured, but no capture on hand shows a
                 * maximised 3.11 window, so the spacing between the two
                 * when they share one box is drawn here rather than
                 * known. They are placed two pixels apart around the
                 * box's middle, which is what the eighteen pixels allow.
                 */
                if (w->style & WS_MAXIMIZE) {
                    draw_triangle(hdc, maxx + BTN / 2 - 1, cy + 3, 3, 0);
                    draw_triangle(hdc, maxx + BTN / 2 - 1, cy + 10, 3, 1);
                } else {
                    draw_triangle(hdc, maxx + BTN / 2 - 1, cy + 6, 3, 0);
                }
                fill(hdc, maxx - 1, cy, 1, cap, black);
            }
            if (minx >= 0) {
                draw_caption_button(hdc, minx, cy);
                draw_triangle(hdc, minx + BTN / 2 - 1, cy + 7, 3, 1);
                fill(hdc, minx - 1, cy, 1, cap, black);
            }
        }

        /* A black rule under the caption, running the full width of the
           window rather than stopping at the frame. Measured. */
        fill(hdc, x, cy + cap, ww, 1, black);
    }

    if (w->menu) {
        int my = cy + cap + 1;

        fill(hdc, cx, my, cw, MENUBAR, g_menu_brush);
        menu_paint_bar(hdc, hwnd, cx, my, cw, MENUBAR);

        /* And under the menu bar, but only across the inner area. */
        fill(hdc, cx, my + MENUBAR, cw, 1, black);
    }

    /* The scroll bars sit between the client area and the sizing border,
       so they are painted last, after the frame they sit inside. */
    scroll_paint(hdc, hwnd);

    ReleaseDC(hwnd, hdc);
    overlay_resume();
}

/* Where the menu bar starts, and how tall it is. menu.c needs both to
   place a drop-down and to decide which bar item a click landed on. */
void wm_menu_bar_origin(HWND hwnd, int *x, int *y)
{
    struct window *w = win_get(hwnd);
    int b = w ? border_of(w->style) : THICK;
    int cap = w ? caption_of(w->style) : CAPTION;

    *x = w ? w->rect.left + b : 0;
    *y = w ? w->rect.top + b + cap + 1 : 0;   /* past the rule under it */
}

int wm_menu_bar_height(void)
{
    return MENUBAR;
}

/*
 * Where the system menu's drop-down hangs: the bottom left corner of the
 * box, which is the caption's left end.
 *
 * It is computed here for the same reason `wm_menu_bar_origin` is, and
 * out of the same numbers the hit test and the painter use - a menu that
 * appeared a pixel off the box it belongs to would be a third copy of
 * the caption's geometry disagreeing with the other two.
 */
void wm_sysmenu_origin(HWND hwnd, int *x, int *y)
{
    struct window *w = win_get(hwnd);
    int b   = w ? border_of(w->style) : THICK;
    int cap = w ? caption_of(w->style) : CAPTION;

    *x = w ? w->rect.left + b : 0;
    *y = w ? w->rect.top + b + cap : 0;
}

/*
 * **WHICH EDGE OF THE SIZING BORDER A POINT IS ON**, which is the whole
 * of what stood between a border that is drawn and a border that can be
 * grabbed. Every point outside the inner area used to answer HTBORDER,
 * and that answer is still right for a window WITHOUT WS_THICKFRAME -
 * HTBORDER is the SDK's code for a frame that cannot be sized, which is
 * what a WS_DLGFRAME window has - so what changed is the other case
 * rather than this one.
 *
 * A maximised window answers HTBORDER too, and that is 3.x's behaviour
 * rather than a shortcut: a window filling its parent has nowhere to be
 * dragged to, and the border is drawn because the style still says so.
 *
 * **THE CORNER ZONE IS CHOSEN AND THE BORDER IS MEASURED**, which is the
 * one number in here that is not out of a capture. The frame is four
 * pixels - 1 black, 2 face, 1 black, measured band for band - and a four
 * by four corner is not a target anybody can hit, so the real thing had a
 * longer grab zone at each corner. "Fidelity: measured" settles that it
 * is NOT DRAWN: the corner ticks earlier versions painted were invented
 * from memory and the capture shows an unbroken frame. So its LENGTH is
 * invisible and unverifiable from any picture, and CAPTION is used for it
 * because that is a number this project already has rather than a new one
 * - the same reasoning 16.16 used to give the combo box's drop-down
 * button the scroll bar's measured sixteen pixels.
 */
static int frame_hit(struct window *w, int b, int px, int py)
{
    int l = w->rect.left,  t  = w->rect.top;
    int r = w->rect.right, bt = w->rect.bottom;
    int west, east, north, south;

    if (!(w->style & WS_THICKFRAME) || (w->style & WS_MAXIMIZE))
        return HTBORDER;

    west  = px <  l + b;
    east  = px >= r - b;
    north = py <  t + b;
    south = py >= bt - b;

    /*
     * A point on one edge and near the end of it is a CORNER, which is
     * what makes the corners reachable at all: promoting in both
     * directions is what keeps the rule symmetric, so that the top left
     * is the same size whichever edge the pointer came in along.
     */
    if (west || east) {
        if (py < t + CAPTION)       north = 1;
        else if (py >= bt - CAPTION) south = 1;
    }
    if (north || south) {
        if (px < l + CAPTION)       west = 1;
        else if (px >= r - CAPTION)  east = 1;
    }

    if (north && west)  return HTTOPLEFT;
    if (north && east)  return HTTOPRIGHT;
    if (south && west)  return HTBOTTOMLEFT;
    if (south && east)  return HTBOTTOMRIGHT;
    if (north)          return HTTOP;
    if (south)          return HTBOTTOM;
    if (west)           return HTLEFT;
    if (east)           return HTRIGHT;

    /* Outside the inner area and on none of the four bands cannot happen
       for a rectangle, and answering the old code if it ever does is the
       safe direction: a border nobody can grab. */
    return HTBORDER;
}

int wm_hit_test(HWND hwnd, int px, int py)
{
    struct window *w = win_get(hwnd);
    int b, cap, cx, cy, cw;

    if (!w) return HTNOWHERE;
    if (px < w->rect.left || px >= w->rect.right ||
        py < w->rect.top  || py >= w->rect.bottom)
        return HTNOWHERE;

    /*
     * **AN APPLICATION'S ICON IS ALL CAPTION**, which is what lets it be
     * dragged and double clicked back into a window - 3.x's answer, and
     * the one 17.9 needed when Recorder minimised itself and could not
     * be restored. A CHILD's icon stays client when its procedure is
     * OURS: Program Manager draws its groups' icons itself and handles
     * their clicks itself, since 9.5. **A PROGRAM'S MDI child is all
     * caption like any other icon**, which 3.x's was and which ClipBook
     * Viewer's minimised Clipboard window needed in 17.9: as client area
     * its double click reached DefMDIChildProc as a client click and the
     * window could not be got back.
     */
    if (w->style & WS_MINIMIZE)
        return (w->parent && !w->proc16) ? HTCLIENT : HTCAPTION;

    b   = border_of(w->style);
    cap = caption_of(w->style);
    cx  = w->rect.left + b;
    cy  = w->rect.top + b;
    cw  = (w->rect.right - w->rect.left) - b * 2;

    if (px < cx || px >= cx + cw || py < cy || py >= w->rect.bottom - b)
        return frame_hit(w, b, px, py);

    if (cap && py < cy + cap) {
        int minx, maxx;

        caption_boxes(w->style, cx, cw, &minx, &maxx);

        if ((w->style & WS_SYSMENU) && px < cx + BTN) return HTSYSMENU;
        if (maxx >= 0 && px >= maxx && px < maxx + BTN) return HTMAXBUTTON;
        if (minx >= 0 && px >= minx && px < minx + BTN) return HTMINBUTTON;
        return HTCAPTION;
    }
    if (w->menu && py < cy + cap + 1 + MENUBAR) return HTMENU;

    /* The bars sit between the client area and the sizing border, so this
       has to come after the frame test and before the client one. */
    {
        int sb = scroll_hit(hwnd, px, py);
        if (sb) return sb;
        if (scroll_corner(hwnd, px, py)) return HTNOWHERE;
    }
    return HTCLIENT;
}

const char *wm_hit_name(int ht)
{
    switch (ht) {
    case HTCLIENT:    return "client";
    case HTCAPTION:   return "caption";
    case HTSYSMENU:   return "sysmenu";
    case HTMENU:      return "menu";
    case HTMINBUTTON: return "minbox";
    case HTMAXBUTTON: return "maxbox";
    case HTBORDER:    return "border";
    case HTLEFT:      return "left";
    case HTRIGHT:     return "right";
    case HTTOP:       return "top";
    case HTTOPLEFT:   return "topleft";
    case HTTOPRIGHT:  return "topright";
    case HTBOTTOM:    return "bottom";
    case HTBOTTOMLEFT:  return "bottomleft";
    case HTBOTTOMRIGHT: return "bottomright";
    default:          return "desktop";
    }
}

void wm_init(void)
{
    g_desktop_brush  = CreateSolidBrush(CR_DESKTOP);
    g_face_brush     = CreateSolidBrush(CR_FACE);
    g_caption_brush  = CreateSolidBrush(CR_CAPTION);
    g_inactive_brush = CreateSolidBrush(CR_INACTIVE);
    g_menu_brush     = CreateSolidBrush(CR_MENU);
    g_shadow_brush   = CreateSolidBrush(CR_SHADOW);
    g_hilight_brush  = CreateSolidBrush(CR_HILIGHT);

    kprintf("wm: chrome ready, caption %d, sizing border %d, menu %d\n",
            CAPTION, THICK, MENUBAR);
}


/*
 * The desktop has no window and no window procedure, so nothing can send
 * it a WM_PAINT - something has to notice. It is painted before any
 * window is asked to, because it is behind all of them.
 *
 * The flag lives here rather than in main.c because the painting does:
 * it used to be the shell loop's business, which meant it stopped
 * happening the moment a program pumped its own messages.
 */
void wm_paint_desktop_if_dirty(void)
{
    if (!g_desktop_dirty) return;
    /* It covers the whole screen, so it waits for an open drop-down to
       close - see menu_popup_covers. */
    if (menu_popup_covers(NULL)) return;
    wm_paint_desktop();
    g_desktop_dirty = 0;
}

/* ------------------------------------------------------------------ */
/* What the chrome measures, answered from the values that draw it     */
/* ------------------------------------------------------------------ */

/*
 * GetSystemMetrics and GetSysColor, milestone 16.6.
 *
 * **THESE LIVE HERE RATHER THAN IN THE API LAYER, and that is the whole
 * point of the placement.** Every number below is one this file already
 * draws with, and CLAUDE.md's "Fidelity: measured" section is where they
 * came from - a native 640x480 capture, measured band by band. A second
 * table in win16user.c holding 18 and 0xC0C0C0 again would be two
 * sources for one measurement, and the copy that is not used for drawing
 * is the copy that drifts.
 *
 * So a program asking how tall a caption is gets the answer from the
 * code that paints captions. If the two ever disagree it is because
 * somebody changed one and the compiler will not say so - which is why
 * they are the same constant rather than the same value.
 *
 * What a program does with them matters: a 1993 application lays its own
 * client area out against these, so getting SM_CYCAPTION wrong does not
 * produce a wrong caption, it produces a program that draws its contents
 * in the wrong place.
 */
int wm_metric(int index)
{
    switch (index) {
    case SM_CXSCREEN:      return (int)fb_width();
    case SM_CYSCREEN:      return (int)fb_height();

    /*
     * The full-screen size is the screen less nothing: 3.x had no
     * taskbar, so a maximised window covers the desktop entirely.
     */
    case SM_CXFULLSCREEN:  return (int)fb_width();
    case SM_CYFULLSCREEN:  return (int)fb_height() - CAPTION;

    case SM_CYCAPTION:     return CAPTION + 1;   /* and its black rule */
    case SM_CYMENU:        return MENUBAR;

    /*
     * The sizing border is four pixels - one black, two face, one black -
     * and CXBORDER is the single-pixel edge a WS_BORDER window has. The
     * two are different questions and a program that confuses them
     * insets its client area by the wrong amount.
     */
    case SM_CXFRAME:
    case SM_CYFRAME:       return THICK;
    case SM_CXBORDER:
    case SM_CYBORDER:      return THIN;
    case SM_CXDLGFRAME:
    case SM_CYDLGFRAME:    return THICK;

    case SM_CXSIZE:
    case SM_CYSIZE:        return BTN;

    case SM_CXVSCROLL:
    case SM_CYHSCROLL:     return SCROLL_SIZE;
    case SM_CYVSCROLL:
    case SM_CXHSCROLL:     return SCROLL_SIZE;
    case SM_CYVTHUMB:
    case SM_CXHTHUMB:      return SCROLL_SIZE;

    case SM_CXICON:
    case SM_CYICON:        return 32;
    case SM_CXCURSOR:      return 12;           /* see "Fidelity" */
    case SM_CYCURSOR:      return 16;

    case SM_CXMIN:         return BTN * 4;
    case SM_CYMIN:         return CAPTION + 2 * THICK;
    case SM_CXMINTRACK:    return BTN * 4;
    case SM_CYMINTRACK:    return CAPTION + 2 * THICK;

    case SM_MOUSEPRESENT:  return 1;
    case SM_SWAPBUTTON:    return 0;
    case SM_DEBUG:         return 0;

    case SM_CMETRICS:      return 36;

    default:
        /*
         * Zero rather than a guess. A program asking for a metric this
         * does not have is better served by an obvious nothing than by a
         * plausible number it will lay something out against.
         */
        return 0;
    }
}

/*
 * **SetSysColors IS REFUSED, AND THE REASON IS THE SWITCH BELOW.**
 *
 * Every value `wm_syscolor` answers with is a compile-time constant
 * that this file also DRAWS with - which is the placement the note
 * above defends, and is why there is no table to write into. Making
 * the colours settable means wm.c reading a table instead, and the
 * moment a program may change it, "Fidelity: measured" describes what
 * the chrome was rather than what it is.
 *
 * That is a decision rather than a gap, and it is a narrow one: a 1993
 * user could change their colour scheme and this system's user cannot.
 * What buys it back is that nothing here HAS a Control Panel colour
 * applet to change them with - see "A desktop with nothing on it" - so
 * the only caller is a program recolouring the desktop underneath
 * itself, which WINTUTOR does to highlight what it is talking about.
 *
 * The call returns void, so a refusal is exactly as visible to the
 * caller as Windows' own success would be: the colours simply do not
 * change. The log says so once.
 */
void SetSysColors(int n, const int *indices, const COLORREF *values)
{
    static int said;

    (void)indices; (void)values;
    if (!said) {
        kprintf("wm: SetSysColors(%d) - the scheme here is the measured "
                "one and does not change\n", n);
        said = 1;
    }
}

COLORREF wm_syscolor(int index)
{
    switch (index) {
    case COLOR_SCROLLBAR:           return CR_FACE;
    case COLOR_BACKGROUND:          return CR_DESKTOP;
    case COLOR_ACTIVECAPTION:       return CR_CAPTION;
    case COLOR_INACTIVECAPTION:     return CR_INACTIVE;
    case COLOR_MENU:                return CR_MENU;
    case COLOR_WINDOW:              return RGB(0xFF, 0xFF, 0xFF);
    case COLOR_WINDOWFRAME:         return CR_FRAME;
    case COLOR_MENUTEXT:            return RGB(0x00, 0x00, 0x00);
    case COLOR_WINDOWTEXT:          return RGB(0x00, 0x00, 0x00);
    case COLOR_CAPTIONTEXT:         return CR_CAPTXT;
    case COLOR_ACTIVEBORDER:        return CR_FACE;
    case COLOR_INACTIVEBORDER:      return CR_FACE;
    case COLOR_APPWORKSPACE:        return RGB(0xFF, 0xFF, 0xFF);
    case COLOR_HIGHLIGHT:           return CR_CAPTION;
    case COLOR_HIGHLIGHTTEXT:       return CR_CAPTXT;
    case COLOR_BTNFACE:             return CR_FACE;
    case COLOR_BTNSHADOW:           return CR_SHADOW;
    case COLOR_GRAYTEXT:            return CR_SHADOW;
    case COLOR_BTNTEXT:             return RGB(0x00, 0x00, 0x00);
    case COLOR_INACTIVECAPTIONTEXT: return CR_INACTTXT;
    case COLOR_BTNHIGHLIGHT:        return CR_HILIGHT;
    default:                        return CR_FACE;
    }
}

/* ------------------------------------------------------------------ */

/*
 * **WHERE A SIZING BORDER IS IS CHECKED BY NOBODY.** Which edge a drag
 * grabs is visible only to somebody dragging one, and a corner zone that
 * is a pixel long, or that promotes along one axis and not the other,
 * still produces a border that sizes - so it looks entirely correct and
 * the corners are simply unreachable. That is the same argument
 * `scroll_selftest` makes for the thumb arithmetic, and it is checkable
 * the same way: `frame_hit` reads nothing but a window's style and its
 * rectangle, so it can be asked about a `struct window` on the stack with
 * no handle, no class and nothing on the screen.
 *
 * The window is 200 by 150 at 100,50 so that every band is a round
 * number: with THICK 4 and CAPTION 18 the west band is x 100..103, the
 * east 296..299, the north y 50..53, the south 196..199, and the corner
 * zone reaches 18 pixels in from each end.
 *
 * Eleven bits, 2047 when every one holds.
 */
void wm_size_selftest(void)
{
    struct window w;
    int score = 0, cx, cy, i;
    RECT r, c;

    static const struct { int x, y; } pts[9] = {
        { 101, 125 }, { 298, 125 }, { 200,  51 }, { 200, 198 },
        { 101,  51 }, { 298,  51 }, { 101, 198 }, { 298, 198 },
        { 101,  60 }
    };

    w.style = WS_THICKFRAME | WS_CAPTION;
    w.rect.left = 100; w.rect.top = 50;
    w.rect.right = 300; w.rect.bottom = 200;

    /* 1-4. The four edges, away from either end of each. */
    if (frame_hit(&w, THICK, 101, 125) == HTLEFT)   score |= 1 << 0;
    if (frame_hit(&w, THICK, 298, 125) == HTRIGHT)  score |= 1 << 1;
    if (frame_hit(&w, THICK, 200,  51) == HTTOP)    score |= 1 << 2;
    if (frame_hit(&w, THICK, 200, 198) == HTBOTTOM) score |= 1 << 3;

    /* 5. And the four corners, which is where a drag resizes both axes. */
    if (frame_hit(&w, THICK, 101,  51) == HTTOPLEFT     &&
        frame_hit(&w, THICK, 298,  51) == HTTOPRIGHT    &&
        frame_hit(&w, THICK, 101, 198) == HTBOTTOMLEFT  &&
        frame_hit(&w, THICK, 298, 198) == HTBOTTOMRIGHT)
        score |= 1 << 4;

    /*
     * 6. **THE PROMOTION IS SYMMETRIC**, which is the bit this check
     *    exists for: a point 10 pixels down the LEFT edge and a point 10
     *    pixels along the TOP edge are both the top left corner, and a
     *    version that promotes in one direction only answers HTLEFT for
     *    one of them. Nothing on the screen says which.
     */
    if (frame_hit(&w, THICK, 101,  60) == HTTOPLEFT &&
        frame_hit(&w, THICK, 110,  51) == HTTOPLEFT)
        score |= 1 << 5;

    /* 7. And it ends where it says it does, on both axes: CAPTION in from
          the end is the first point that is not a corner any more. */
    if (frame_hit(&w, THICK, 101,  50 + CAPTION) == HTLEFT &&
        frame_hit(&w, THICK, 100 + CAPTION,  51) == HTTOP)
        score |= 1 << 6;

    /*
     * 8. **A WINDOW WITH NO SIZING BORDER ANSWERS HTBORDER**, which is
     *    the SDK's own code for a frame that cannot be sized rather than
     *    a refusal invented here - so the answer this project gave before
     *    16.42 was already right for the 517 captioned templates the
     *    distribution ships with WS_DLGFRAME.
     */
    w.style = WS_CAPTION;
    for (i = 0; i < 9; i++)
        if (frame_hit(&w, THICK, pts[i].x, pts[i].y) != HTBORDER) break;
    if (i == 9) score |= 1 << 7;

    /*
     * 9. And neither can a MAXIMISED one, which is the one thing in
     *    `frame_hit` that is about the other half of this milestone:
     *    a window filling its parent has nowhere to be sized to, and a
     *    drag that moved its edges would leave WS_MAXIMIZE set on
     *    something that is no longer maximised.
     */
    w.style = WS_THICKFRAME | WS_CAPTION | WS_MAXIMIZE;
    for (i = 0; i < 9; i++)
        if (frame_hit(&w, THICK, pts[i].x, pts[i].y) != HTBORDER) break;
    if (i == 9) score |= 1 << 8;

    /*
     * 10. **THE FLOOR IS THE MEASURED CHROME PLUS ONE PIXEL**, and it is
     *     checked against the bands out of "Fidelity: measured" rather
     *     than against the function that computes it - a sizeable frame
     *     is four pixels on each side, a caption is eighteen and the
     *     black rule under it is one. Comparing the computation with
     *     `wm_frame_rect` would be comparing it with itself, which is
     *     what the first version of this bit did and why it could not
     *     see `wm_min_size` asking the CLAMPING one and answering 1 by 1
     *     for every window on the desktop.
     *
     *     The round trip is asserted with it, because what the number is
     *     FOR is that a window dragged to it still has a client area:
     *     one pixel, rather than the none an inverted rectangle would be
     *     clamped to.
     */
    wm_min_size(0, &cx, &cy);
    r.left = 0; r.top = 0; r.right = (int16_t)cx; r.bottom = (int16_t)cy;
    wm_frame_rect(&r, WS_THICKFRAME | WS_CAPTION, 0, &c);
    if (cx == THICK * 2 + 1 && cy == THICK * 2 + CAPTION + 1 + 1
        && c.right - c.left == 1 && c.bottom - c.top == 1)
        score |= 1 << 9;

    /*
     * 11. **THE TWO TABLES LINE UP, AND THAT IS WHY THE ARITHMETIC
     *     WORKS.** `defwnd.c` turns a hit code into a SC_SIZE direction
     *     with `ht - HTLEFT + 1`, which is only correct because the eight
     *     HT codes and the eight WMSZ ones happen to run in the same
     *     order - and the HT numbers are the vendor's where the WMSZ ones
     *     are a decision here, 3.x naming none. So this is two
     *     independently sourced tables checked against each other, which
     *     is what `win16_check_ordinals` does for the spec files.
     */
    if (HTLEFT        - HTLEFT + 1 == WMSZ_LEFT        &&
        HTRIGHT       - HTLEFT + 1 == WMSZ_RIGHT       &&
        HTTOP         - HTLEFT + 1 == WMSZ_TOP         &&
        HTTOPLEFT     - HTLEFT + 1 == WMSZ_TOPLEFT     &&
        HTTOPRIGHT    - HTLEFT + 1 == WMSZ_TOPRIGHT    &&
        HTBOTTOM      - HTLEFT + 1 == WMSZ_BOTTOM      &&
        HTBOTTOMLEFT  - HTLEFT + 1 == WMSZ_BOTTOMLEFT  &&
        HTBOTTOMRIGHT - HTLEFT + 1 == WMSZ_BOTTOMRIGHT)
        score |= 1 << 10;

    if (score == 2047)
        kprintf("wm: size selftest OK, %d of 2047\n", score);
    else
        kprintf("wm: SIZE SELFTEST WRONG, %d of 2047\n", score);
}
