/*
 * shape.c - lines, rectangles, frames and text.
 *
 * Everything here goes through dc_plot, which clips to the DC's rectangle.
 * That is a pixel at a time and it is slow, and it stays that way until
 * there is a reason for it not to be: the band list that would make a span
 * blitter worth writing does not exist yet, and a fast blitter written
 * against the wrong clipping model would only be written twice.
 */

#include "gdiobj.h"
#include "prdc.h"
#include "tfont.h"
#include "metafile.h"
#include "font.h"
#include "user.h"
#include "kalloc.h"
#include "serial.h"

/*
 * Pen dash patterns, as a period and a bitmask consulted per pixel along
 * the line. Real GDI tracks the pattern across a polyline rather than
 * restarting it at every segment; ours restarts, which shows only on
 * dotted polygons and is noted rather than fixed.
 */
static int pen_ink(int style, int step)
{
    switch (style) {
    case PS_NULL:         return 0;
    case PS_DASH:         return (step % 8) < 5;
    case PS_DOT:          return (step % 2) == 0;
    case PS_DASHDOT:      return (step % 10) < 5 || (step % 10) == 7;
    case PS_DASHDOTDOT:   return (step % 12) < 5 || (step % 12) == 7
                                 || (step % 12) == 9;
    default:              return 1;                 /* PS_SOLID */
    }
}

static void plot_pen(struct dc *d, const struct gdi_obj *pen, int x, int y)
{
    uint32_t dev = dev_from_colorref(pen->u.pen.color);
    int wdt = pen->u.pen.width;

    if (wdt <= 1) {
        dc_plot(d, x, y, dev);
        return;
    }

    /* A wide pen is a square brush centred on the point, which is what the
       original did and why wide lines have blunt ends. */
    {
        int half = wdt / 2, dx, dy;
        for (dy = -half; dy <= half - (wdt + 1) % 2; dy++)
            for (dx = -half; dx <= half - (wdt + 1) % 2; dx++)
                dc_plot(d, x + dx, y + dy, dev);
    }
}

static void line(struct dc *d, const struct gdi_obj *pen,
                 int x0, int y0, int x1, int y1)
{
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx < 0 ? -1 : 1;
    int sy = dy < 0 ? -1 : 1;
    int err, step = 0;

    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    err = dx - dy;

    for (;;) {
        if (pen_ink(pen->u.pen.style, step)) plot_pen(d, pen, x0, y0);
        step++;

        /*
         * LineTo does not draw its end point: the position moves there so
         * the next LineTo starts from it, which is what makes a chain of
         * them join without doubling a pixel.
         */
        if (x0 == x1 && y0 == y1) break;
        {
            int e2 = err * 2;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 <  dx) { err += dx; y0 += sy; }
        }
    }
}

DWORD MoveTo(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    DWORD prev;

    if (!d) return 0;
    prev = ((DWORD)(uint16_t)d->pos.y << 16) | (uint16_t)d->pos.x;
    d->pos.x = (int16_t)x;
    d->pos.y = (int16_t)y;
    rec2(d, META_MOVETO, y, x);
    return prev;
}

int LineTo(HDC hdc, int x, int y)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *pen;

    if (!d) return 0;

    if (d->meta) {
        rec2(d, META_LINETO, y, x);
        d->pos.x = (int16_t)x;
        d->pos.y = (int16_t)y;
        return 1;
    }

    if (d->pr_vec) {
        prdc_line(d, d->pos.x, d->pos.y, x, y);
        d->pos.x = (int16_t)x;
        d->pos.y = (int16_t)y;
        return 1;
    }

    pen = obj_get(d->pen, OBJ_PEN);
    if (!pen) return 0;

    if (pen->u.pen.style != PS_NULL)
        line(d, pen, d->pos.x, d->pos.y, x, y);

    d->pos.x = (int16_t)x;
    d->pos.y = (int16_t)y;
    return 1;
}

int Rectangle(HDC hdc, int l, int t, int r, int b)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *pen, *brush;
    int x, y;

    if (!d) return 0;
    if (d->meta) { rec4(d, META_RECTANGLE, b, r, t, l); return 1; }
    if (r <= l || b <= t) return 1;
    if (d->pr_vec) { prdc_rect(d, l, t, r, b); return 1; }

    pen   = obj_get(d->pen, OBJ_PEN);
    brush = obj_get(d->brush, OBJ_BRUSH);
    if (!pen) return 0;

    /* Interior first, then the border on top: the border belongs to the
       rectangle, and right and bottom are exclusive. The interior is
       narrowed to what the clip can reach - see dc_log_bounds. */
    /*
     * **WITH A NULL PEN THE FILL TAKES THE TOP AND LEFT BORDER'S PLACE**:
     * the documented rule is a rectangle one pixel smaller in width and
     * height, which is [l, r-1) by [t, b-1) - not the interior a border
     * would have left. PowerPoint clears its off-screen text bitmap with
     * exactly that call, and the row and column a border-sized inset
     * left alone kept the old placeholder outline, which then came back
     * to the screen as a dotted line inside every title being typed.
     */
    {
        int np = pen->u.pen.style == PS_NULL;
        int il = np ? l : l + 1, it = np ? t : t + 1;
        int ir = r - 1, ib = b - 1;

        if (dc_log_bounds(d, &il, &it, &ir, &ib))
            for (y = it; y < ib; y++)
                for (x = il; x < ir; x++) {
                    int32_t pat = brush_pixel(d, brush, x, y);
                    if (pat >= 0) dc_plot(d, x, y, (uint32_t)pat);
                }
    }

    if (pen->u.pen.style != PS_NULL) {
        line(d, pen, l,     t,     r - 1, t);
        line(d, pen, r - 1, t,     r - 1, b - 1);
        line(d, pen, r - 1, b - 1, l,     b - 1);
        line(d, pen, l,     b - 1, l,     t);
    }
    return 1;
}

int FillRect(HDC hdc, const RECT *rc, HBRUSH hbr)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *brush;
    int x, y;

    if (!d || !rc) return 0;
    brush = obj_get(hbr, OBJ_BRUSH);
    if (!brush) return 0;
    if (d->pr_vec) { prdc_fill_rect(d, rc, hbr); return 1; }

    {
        int l = rc->left, t = rc->top, r = rc->right, b = rc->bottom;

        if (dc_log_bounds(d, &l, &t, &r, &b))
            for (y = t; y < b; y++)
                for (x = l; x < r; x++) {
                    int32_t pat = brush_pixel(d, brush, x, y);
                    if (pat >= 0) dc_plot_copy(d, x, y, (uint32_t)pat);
                }
    }
    return 1;
}

/*
 * **INVERTING IS HOW 3.x SHOWED A SELECTION**, and it is why nobody ever
 * had to decide what colour one is - the same reasoning the caret rests
 * on. It is also why this is one PatBlt and not a fill: DSTINVERT reads
 * what is there, and drawing it twice puts the screen back exactly.
 */
int InvertRect(HDC hdc, const RECT *rc)
{
    if (!rc) return 0;
    return PatBlt(hdc, rc->left, rc->top,
                  rc->right - rc->left, rc->bottom - rc->top, DSTINVERT);
}

/*
 * The dotted rectangle that says where the keyboard is. Drawn by
 * INVERTING, for the reason above and for one more: a program draws it
 * to show the focus and draws it AGAIN to take it away, and that only
 * works if the second one undoes the first exactly. So it must not
 * consult the pen or the brush, and it must alternate on an absolute
 * grid rather than from the rectangle's own corner - two focus
 * rectangles that share an edge have to agree about which pixels on it
 * are inked, or the overlap survives the erase.
 */
int DrawFocusRect(HDC hdc, const RECT *rc)
{
    struct dc *d = dc_get(hdc);
    int x, y;

    if (!d || !rc) return 0;
    if (rc->right <= rc->left || rc->bottom <= rc->top) return 0;

    for (x = rc->left; x < rc->right; x++) {
        if (((x + rc->top) & 1) == 0)
            dc_plot_copy(d, x, rc->top, dc_peek(d, x, rc->top) ^ 0xFFFFFFu);
        if (((x + rc->bottom - 1) & 1) == 0)
            dc_plot_copy(d, x, rc->bottom - 1,
                    dc_peek(d, x, rc->bottom - 1) ^ 0xFFFFFFu);
    }
    for (y = rc->top + 1; y < rc->bottom - 1; y++) {
        if (((rc->left + y) & 1) == 0)
            dc_plot_copy(d, rc->left, y, dc_peek(d, rc->left, y) ^ 0xFFFFFFu);
        if (((rc->right - 1 + y) & 1) == 0)
            dc_plot_copy(d, rc->right - 1, y,
                    dc_peek(d, rc->right - 1, y) ^ 0xFFFFFFu);
    }
    return 1;
}

int FrameRect(HDC hdc, const RECT *rc, HBRUSH hbr)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *brush;
    int x, y;

    if (!d || !rc) return 0;
    if (rc->right <= rc->left || rc->bottom <= rc->top) return 1;
    brush = obj_get(hbr, OBJ_BRUSH);
    if (!brush) return 0;
    if (d->pr_vec) { prdc_frame_rect(d, rc, hbr); return 1; }

    for (x = rc->left; x < rc->right; x++) {
        int32_t p = brush_pixel(d, brush, x, rc->top);
        if (p >= 0) dc_plot_copy(d, x, rc->top, (uint32_t)p);
        p = brush_pixel(d, brush, x, rc->bottom - 1);
        if (p >= 0) dc_plot_copy(d, x, rc->bottom - 1, (uint32_t)p);
    }
    for (y = rc->top; y < rc->bottom; y++) {
        int32_t p = brush_pixel(d, brush, rc->left, y);
        if (p >= 0) dc_plot_copy(d, rc->left, y, (uint32_t)p);
        p = brush_pixel(d, brush, rc->right - 1, y);
        if (p >= 0) dc_plot_copy(d, rc->right - 1, y, (uint32_t)p);
    }
    return 1;
}

