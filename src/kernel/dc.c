/*
 * dc.c - device contexts.
 *
 * A DC is a drawing target plus the attributes that say how to draw on it:
 * the selected pen, brush and font, the current position, the text and
 * background colours, and one clipping rectangle.
 *
 * GetDC hands out of a cache of five, the way 3.x did. That looks like an
 * arbitrary limit until you remember it is the behaviour applications were
 * written against: leaking DCs was a bug that showed up as the sixth one
 * failing, and reproducing that is the point of this project.
 */

#include "task.h"
#include "gdiobj.h"
#include "prdc.h"
#include "metafile.h"
#include "window.h"
#include "user.h"
#include "fb.h"
#include "serial.h"
#include "wing.h"

/*
 * **COMMON_DCS IS MEASURED AND MAX_DCS IS NOT.** Five is the cache
 * GetDC hands out of and is 3.x's own behaviour, reproduced on purpose -
 * see above. MAX_DCS is the whole table, which is those five plus every
 * memory DC a program makes, and 3.x had no such limit at all: a
 * CreateCompatibleDC succeeded while there was memory for it.
 *
 * So sixteen was a number chosen here, and PBRUSH.EXE is what found it -
 * its companion library is a DC CACHE among other things, `GetVCacheDC`
 * being one of the seven entry points it exports. With the shell's own
 * and the five common ones there was nothing left, and what that looks
 * like is a toolbox that draws nothing: a paint that cannot get a DC
 * simply does not happen.
 *
 * Ninth instance of the shape CLAUDE.md states flatly - DLG_ITEM_MAX in
 * 16.17, the window text in 16.19, NE_MAX_SEGMENTS in 16.22,
 * MAX_CLASSES and GLOBAL_MAX in 16.25, the scroll state and MAX_MODULES
 * in 16.31, and this. The number is 128 and the HIGH-WATER MARK is
 * reported at every boot, so that the next program to need more finds
 * a measurement rather than another guess.
 */
#define MAX_DCS       128
#define COMMON_DCS    5

static struct dc g_dcs[MAX_DCS];

static int       g_common_out;
static int       g_dc_live, g_dc_peak;

/*
 * The high-water mark, so that the table's size is a measurement the
 * next time something needs more rather than another number chosen
 * here. Printed once at the end of the boot checks.
 */
void dc_report(void)
{
    kprintf("gdi: %d of %d device contexts used at once, %d still out\n",
            g_dc_peak, MAX_DCS, g_dc_live);
}

unsigned g_win_gen = 1;

static void dc_clip_to_window(HDC h, HWND hwnd);
static void dc_move_dev(struct dc *d, int x, int y);

/*
 * **AN OWN DC'S CLIP IS REMADE WHEN THE WINDOWS CHANGE**, because it is
 * kept: Word 6 asks for its document window's DC while the window is
 * still hidden, so the clip came out empty, and it never asks again -
 * every character it drew was clipped away. Anything that shows, hides,
 * moves or destroys a window bumps g_win_gen, and the next call on an
 * own DC remakes its clip first. One comparison for every other DC.
 *
 * **AND SO IS ONE OF THE FIVE THAT A PROGRAM HOLDS**, its origin moved
 * after the window, which is what 3.1's USER did for every DC it had
 * handed out when windows changed. Andromeda's 3-D filter takes its
 * dialog's DC in WM_INITDIALOG, before the dialog is shown, and draws
 * its wireframe through it from then on: a clip made once, while the
 * dialog was hidden, kept all of it off the screen. A paint's DC is not
 * remade - its clip is the update rectangle - and nor is GetWindowDC's.
 */
struct dc *dc_get(HDC h)
{
    int i;

    if ((h & (H_DC_TAG | H_OBJ_TAG | 0x8001)) != H_DC_TAG) return NULL;
    i = (int)H_INDEX(h, 0x1FFF);
    if (i < 0 || i >= MAX_DCS || !g_dcs[i].in_use) return NULL;
    if (g_dcs[i].own_wnd && g_dcs[i].own_gen != g_win_gen) {
        struct window *w = win_get(g_dcs[i].own_wnd);

        g_dcs[i].own_gen = g_win_gen;
        if (w && g_dcs[i].common) {
            dc_move_dev(&g_dcs[i], g_dcs[i].dev.x + w->client.left - g_dcs[i].own_x,
                        g_dcs[i].dev.y + w->client.top - g_dcs[i].own_y);
            g_dcs[i].own_x = w->client.left;
            g_dcs[i].own_y = w->client.top;
        }
        dc_clip_to_window(h, g_dcs[i].own_wnd);
    }
    if (g_wing_count && g_dcs[i].is_memory) wing_dc_touch(&g_dcs[i]);
    return &g_dcs[i];
}

/*
 * **RECORDING IS A QUESTION EVERY OUTPUT CALL ASKS ITS DC**, and these
 * three are what it costs at the call site. There is no single
 * chokepoint to put it in, because Rectangle, TextOut and LineTo reach
 * the surface separately - which is the shape Windows had too, where
 * every output function asked the device whether it was a metafile.
 *
 * The coordinate pairs go in Y FIRST. A record is a PASCAL stack frame
 * read from the top downwards, so the last argument pushed is the first
 * word stored; see metafile.h, where the rule is stated once.
 */
void rec0(struct dc *d, uint16_t fn)
{
    if (d->meta) meta_record(d->meta, fn, NULL, 0);
}

void rec1(struct dc *d, uint16_t fn, int a)
{
    uint16_t p = (uint16_t)a;

    if (d->meta) meta_record(d->meta, fn, &p, 1);
}

void rec2(struct dc *d, uint16_t fn, int first, int second)
{
    uint16_t p[2];

    if (!d->meta) return;
    p[0] = (uint16_t)first;
    p[1] = (uint16_t)second;
    meta_record(d->meta, fn, p, 2);
}

void rec4(struct dc *d, uint16_t fn, int a, int b, int c, int e)
{
    uint16_t p[4];

    if (!d->meta) return;
    p[0] = (uint16_t)a;
    p[1] = (uint16_t)b;
    p[2] = (uint16_t)c;
    p[3] = (uint16_t)e;
    meta_record(d->meta, fn, p, 4);
}

void recd(struct dc *d, uint16_t fn, DWORD v)
{
    rec2(d, fn, (int)(uint16_t)v, (int)(uint16_t)(v >> 16));
}

RECT g_dc_excl;
int  g_dc_excl_on;

static HDC dc_alloc(struct dc **out)
{
    int i;

    for (i = 0; i < MAX_DCS; i++) {
        if (g_dcs[i].in_use) continue;

        g_dcs[i].in_use     = 1;
        g_dcs[i].is_memory  = 0;
        g_dcs[i].own_wnd    = 0;
        g_dcs[i].common     = 0;
        g_dcs[i].owner      = 0;
        g_dcs[i].by_task    = 0;
        g_dcs[i].win_dc     = 0;
        g_dcs[i].nabove     = 0;
        g_dcs[i].pen        = GetStockObject(BLACK_PEN);
        g_dcs[i].brush      = GetStockObject(WHITE_BRUSH);
        g_dcs[i].font       = GetStockObject(SYSTEM_FONT);
        g_dcs[i].bitmap     = 0;
        g_dcs[i].pos.x      = 0;
        g_dcs[i].pos.y      = 0;
        g_dcs[i].org.x      = 0;
        g_dcs[i].org.y      = 0;
        g_dcs[i].dev.x      = 0;
        g_dcs[i].dev.y      = 0;

        /* MM_TEXT and a 1:1 mapping, which is what every DC in this
           kernel stays as and what dc_plot's fast path assumes. */
        g_dcs[i].map_mode   = MM_TEXT;
        g_dcs[i].wnd_org.x  = 0;
        g_dcs[i].wnd_org.y  = 0;
        g_dcs[i].wnd_ext.x  = 1;
        g_dcs[i].wnd_ext.y  = 1;
        g_dcs[i].vp_ext.x   = 1;
        g_dcs[i].vp_ext.y   = 1;
        g_dcs[i].text_color = RGB(0, 0, 0);
        g_dcs[i].bk_color   = RGB(255, 255, 255);
        g_dcs[i].bk_mode    = OPAQUE;
        g_dcs[i].rop2       = R2_COPYPEN;
        g_dcs[i].text_align = TA_LEFT | TA_TOP;
        g_dcs[i].poly_fill  = ALTERNATE;
        g_dcs[i].stretch    = STRETCH_DELETESCANS;
        g_dcs[i].palette    = 0;
        g_dcs[i].meta       = 0;
        g_dcs[i].pr         = NULL;
        g_dcs[i].pr_vec     = 0;
        g_dcs[i].nsaved     = 0;

        /*
         * **A DC HANDED OUT AFRESH HAS NO CLIP REGION**, and saying so
         * here rather than relying on the slot being zero is what makes
         * a REUSED slot safe: a DC released while narrowed would
         * otherwise hand its clip to whoever got the slot next, which
         * is the stale-slot shape this project has met five times.
         */
        rgn_init(&g_dcs[i].cliprgn);
        g_dcs[i].has_cliprgn = 0;
        if (++g_dc_live > g_dc_peak) g_dc_peak = g_dc_live;
        *out = &g_dcs[i];
        return (HDC)H_MAKE(H_DC_TAG, i);
    }

    kprintf("gdi: no free DC, all %u in use\n", (uint32_t)MAX_DCS);
    *out = NULL;
    return 0;
}