/* ------------------------------------------------------------------ */

static int dc_font_bold(const struct dc *d)
{
    struct gdi_obj *f = obj_get(d->font, OBJ_FONT);
    return f ? f->u.font.bold : 0;
}

/* ------------------------------------------------------------------ */
/* Fonts a program asked for - see tfont.h                             */
/* ------------------------------------------------------------------ */

/*
 * **A FONT'S SIZE IS IN THE DC'S LOGICAL UNITS**, so it becomes pixels
 * here rather than when the object was made: the same HFONT selected
 * into an MM_TEXT DC and an MM_TWIPS one is two sizes. Everything this
 * kernel draws itself is MM_TEXT, where all of the conversions below are
 * the identity and cost one comparison.
 */
static int log_to_dev_y(const struct dc *d, int v)
{
    int64_t n;

    if (d->map_mode == MM_TEXT || !d->wnd_ext.y) return v;
    n = (int64_t)v * (d->vp_ext.y < 0 ? -d->vp_ext.y : d->vp_ext.y);
    return (int)(n / (d->wnd_ext.y < 0 ? -d->wnd_ext.y : d->wnd_ext.y));
}

static int log_to_dev_x(const struct dc *d, int v)
{
    int64_t n;

    if (d->map_mode == MM_TEXT || !d->wnd_ext.x) return v;
    n = (int64_t)v * (d->vp_ext.x < 0 ? -d->vp_ext.x : d->vp_ext.x);
    return (int)(n / (d->wnd_ext.x < 0 ? -d->wnd_ext.x : d->wnd_ext.x));
}

static int dev_to_log(const struct dc *d, int v, int axis_x)
{
    int64_t n;
    int vp = axis_x ? d->vp_ext.x : d->vp_ext.y;
    int wn = axis_x ? d->wnd_ext.x : d->wnd_ext.y;

    if (d->map_mode == MM_TEXT || !vp) return v;
    if (vp < 0) vp = -vp;
    if (wn < 0) wn = -wn;
    n = (int64_t)v * wn;
    return (int)((n + vp / 2) / vp);
}

void dc_font(const struct dc *d, struct tfont *out)
{
    struct gdi_obj *f = obj_get(d->font, OBJ_FONT);
    struct tfont_map m;

    int h;

    m.family = f ? f->u.font.family : TF_SYSTEM;
    m.style  = f ? f->u.font.style  : 0;
    h = f ? log_to_dev_y(d, f->u.font.lf.lfHeight) : 0;

    /*
     * **A PRINTER HAS NO SYSTEM FONT.** The 8x13 bitmap is the screen's,
     * and at 300 dpi it would print a millimetre high - so on a printer
     * DC the raster faces a program asks for become Liberation, Mono for
     * a fixed pitch and Sans for the rest, as a 3.1 printer driver's
     * device fonts stood in for them. A height of nought is the
     * printer's ten points rather than the screen's sixteen pixels -
     * and so is a STOCK font's, whose height is the screen's: Notepad
     * prints in the font a fresh printer DC holds, and that height in
     * printer pixels is three points.
     */
    if (d->pr) {
        if (!f || f->stock) {
            /*
             * A fresh printer DC's font is the DEVICE's default, which on
             * the era's drivers was Courier - and Notepad depends on it
             * being fixed pitch: it centres its header by padding with
             * spaces to a character count. Mono is Courier's stand-in.
             * Chosen rather than measured; recorded as such.
             */
            m.family = TF_MONO;
        } else if (m.family == TF_SYSTEM) {
            /* FIXED_PITCH is 1 in lfPitchAndFamily's low two bits */
            m.family = (f && (f->u.font.lf.lfPitchAndFamily & 3) == 1)
                       ? TF_MONO : TF_SANS;
            if (f && f->u.font.bold) m.style |= TF_BOLD;
        }
        if (h == 0 || !f || f->stock) h = -(10 * prdc_dpi(d) / 72);
    }
    tfont_realize(&m, h,
                  f ? f->u.font.lf.lfUnderline : 0,
                  f ? f->u.font.lf.lfStrikeOut : 0, out);
    if (out->sys) out->bold = f ? f->u.font.bold : 0;
}

/* The width of a run in DEVICE pixels, by the same advances the drawing
   steps by - one function, so the two cannot disagree. */
static int tt_width_dev(const struct tfont *t, const char *s, int n)
{
    int w = 0, i;

    for (i = 0; (n < 0 || i < n) && s[i]; i++)
        w += tfont_advance(t, (uint8_t)s[i]);
    return w;
}

/* A device pixel, with the DC's clip and raster operation - dc_plot
   without the transform, because a glyph is placed in device space. */
static void plot_dev(struct dc *d, int dx, int dy, uint32_t dev)
{
    if (dc_clipped(d, dx, dy)) return;
    if (d->rop2 && d->rop2 != R2_COPYPEN)
        dev = dc_rop2(d->rop2, dev, d->surf.bits[dy * d->surf.pitch + dx]);
    d->surf.bits[dy * d->surf.pitch + dx] = dev;
    if (!d->is_memory) fb_mark(dx, dy);
}

struct ink { struct dc *d; uint32_t fg; };

static void ink_plot(void *ctx, int x, int y)
{
    struct ink *k = (struct ink *)ctx;
    plot_dev(k->d, x, y, k->fg);
}

/*
 * **AN ELLIPSE IS A ROUNDED RECTANGLE WHOSE CORNER IS THE WHOLE
 * RECTANGLE**, which is not a trick but the definition: RoundRect's
 * corner arithmetic is the midpoint ellipse rule, and asking for a
 * corner as wide and as tall as the shape leaves no straight edges
 * between the four quadrants.
 *
 * So there is ONE ellipse rasteriser in this kernel rather than two
 * that eventually disagree about a pixel, which is the same reasoning
 * 12.14 recorded when the glyph and path rasterisers were pulled
 * together.
 */
int Ellipse(HDC hdc, int l, int t, int r, int b)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    if (d->meta) { rec4(d, META_ELLIPSE, b, r, t, l); return 1; }
    if (d->pr_vec) { prdc_ellipse(d, l, t, r, b); return 1; }
    return RoundRect(hdc, l, t, r, b, r - l, b - t);
}

/* ------------------------------------------------------------------ */
/* Justification, milestone 16.36                                       */
/* ------------------------------------------------------------------ */

/*
 * **SetTextJustification IS HOW A WORD PROCESSOR JUSTIFIES A LINE**, and
 * it is the one text attribute where getting the arithmetic nearly right
 * is worse than not having it: WRITE.EXE measures a line, asks for the
 * shortfall to be spread over its spaces, and then draws it. If the
 * measurement and the drawing disagree by a pixel per space, the text
 * lands where the program did not put it and nothing says so.
 *
 * So the rule lives in exactly one place. `just_step` is asked after
 * every character by both the measuring walk and the drawing loop, over
 * the same string from the same starting state, which is what makes the
 * two identical by construction rather than by care.
 *
 * The share is the CEILING of what is left over what is left, so the
 * remainder goes to the leftmost breaks and the total over the run is
 * exactly what was asked for. A negative nBreakExtra condenses, which
 * the API allows, so the rounding is by magnitude rather than toward
 * zero - otherwise a condensed line loses a pixel it was promised.
 */
struct just {
    int extra;
    int count;
};

static void just_begin(const struct dc *d, struct just *j)
{
    j->extra = d->break_extra;
    j->count = d->break_count;
}

static int just_step(struct just *j, char c)
{
    int add;

    if (c != FONT_BREAK_CHAR || j->count <= 0) return 0;

    if (j->extra >= 0) add =  ( j->extra + j->count - 1) / j->count;
    else               add = -((-j->extra + j->count - 1) / j->count);

    j->extra -= add;
    j->count--;
    return add;
}

/*
 * The width of a run as it will be DRAWN, which is the only width worth
 * answering with. With no justification set this is font_text_width and
 * the loop costs one comparison per character.
 */
static int just_width(const struct dc *d, const char *s, int n, int bold)
{
    struct just j;
    int w, i;

    w = bold ? font_text_width_bold(s, n) : font_text_width(s, n);
    if (d->break_count <= 0) return w;

    just_begin(d, &j);
    for (i = 0; (n < 0 || i < n) && s[i]; i++)
        w += just_step(&j, s[i]);
    return w;
}

/* The width a run will be DRAWN at, in logical units, whichever kind of
   font the DC holds - the system font's path is just_width unchanged. */
static int run_width(const struct dc *d, const struct tfont *t,
                     const char *s, int n)
{
    struct just j;
    int w, i;

    if (t->sys) return just_width(d, s, n, t->bold);

    w = dev_to_log(d, tt_width_dev(t, s, n), 1);
    if (d->break_count <= 0) return w;
    just_begin(d, &j);
    for (i = 0; (n < 0 || i < n) && s[i]; i++)
        w += just_step(&j, s[i]);
    return w;
}

/* A line's height and its baseline, in logical units, for the layout
   DrawText does. */
static int line_height(const struct dc *d, const struct tfont *t)
{
    return t->sys ? FONT_HEIGHT
                  : dev_to_log(d, t->ascent + t->descent, 0);
}

static int line_baseline(const struct dc *d, const struct tfont *t)
{
    return t->sys ? FONT_BASELINE : dev_to_log(d, t->ascent, 0);
}

/*
 * TextOut for a TrueType face. **IN DEVICE SPACE FROM THE FIRST PIXEL**:
 * the start is transformed once and every glyph is placed at a device
 * offset from it, because a glyph is a picture in pixels and running it
 * through a mapping a pixel at a time would spread it apart. The
 * justification's extra is logical, so each share is converted as it is
 * added - the identity in MM_TEXT, which is what a word processor uses.
 *
 * The vertical alignment is the three 3.1 had and all three are real
 * here, where the system font's path has no separate baseline: TA_TOP
 * puts the top of the cell at y, TA_BASELINE the baseline, TA_BOTTOM the
 * bottom of the descent.
 */
static int tt_textout(struct dc *d, const struct tfont *t, int x, int y,
                      const char *s, int n)
{
    struct ink k;
    struct just jst;
    uint32_t bg;
    int pen, start, base, i, top, h;

    k.d  = d;
    k.fg = dev_from_colorref(d->text_color);
    bg   = dev_from_colorref(d->bk_color);

    if ((d->text_align & TA_CENTER) == TA_CENTER)     x -= run_width(d, t, s, n) / 2;
    else if ((d->text_align & TA_CENTER) == TA_RIGHT) x -= run_width(d, t, s, n);

    pen  = dc_devx(d, x);
    base = dc_devy(d, y);
    if ((d->text_align & TA_BASELINE) == TA_BASELINE)  ;
    else if (d->text_align & TA_BOTTOM)                base -= t->descent;
    else                                               base += t->ascent;
    top = base - t->ascent;
    h   = t->ascent + t->descent;

    start = pen;
    just_begin(d, &jst);

    /*
     * On a printer the run goes as text, a chunk at a time, with the
     * advances this loop would have stepped by - justification included
     * - so the page carries the program's own layout.
     */
    if (d->pr_vec) {
        int advs[64], k = 0, from = 0;

        for (i = 0; ; i++) {
            int stop = !((n < 0 || i < n) && s[i]);

            if (!stop) {
                int a = tfont_advance(t, (uint8_t)s[i]);
                int extra = just_step(&jst, s[i]);

                if (extra) a += log_to_dev_x(d, extra);
                advs[k++] = a;
            }
            if (stop || k == 64) {
                int w = 0, q;

                if (k) prdc_text(d, t, pen, base, top, h, s + from, k, advs);
                for (q = 0; q < k; q++) w += advs[q];
                pen += w;
                from = i + (stop ? 0 : 1);
                k = 0;
            }
            if (stop) break;
        }
        return 1;
    }

    for (i = 0; (n < 0 || i < n) && s[i]; i++) {
        uint8_t c = (uint8_t)s[i];
        int adv = tfont_advance(t, c);
        int extra = just_step(&jst, s[i]);

        if (extra) adv += log_to_dev_x(d, extra);
        if (d->bk_mode == OPAQUE) {
            int row, col;
            for (row = 0; row < h; row++)
                for (col = 0; col < adv; col++)
                    plot_dev(d, pen + col, top + row, bg);
        }
        tfont_draw(t, pen, base, c, ink_plot, &k);
        pen += adv;
    }

    if (t->underline || t->strike) {
        int uy, uh, sy, sh, row, col;

        tfont_lines(t, &uy, &uh, &sy, &sh);
        for (row = 0; row < uh && t->underline; row++)
            for (col = start; col < pen; col++)
                plot_dev(d, col, base - uy + row, k.fg);
        for (row = 0; row < sh && t->strike; row++)
            for (col = start; col < pen; col++)
                plot_dev(d, col, base - sy - sh / 2 + row, k.fg);
    }
    return 1;
}

int gdi_char_metrics(HDC hdc, uint8_t c, int *adv, int *a, int *b, int *cw)
{
    struct dc *d = dc_get(hdc);
    struct tfont t;
    int aa, bb, cc;

    if (!d) return 0;
    dc_font(d, &t);
    if (t.sys) return 0;

    tfont_abc(&t, c, &aa, &bb, &cc);
    if (adv) *adv = dev_to_log(d, tfont_advance(&t, c), 1);
    if (a)   *a   = dev_to_log(d, aa, 1);
    if (b)   *b   = dev_to_log(d, bb, 1);
    if (cw)  *cw  = dev_to_log(d, cc, 1);
    return 1;
}

const char *gdi_face_name(HDC hdc)
{
    struct dc *d = dc_get(hdc);
    struct tfont t;

    if (!d) return FONT_FACE_NAME;
    dc_font(d, &t);
    return t.sys ? FONT_FACE_NAME : tfont_family_name(t.family);
}

/*
 * **THE TWO ARGUMENTS ARE A TOTAL AND A COUNT, NOT A WIDTH PER BREAK**,
 * and they persist until changed: a program sets them once per line and
 * draws the line in as many pieces as it likes. SetTextJustification(0,
 * 0) is the documented reset, and WRITE calls exactly that between
 * paragraphs.
 */
int SetTextJustification(HDC hdc, int extra, int count)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    if (count < 0) return 0;
    if (d->meta) {
        uint16_t p[2];

        p[0] = (uint16_t)count;
        p[1] = (uint16_t)extra;
        meta_record(d->meta, META_SETTEXTJUSTIFICATION, p, 2);
        return 1;
    }

    d->break_extra = extra;
    d->break_count = count;
    return 1;
}

/* A device pixel, with the DC's clip and no raster operation: what the
   system font is drawn with, its point having been mapped already. */
static void dev_copy(struct dc *d, int dx, int dy, uint32_t c)
{
    if (dc_clipped(d, dx, dy)) return;
    d->surf.bits[dy * d->surf.pitch + dx] = c;
    if (!d->is_memory) fb_mark(dx, dy);
}

int TextOut(HDC hdc, int x, int y, const char *s, int n)
{
    struct dc *d = dc_get(hdc);
    uint32_t fg, bg;
    int bold, pen, i;
    struct just jst;
    struct tfont sys;

    if (!d || !s) return 0;

    /*
     * The count, then the string where the far pointer was, then y and
     * x - which is the order the PASCAL stack left them in and is why
     * this record is built in three parts. See metafile.h.
     */
    if (d->meta) {
        uint16_t head[1], tail[2];
        int len = n;

        if (len < 0) for (len = 0; s[len]; len++) ;
        head[0] = (uint16_t)len;
        tail[0] = (uint16_t)y;
        tail[1] = (uint16_t)x;
        meta_record_parts(d->meta, META_TEXTOUT, head, 1, s, len, tail, 2);
        return 1;
    }

    /*
     * **TA_UPDATECP DRAWS AT THE CURRENT POSITION AND MOVES IT**, and x
     * and y are ignored. PowerPoint 4's outline sets it with TA_BASELINE,
     * MoveTo's each line and passes 0,0 - so every line was drawn with its
     * baseline on the window's top edge, and only the descenders of the
     * outline's text showed, clipped into one row above the first slide.
     * Left-aligned text leaves the position at its right end and
     * right-aligned at its left; centred leaves it where it was.
     */
    if (d->text_align & TA_UPDATECP) {
        int len = n, w;

        if (len < 0) for (len = 0; s[len]; len++) ;
        w = (int)(int16_t)LOWORD(GetTextExtent(hdc, s, len));
        x = d->pos.x;
        y = d->pos.y;
        if ((d->text_align & TA_CENTER) == TA_RIGHT)       d->pos.x = (int16_t)(x - w);
        else if ((d->text_align & TA_CENTER) != TA_CENTER) d->pos.x = (int16_t)(x + w);
    }

    dc_font(d, &sys);
    if (!sys.sys) return tt_textout(d, &sys, x, y, s, n);

    bold = dc_font_bold(d);
    fg   = dev_from_colorref(d->text_color);
    bg   = dev_from_colorref(d->bk_color);

    /*
     * **A RASTER FONT IS DRAWN AT ITS OWN SIZE, WHATEVER THE MAPPING.**
     * The point the string is drawn at goes through it; the glyphs'
     * pixels do not, being a bitmap rather than an outline - so from
     * here the pen is in device pixels. Under MM_TEXT that is the
     * arithmetic it always was; under a scaled mode it is what stopped
     * a help file's metafile buttons, which ask for "Helv" at 64 units
     * in a 114-unit picture, from drawing their captions two pixels
     * high.
     */
    x = dc_devx(d, x);
    y = dc_devy(d, y);

    /*
     * THE ALIGNMENT MOVES THE STRING, NOT THE PEN. A program that sets
     * TA_CENTER and then draws at the middle of its window expects the
     * text centred on that point - so the run has to be measured before
     * the first glyph is placed. The horizontal choice is a three-value
     * field masked by TA_CENTER rather than two independent bits, which
     * is why TA_RIGHT has to be tested after it.
     */
    if (d->text_align & (TA_CENTER & ~TA_RIGHT) ||
        (d->text_align & TA_CENTER) == TA_RIGHT) {
        int w = just_width(d, s, n, 0) + (bold ? 1 : 0);

        if ((d->text_align & TA_CENTER) == TA_CENTER)     x -= w / 2;
        else if ((d->text_align & TA_CENTER) == TA_RIGHT) x -= w;
    }

    /*
     * Vertically, TA_BOTTOM puts the BOTTOM of the cell at y. There is
     * one font and no separate baseline metric, so TA_BASELINE is
     * treated as the bottom - a real difference from a system with
     * descenders below the cell, and the honest place to say so.
     */
    if (d->text_align & (TA_BOTTOM | TA_BASELINE)) y -= FONT_HEIGHT;

    pen  = x;
    just_begin(d, &jst);

    for (i = 0; (n < 0 || i < n) && s[i]; i++) {
        int gi  = font_glyph_index(s[i]);
        int adv = g_sysfont_adv[gi] + bold;
        int row, col;

        /* The justified space is part of the space, so an opaque
           background fills it and the pen steps over all of it. */
        adv += just_step(&jst, s[i]);

        if (d->bk_mode == OPAQUE) {
            for (row = 0; row < FONT_HEIGHT; row++)
                for (col = 0; col < adv; col++)
                    dev_copy(d, pen + col, y + row, bg);
        }

        for (row = 0; row < FONT_HEIGHT; row++) {
            /* Shifted up one so the bold smear has a column to land in. */
            unsigned bits = (unsigned)g_sysfont_bits[gi][row] << 1;

            if (!bits) continue;
            if (bold) bits |= bits >> 1;

            for (col = 0; col < 9; col++)
                if (bits & (0x100u >> col))
                    dev_copy(d, pen + col, y + row, fg);
        }

        pen += adv;
    }

    /*
     * **AN UNDERLINE AND A STRIKE-OUT ON THE SYSTEM FONT**, which 3.1's
     * GDI synthesised for a raster face and this path dropped: the
     * LOGFONT carried the flags and nothing read them. WINHELP.EXE asks
     * for "Helv" with lfUnderline for every jump, so its jumps came out
     * green and plain. The rows are chosen - one below the baseline and
     * the middle of the lower case - because the cell is our own.
     */
    {
        int col;

        if (sys.underline)
            for (col = x; col < pen; col++)
                dev_copy(d, col, y + FONT_BASELINE + 1, fg);
        if (sys.strike)
            for (col = x; col < pen; col++)
                dev_copy(d, col, y + FONT_BASELINE - 3, fg);
    }
    return 1;
}