static void dc_set_surface(struct dc *d, uint32_t *bits, int w, int h, int pitch)
{
    d->surf.bits  = bits;
    d->surf.w     = w;
    d->surf.h     = h;
    d->surf.pitch = pitch;
    d->clip.left   = 0;
    d->clip.top    = 0;
    d->clip.right  = (int16_t)w;
    d->clip.bottom = (int16_t)h;
}

/*
 * **GetDC IS FOR THE WINDOW'S CLIENT AREA, AND IGNORED ITS ARGUMENT
 * UNTIL 16.14.**
 *
 * The comment that stood here said "one window, and it is the whole
 * screen's worth", which was true when it was written and stopped being
 * true the moment there was more than one window. Nothing noticed for
 * eleven milestones because everything that draws here draws inside
 * WM_PAINT, and BeginPaint sets the clip and the origin itself
 * afterwards - so the only callers were ones that wanted a screen DC
 * anyway.
 *
 * WINMINE.EXE is the first program to draw OUTSIDE a paint. It uncovers
 * a square in response to the mouse and blits the tile straight away
 * through GetDC, which is what every game of the era did, and every one
 * of those tiles landed at the TOP LEFT OF THE DESKTOP - the client
 * coordinates it asked for, taken as screen coordinates. Its LED
 * counters and its smiley went there too.
 *
 * So a DC from GetDC(hwnd) starts where the client area starts and is
 * clipped to what is visible of it, which is what the SDK describes and
 * what BeginPaint has always done by hand. **GetDC(0) is still the whole
 * screen**, which is what the drop-downs and the frame painter want and
 * now say.
 */
/*
 * Point a DC at a window's client area: clipped to what is visible of
 * it and with the origin at its corner, which is what lets a program
 * draw at 0,0 and mean its own top left.
 *
 * Factored out of GetDC because a window with CS_OWNDC needs the same
 * thing done EVERY time it asks - its DC outlives the window moving,
 * and a DC still clipped to where the window used to be draws nothing
 * and explains nothing.
 */
/*
 * The windows in front of HWND that overlap its client area - or with
 * WHOLE its whole rectangle, frame included - which a DC for it keeps its
 * drawing out of: the windows of OTHER top-level windows, and not one
 * inside one already counted. Its own children and its siblings it draws
 * over, as a 3.1 DC did - a control's siblings clipped it only when it
 * asked for WS_CLIPSIBLINGS, and dialogs did not. How many, into OUT,
 * or -1 when there are more than DC_ABOVE - the first DC_ABOVE in OUT
 * even so. win_invalidate_above asks it too: what is kept out needs no
 * repaint.
 */
int win_rects_above(HWND hwnd, int whole, RECT *out)
{
    struct window *w = win_get(hwnd);
    HWND order[MAX_WINDOWS], took[DC_ABOVE];
    const RECT *r;
    HWND top;
    int n, i, k, self = -1, got = 0;

    if (!w) return 0;
    r = whole ? &w->rect : &w->client;
    n = win_paint_order(order, MAX_WINDOWS);
    for (i = 0; i < n; i++) if (order[i] == hwnd) { self = i; break; }
    if (self < 0) return 0;
    top = win_top(hwnd);
    for (i = self + 1; i < n; i++) {
        struct window *a = win_get(order[i]);

        if (!a || win_top(order[i]) == top) continue;
        if (a->rect.left >= r->right || r->left >= a->rect.right
            || a->rect.top >= r->bottom || r->top >= a->rect.bottom)
            continue;
        for (k = 0; k < got; k++) if (win_is_ancestor(took[k], order[i])) break;
        if (k < got) continue;
        if (got == DC_ABOVE) return -1;
        took[got] = order[i];
        out[got++] = a->rect;
    }
    return got;
}

static void dc_note_above(HDC h, HWND hwnd)
{
    struct dc *d = dc_get(h);
    int n;

    if (!d) return;
    n = win_rects_above(hwnd, 0, d->above);
    d->nabove = n < 0 ? DC_ABOVE : n;
}

/* The same for a screen DC the frame painter draws a window's frame
   through, which keeps it out of the windows in front as its client
   area is kept out of them. */
void dc_exclude_above(HDC h, HWND hwnd)
{
    struct dc *d = dc_get(h);
    int n;

    if (!d) return;
    n = win_rects_above(hwnd, 1, d->above);
    d->nabove = n < 0 ? DC_ABOVE : n;
}

static void dc_clip_to_window(HDC h, HWND hwnd)
{
    struct window *w = hwnd ? win_get(hwnd) : NULL;
    RECT vis, c;

    if (!w) return;
    if (!win_on_screen(hwnd)) {
        SetClipRect(h, 0, 0, 0, 0);
        return;
    }
    c = w->client;

    win_visible_rect(hwnd, &vis);
    if (c.left   < vis.left)   c.left   = vis.left;
    if (c.top    < vis.top)    c.top    = vis.top;
    if (c.right  > vis.right)  c.right  = vis.right;
    if (c.bottom > vis.bottom) c.bottom = vis.bottom;

    SetClipRect(h, c.left, c.top, c.right, c.bottom);
    dc_note_above(h, hwnd);
}

/*
 * **AN OWN DC FOLLOWS ITS WINDOW.** A class asks for CS_OWNDC so that it
 * can call GetDC once and keep the handle, which Word 6's document window
 * does - and then maximises the window. The DC stayed aimed where the
 * window had been, and every character typed was drawn there, behind the
 * frame. So a move shifts the origin by the distance moved, which keeps
 * any viewport offset the program set itself, and redoes the clip.
 */
/*
 * **A CLIP REGION MOVES WITH THE DEVICE ORIGIN**, because it is kept on
 * the surface rather than relative to the DC. Excel 5's edit control
 * selects one into its own DC while its dialog is still at the place it
 * was created, and the dialog is then moved into view: the origin
 * followed and the region did not, so every character the control drew
 * was clipped away and Save As showed an empty File Name field. Every
 * change of `dev` goes through here, saved states included.
 */
static void dc_move_dev(struct dc *d, int x, int y)
{
    int dx = x - d->dev.x, dy = y - d->dev.y, i;

    if (!dx && !dy) return;
    if (d->has_cliprgn) rgn_offset(&d->cliprgn, dx, dy);
    for (i = 0; i < d->nsaved; i++)
        if (d->saved[i].has_cliprgn) rgn_offset(&d->saved[i].cliprgn, dx, dy);
    d->dev.x = (int16_t)x;
    d->dev.y = (int16_t)y;
}

void dc_window_moved(HWND hwnd, int dx, int dy)
{
    struct window *w = win_get(hwnd);
    struct dc *d;

    if (!w || !w->own_dc) return;
    d = dc_get(w->own_dc);
    if (!d) return;
    dc_move_dev(d, d->dev.x + dx, d->dev.y + dy);
    dc_clip_to_window(w->own_dc, hwnd);
}

/*
 * Where a DC's device space sits on the surface: a window's client
 * corner for a window DC. Kept apart from the viewport origin, which is
 * the program's - see `dev` in gdiobj.h.
 */
void dc_set_device_origin(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);

    if (!d) return;
    dc_move_dev(d, x, y);
}

static void dc_aim_at_window(HDC h, HWND hwnd)
{
    struct window *w = hwnd ? win_get(hwnd) : NULL;
    RECT vis, c;

    if (!w) return;
    if (!win_on_screen(hwnd)) {
        SetClipRect(h, 0, 0, 0, 0);
        dc_set_device_origin(h, w->client.left, w->client.top);
        return;
    }
    c = w->client;

    /* Not outside what an ancestor allows, for the reason BeginPaint
       gives: a child cannot paint over the parent that is supposed to
       contain it. */
    win_visible_rect(hwnd, &vis);
    if (c.left   < vis.left)   c.left   = vis.left;
    if (c.top    < vis.top)    c.top    = vis.top;
    if (c.right  > vis.right)  c.right  = vis.right;
    if (c.bottom > vis.bottom) c.bottom = vis.bottom;

    SetClipRect(h, c.left, c.top, c.right, c.bottom);
    dc_set_device_origin(h, w->client.left, w->client.top);
    dc_note_above(h, hwnd);
}

static HDC dc_common(HWND hwnd);

HDC GetDC(HWND hwnd)
{
    struct dc *d;

    if (!fb_ready()) return 0;

    /*
     * **A WINDOW WITH CS_OWNDC ANSWERS WITH THE SAME DC EVERY TIME**,
     * and that DC is not one of the five. The class asked for it
     * precisely so that it could KEEP one, which a cache of five cannot
     * lend. See CS_OWNDC in user.h for what needed it.
     */
    if (hwnd && (win_class_style(hwnd) & CS_OWNDC)) {
        struct window *ow = win_get(hwnd);

        if (ow) {
            if (!ow->own_dc) {
                HDC oh = dc_alloc(&d);

                if (!oh) return 0;
                dc_set_surface(d, (uint32_t *)fb_bits(),
                               (int)fb_width(), (int)fb_height(),
                               (int)(fb_pitch() / 4));
                ow->own_dc = oh;
                dc_aim_at_window(oh, hwnd);
                d->own_wnd = hwnd;
                d->win_dc  = 1;
                d->own_gen = g_win_gen;
            } else {
                /* Kept, so its origin is the program's and the window's
                   moves already reached it - only the clip is fresh. */
                dc_clip_to_window(ow->own_dc, hwnd);
            }
            return ow->own_dc;
        }
    }

    return dc_common(hwnd);
}