DWORD GetTextExtent(HDC hdc, const char *s, int n)
{
    struct dc *d = dc_get(hdc);
    struct tfont t;
    int w;

    if (!d || !s) return 0;
    dc_font(d, &t);
    w = run_width(d, &t, s, n);
    return ((DWORD)(uint16_t)line_height(d, &t) << 16) | (uint16_t)w;
}

/*
 * DrawText - a run of text laid out inside a rectangle.
 *
 * TextOut puts a string at a point; DrawText is the one that knows about
 * a box, and the difference is why every WM_PAINT in the SDK uses it.
 * Alignment, vertical centring, wrapping and measuring are all the same
 * call with different flags.
 *
 * What is here: DT_LEFT, DT_CENTER and DT_RIGHT; DT_TOP, DT_VCENTER and
 * DT_BOTTOM; DT_SINGLELINE; DT_WORDBREAK; DT_CALCRECT; and a break on an
 * embedded newline, which happens whether or not anything asked for it.
 *
 * What is not, each a refusal rather than an approximation: DT_EXPANDTABS
 * and DT_TABSTOP, because a tab stop needs metrics this font has no
 * story for; DT_NOPREFIX, because nothing draws an accelerator underline
 * through this path yet; and DT_NOCLIP, which is ignored because the
 * DC's clip rectangle is honoured by every plot regardless, and claiming
 * otherwise would be the lie rather than the limitation.
 *
 * **DT_VCENTER and DT_BOTTOM only mean anything with DT_SINGLELINE**,
 * which is documented behaviour rather than a limit here: a block of
 * wrapped text has no single line to centre.
 *
 * THE SPLIT IS MEASURED BEFORE ANYTHING IS DRAWN, and that ordering is
 * the whole shape of the function. DT_CALCRECT needs the height without
 * drawing, and DT_VCENTER needs it before it can place the first line -
 * so the layout runs twice over a deterministic split rather than once
 * with a correction afterwards. A correction would mean painting over
 * text already drawn, which needs a brush this layer has no business
 * choosing.
 */

/*
 * One step of the split: where this line ends, and where the next
 * begins.
 *
 * **A CARRIAGE RETURN IS A LINE BREAK AND SO IS CRLF**, which this saw
 * only the LF of - so the CR stayed at the end of the line, reached the
 * font, and drew as FONT_MISSING. Program Manager's About box is the
 * first multi-line message in this project and it read "win311 Program
 * Manager?" with a question mark where the line ended. That is 16.44's
 * tab in the menus, one text layer along and found the same way: by
 * looking at a picture.
 *
 * **AND AN EXPLICIT BREAK CONSUMES ITSELF AND NOTHING MORE.** Skipping
 * every following newline as well collapses a blank line, which is a
 * thing a message may legitimately contain; skipping the spaces is right
 * only after a WORDBREAK wrap, where they are the space the break was
 * taken at. The two cases are told apart here rather than run together,
 * which is what the single loop did.
 */
static int dt_width(const struct dc *d, const struct tfont *t,
                    const char *s, int n)
{
    return t->sys ? font_text_width(s, n)
                  : dev_to_log(d, tt_width_dev(t, s, n), 1);
}

static int dt_strip(const char *s, int n, char *out, int *accel);

/*
 * **THE BREAK IS DECIDED ON WHAT WILL BE DRAWN**, which is the run
 * without its ampersand. Measured as typed, "&Left:" is a character
 * wider than the "Left:" that is drawn, so a label whose box fits the
 * drawn text exactly wrapped its last character onto a second line
 * that the box then clipped - Write's Page Layout read "Left" and
 * "Bottom" with no colons, in 17.8. Same rule as the TAB in 16.44 and
 * the CR in 16.45: the measurement and the drawing read one string.
 */
#define DT_LINE_MAX 200

static int dt_drawn_width(const struct dc *d, const struct tfont *t,
                          const char *s, int n, UINT format)
{
    char line[DT_LINE_MAX];
    int accel;

    if (!(format & DT_NOPREFIX) && n < DT_LINE_MAX)
        n = dt_strip(s, n, line, &accel), s = line;
    return dt_width(d, t, s, n);
}

static int dt_line(const struct dc *d, const struct tfont *t,
                   const char *s, int n, int start, int box_w, UINT format,
                   int *next)
{
    int end, last_space = -1, wrapped = 0;

    if (format & DT_SINGLELINE) { *next = n; return n; }

    for (end = start; end < n; end++) {
        if (s[end] == '\n' || s[end] == '\r') break;
        if (s[end] == ' ') last_space = end;

        if ((format & DT_WORDBREAK) && box_w > 0 && end > start
            && dt_drawn_width(d, t, s + start, end - start + 1, format)
               > box_w) {
            /* At the last space if there was one, and inside the word if
               there was not - which is what the original did with a word
               wider than its box. */
            end = (last_space > start) ? last_space : end;
            wrapped = 1;
            break;
        }
    }

    *next = end;

    if (wrapped) {
        while (*next < n && s[*next] == ' ') (*next)++;
    } else if (*next < n) {
        /* CRLF is one break, and so is either on its own. */
        if (s[*next] == '\r' && *next + 1 < n && s[*next + 1] == '\n')
            *next += 2;
        else
            (*next)++;
    }
    return end;
}

/*
 * **AN AMPERSAND MARKS THE NEXT CHARACTER AND IS NOT ITSELF DRAWN.**
 * "&Browse..." is Browse with the B underlined, and a DrawText that
 * skips this puts a literal & on every button and label in every dialog
 * ever written. DT_NOPREFIX is how a caller asks for the text as typed -
 * which is what a filename wants, since a filename may contain one.
 *
 * menu.c has had its own copy of this since 9.2, because a menu measures
 * and draws its items itself rather than through DrawText. The two agree
 * because they are the same three rules; if a third place ever needs it,
 * that is the moment to give them one home.
 *
 * The line buffer is a bound rather than a policy: a line longer than
 * this is drawn as typed, ampersands and all, which is a visible
 * deviation and not a crash. No label of this era is close to it.
 * DT_LINE_MAX is defined above dt_line, which needs it first.
 */
static int dt_strip(const char *s, int n, char *out, int *accel)
{
    int i, m = 0;

    *accel = -1;

    for (i = 0; i < n; i++) {
        if (s[i] == '&' && i + 1 < n) {
            /* "&&" is a literal ampersand, which is how a caption says
               one at all. */
            if (s[i + 1] == '&') { out[m++] = '&'; i++; continue; }
            if (*accel < 0) *accel = m;
            continue;
        }
        out[m++] = s[i];
    }

    return m;
}

int DrawText(HDC hdc, const char *s, int n, RECT *rc, UINT format)
{
    struct dc *d = dc_get(hdc);
    struct tfont t;
    int line_h, base;
    int box_w, box_h, lines = 0, widest = 0;
    int start, next, end, top, i;

    if (!d || !s || !rc) return 0;
    dc_font(d, &t);
    line_h = line_height(d, &t);
    base   = line_baseline(d, &t);

    if (n < 0) { n = 0; while (s[n]) n++; }

    box_w = rc->right - rc->left;
    box_h = rc->bottom - rc->top;
    if (box_w < 0) box_w = 0;

    /* ---- measure ---------------------------------------------- */

    for (start = 0; start < n; start = next) {
        int w;

        char line[DT_LINE_MAX];
        const char *run = s + start;
        int len, accel;

        end = dt_line(d, &t, s, n, start, box_w, format, &next);
        len = end - start;
        if (!(format & DT_NOPREFIX) && len < DT_LINE_MAX)
            len = dt_strip(run, len, line, &accel), run = line;

        w = dt_width(d, &t, run, len);
        if (w > widest) widest = w;
        lines++;
        if (format & DT_SINGLELINE) break;
        if (next <= start) break;            /* no progress, stop */
    }
    if (!lines) lines = 1;                   /* an empty string is a line */

    if (format & DT_CALCRECT) {
        rc->right  = (int16_t)(rc->left + widest);
        rc->bottom = (int16_t)(rc->top + lines * line_h);
        return lines * line_h;
    }

    /* ---- place, then draw ------------------------------------- */

    top = rc->top;
    if (format & DT_SINGLELINE) {
        if (format & DT_VCENTER)      top = rc->top + (box_h - line_h) / 2;
        else if (format & DT_BOTTOM)  top = rc->bottom - line_h;
        if (top < rc->top) top = rc->top;
    }

    i = 0;
    for (start = 0; start < n; start = next) {
        int w, x;

        char line[DT_LINE_MAX];
        const char *run = s + start;
        int len, accel = -1;

        end = dt_line(d, &t, s, n, start, box_w, format, &next);
        len = end - start;
        if (!(format & DT_NOPREFIX) && len < DT_LINE_MAX)
            len = dt_strip(run, len, line, &accel), run = line;

        w = dt_width(d, &t, run, len);

        x = rc->left;
        if (format & DT_CENTER)     x = rc->left + (box_w - w) / 2;
        else if (format & DT_RIGHT) x = rc->right - w;

        TextOut(hdc, x, top + i * line_h, run, len);

        if (accel >= 0) {
            /* Just under the baseline, which is where the original put
               it - the same rule menu.c uses for a menu item. */
            HBRUSH b = CreateSolidBrush(d->text_color);
            RECT ur;
            int ux = x + dt_width(d, &t, run, accel);
            int uw = dt_width(d, &t, run + accel, 1);

            ur.left   = (int16_t)ux;
            ur.top    = (int16_t)(top + i * line_h + base + 1);
            ur.right  = (int16_t)(ux + uw - 1);
            ur.bottom = (int16_t)(ur.top + 1);
            if (b) { FillRect(hdc, &ur, b); DeleteObject(b); }
        }

        i++;
        if (format & DT_SINGLELINE) break;
        if (next <= start) break;
    }

    return lines * line_h;
}

/*
 * One row of a rounded corner, mirrored into all four. Called with the
 * ellipse point (x, y) measured from the corner's centre: the span
 * between the two mirrored x values is interior, and the two ends are
 * the outline.
 *
 * Filling as spans rather than plotting four arcs and flooding
 * afterwards is what makes this work with one clip rectangle and no
 * region support - there would be nothing to flood into.
 *
 * The brush is sampled per pixel because a patterned brush has a
 * different colour at every position, which is the same reason Rectangle
 * and FillRect do it rather than taking one colour out of the object.
 */
static void round_span(struct dc *d, struct gdi_obj *pen,
                       struct gdi_obj *brush,
                       int l, int t, int r, int b,
                       int a, int c, int x, int y)
{
    int cxl = l + a, cxr = r - 1 - a;
    int cyt = t + c, cyb = b - 1 - c;
    int top = cyt - y, bot = cyb + y;
    int left = cxl - x, right = cxr + x;
    int i, np = pen->u.pen.style == PS_NULL;

    if (y > c || x > a) return;

    /* With no outline the ends are interior too - see RoundRect. */
    for (i = np ? left : left + 1; i < (np ? right + 1 : right); i++) {
        int32_t pat = brush_pixel(d, brush, i, top);

        if (pat >= 0) dc_plot(d, i, top, (uint32_t)pat);
        pat = brush_pixel(d, brush, i, bot);
        if (pat >= 0) dc_plot(d, i, bot, (uint32_t)pat);
    }

    if (pen->u.pen.style == PS_NULL) return;

    /*
     * **THROUGH plot_pen, BECAUSE A COLORREF IS NOT A DEVICE PIXEL.**
     *
     * These four handed `pen->u.pen.color` straight to `dc_plot`, which
     * wants the pixel and not the COLORREF - so every corner of every
     * rounded rectangle was drawn with its red and blue exchanged. It is
     * the gotcha this file has carried since milestone 4, written into
     * the one function added since.
     *
     * **It could not be seen until CALC.EXE drew a coloured one.** Black,
     * white and the button face are all symmetric under that swap -
     * 0x000000, 0xFFFFFF, 0xC0C0C0 - and so is every other colour the
     * 3.x palette puts in chrome except navy, which nothing outlines a
     * rounded rectangle with. The first pen that could show it was
     * CALC's blue one, and it came out red next to its own blue digits,
     * which is what made two colours from one COLORREF visible in a
     * single button.
     *
     * Going through `plot_pen` rather than converting here is the same
     * reasoning as everywhere else in this project: one place knows how
     * to put a pen pixel down, and it also honours the pen's width,
     * which these four had quietly ignored.
     */
    plot_pen(d, pen, left,  top);
    plot_pen(d, pen, right, top);
    plot_pen(d, pen, left,  bot);
    plot_pen(d, pen, right, bot);
}

/* ------------------------------------------------------------------ */
/* Metrics, and the one shape a rectangle cannot stand in for          */
/* ------------------------------------------------------------------ */

/*
 * **THIS IS WHAT AN APPLICATION LAYS ITSELF OUT AGAINST**, which makes
 * it a different kind of call from anything that draws: a wrong
 * tmHeight does not produce wrong-looking text, it produces a program
 * that puts its contents in the wrong place. CLOCK already shows what
 * that looks like - it measures before it draws.
 *
 * Every number comes from font.c, which is where the font is, for the
 * reason GetSystemMetrics reads wm.c's own values.
 */
BOOL GetTextMetrics(HDC hdc, TEXTMETRIC *tm)
{
    struct dc *d = dc_get(hdc);

    if (!d || !tm) return FALSE;

    {
        struct tfont t;

        dc_font(d, &t);
        if (!t.sys) {
            /* In device pixels from the face, then into the DC's logical
               units, which is what every number a program reads here is
               measured in. */
            tfont_metrics(&t, tm);
            tm->tmHeight          = (int16_t)dev_to_log(d, tm->tmHeight, 0);
            tm->tmAscent          = (int16_t)dev_to_log(d, tm->tmAscent, 0);
            tm->tmDescent         = (int16_t)dev_to_log(d, tm->tmDescent, 0);
            tm->tmInternalLeading = (int16_t)dev_to_log(d, tm->tmInternalLeading, 0);
            tm->tmExternalLeading = (int16_t)dev_to_log(d, tm->tmExternalLeading, 0);
            tm->tmAveCharWidth    = (int16_t)dev_to_log(d, tm->tmAveCharWidth, 1);
            tm->tmMaxCharWidth    = (int16_t)dev_to_log(d, tm->tmMaxCharWidth, 1);
            return TRUE;
        }
    }

    gdi_system_metrics(tm);
    return TRUE;
}

void gdi_system_metrics(TEXTMETRIC *tm)
{
    int i;

    for (i = 0; i < (int)sizeof(*tm); i++) ((uint8_t *)tm)[i] = 0;

    tm->tmHeight  = (int16_t)FONT_HEIGHT;
    tm->tmAscent  = (int16_t)FONT_BASELINE;
    tm->tmDescent = (int16_t)(FONT_HEIGHT - FONT_BASELINE);

    /*
     * **INTERNAL LEADING IS ZERO AND THAT IS A CLAIM, NOT A DEFAULT.**
     * It is the part of the ascent used by accents rather than by the
     * capitals, and this font has no accented glyphs at all - printable
     * ASCII only, which is the limitation WINVER's copyright line made
     * visible. If Latin-1 is ever drawn, this has to be measured.
     *
     * External leading is the gap a program should add BETWEEN lines,
     * and the 13-pixel cell already includes it - which is why the
     * program item grid in "Fidelity: measured" stacks caption lines
     * exactly 13 apart with nothing between them.
     */
    tm->tmInternalLeading = 0;
    tm->tmExternalLeading = 0;

    tm->tmAveCharWidth = (int16_t)font_avg_width();
    tm->tmMaxCharWidth = (int16_t)font_max_width();
    tm->tmWeight       = 400;           /* FW_NORMAL */

    tm->tmFirstChar   = FONT_FIRST;
    tm->tmLastChar    = FONT_LAST;
    tm->tmDefaultChar = FONT_MISSING;
    tm->tmBreakChar   = FONT_BREAK_CHAR;

    /*
     * Variable pitch, sans serif. **The low bit reads backwards from its
     * name**: TMPF_FIXED_PITCH SET means the font is VARIABLE pitch,
     * which is one of the few places the SDK is actively misleading.
     */
    tm->tmPitchAndFamily = TMPF_FIXED_PITCH | FF_SWISS;
    tm->tmCharSet        = 0;           /* ANSI_CHARSET */

    tm->tmOverhang = 0;
    tm->tmDigitizedAspectX = 96;
    tm->tmDigitizedAspectY = 96;
    return;
}

/*
 * A rectangle with rounded corners - one of the few shapes 3.x drew that
 * a straight rectangle cannot stand in for. CALC draws its display with
 * one.
 *
 * **ALIASED, AND NOT THROUGH gfx.c.** There is a real rasteriser in this
 * kernel with paths and antialiasing, and this deliberately does not use
 * it: GDI's shapes are single-pixel pen-and-brush drawing, and a
 * smoothed corner in a 1993 dialog would be as wrong as a bevelled
 * frame. Decision 10's test is what somebody in 1993 would have noticed,
 * and they would have noticed this.
 *
 * So it is the midpoint ellipse rule in integers, one quadrant computed
 * and mirrored into four - which needs no floating point, which this
 * kernel does not have.
 */