/*
 * One of the five, aimed at a window's client area - or the screen for
 * a null one. GetWindowDC comes here even for a window with CS_OWNDC:
 * the own DC is the client area's, and handing it out for the frame
 * left it aimed at the frame for good, because releasing it does
 * nothing.
 */
static HDC dc_common(HWND hwnd)
{
    struct dc *d;
    HDC h;

    if (g_common_out >= COMMON_DCS) {
        /*
         * **AND NAME WHO HAS THEM**, which is the difference
         * between a shortage and a bug report. The five are a
         * behaviour to preserve rather than a limit to raise -
         * applications were written against them, and a DC leak
         * that surfaces on the sixth call is the bug the original
         * had. So the useful answer is never "raise it": it is
         * whose ReleaseDC is missing.
         */
        static int said;
        int i;

        kprintf("gdi: all %d common DCs are out, GetDC fails\n", COMMON_DCS);
        /* Once. A program that keeps asking asks thousands of
           times, and the first answer is the whole of it. */
        for (i = 0; !said && i < MAX_DCS; i++)
            if (g_dcs[i].in_use && g_dcs[i].common)
                kprintf("gdi:   one is held for window %u\n",
                        (uint32_t)g_dcs[i].owner);
        said = 1;
        return 0;
    }

    h = dc_alloc(&d);
    if (!h) return 0;

    d->common  = 1;
    d->owner   = hwnd;
    d->win_dc  = hwnd != 0;
    d->by_task = task_cur();
    g_common_out++;
    dc_set_surface(d, (uint32_t *)fb_bits(),
                   (int)fb_width(), (int)fb_height(),
                   (int)(fb_pitch() / 4));

    dc_aim_at_window(h, hwnd);
    if (hwnd && win_get(hwnd)) {
        d->own_wnd = hwnd;
        d->own_gen = g_win_gen;
        d->own_x   = win_get(hwnd)->client.left;
        d->own_y   = win_get(hwnd)->client.top;
    }
    return h;
}

/*
 * **THE WHOLE WINDOW, FRAME INCLUDED**, which is the one thing GetDC
 * deliberately excludes. A program asks for this when it means to draw
 * its own non-client area - a border its class does not provide, a
 * caption it paints itself - and CHARMAP is the one among the twenty-four
 * that does.
 *
 * Everything else about it is GetDC, which is why it is written as GetDC
 * and then widened rather than as a second copy of the same eight lines.
 */
HDC GetWindowDC(HWND hwnd)
{
    HDC h = fb_ready() ? dc_common(hwnd) : 0;
    struct window *w = win_get(hwnd);
    struct dc *d;
    RECT vis;

    if (!h || !w) return h;

    d = dc_get(h);
    if (!d) return h;
    d->own_wnd = 0;                 /* not remade: see dc_get */

    win_visible_rect(hwnd, &vis);
    d->clip = w->rect;
    if (!win_on_screen(hwnd))      /* see win_on_screen */
        d->clip.right = d->clip.left, d->clip.bottom = d->clip.top;
    if (d->clip.left   < vis.left)   d->clip.left   = vis.left;
    if (d->clip.top    < vis.top)    d->clip.top    = vis.top;
    if (d->clip.right  > vis.right)  d->clip.right  = vis.right;
    if (d->clip.bottom > vis.bottom) d->clip.bottom = vis.bottom;

    dc_move_dev(d, w->rect.left, w->rect.top);
    return h;
}

/*
 * Every region this DC owns - its own clip and any a SaveDC put aside.
 * A DC slot is reused, so a clip left behind would narrow the next
 * caller's drawing for reasons nothing could connect to it.
 */
static void dc_drop_clips(struct dc *d)
{
    int i;

    if (d->has_cliprgn) rgn_free(&d->cliprgn);
    d->has_cliprgn = 0;
    for (i = 0; i < d->nsaved; i++)
        if (d->saved[i].has_cliprgn) {
            rgn_free(&d->saved[i].cliprgn);
            d->saved[i].has_cliprgn = 0;
        }
    d->nsaved = 0;
}

int ReleaseDC(HWND hwnd, HDC hdc)
{
    struct dc *d = dc_get(hdc);


    (void)hwnd;
    if (!d || d->is_memory) return 0;

    /* A window's own DC is not the cache's to take back: releasing it is
       a no-op and the window keeps it until it is destroyed. The same
       test covers an information context, which is deleted rather than
       released - see DeleteDC. */
    if (!d->common) return 1;

    if (g_common_out > 0) g_common_out--;
    dc_drop_clips(d);
    d->in_use = 0;
    if (g_dc_live > 0) g_dc_live--;
    return 1;
}

/*
 * **A CACHED DC IS THE NINTH THING A FINISHED TASK GIVES BACK**,
 * after its windows, its dialogs, its classes, its menus, its
 * hooks, its accelerator tables, its icons and its atoms. Nothing
 * reclaimed one until WINTUTOR.EXE was started from the shell and
 * kept three: one for the screen and two for windows that were
 * destroyed a moment later.
 *
 * **AND THE CACHE IS FIVE, WHICH IS A BEHAVIOUR RATHER THAN A
 * LIMIT** - applications were written against it - so three left
 * behind is not a leak that grows slowly, it is the next program
 * on this machine getting two. That one then puts up its own
 * out-of-memory box about a machine with gigabytes free, which is
 * the plausible wrong answer this project keeps meeting.
 *
 * Only what the TASK took, which is what by_task records: a DC the
 * shell holds across a WinExec is not this sweep's to take.
 */

void dc_task_ended(int task)
{
    int i;

    for (i = 0; i < MAX_DCS; i++) {
        struct dc *d = &g_dcs[i];

        if (!d->in_use || !d->common || !task || d->by_task != task) continue;
        kprintf("gdi: DC for window %u released with the task\n",
                (uint32_t)d->owner);
        ReleaseDC(d->owner, (HDC)H_MAKE(H_DC_TAG, (UINT)i));
    }
}

/*
 * An information context: a DC the caller owns and deletes, rather than
 * one of the five the cache lends. See DeleteDC for why the distinction
 * is `common` rather than `is_memory`.
 */
HDC CreateIC(void)
{
    struct dc *d;
    HDC h = dc_alloc(&d);

    if (!h) return 0;
    dc_set_surface(d, (uint32_t *)fb_bits(),
                   (int)fb_width(), (int)fb_height(),
                   (int)(fb_pitch() / 4));
    return h;
}

HDC CreateCompatibleDC(HDC hdc)
{
    struct dc *d;
    HDC h;

    (void)hdc;

    h = dc_alloc(&d);
    if (!h) return 0;

    d->is_memory = 1;

    /*
     * **A FRESH MEMORY DC HAS A REAL BITMAP IN IT, AND THE HANDLE HAS TO
     * BE REAL TOO.** The SDK says a memory DC starts with a monochrome
     * bitmap one pixel wide and one high; the comment that stood here said
     * so and then selected nothing, leaving `d->bitmap` zero.
     *
     * That looks harmless and is not, because **SelectObject returns the
     * object it replaced and a caller reads NULL as failure.** SOL.EXE
     * probes for room for its card faces by creating a compatible bitmap,
     * selecting it, and believing the answer - so it was told there was
     * not enough memory to move a card, having been given every byte it
     * asked for. See "Not enough memory, and the handle that was not
     * there" in CLAUDE.md.
     */
    SelectObject(h, gdi_default_bitmap());
    return h;
}

/*
 * **A RECORDING DC IS A DC WITH NO SURFACE**, which is the whole of what
 * makes it safe: its width and height are zero, so `dc_clipped` rejects
 * every pixel before `dc_plot` reaches the bits. An output call that
 * metafile.c did not intercept therefore draws nothing rather than
 * writing through a null pointer.
 *
 * It still answers questions - GetTextExtent, GetTextMetrics,
 * GetDeviceCaps - because those read the font and the display rather
 * than the surface, and a program laying a picture out needs them. That
 * is what Windows called the reference device.
 */
HDC dc_create_meta(HANDLE16 hmf)
{
    struct dc *d;
    HDC h = dc_alloc(&d);

    if (!h) return 0;
    d->meta = hmf;
    d->surf.bits = NULL;
    d->surf.w = 0;
    d->surf.h = 0;
    d->surf.pitch = 0;
    d->clip.left = d->clip.top = 0;
    d->clip.right = d->clip.bottom = 0;
    return h;
}

/*
 * A PRINTER DC, for prdc.c: no surface, as a recording DC has none, and
 * a clip that is the whole page in the printer's own pixels - which is
 * what GetClipBox answers and what the printer clips its drawing to.
 */
HDC dc_create_printer(void *job, int w, int h)
{
    struct dc *d;
    HDC hdc = dc_alloc(&d);

    if (!hdc) return 0;
    d->pr = job;
    d->pr_vec = 1;
    d->surf.bits = NULL;
    d->surf.w = 0;
    d->surf.h = 0;
    d->surf.pitch = 0;
    d->clip.left = d->clip.top = 0;
    d->clip.right = w;
    d->clip.bottom = h;
    return hdc;
}

/*
 * **A RASTER PRINTER'S PAGE.** The DC draws on `bits` with the code that
 * draws the screen, and is marked as a memory DC so that nothing it draws
 * dirties the display - but with no bitmap selected, and SelectObject
 * refuses one, because the page is the printer's and not a program's.
 */
void dc_set_page(HDC hdc, uint32_t *bits, int w, int h)
{
    struct dc *d = dc_get(hdc);

    if (!d || !d->pr) return;
    d->pr_vec = 0;
    d->is_memory = 1;
    dc_set_surface(d, bits, w, h, w);
}

/* And back to the PDF printer's kind when the page is given back. */
void dc_clear_page(HDC hdc, int w, int h)
{
    struct dc *d = dc_get(hdc);

    if (!d || !d->pr) return;
    d->pr_vec = 1;
    d->is_memory = 0;
    d->surf.bits = NULL;
    d->surf.w = d->surf.h = d->surf.pitch = 0;
    d->clip.left = d->clip.top = 0;
    d->clip.right = (int16_t)w;
    d->clip.bottom = (int16_t)h;
}

HANDLE16 dc_meta(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->meta : 0;
}

void dc_end_meta(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d || !d->meta) return;
    d->meta = 0;
    dc_drop_clips(d);
    d->in_use = 0;
    if (g_dc_live > 0) g_dc_live--;
}

int DeleteDC(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;

    /*
     * **WHAT MAY BE DELETED IS WHAT THE CACHE DID NOT HAND OUT.** The
     * test used to be `is_memory`, which refused an INFORMATION CONTEXT
     * - and `CreateIC` answers with a screen DC, because the screen is
     * the only device here.
     *
     * So every CreateIC took one of the five common DCs and DeleteDC,
     * which is the documented way to destroy an IC, refused to give it
     * back. `apitest.exe` makes one on every boot, so the machine has
     * been running four-fifths of a DC cache since 16.17 - and the program
     * that finally ran out was WINTUTOR, six calls later and with
     * nothing to connect it to an information context.
     *
     * `common` is the right question: a DC from the cache is released,
     * anything else is deleted, and that covers a memory DC and an IC
     * with one test instead of a list of kinds.
     */
    if (d->common) {
        kprintf("gdi: DeleteDC on a cached DC, use ReleaseDC\n");
        return 0;
    }
    if (d->pr) prdc_delete(d);
    dc_drop_clips(d);
    d->in_use = 0;
    if (g_dc_live > 0) g_dc_live--;
    return 1;
}

HGDIOBJ SelectObject(HDC hdc, HGDIOBJ obj)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *o;
    HGDIOBJ prev;

    if (!d) return 0;

    o = obj_get(obj, 0);
    if (!o) return 0;

    /*
     * A metafile records the selection AND keeps the DC's own idea of
     * what is selected, because the recording DC is still asked to
     * measure text and hand back the previous object.
     */
    if (d->meta) meta_select(d->meta, obj);

    switch (o->type) {
    case OBJ_PEN:
        prev = d->pen;
        d->pen = (HPEN)obj;
        return prev;

    case OBJ_BRUSH:
        prev = d->brush;
        d->brush = (HBRUSH)obj;
        return prev;

    case OBJ_FONT:
        prev = d->font;
        d->font = (HFONT)obj;
        return prev;

    case OBJ_BITMAP:
        if (!d->is_memory || d->pr) {
            kprintf("gdi: bitmaps select into memory DCs only\n");
            return 0;
        }
        prev = d->bitmap;
        d->bitmap = (HBITMAP)obj;
        dc_set_surface(d, o->u.bitmap.surf.bits,
                       o->u.bitmap.surf.w, o->u.bitmap.surf.h,
                       o->u.bitmap.surf.pitch);
        return prev;

    default:
        return 0;
    }
}

COLORREF SetTextColor(HDC hdc, COLORREF c)
{
    struct dc *d = dc_get(hdc);
    COLORREF prev;

    if (!d) return 0;
    prev = d->text_color;
    d->text_color = c;
    recd(d, META_SETTEXTCOLOR, c);
    return prev;
}

COLORREF SetBkColor(HDC hdc, COLORREF c)
{
    struct dc *d = dc_get(hdc);
    COLORREF prev;

    if (!d) return 0;
    prev = d->bk_color;
    d->bk_color = c;
    recd(d, META_SETBKCOLOR, c);
    return prev;
}

int GetBkMode(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->bk_mode : 0;
}

int SetBkMode(HDC hdc, int mode)
{
    struct dc *d = dc_get(hdc);
    int prev;

    if (!d) return 0;
    prev = d->bk_mode;
    d->bk_mode = mode;
    rec1(d, META_SETBKMODE, mode);
    return prev;
}

/*
 * Moves the origin the caller draws relative to. BeginPaint sets it to the
 * client area so that an application can draw at 0,0 and mean the top left
 * of its own window, which is what every SDK sample assumes.
 */
DWORD SetViewportOrg(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    DWORD prev;

    if (!d) return 0;
    prev = MAKELONG(d->org.x, d->org.y);
    d->org.x = (int16_t)x;
    d->org.y = (int16_t)y;
    rec2(d, META_SETVIEWPORTORG, y, x);
    return prev;
}

/* ------------------------------------------------------------------ */
/* The mapping modes, milestone 16.18                                  */
/* ------------------------------------------------------------------ */

/*
 * **THERE IS ONE MulDiv AND IT WAS ALREADY HERE**, in win16gdi.c since
 * 16.1, and the mapping uses that one rather than a second. A second
 * would have been the copy that drifts - which is the rule
 * GetSystemMetrics, tmAveCharWidth and wm_raised are all here to
 * follow - and it would have drifted immediately, because the first
 * version written for this milestone answered -1 for a zero divisor
 * where the documentation says -32768.
 */

/*
 * The transform, in the direction everything that draws needs it.
 * `dc_devx` in gdiobj.h takes the MM_TEXT shortcut and calls these only
 * when there is a mapping to apply.
 */
int dc_dev_x(const struct dc *d, int x)
{
    if (d->wnd_ext.x == 0) return x + d->org.x + d->dev.x;
    return W16MulDiv(x - d->wnd_org.x, d->vp_ext.x, d->wnd_ext.x)
         + d->org.x + d->dev.x;
}

int dc_dev_y(const struct dc *d, int y)
{
    if (d->wnd_ext.y == 0) return y + d->org.y + d->dev.y;
    return W16MulDiv(y - d->wnd_org.y, d->vp_ext.y, d->wnd_ext.y)
         + d->org.y + d->dev.y;
}

static int dc_log_x(const struct dc *d, int x)
{
    x -= d->dev.x;
    if (d->map_mode == MM_TEXT) return x - d->org.x + d->wnd_org.x;
    if (d->vp_ext.x == 0) return x - d->org.x;
    return W16MulDiv(x - d->org.x, d->wnd_ext.x, d->vp_ext.x) + d->wnd_org.x;
}

static int dc_log_y(const struct dc *d, int y)
{
    y -= d->dev.y;
    if (d->map_mode == MM_TEXT) return y - d->org.y + d->wnd_org.y;
    if (d->vp_ext.y == 0) return y - d->org.y;
    return W16MulDiv(y - d->org.y, d->wnd_ext.y, d->vp_ext.y) + d->wnd_org.y;
}

/*
 * **THE FIVE FIXED MODES ARE THE DISPLAY'S OWN DPI WRITTEN AS A
 * FRACTION**, and nothing else. A logical unit of 0.01 inch on a 96 DPI
 * display is 96/100 of a pixel, so the viewport extent is 96 and the
 * window extent is 100 - and the same number, 96, is what
 * GetDeviceCaps(LOGPIXELSX) answers, so the two cannot disagree.
 *
 * **AND FOUR OF THE FIVE INVERT Y**, because they describe paper: in
 * MM_LOENGLISH a larger y is further UP the page. That is one sign in
 * one place and it is the thing most likely to be left out, because a
 * program that only ever draws downwards looks correct without it.
 */
#define DPI 96

int SetMapMode(HDC hdc, int mode)
{
    struct dc *d = dc_get(hdc);
    int prev;
    int per_inch = 0;

    if (!d) return 0;
    prev = d->map_mode;

    switch (mode) {
    case MM_TEXT:
        d->wnd_ext.x = d->wnd_ext.y = 1;
        d->vp_ext.x  = d->vp_ext.y  = 1;
        break;

    case MM_LOMETRIC:   per_inch = 254;  break;   /* 0.1 mm   */
    case MM_HIMETRIC:   per_inch = 2540; break;   /* 0.01 mm  */
    case MM_LOENGLISH:  per_inch = 100;  break;   /* 0.01 in  */
    case MM_HIENGLISH:  per_inch = 1000; break;   /* 0.001 in */
    case MM_TWIPS:      per_inch = 1440; break;   /* 1/1440in */

    case MM_ISOTROPIC:
    case MM_ANISOTROPIC:
        /*
         * **THE PROGRAM SETS THE EXTENTS AND THIS MUST NOT TOUCH
         * THEM.** That is the whole difference between these two modes
         * and the five above, and resetting them here would undo a
         * SetWindowExt the caller made first - which is an ordinary
         * order for a program to use.
         */
        break;

    default:
        kprintf("gdi: SetMapMode(%d) is not a mapping mode\n", mode);
        return prev;
    }

    if (per_inch) {
        /* A printer's inch is its own: 300 pixels, not the screen's 96. */
        int dpi = d->pr ? prdc_dpi(d) : DPI;

        d->wnd_ext.x = (int16_t)per_inch;
        d->wnd_ext.y = (int16_t)per_inch;
        d->vp_ext.x  = (int16_t)dpi;
        d->vp_ext.y  = (int16_t)-dpi;       /* y up the page */
    }

    d->map_mode = mode;
    rec1(d, META_SETMAPMODE, mode);
    return prev;
}