int RoundRect(HDC hdc, int l, int t, int r, int b, int ew, int eh)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *pen, *brush;
    int a, c, x, y;
    long a2, c2, fx, fy, sigma;

    if (!d) return 0;
    if (d->meta) {
        uint16_t p[6];

        p[0] = (uint16_t)eh; p[1] = (uint16_t)ew;
        p[2] = (uint16_t)b;  p[3] = (uint16_t)r;
        p[4] = (uint16_t)t;  p[5] = (uint16_t)l;
        meta_record(d->meta, META_ROUNDRECT, p, 6);
        return 1;
    }
    if (r <= l || b <= t) return 1;
    if (d->pr_vec) { prdc_round_rect(d, l, t, r, b, ew, eh); return 1; }

    pen   = obj_get(d->pen, OBJ_PEN);
    brush = obj_get(d->brush, OBJ_BRUSH);
    if (!pen) return 0;

    /* The arguments are the FULL width and height of the corner
       ellipse, so each corner is half of each. */
    a = ew / 2;
    c = eh / 2;
    if (a * 2 > r - l) a = (r - l) / 2;
    if (c * 2 > b - t) c = (b - t) / 2;
    if (a < 0) a = 0;
    if (c < 0) c = 0;

    if (a == 0 || c == 0) return Rectangle(hdc, l, t, r, b);

    /*
     * **WITH A NULL PEN THE SHAPE IS ONE PIXEL SMALLER, AND THE FILL TAKES
     * THE OUTLINE'S PLACE** - Rectangle's rule, which is the documented
     * one for every filled shape. Without it the fill stopped where an
     * outline would have started, so a rounded box or an ellipse drawn
     * with NULL_PEN kept a column of whatever was there before down its
     * left side - and painted a row below its bottom edge, which is
     * exclusive. rr_selftest without this answers 38 of 63.
     */
    if (pen->u.pen.style == PS_NULL) {
        r--; b--;
        if (r <= l || b <= t) return 1;
        if (a * 2 > r - l) a = (r - l) / 2;
        if (c * 2 > b - t) c = (b - t) / 2;
        if (a == 0 || c == 0) {
            int32_t pat;

            for (y = t; y < b; y++)
                for (x = l; x < r; x++) {
                    pat = brush_pixel(d, brush, x, y);
                    if (pat >= 0) dc_plot(d, x, y, (uint32_t)pat);
                }
            return 1;
        }
    }

    /* The straight middle band, full width, between the two corners. */
    for (y = t + c; y < b - c; y++) {
        int x0 = l + 1, x1 = r - 1;

        if (pen->u.pen.style == PS_NULL) { x0 = l; x1 = r; }
        for (x = x0; x < x1; x++) {
            int32_t pat = brush_pixel(d, brush, x, y);
            if (pat >= 0) dc_plot(d, x, y, (uint32_t)pat);
        }
    }

    if (pen->u.pen.style != PS_NULL) {
        line(d, pen, l + a, t,     r - 1 - a, t);
        line(d, pen, l + a, b - 1, r - 1 - a, b - 1);
        line(d, pen, l,     t + c, l,         b - 1 - c);
        line(d, pen, r - 1, t + c, r - 1,     b - 1 - c);
    }

    a2 = (long)a * a;
    c2 = (long)c * c;

    /*
     * Midpoint ellipse, region one and then region two. `sigma` is the
     * decision variable and everything is integer; the two loops meet
     * where the tangent turns through 45 degrees, which is what the
     * fx/fy comparison is testing.
     */
    x = 0; y = c;
    fx = 0; fy = 2 * a2 * (long)c;
    sigma = c2 - a2 * (long)c + a2 / 4;

    while (fx <= fy) {
        round_span(d, pen, brush, l, t, r, b, a, c, x, y);
        if (sigma >= 0) { sigma += a2 - fy; fy -= 2 * a2; y--; }
        sigma += c2 * (2 * (long)x + 3);
        fx += 2 * c2;
        x++;
    }

    x = a; y = 0;
    fx = 2 * c2 * (long)a; fy = 0;
    sigma = a2 - c2 * (long)a + c2 / 4;

    while (fx >= fy) {
        round_span(d, pen, brush, l, t, r, b, a, c, x, y);
        if (sigma >= 0) { sigma += c2 - fx; fx -= 2 * c2; x--; }
        sigma += a2 * (2 * (long)y + 3);
        fy += 2 * a2;
        y++;
    }

    return 1;
}


/* ---- the paint bucket, milestone 16.33 ----------------------------- */

/*
 * **THE TWO FILL TYPES ARE OPPOSITE QUESTIONS ABOUT THE SAME COLOUR.**
 * FLOODFILLBORDER fills while the pixel is NOT `cr` - `cr` is the fence
 * and everything inside it goes, whatever colour it was. FLOODFILLSURFACE
 * fills while the pixel IS `cr` - `cr` is the paint being replaced, and
 * anything else stops it. A paint program's bucket is the second and its
 * fill-to-outline is the first, and getting them the wrong way round
 * fills either nothing or the entire drawing.
 *
 * **IT IS A SPAN FILL, NOT A RECURSION**, and that is not a preference.
 * The obvious four-way recursion is one C frame per pixel: a modest area
 * is tens of thousands of frames, and this kernel's thread stacks are
 * measured in kilobytes. A span fill puts one entry on an explicit stack
 * per horizontal RUN rather than per pixel, which is fewer entries than
 * there are rows in all but pathological shapes.
 *
 * **AND THE STACK IS BOUNDED AND SAYS SO.** A limit chosen here is not a
 * measurement - CLAUDE.md says so eight times - so what this does when
 * it runs out is not to guess: it stops, leaves what it has already
 * painted, reports failure and names the limit. A partly filled area
 * that says why is a better answer than a kernel that runs off its
 * stack, and the caller gets FALSE, which ExtFloodFill is documented to
 * return when it cannot fill.
 */
#define FLOOD_SPANS  4096

struct span {
    int16_t x1, x2, y;
};

/*
 * Whether this pixel is one the fill may cover. **The clip test is the
 * one dc_plot makes**, on the device coordinates the mapping produces
 * rather than on the logical ones - which is the trap milestone 4
 * recorded and 9.4 paid for, and the reason a fill that ignored it would
 * spill out of the window it was asked to fill.
 *
 * **AND A PIXEL ALREADY THE FILL COLOUR IS DONE**, whichever mode this
 * is. That test is what makes the walk terminate, and it is not an
 * optimisation: nothing here marks a pixel as visited, so the only thing
 * that stops a run being walked again is that it no longer wants
 * filling.
 *
 * A SURFACE fill gets that for free - it replaces one colour with
 * another, so a filled pixel is no longer the target. **A BORDER fill
 * does not**, and that is the trap: it fills everything that is NOT the
 * border colour, and a pixel painted red is still not black, so without
 * this it would refill its own work for ever. The first version of this
 * function had the test and the first version of the caller did not; the
 * area check found it in one run, answering 201 of 511.
 */
static int flood_wants(struct dc *d, int x, int y, uint32_t target,
                       int surface, uint32_t fill)
{
    uint32_t p;

    if (dc_clipped(d, dc_devx(d, x), dc_devy(d, y))) return 0;
    p = dc_peek(d, x, y) & 0xFFFFFFu;
    if (p == fill) return 0;
    return surface ? (p == target) : (p != target);
}

int ExtFloodFill(HDC hdc, int x, int y, COLORREF cr, WORD type)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *brush;
    struct span *stack;
    int top = 0, filled = 0, surface = (type == FLOODFILLSURFACE);
    uint32_t target, fill;
    int32_t seedpat;

    if (!d) return 0;

    brush = obj_get(d->brush, OBJ_BRUSH);
    if (!brush) return 0;

    target = dev_from_colorref(cr) & 0xFFFFFFu;

    /*
     * **THE COLOUR THE BRUSH LAYS DOWN**, sampled where the fill starts.
     * A HOLLOW brush lays down nothing at all, and there is then nothing
     * to do and no way to make progress - Windows treated that as
     * success, because a fill with no paint has been done.
     *
     * A hatched or patterned brush has no single colour, and this takes
     * the one under the seed. What that costs is stated rather than
     * hidden: the gaps in a hatch keep their old colour and go on
     * wanting to be filled, so a hatched flood of a large area can
     * exhaust the span stack and say so. Nothing in the twenty-four
     * floods with a hatch.
     */
    seedpat = brush_pixel(d, brush, x, y);
    if (seedpat < 0) return 1;
    fill = (uint32_t)seedpat & 0xFFFFFFu;

    /*
     * **THE SEED DECIDES WHETHER THERE IS ANYTHING TO DO.** A surface
     * fill started on a pixel that is not the target colour fills
     * nothing, and a border fill started ON the border fills nothing -
     * both are FALSE rather than an empty success, because a program
     * that asked to fill and was told it did needs to know which.
     *
     * It is also what refuses a RECORDING DC, which has no pixels to
     * read: its surface is zero by zero, so `dc_clipped` rejects the
     * seed. META_FLOODFILL is not one of the twenty-six record kinds
     * 16.25 measured in the distribution's only metafile, so a recorder
     * that answered here would be inventing a record nothing plays.
     *
     * **A SEED THAT IS ALREADY THE FILL COLOUR IS SUCCESS, NOT A
     * REFUSAL**, and that is the one case the test above cannot tell
     * apart on its own: filling white with white asks for something
     * that is already so.
     */
    if ((dc_peek(d, x, y) & 0xFFFFFFu) == fill) return 1;
    if (!flood_wants(d, x, y, target, surface, fill)) return 0;

    stack = (struct span *)kalloc(sizeof(struct span) * FLOOD_SPANS);
    if (!stack) return 0;

    stack[top].x1 = (int16_t)x;
    stack[top].x2 = (int16_t)x;
    stack[top].y  = (int16_t)y;
    top++;

    while (top > 0) {
        struct span s = stack[--top];
        int lx = s.x1, rx = s.x2, sy = s.y, i;

        /* Grow the run to both ends of whatever it is standing in. */
        while (flood_wants(d, lx - 1, sy, target, surface, fill)) lx--;
        while (flood_wants(d, rx + 1, sy, target, surface, fill)) rx++;

        for (i = lx; i <= rx; i++) {
            int32_t pat = brush_pixel(d, brush, i, sy);

            if (pat >= 0) dc_plot_copy(d, i, sy, (uint32_t)pat);
        }
        filled = 1;

        /*
         * Both neighbours of the run just filled, as runs of their own.
         * A row is only pushed where the run it belongs to actually
         * starts, so a shape with a hole in it is entered once per hole
         * rather than once per pixel.
         */
        {
            int dir;

            for (dir = -1; dir <= 1; dir += 2) {
                int ny = sy + dir, i2 = lx;

                while (i2 <= rx) {
                    if (!flood_wants(d, i2, ny, target, surface, fill)) { i2++; continue; }
                    if (top >= FLOOD_SPANS) {
                        kprintf("gdi: ExtFloodFill ran out of spans at %d, "
                                "the area is left part filled\n", FLOOD_SPANS);
                        kfree(stack);
                        return 0;
                    }
                    stack[top].x1 = (int16_t)i2;
                    stack[top].x2 = (int16_t)i2;
                    stack[top].y  = (int16_t)ny;
                    top++;
                    while (i2 <= rx
                           && flood_wants(d, i2, ny, target, surface, fill))
                        i2++;
                }
            }
        }
    }

    kfree(stack);
    return filled;
}


/*
 * **THE PAINT BUCKET, CHECKED BY AREA.** Where a fill stops is the whole
 * of what it does, and a fill that stops in the wrong place still
 * produces a picture - which is the failure shape this project keeps
 * meeting. So what is asserted here is how many pixels changed, on a
 * shape whose answer can be worked out on paper: a 16 by 16 box outline
 * has a 14 by 14 interior, and 32 by 32 minus the box is 768.
 *
 * Nine bits, 511 when every one holds.
 */
#define FT_W 32
#define FT_H 32

static int flood_count(HDC hdc, COLORREF want)
{
    int x, y, n = 0;

    for (y = 0; y < FT_H; y++)
        for (x = 0; x < FT_W; x++)
            if (GetPixel(hdc, x, y) == want) n++;
    return n;
}

void flood_selftest(void)
{
    HDC hdc = CreateCompatibleDC(0);
    HBITMAP bm = CreateCompatibleBitmap(0, FT_W, FT_H);
    HBRUSH white = GetStockObject(WHITE_BRUSH);
    HBRUSH red, blue, old;
    HPEN black = GetStockObject(BLACK_PEN);
    const COLORREF CR_RED  = RGB(255, 0, 0);
    const COLORREF CR_BLUE = RGB(0, 0, 255);
    const COLORREF CR_WHITE = RGB(255, 255, 255);
    const COLORREF CR_BLACK = RGB(0, 0, 0);
    RECT all;
    int score = 0;

    if (!hdc || !bm) {
        kprintf("gdi: FLOOD SELFTEST could not start\n");
        return;
    }
    SelectObject(hdc, bm);
    SelectObject(hdc, black);

    red  = CreateSolidBrush(CR_RED);
    blue = CreateSolidBrush(CR_BLUE);

    all.left = 0; all.top = 0;
    all.right = FT_W; all.bottom = FT_H;

    /* White everywhere, with a black 16x16 box outline in the middle. */
    FillRect(hdc, &all, white);
    old = (HBRUSH)SelectObject(hdc, white);
    Rectangle(hdc, 8, 8, 24, 24);

    /* 1. The shape is what it is meant to be before anything is filled:
          all white but the box's own outline, which is 16*4 - 4 = 60. */
    if (flood_count(hdc, CR_BLACK) == 60) score |= 1 << 0;

    /* 2. **FLOODFILLBORDER STOPS AT THE COLOUR RATHER THAN ON IT.**
          Started inside, it fills every pixel that is not black, which
          is the 14 by 14 interior. */
    SelectObject(hdc, red);
    if (ExtFloodFill(hdc, 16, 16, CR_BLACK, FLOODFILLBORDER)
        && flood_count(hdc, CR_RED) == 196)
        score |= 1 << 1;

    /* 3. And it did not escape: the outside is still white, which is
          1024 - 256 = 768. */
    if (flood_count(hdc, CR_WHITE) == 768) score |= 1 << 2;

    /* 4. **FLOODFILLSURFACE IS THE OPPOSITE QUESTION**: started outside
          on white, it replaces the white and stops at anything else -
          so it fills the 768 and does not reach the interior. */
    SelectObject(hdc, blue);
    if (ExtFloodFill(hdc, 0, 0, CR_WHITE, FLOODFILLSURFACE)
        && flood_count(hdc, CR_BLUE) == 768)
        score |= 1 << 3;

    /* 5. The interior is untouched, which is what says it stopped. */
    if (flood_count(hdc, CR_RED) == 196) score |= 1 << 4;

    /* 6. A SURFACE fill whose seed is not the target colour fills
          nothing and says so - FALSE rather than an empty success,
          because a program that asked to fill needs to know which. */
    SelectObject(hdc, white);
    if (!ExtFloodFill(hdc, 16, 16, CR_WHITE, FLOODFILLSURFACE)
        && flood_count(hdc, CR_RED) == 196)
        score |= 1 << 5;

    /* 7. And a BORDER fill started ON the border is the same refusal
          from the other direction. */
    if (!ExtFloodFill(hdc, 8, 8, CR_BLACK, FLOODFILLBORDER)
        && flood_count(hdc, CR_BLACK) == 60)
        score |= 1 << 6;

    /*
     * 8. **THE CLIP BOUNDS IT**, which is what stops a bucket running
     *    out of the window it was asked to fill. With the left half
     *    clipped away, a surface fill of the blue reaches only the
     *    right half of it: 768 blue pixels minus the ones at x < 16.
     *    The outside above and below the box is 16 columns by 32 rows
     *    on the right, less the right half of the box, which is
     *    512 - 128 = 384.
     */
    SetClipRect(hdc, 16, 0, FT_W, FT_H);
    SelectObject(hdc, red);
    ExtFloodFill(hdc, 20, 0, CR_BLUE, FLOODFILLSURFACE);
    SetClipRect(hdc, 0, 0, FT_W, FT_H);
    if (flood_count(hdc, CR_BLUE) == 384) score |= 1 << 7;

    /*
     * 9. **A FILL THAT CHANGES NOTHING MUST STILL TERMINATE.** Nothing
     *    here marks a pixel as visited, so what stops a run being walked
     *    again is that it no longer wants filling - and a surface fill
     *    whose brush IS the colour being replaced leaves every pixel
     *    wanting. Windows treated that as success because there was
     *    nothing to do; a span fill that trusted the pixel to change
     *    would go round until its stack gave out. The check is that this
     *    RETURNS at all, and that the picture is untouched - which by
     *    now is the 196 of interior plus the 384 the clipped fill above
     *    turned red, and that arithmetic is the fifteenth time in this
     *    project that the failing thing was the check rather than the
     *    code.
     */
    SelectObject(hdc, red);
    if (ExtFloodFill(hdc, 16, 16, CR_RED, FLOODFILLSURFACE)
        && flood_count(hdc, CR_RED) == 196 + 384
        && flood_count(hdc, CR_BLACK) == 60)
        score |= 1 << 8;

    SelectObject(hdc, old);
    DeleteObject(red);
    DeleteObject(blue);
    DeleteDC(hdc);
    DeleteObject(bm);

    if (score == 511)
        kprintf("flood: selftest OK, %d of 511\n", score);
    else
        kprintf("flood: SELFTEST WRONG, %d of 511\n", score);
}

/* ------------------------------------------------------------------ */
/* Justification, checked by drawing it, milestone 16.36                */
/* ------------------------------------------------------------------ */

/*
 * **WHAT THIS CHECK EXISTS FOR IS BIT 5, AND THE REST IS ARITHMETIC
 * AROUND IT.** SetTextJustification is only worth anything if the
 * MEASUREMENT and the DRAWING agree, and a program cannot see that from
 * outside: WRITE measures a line, asks for the shortfall to be spread
 * over its spaces, draws it, and lays the next line out against the
 * number it was given. A GetTextExtent that answered correctly over a
 * TextOut that drew one pixel per space differently would be invisible
 * to any check a 1993 program could make - and visible on the screen as
 * text that does not line up with what the program thinks it drew.
 *
 * So the string is drawn twice into a memory DC, once justified and once
 * not, and the RIGHTMOST INKED PIXEL is compared. The last character is
 * the same glyph in both, so the difference in where its ink lands is
 * exactly the space that was distributed - which is a number the
 * measurement also has to produce.
 */
#define JT_W 160
#define JT_H 16

static int just_right_edge(HDC hdc)
{
    int x, y, last = -1;

    for (x = 0; x < JT_W; x++)
        for (y = 0; y < JT_H; y++)
            if (GetPixel(hdc, x, y) == RGB(0, 0, 0)) { last = x; break; }
    return last;
}

static int just_extent(HDC hdc, const char *s)
{
    return (int)(GetTextExtent(hdc, s, -1) & 0xFFFF);
}

void just_selftest(void)
{
    HDC hdc = CreateCompatibleDC(0);
    HBITMAP bm = CreateCompatibleBitmap(0, JT_W, JT_H);
    HBRUSH white = GetStockObject(WHITE_BRUSH);
    const char *three = "a b c d";        /* three break characters */
    const char *two   = "a b c";          /* two of them */
    RECT all;
    int plain, edge_plain, edge_just;
    int score = 0;

    if (!hdc || !bm) {
        kprintf("gdi: JUST SELFTEST could not start\n");
        return;
    }
    SelectObject(hdc, bm);
    all.left = 0; all.top = 0; all.right = JT_W; all.bottom = JT_H;

    /* 1. Nothing set, and the extent is the plain width. */
    plain = just_extent(hdc, three);
    if (plain > 0 && plain == font_text_width(three, -1)) score |= 1 << 0;

    /*
     * 2. **THE TOTAL IS EXACTLY WHAT WAS ASKED FOR.** Seven pixels over
     *    three breaks is 3 + 2 + 2 - the ceiling of what is left over
     *    what is left, so the remainder goes to the leftmost break - and
     *    what matters is that they sum to seven rather than to six.
     */
    SetTextJustification(hdc, 7, 3);
    if (just_extent(hdc, three) == plain + 7) score |= 1 << 1;

    /*
     * 3. **A RUN WITH FEWER BREAKS THAN THE COUNT GETS ONLY ITS OWN.**
     *    Two breaks out of three take 3 and then 2, which is five and
     *    not seven - a program drawing a line in pieces relies on that,
     *    because the third piece is where the last two pixels go.
     */
    if (just_extent(hdc, two) == font_text_width(two, -1) + 5) score |= 1 << 2;

    /* 4. A negative total condenses, and by exactly as much. */
    SetTextJustification(hdc, -6, 3);
    if (just_extent(hdc, three) == plain - 6) score |= 1 << 3;

    /* 5. SetTextJustification(0, 0) is the documented reset. */
    SetTextJustification(hdc, 0, 0);
    if (just_extent(hdc, three) == plain) score |= 1 << 4;

    /*
     * 6. **THE DRAWING AGREES WITH THE MEASUREMENT**, which is the bit
     *    this whole check is for. The same string, the same last glyph,
     *    seven pixels of difference in where its ink lands.
     */
    FillRect(hdc, &all, white);
    TextOut(hdc, 0, 1, three, -1);
    edge_plain = just_right_edge(hdc);

    SetTextJustification(hdc, 7, 3);
    FillRect(hdc, &all, white);
    TextOut(hdc, 0, 1, three, -1);
    edge_just = just_right_edge(hdc);

    if (edge_plain > 0 && edge_just - edge_plain == 7) score |= 1 << 5;

    /*
     * 7. **SaveDC CARRIES IT**, on exactly the terms 16.18 recorded for
     *    the mapping mode: a program that saves, justifies one line and
     *    restores would otherwise stay justified silently.
     */
    SetTextJustification(hdc, 0, 0);
    SaveDC(hdc);
    SetTextJustification(hdc, 12, 3);
    RestoreDC(hdc, -1);
    if (just_extent(hdc, three) == plain) score |= 1 << 6;

    /* 8. A negative count is refused; a negative EXTRA is not. */
    if (!SetTextJustification(hdc, 4, -1)) score |= 1 << 7;

    SetTextJustification(hdc, 0, 0);
    DeleteDC(hdc);
    DeleteObject(bm);

    kprintf("just: selftest %s, %d of 255\n",
            score == 255 ? "OK" : "WRONG", score);
}