int GetMapMode(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->map_mode : 0;
}

/*
 * **THE EXTENT SETTERS ARE IGNORED IN A FIXED MODE, AND SAYING SO IS
 * THE POINT.** Windows refused them silently; a program that sets an
 * extent in MM_TEXT and then draws has made a mistake that produces a
 * picture at the wrong scale and no error, so this names it once.
 *
 * **THE ORIGINS ARE NOT EXTENTS AND ARE NEVER IGNORED.** MM_TEXT fixes
 * the scale at one and says nothing about where the origin is, so
 * SetWindowOrg is how a program scrolls its own coordinate space
 * without leaving the mode - which is exactly the case the first
 * version of the transform below got wrong.
 */
static int fixed_mode(const struct dc *d)
{
    return d->map_mode != MM_ISOTROPIC && d->map_mode != MM_ANISOTROPIC;
}

DWORD SetWindowOrg(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    DWORD prev;

    if (!d) return 0;
    prev = MAKELONG(d->wnd_org.x, d->wnd_org.y);
    d->wnd_org.x = (int16_t)x;
    d->wnd_org.y = (int16_t)y;
    rec2(d, META_SETWINDOWORG, y, x);
    return prev;
}

DWORD SetWindowExt(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    DWORD prev;

    if (!d) return 0;
    prev = MAKELONG(d->wnd_ext.x, d->wnd_ext.y);

    if (fixed_mode(d)) {
        static int told;

        if (!told) {
            told = 1;
            kprintf("gdi: SetWindowExt in mode %d, which sets its own "
                    "extents - ignored, as Windows did\n", d->map_mode);
        }
        return prev;
    }

    if (x == 0 || y == 0) return prev;      /* a zero extent is no scale */
    d->wnd_ext.x = (int16_t)x;
    d->wnd_ext.y = (int16_t)y;
    rec2(d, META_SETWINDOWEXT, y, x);
    return prev;
}

DWORD SetViewportExt(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    DWORD prev;

    if (!d) return 0;
    prev = MAKELONG(d->vp_ext.x, d->vp_ext.y);

    if (fixed_mode(d)) return prev;
    if (x == 0 || y == 0) return prev;

    d->vp_ext.x = (int16_t)x;
    d->vp_ext.y = (int16_t)y;
    rec2(d, META_SETVIEWPORTEXT, y, x);

    /*
     * **MM_ISOTROPIC MEANS THE TWO AXES MUST SCALE EQUALLY**, and this
     * is where Windows made that true rather than at the point of
     * drawing: the SMALLER scale wins, so a circle stays a circle and
     * the picture fits. A program that asked for isotropic and got
     * anisotropic draws ellipses.
     */
    if (d->map_mode == MM_ISOTROPIC) {
        int sx = d->vp_ext.x < 0 ? -d->vp_ext.x : d->vp_ext.x;
        int sy = d->vp_ext.y < 0 ? -d->vp_ext.y : d->vp_ext.y;
        int wx = d->wnd_ext.x < 0 ? -d->wnd_ext.x : d->wnd_ext.x;
        int wy = d->wnd_ext.y < 0 ? -d->wnd_ext.y : d->wnd_ext.y;

        if (wx && wy) {
            /* Compare sx/wx against sy/wy without dividing. */
            if ((long)sx * wy > (long)sy * wx) {
                int n = W16MulDiv(sy, wx, wy);

                d->vp_ext.x = (int16_t)(d->vp_ext.x < 0 ? -n : n);
            } else {
                int n = W16MulDiv(sx, wy, wx);

                d->vp_ext.y = (int16_t)(d->vp_ext.y < 0 ? -n : n);
            }
        }
    }

    return prev;
}

DWORD GetWindowOrg(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? MAKELONG(d->wnd_org.x, d->wnd_org.y) : 0;
}

DWORD GetWindowExt(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? MAKELONG(d->wnd_ext.x, d->wnd_ext.y) : 0;
}

DWORD GetViewportOrg(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? MAKELONG(d->org.x, d->org.y) : 0;
}

DWORD GetViewportExt(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? MAKELONG(d->vp_ext.x, d->vp_ext.y) : 0;
}

/*
 * **THIS IS WHAT A PROGRAM USES LONG BEFORE IT DRAWS.** A word
 * processor converts a page rectangle to pixels to decide how much fits
 * on a screen; a paint program converts a click back to its own units
 * to decide what was hit. Both happen at startup, which is why these
 * have to be right even in a system where a scaled LINE is still drawn
 * one logical unit at a time.
 */
BOOL LPtoDP(HDC hdc, POINT *pts, int n)
{
    struct dc *d = dc_get(hdc);
    int i;

    if (!d || !pts || n < 0) return FALSE;
    for (i = 0; i < n; i++) {
        pts[i].x = (int16_t)(dc_devx(d, pts[i].x) - d->dev.x);
        pts[i].y = (int16_t)(dc_devy(d, pts[i].y) - d->dev.y);
    }
    return TRUE;
}

BOOL DPtoLP(HDC hdc, POINT *pts, int n)
{
    struct dc *d = dc_get(hdc);
    int i;

    if (!d || !pts || n < 0) return FALSE;
    for (i = 0; i < n; i++) {
        pts[i].x = (int16_t)dc_log_x(d, pts[i].x + d->dev.x);
        pts[i].y = (int16_t)dc_log_y(d, pts[i].y + d->dev.y);
    }
    return TRUE;
}

/* Device coordinates, deliberately: the clip rectangle belongs to the
   surface, not to whatever origin the caller is currently drawing from. */
void SetClipRect(HDC hdc, int l, int t, int r, int b)
{
    struct dc *d = dc_get(hdc);

    if (!d) return;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > d->surf.w) r = d->surf.w;
    if (b > d->surf.h) b = d->surf.h;

    d->clip.left   = (int16_t)l;
    d->clip.top    = (int16_t)t;
    d->clip.right  = (int16_t)(r < l ? l : r);
    d->clip.bottom = (int16_t)(b < t ? t : b);
}

/*
 * **`IntersectClipRect` AND `GetClipBox` USED TO BE HERE AND MEANT
 * SOMETHING ELSE**, which is worth recording rather than quietly
 * replacing.
 *
 * They operated on `d->clip` - the DC's own bound, in DEVICE
 * coordinates, which is the window's visible area and belongs to
 * whoever handed the DC out. The API's calls operate on the
 * APPLICATION's clip, in LOGICAL coordinates. Two different fields,
 * two different coordinate spaces, one pair of names.
 *
 * Both have been exposed to 16-bit code since 16.1, so a 1993 program
 * calling GetClipBox was handed a rectangle in SCREEN coordinates it
 * had no way to interpret, and one calling IntersectClipRect narrowed
 * the window's visible area until the next BeginPaint put it back.
 * **Nothing could see either, because no program this kernel had run
 * calls them** - which is the sixth time a comment asserting what a
 * caller would do turned out to be a guess until a caller did it.
 *
 * The honest versions are at the bottom of this file, beside the rest
 * of the clip region. `SetClipRect` keeps its own name and its own
 * meaning, because it never claimed to be an API call.
 */

/*
 * Both of these take LOGICAL coordinates, like everything else callers
 * pass, and dc_plot and dc_peek translate them. The extra clip test here
 * exists only so that a pixel outside the clip reports CLR_INVALID rather
 * than silently doing nothing, and it has to translate too: testing
 * logical coordinates against the device clip rectangle rejected every
 * pixel the moment a viewport origin was set. That went unnoticed from
 * milestone 4 until an icon was drawn inside a BeginPaint DC.
 */
COLORREF SetPixel(HDC hdc, int x, int y, COLORREF c)
{
    struct dc *d = dc_get(hdc);

    if (!d) return (COLORREF)-1;
    if (d->meta) {
        rec4(d, META_SETPIXEL, (int)(uint16_t)c, (int)(uint16_t)(c >> 16),
             y, x);
        return c;
    }
    if (d->pr_vec) { prdc_pixel(d, x, y, c); return c; }
    if (dc_clipped(d, x + d->org.x + d->dev.x, y + d->org.y + d->dev.y)) return (COLORREF)-1;

    dc_plot_copy(d, x, y, dev_from_colorref(c));
    return c;
}

COLORREF GetPixel(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);

    if (!d) return (COLORREF)-1;
    if (dc_clipped(d, x + d->org.x + d->dev.x, y + d->org.y + d->dev.y)) return (COLORREF)-1;

    return colorref_from_dev(dc_peek(d, x, y));
}

/*
 * The binary raster operation and the text alignment, both of which are
 * DC attributes in exactly the way the pen and the brush are: set once,
 * and honoured by everything drawn afterwards until something changes
 * them back. Returning the previous value is what lets a caller do that.
 */
int SetROP2(HDC hdc, int mode)
{
    struct dc *d = dc_get(hdc);
    int prev;

    if (!d) return 0;
    if (mode < R2_BLACK || mode > R2_WHITE) return 0;

    prev = d->rop2 ? d->rop2 : R2_COPYPEN;
    d->rop2 = mode;
    rec1(d, META_SETROP2, mode);
    return prev;
}

int GetROP2(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    return d->rop2 ? d->rop2 : R2_COPYPEN;
}

UINT SetTextAlign(HDC hdc, UINT flags)
{
    struct dc *d = dc_get(hdc);
    UINT prev;

    if (!d) return 0;
    prev = d->text_align;
    d->text_align = flags;
    rec1(d, META_SETTEXTALIGN, (int)flags);
    return prev;
}

UINT GetTextAlign(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->text_align : 0;
}

COLORREF GetBkColor(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->bk_color : 0x80000000ul;   /* CLR_INVALID */
}

COLORREF GetTextColor(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->text_color : 0x80000000ul;
}


/* ---- what a program asks about a DC, milestone 16.15 --------------- */

/*
 * **THE ORIGIN IS WHERE THIS DC's (0,0) IS ON THE SCREEN**, which is
 * what a program needs to turn its own coordinates into somebody else's
 * - and the reason it asks is almost always that it is about to BitBlt
 * between two DCs that do not share an origin.
 */
DWORD GetDCOrg(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    return (DWORD)((uint16_t)d->dev.x | ((uint32_t)(uint16_t)d->dev.y << 16));
}

/*
 * Is this point, or any part of this rectangle, inside what the DC may
 * draw on. With one clip rectangle this is arithmetic; with the y-sorted
 * band list CLAUDE.md keeps deferring it would be a region test, and the
 * callers would not change.
 *
 * Logical coordinates in, as everywhere else, so the viewport origin is
 * added exactly the way dc_plot adds it - which is the trap milestone 4
 * recorded and 9.4 paid for.
 */
BOOL PtVisible(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);

    if (!d) return FALSE;
    return !dc_clipped(d, x + d->org.x + d->dev.x, y + d->org.y + d->dev.y);
}

BOOL RectVisible(HDC hdc, const RECT *r)
{
    struct dc *d = dc_get(hdc);
    int l, t, rr, b;

    if (!d || !r) return FALSE;

    l  = r->left   + d->org.x + d->dev.x;
    t  = r->top    + d->org.y + d->dev.y;
    rr = r->right  + d->org.x + d->dev.x;
    b  = r->bottom + d->org.y + d->dev.y;

    /* Any overlap at all, because the question is whether drawing it
       would put a single pixel on the screen. */
    return !(rr <= d->clip.left || l >= d->clip.right ||
             b <= d->clip.top   || t >= d->clip.bottom);
}

/*
 * **SetBrushOrg MOVES WHERE A PATTERN STARTS**, and it exists because a
 * hatch or a tiled bitmap is aligned to the DC rather than to the shape
 * being filled: scroll a window by three pixels without moving the
 * origin with it and every hatched area shifts under its own outline.
 *
 * In SCREEN coordinates, which is Win16's rule (Win32 moved it to the
 * window). Stored, and honoured where a pattern pixel is chosen - brush_pixel in
 * gdiobj.c, which only began to read it in Office 4.2. The original
 * restricted it to 0-7 on both axes because the brush was an 8x8 tile;
 * here it is taken modulo the tile, which is the same thing said in a
 * way that does not depend on the tile being eight.
 */
DWORD SetBrushOrg(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    DWORD prev;

    if (!d) return 0;
    prev = (DWORD)((uint16_t)d->brush_org.x
                   | ((uint32_t)(uint16_t)d->brush_org.y << 16));
    d->brush_org.x = (int16_t)x;
    d->brush_org.y = (int16_t)y;
    return prev;
}

/* The same two words back. PBRUSH reads it before it scrolls, so that it
   can put the pattern back where it was afterwards. */
DWORD GetBrushOrg(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    return (DWORD)((uint16_t)d->brush_org.x
                   | ((uint32_t)(uint16_t)d->brush_org.y << 16));
}

/*
 * **UnrealizeObject IS A TRUE ANSWER RATHER THAN A STUB**, on exactly
 * the terms LockSegment is in 16.3. It told GDI to forget a brush's
 * realised form so that the NEXT SelectObject would rebuild it against
 * the current brush origin - which mattered because realising a brush
 * meant mapping its colours into the device's palette and caching the
 * result. Nothing here caches anything: a brush is four fields read at
 * the moment it is used, and the origin is read then too. So there is
 * nothing to forget, and a program cannot tell the difference.
 *
 * For a PALETTE it meant something else again - reset the palette so the
 * next RealizePalette maps it from scratch - and there are no palettes
 * here, which is why that case is refused by name rather than silently
 * agreed to.
 */
BOOL UnrealizeObject(HGDIOBJ obj)
{
    struct gdi_obj *o = obj_get(obj, 0);

    if (!o) return FALSE;
    if (o->type == OBJ_BRUSH) return TRUE;

    kprintf("gdi: UnrealizeObject on something that is not a brush, "
            "and there are no palettes here\n");
    return FALSE;
}

/*
 * **SaveDC AND RestoreDC ARE A STACK, AND THE RETURN VALUE IS THE
 * DEPTH.** That is not decoration: RestoreDC takes a level rather than
 * simply popping, so a program can push four states and unwind to the
 * second in one call - and a NEGATIVE level counts back from the top,
 * which is how every program of the era actually used it, with -1
 * meaning "the one I just saved".
 */
/*
 * **SetStretchBltMode IS REMEMBERED AND CANNOT BE HONOURED, AND SAYING
 * SO ONCE IS BETTER THAN PRETENDING.** The three modes differ in what a
 * shrink does with the rows it has to drop - AND them together, OR them
 * together, or keep one and delete the rest - and `blt.c` samples
 * nearest neighbour, which IS STRETCH_DELETESCANS. So that is what
 * happens whatever is asked for.
 *
 * It is still stored, because a program sets it, reads it back and
 * expects its own value; and because a metafile records it, which is
 * how PRINTMAN's own page carries `SETSTRETCHBLTMODE 3`.
 *
 * Wanted by five of the twenty-four, which is as many as anything else
 * missing after 16.23.
 */
int SetStretchBltMode(HDC hdc, int mode)
{
    struct dc *d = dc_get(hdc);
    static int told;
    int prev;

    if (!d) return 0;
    if (mode < BLACKONWHITE || mode > COLORONCOLOR) return 0;

    if (mode != STRETCH_DELETESCANS && !told) {
        told = 1;
        kprintf("gdi: stretch mode %d asked for, the blitter samples "
                "nearest neighbour\n", mode);
    }

    prev = d->stretch;
    d->stretch = mode;
    rec1(d, META_SETSTRETCHBLTMODE, mode);
    return prev;
}

int GetStretchBltMode(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->stretch : 0;
}

int SaveDC(HDC hdc)
{
    struct dc *d = dc_get(hdc);
    struct dc_state *st;

    if (!d) return 0;
    if (d->nsaved >= DC_SAVED) {
        kprintf("gdi: SaveDC is %d deep already\n", DC_SAVED);
        return 0;
    }

    st = &d->saved[d->nsaved++];
    st->pen        = d->pen;
    st->brush      = d->brush;
    st->font       = d->font;
    st->clip       = d->clip;
    st->pos        = d->pos;
    st->org        = d->org;
    st->brush_org  = d->brush_org;
    st->text_color = d->text_color;
    st->bk_color   = d->bk_color;
    st->bk_mode    = d->bk_mode;
    st->map_mode   = d->map_mode;
    st->wnd_org    = d->wnd_org;
    st->wnd_ext    = d->wnd_ext;
    st->vp_ext     = d->vp_ext;
    st->rop2       = d->rop2;
    st->text_align = d->text_align;
    st->poly_fill  = d->poly_fill;
    st->break_extra = d->break_extra;
    st->break_count = d->break_count;

    rgn_init(&st->cliprgn);
    st->has_cliprgn = 0;
    if (d->has_cliprgn && rgn_copy(&st->cliprgn, &d->cliprgn))
        st->has_cliprgn = 1;

    st->stretch = d->stretch;
    st->palette = d->palette;
    rec0(d, META_SAVEDC);
    return d->nsaved;
}