/*
 * dt_selftest - where DrawText breaks a line, which is arithmetic.
 *
 * **WHERE A LINE ENDS IS CHECKED BY NOBODY OTHERWISE.** A message box
 * with one line too many looks like a message box, and one whose line
 * ends a character early looks like a message box with a question mark
 * in it - which is exactly what Program Manager's About box said until
 * 16.45, because the CR of a CRLF reached the font. 16.44's tab in the
 * menus is the same failure one text layer along, and both were found
 * by looking at a picture rather than by any check here.
 *
 * DT_CALCRECT is what makes it arithmetic: it answers the height in
 * pixels and nothing else, so the number of lines is that over the font
 * cell and every expected value can be worked out on paper.
 *
 * The two that matter are the pair the single skip-loop could not tell
 * apart: **CRLF IS ONE BREAK AND NOT TWO**, and **A BLANK LINE IS A
 * LINE**. A version that consumed every newline it found gets the first
 * right and collapses the second; one that consumes exactly one gets
 * both, and nothing on a screen distinguishes them until a message
 * carries an empty line.
 */
#define DL_W 160
#define DL_H 80

static int dt_lines(HDC hdc, const char *s, int *widest)
{
    RECT rc;
    int h;

    rc.left = 0; rc.top = 0; rc.right = DL_W; rc.bottom = DL_H;
    h = DrawText(hdc, s, -1, &rc, DT_CALCRECT);
    if (widest) *widest = rc.right - rc.left;
    return h / FONT_HEIGHT;
}

void dt_selftest(void)
{
    HDC hdc = CreateCompatibleDC(0);
    HBITMAP bm = CreateCompatibleBitmap(0, DL_W, DL_H);
    RECT rc;
    int w, score = 0;

    if (!hdc || !bm) {
        kprintf("gdi: DT SELFTEST could not start\n");
        return;
    }
    SelectObject(hdc, bm);

    /* 1. An LF breaks a line, which is the one that always worked. */
    if (dt_lines(hdc, "a\nb", 0) == 2) score |= 1 << 0;

    /* 2. And a CR on its own breaks one too. */
    if (dt_lines(hdc, "a\rb", 0) == 2) score |= 1 << 1;

    /* 3. **AND CRLF IS ONE BREAK**, so this is two lines and not three. */
    if (dt_lines(hdc, "a\r\nb", 0) == 2) score |= 1 << 2;

    /* 4. **A BLANK LINE IS A LINE**, which a loop that skipped every
     *    following newline would have swallowed. */
    if (dt_lines(hdc, "a\n\nb", 0) == 3) score |= 1 << 3;

    /* 5. The same with CRLF, where the two rules meet: three lines out
     *    of four terminator bytes. */
    if (dt_lines(hdc, "a\r\n\r\nb", 0) == 3) score |= 1 << 4;

    /*
     * 6. **THE TERMINATOR IS NOT PART OF THE LINE IT ENDS**, which is
     *    the visible half: a CR left in the run reaches the font, which
     *    covers printable ASCII and answers FONT_MISSING for everything
     *    else. The first line is the widest by construction, so what the
     *    second one measures cannot rescue the comparison.
     */
    dt_lines(hdc, "aaa\r\nb", &w);
    if (w > 0 && w == font_text_width("aaa", 3)) score |= 1 << 5;

    /*
     * 7. **DT_SINGLELINE IS ONE LINE WHATEVER THE TEXT HOLDS**, which is
     *    16.20's rule for the edit control arriving in the one function
     *    both kinds of control measure through.
     */
    rc.left = 0; rc.top = 0; rc.right = DL_W; rc.bottom = DL_H;
    if (DrawText(hdc, "a\nb\nc", -1, &rc, DT_CALCRECT | DT_SINGLELINE)
        == FONT_HEIGHT) score |= 1 << 6;

    /* 8. And an empty string is a line rather than none, because a label
     *    with no text still occupies its row. */
    if (dt_lines(hdc, "", 0) == 1) score |= 1 << 7;

    /*
     * 9. **A WRAP IS DECIDED ON WHAT IS DRAWN**, so "&Left:" in a box
     *    exactly as wide as "Left:" is one line - measured as typed it
     *    is a character too wide and the colon wraps away, which is what
     *    Write's Page Layout showed in 17.8.
     */
    w = font_text_width("Left:", 5);
    rc.left = 0; rc.top = 0; rc.right = w; rc.bottom = DL_H;
    if (DrawText(hdc, "&Left:", -1, &rc, DT_CALCRECT | DT_WORDBREAK)
        == FONT_HEIGHT) score |= 1 << 8;

    /* 10. And its control: with DT_NOPREFIX the ampersand IS drawn, so
     *     the same text in the same box does not fit - which says bit 9
     *     was decided at the edge rather than with room to spare. */
    rc.left = 0; rc.top = 0; rc.right = w; rc.bottom = DL_H;
    if (DrawText(hdc, "&Left:", -1, &rc,
                 DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX)
        == 2 * FONT_HEIGHT) score |= 1 << 9;

    /*
     * 11. **TA_UPDATECP DRAWS AT THE CURRENT POSITION AND MOVES IT**,
     *     whatever x and y say - PowerPoint's outline passes 0,0.
     * 12. And the ink is there, not at the x it was handed: nothing in
     *     the first ten columns, which is where 0,0 would have put it.
     */
    {
        RECT all;
        int x, y, ink = 0;

        all.left = 0; all.top = 0; all.right = DL_W; all.bottom = DL_H;
        FillRect(hdc, &all, GetStockObject(WHITE_BRUSH));
        SetTextAlign(hdc, TA_UPDATECP);
        MoveTo(hdc, 10, 0);
        TextOut(hdc, 0, 0, "aaa", 3);
        if ((int)(int16_t)LOWORD(GetCurrentPosition(hdc))
            == 10 + font_text_width("aaa", 3)) score |= 1 << 10;
        for (y = 0; y < FONT_HEIGHT && y < DL_H; y++)
            for (x = 0; x < 10; x++)
                if ((GetPixel(hdc, x, y) & 0xFFFFFF) == 0) ink++;
        if (!ink) score |= 1 << 11;
        SetTextAlign(hdc, TA_LEFT);
    }

    DeleteDC(hdc);
    DeleteObject(bm);

    kprintf("dt: selftest %s, %d of 4095\n",
            score == 4095 ? "OK" : "WRONG", score);
}

/*
 * RoundRect and Ellipse with a NULL pen, on a white 24x24 bitmap with a
 * black brush. The rule is Rectangle's: the shape covers [l, r-1) by
 * [t, b-1), so the left column and top row are FILLED and the right
 * column and bottom row are not. Each pair below is one bit for the edge
 * that must be painted and one for the edge that must not be, because a
 * fill that grew by a pixel everywhere would pass the first half alone.
 */
static int rr_black(HDC hdc, int x, int y)
{
    return (GetPixel(hdc, x, y) & 0xFFFFFF) == 0;
}

void rr_selftest(void)
{
    HDC hdc = CreateCompatibleDC(0);
    HBITMAP bm = CreateCompatibleBitmap(0, 24, 24);
    RECT all = { 0, 0, 24, 24 };
    int score = 0;

    if (!hdc || !bm) {
        kprintf("gdi: RR SELFTEST could not start\n");
        return;
    }
    SelectObject(hdc, bm);
    SelectObject(hdc, GetStockObject(NULL_PEN));
    SelectObject(hdc, GetStockObject(BLACK_BRUSH));

    FillRect(hdc, &all, GetStockObject(WHITE_BRUSH));
    RoundRect(hdc, 2, 2, 22, 22, 8, 8);
    if (rr_black(hdc, 2, 12))   score |= 1 << 0;   /* left column filled */
    if (!rr_black(hdc, 21, 12)) score |= 1 << 1;   /* right column not   */
    if (rr_black(hdc, 12, 2))   score |= 1 << 2;   /* top row filled     */
    if (!rr_black(hdc, 12, 21)) score |= 1 << 3;   /* bottom row not     */

    FillRect(hdc, &all, GetStockObject(WHITE_BRUSH));
    Ellipse(hdc, 2, 2, 22, 22);
    if (rr_black(hdc, 2, 11) && !rr_black(hdc, 21, 11)) score |= 1 << 4;

    /* And the control: with a pen the outline is there on all four sides,
       drawn in the pen's colour on the last column. */
    FillRect(hdc, &all, GetStockObject(WHITE_BRUSH));
    SelectObject(hdc, GetStockObject(BLACK_PEN));
    SelectObject(hdc, GetStockObject(WHITE_BRUSH));
    RoundRect(hdc, 2, 2, 22, 22, 8, 8);
    if (rr_black(hdc, 2, 12) && rr_black(hdc, 21, 12) &&
        !rr_black(hdc, 12, 12)) score |= 1 << 5;

    DeleteDC(hdc);
    DeleteObject(bm);

    kprintf("rr: selftest %s, %d of 63\n",
            score == 63 ? "OK" : "WRONG", score);
}