BOOL RestoreDC(HDC hdc, int level)
{
    struct dc *d = dc_get(hdc);
    const struct dc_state *st;

    if (!d || !d->nsaved) return FALSE;

    if (level < 0) level = d->nsaved + level + 1;
    if (level < 1 || level > d->nsaved) return FALSE;

    /* Everything above the level asked for is discarded, which is what
       makes this an unwind rather than a peek. */
    st = &d->saved[level - 1];
    d->pen        = st->pen;
    d->brush      = st->brush;
    d->font       = st->font;
    d->clip       = st->clip;
    d->pos        = st->pos;
    d->org        = st->org;
    d->brush_org  = st->brush_org;
    d->text_color = st->text_color;
    d->bk_color   = st->bk_color;
    d->bk_mode    = st->bk_mode;
    d->map_mode   = st->map_mode;
    d->wnd_org    = st->wnd_org;
    d->wnd_ext    = st->wnd_ext;
    d->vp_ext     = st->vp_ext;
    d->rop2       = st->rop2;
    d->text_align = st->text_align;
    d->poly_fill  = st->poly_fill;
    d->break_extra = st->break_extra;
    d->break_count = st->break_count;
    d->stretch    = st->stretch;
    d->palette    = st->palette;
    rec1(d, META_RESTOREDC, level - d->nsaved - 1);

    /* The clip comes back, and the levels above it are discarded - which
       means their copies are freed rather than leaked, because an unwind
       that leaks is an unwind nobody can repeat. */
    if (d->has_cliprgn) rgn_free(&d->cliprgn);
    d->has_cliprgn = 0;
    if (st->has_cliprgn) {
        rgn_init(&d->cliprgn);
        if (rgn_copy(&d->cliprgn, &st->cliprgn)) d->has_cliprgn = 1;
    }
    {
        int i;
        for (i = level - 1; i < d->nsaved; i++)
            if (d->saved[i].has_cliprgn) {
                rgn_free(&d->saved[i].cliprgn);
                d->saved[i].has_cliprgn = 0;
            }
    }

    d->nsaved = level - 1;
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* The application's own clip                                          */
/* ------------------------------------------------------------------ */

/*
 * **THE CLIP REGION IS HELD IN SURFACE COORDINATES AND ARRIVES IN THE
 * PROGRAM'S DEVICE ONES**, which the SDK specifies and which are not its
 * logical ones: in Windows a DC's device space was the WINDOW's, device
 * (0,0) the client corner, whatever the viewport origin or mapping mode.
 * **Here there is one surface and its coordinates are the SCREEN's**,
 * which a program has no way of knowing, so the region is moved by the
 * client corner - `dev` - and by nothing else.
 *
 * It was mapped through the whole logical transform until Office 4.2,
 * which was right only while the client corner was folded into the
 * viewport origin - see `dev` in gdiobj.h. Once the two were separate
 * that mapping added the program's own viewport origin as well.
 *
 * That is decision 10 in miniature: the same API, the same behaviour a
 * program sees, and a different thing underneath because the surface
 * underneath is different.
 */
static int clip_to_device(struct dc *d, const struct region *src,
                          struct region *dst)
{
    struct region one;
    int i, ok = 1;

    rgn_init(&one);
    rgn_set_rect(dst, 0, 0, 0, 0);

    for (i = 0; i < src->count && ok; i++) {
        const RECT *q = &src->rects[i];

        /*
         * **DEVICE UNITS, SO ONLY THE CLIENT CORNER IS ADDED** - not the
         * viewport origin, the window origin or the mapping mode, which
         * is what "device coordinates" means and what separates a clip
         * region from every other coordinate a DC is handed. This mapped
         * it through the whole logical transform until Office 4.2:
         * PowerPoint 4 selects its "client minus update region" while its
         * viewport origin sits in the middle of the slide, so the clip
         * landed shifted by that much and half of every selection frame
         * and placeholder was drawn and the other half was not.
         */
        int x0 = q->left + d->dev.x,  x1 = q->right + d->dev.x;
        int y0 = q->top + d->dev.y,   y1 = q->bottom + d->dev.y;

        if (!rgn_set_rect(&one, x0, y0, x1, y1)) { ok = 0; break; }
        if (rgn_combine(dst, dst, &one, RGN_OR) == RGN_ERROR) ok = 0;
    }

    rgn_free(&one);
    return ok;
}

static int clip_result(struct dc *d)
{
    if (!d->has_cliprgn) return SIMPLEREGION;
    return rgn_kind(&d->cliprgn);
}

int SelectClipRgn(HDC hdc, HRGN h)
{
    struct dc *d = dc_get(hdc);
    struct region *src;

    if (!d) return RGN_ERROR;

    /*
     * **A NULL REGION TAKES THE CLIP AWAY**, which is how every program
     * puts one back - the pair is SelectClipRgn(hdc, hrgn) to narrow and
     * SelectClipRgn(hdc, NULL) to widen, and a version that treated null
     * as an error would leave the DC narrowed for ever.
     */
    if (!h) {
        if (d->has_cliprgn) rgn_free(&d->cliprgn);
        d->has_cliprgn = 0;
        return NULLREGION;
    }

    src = gdi_region_of(h);
    if (!src) return RGN_ERROR;

    if (!d->has_cliprgn) rgn_init(&d->cliprgn);
    if (!clip_to_device(d, src, &d->cliprgn)) {
        rgn_free(&d->cliprgn);
        d->has_cliprgn = 0;
        return RGN_ERROR;
    }
    d->has_cliprgn = 1;
    return rgn_kind(&d->cliprgn);
}

/* The DC's own bound as a region, which is what the rectangle calls
   start from when no clip has been set yet. */
static int clip_ensure(struct dc *d)
{
    if (d->has_cliprgn) return 1;

    rgn_init(&d->cliprgn);
    if (!rgn_set_rect(&d->cliprgn, d->clip.left, d->clip.top,
                      d->clip.right, d->clip.bottom)) return 0;
    d->has_cliprgn = 1;
    return 1;
}

static int clip_rect_op(HDC hdc, int l, int t, int r, int b, int op)
{
    struct dc *d = dc_get(hdc);
    struct region one;
    int rc;
    int x0, y0, x1, y1;

    if (!d) return RGN_ERROR;
    if (!clip_ensure(d)) return RGN_ERROR;

    x0 = dc_devx(d, l); x1 = dc_devx(d, r);
    y0 = dc_devy(d, t); y1 = dc_devy(d, b);

    rgn_init(&one);
    if (!rgn_set_rect(&one, x0, y0, x1, y1)) { rgn_free(&one); return RGN_ERROR; }
    rc = rgn_combine(&d->cliprgn, &d->cliprgn, &one, op);
    rgn_free(&one);

    return rc == RGN_ERROR ? RGN_ERROR : clip_result(d);
}

int ExcludeClipRect(HDC hdc, int l, int t, int r, int b)
{
    struct dc *d = dc_get(hdc);

    if (d && d->meta) {
        rec4(d, META_EXCLUDECLIPRECT, b, r, t, l);
        return SIMPLEREGION;
    }
    return clip_rect_op(hdc, l, t, r, b, RGN_DIFF);
}

int IntersectClipRect(HDC hdc, int l, int t, int r, int b)
{
    struct dc *d = dc_get(hdc);

    if (d && d->meta) {
        rec4(d, META_INTERSECTCLIPRECT, b, r, t, l);
        return SIMPLEREGION;
    }
    return clip_rect_op(hdc, l, t, r, b, RGN_AND);
}

int OffsetClipRgn(HDC hdc, int dx, int dy)
{
    struct dc *d = dc_get(hdc);

    if (!d) return RGN_ERROR;
    if (d->meta) {
        rec2(d, META_OFFSETCLIPRGN, dy, dx);
        return SIMPLEREGION;
    }
    if (!d->has_cliprgn) return SIMPLEREGION;    /* nothing to move */

    /* A DIFFERENCE rather than a point, so only the scale applies and
       not the origin - the same distinction MoveTo's delta has. */
    rgn_offset(&d->cliprgn,
               dc_devx(d, dx) - dc_devx(d, 0),
               dc_devy(d, dy) - dc_devy(d, 0));
    return rgn_kind(&d->cliprgn);
}

/*
 * **GetClipBox ANSWERS IN LOGICAL COORDINATES**, because that is what
 * the caller draws in - a program asks for it to decide what is worth
 * painting, and comparing it against screen coordinates it never chose
 * would give an answer that is off by wherever the window is.
 */
int GetClipBox(HDC hdc, RECT *out)
{
    struct dc *d = dc_get(hdc);
    RECT box;

    if (!d || !out) return RGN_ERROR;

    box = d->clip;
    if (d->has_cliprgn) {
        const RECT *b = &d->cliprgn.box;

        if (b->left   > box.left)   box.left   = b->left;
        if (b->top    > box.top)    box.top    = b->top;
        if (b->right  < box.right)  box.right  = b->right;
        if (b->bottom < box.bottom) box.bottom = b->bottom;
    }

    if (box.right <= box.left || box.bottom <= box.top) {
        out->left = out->top = out->right = out->bottom = 0;
        return NULLREGION;
    }

    out->left   = (int16_t)dc_log_x(d, box.left);
    out->top    = (int16_t)dc_log_y(d, box.top);
    out->right  = (int16_t)dc_log_x(d, box.right);
    out->bottom = (int16_t)dc_log_y(d, box.bottom);
    return clip_result(d);
}

/*
 * **A FILL IS BOUNDED BY WHAT IT CAN REACH, NOT BY WHAT IT WAS ASKED.**
 * `Rectangle(hdc, -12285, -12285, 12285, 12285)` is an ordinary way to
 * say "paint all of it", and PowerPoint 4 does it on a 13 by 13 memory
 * bitmap while it builds its check marks: walked a logical pixel at a
 * time that is six hundred million rejected plots. This narrows a
 * half-open logical range to the clip box in logical units, a unit wider
 * on every side so a scaling mapping's rounding cannot cut a pixel off -
 * dc_plot still clips each one exactly. An inverted axis is why the box
 * is taken as a min and a max rather than as left and right.
 *
 * Returns 0 when nothing of the range can land.
 */
int dc_log_bounds(const struct dc *d, int *l, int *t, int *r, int *b)
{
    RECT box = d->clip;
    int x0, x1, y0, y1;

    if (d->has_cliprgn) {
        const RECT *c = &d->cliprgn.box;
        if (c->left   > box.left)   box.left   = c->left;
        if (c->top    > box.top)    box.top    = c->top;
        if (c->right  < box.right)  box.right  = c->right;
        if (c->bottom < box.bottom) box.bottom = c->bottom;
    }
    if (box.right <= box.left || box.bottom <= box.top) return 0;

    x0 = dc_log_x(d, box.left);  x1 = dc_log_x(d, box.right);
    y0 = dc_log_y(d, box.top);   y1 = dc_log_y(d, box.bottom);
    if (x0 > x1) { int s = x0; x0 = x1; x1 = s; }
    if (y0 > y1) { int s = y0; y0 = y1; y1 = s; }
    x0--; y0--; x1++; y1++;

    if (*l < x0) *l = x0;
    if (*t < y0) *t = y0;
    if (*r > x1) *r = x1;
    if (*b > y1) *b = y1;
    return *r > *l && *b > *t;
}

/*
 * The current position, in LOGICAL coordinates, packed the way every
 * Win16 call that answers with a point packs one: y in the high word.
 */
DWORD GetCurrentPosition(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    return ((DWORD)(WORD)(int16_t)d->pos.y << 16)
         | (DWORD)(WORD)(int16_t)d->pos.x;
}

/*
 * **A HIDDEN WINDOW DRAWS NOTHING, THROUGH ANY DOOR**, which is
 * win_on_screen's whole promise and which nothing else at boot can
 * see: the one apitest pass that drew on its own never-shown dialog now
 * draws into a bitmap, so without this the clip could be removed again
 * and every check would still pass. The doors are GetDC, GetWindowDC
 * and the frame painter, which draws through GetDC(0) and so cannot be
 * asked about by drawing through a window's own DC.
 *
 * The screen under the window is summed before and after, because
 * "SetPixel said CLR_INVALID" and "nothing reached the screen" are two
 * claims and only the second is the bug 17.9 had. And the last bit is
 * the control: once shown, the same window draws through both its own
 * DC and the frame painter, so a version that clipped every window
 * away scores the first five and not that.
 */
static DWORD screen_sum(HDC s)
{
    DWORD sum = 0;
    int x, y;

    for (y = 10; y < 50; y++)
        for (x = 10; x < 50; x++)
            sum = (sum << 1 | sum >> 31) ^ GetPixel(s, x, y);
    return sum;
}

void dc_hidden_selftest(void)
{
    int bits = 0;
    HWND p, c;
    HDC s, h;
    DWORD before;
    COLORREF ink;

    p = CreateWindow("STATIC", "", WS_POPUP | WS_BORDER | WS_VSCROLL,
                     10, 10, 40, 40, 0, 0, 0, NULL);
    c = p ? CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE, 0, 0, 20, 20,
                         p, 0, 0, NULL) : 0;
    s = GetDC(0);
    if (!p || !c || !s) {
        kprintf("dc: HIDDEN SELFTEST WRONG, no window\n");
        if (s) ReleaseDC(0, s);
        if (p) DestroyWindow(p);
        return;
    }

    before = screen_sum(s);
    ink = GetPixel(s, 12, 12) ^ 0x00FFFFFFul;

    /* 1. The hidden window's own DC refuses. */
    h = GetDC(p);
    if (h) {
        if (SetPixel(h, 1, 1, ink) == (COLORREF)-1) bits |= 1;
        ReleaseDC(p, h);
    }

    /* 2. A VISIBLE child of a hidden parent is no more on the screen. */
    h = GetDC(c);
    if (h) {
        if (SetPixel(h, 1, 1, ink) == (COLORREF)-1) bits |= 2;
        ReleaseDC(c, h);
    }

    /* 3. And the frame's door, which GetWindowDC opens separately. */
    h = GetWindowDC(p);
    if (h) {
        if (SetPixel(h, 1, 1, ink) == (COLORREF)-1) bits |= 4;
        ReleaseDC(p, h);
    }

    /* 4. The frame painter, which is the door 17.9 found second: it
          draws through GetDC(0), so only the screen can say. */
    wm_paint_nonclient(p);
    wm_paint_nonclient(c);
    if (screen_sum(s) == before) bits |= 8;

    /* 5-6. The controls: shown, it draws, through both - the frame
            first, because the ink below would change the sum on its
            own and the frame's bit would then prove nothing. */
    ShowWindow(p, SW_SHOWNA);
    wm_paint_nonclient(p);
    if (screen_sum(s) != before) bits |= 32;
    h = GetDC(p);
    if (h) {
        if (SetPixel(h, 1, 1, ink) != (COLORREF)-1
            && GetPixel(h, 1, 1) == ink) bits |= 16;
        ReleaseDC(p, h);
    }
    ReleaseDC(0, s);

    DestroyWindow(p);

    kprintf("dc: hidden selftest %s, %d of 63\n",
            bits == 63 ? "OK" : "WRONG", bits);
}

/*
 * **A WINDOW'S DRAWING KEEPS OUT OF THE WINDOWS IN FRONT OF IT**, which
 * one clip rectangle could not do and Photoshop 3 showed: it drew its
 * picture through GetDC over a plug-in's dialog. Two windows overlapping,
 * the screen read back through the screen's own DC: the lower one's ink
 * lands where nothing covers it and not where the upper one does, the
 * upper one draws all over its own, and a child is drawn over by its
 * parent as a 3.1 DC did. Four bits - and two more for what followed
 * from it, December 2026: the screen DC the frame painter draws a
 * window's frame through keeps out of the same windows, and so a repaint
 * of the lower window marks its child and not the window in front.
 */
void dc_above_selftest(void)
{
    HWND lo, hi, kid;
    HDC d, s;
    int score = 0;
    COLORREF red = RGB(255, 0, 0), blue = RGB(0, 0, 255);

    lo = CreateWindow("STATIC", "", WS_POPUP | WS_VISIBLE, 20, 300, 100, 100, 0, 0, 0, 0);
    hi = CreateWindow("STATIC", "", WS_POPUP | WS_VISIBLE, 70, 350, 100, 100, 0, 0, 0, 0);
    kid = lo ? CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE, 0, 0, 20, 20,
                            lo, 0, 0, 0) : 0;
    if (!lo || !hi || !kid) {
        kprintf("gdi: ABOVE SELFTEST WRONG, no windows\n");
        if (lo) DestroyWindow(lo);
        if (hi) DestroyWindow(hi);
        return;
    }
    BringWindowToTop(hi);

    d = GetDC(lo);
    s = GetDC(0);
    if (d && s) {
        SetPixel(d, 10, 10, red);           /* screen 30,310 - uncovered */
        SetPixel(d, 60, 60, red);           /* screen 80,360 - under hi  */
        SetPixel(d, 5, 5, red);             /* over its own child        */
        if (GetPixel(s, 30, 310) == red) score |= 1 << 0;
        if (GetPixel(s, 80, 360) != red) score |= 1 << 1;
        if (GetPixel(s, 25, 305) == red) score |= 1 << 3;
    }
    if (d) ReleaseDC(lo, d);
    d = GetDC(hi);
    if (d && s) {
        SetPixel(d, 10, 10, blue);          /* screen 80,360 */
        if (GetPixel(s, 80, 360) == blue) score |= 1 << 2;
    }
    if (d) ReleaseDC(hi, d);
    if (s) ReleaseDC(0, s);
    s = GetDC(0);
    if (s) {
        dc_exclude_above(s, lo);
        SetPixel(s, 32, 312, blue);         /* lo's, uncovered */
        SetPixel(s, 82, 362, red);          /* under hi        */
        ReleaseDC(0, s);
    }
    s = GetDC(0);
    if (s && GetPixel(s, 32, 312) == blue && GetPixel(s, 82, 362) != red)
        score |= 1 << 4;
    if (s) ReleaseDC(0, s);
    ValidateRect(lo, NULL);
    ValidateRect(hi, NULL);
    ValidateRect(kid, NULL);
    InvalidateRect(lo, NULL, TRUE);
    {
        RECT u;

        if (!GetUpdateRect(hi, &u, FALSE) && GetUpdateRect(kid, &u, FALSE))
            score |= 1 << 5;
    }
    DestroyWindow(hi);
    DestroyWindow(lo);

    /* 6 and 7: a DC taken from GetDC while its window was hidden, and
       held, draws once the window is shown - and where the window has
       moved to. Andromeda's 3-D filter draws its whole dialog so. */
    {
        HWND late = CreateWindow("STATIC", "", WS_POPUP, 200, 300, 50, 50,
                                 0, 0, 0, 0);
        HDC held = late ? GetDC(late) : 0;

        if (late && held) {
            ShowWindow(late, SW_SHOWNA);
            SetPixel(held, 5, 5, red);
            s = GetDC(0);
            if (s && GetPixel(s, 205, 305) == red) score |= 1 << 6;
            if (s) ReleaseDC(0, s);
            MoveWindow(late, 220, 300, 50, 50, FALSE);
            SetPixel(held, 6, 6, blue);
            s = GetDC(0);
            if (s && GetPixel(s, 226, 306) == blue) score |= 1 << 7;
            if (s) ReleaseDC(0, s);
        }
        if (held) ReleaseDC(late, held);
        if (late) DestroyWindow(late);
    }

    if (score == 255)
        kprintf("gdi: above selftest OK, %d of 255\n", score);
    else
        kprintf("gdi: ABOVE SELFTEST WRONG, %d of 255\n", score);
}
