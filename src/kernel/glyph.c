/*
 * glyph.c - a TrueType outline, rasterised.
 *
 * The scanline work is in raster.c and shared with the 2D path
 * rasteriser. What is specific to a font is here: the scale from font
 * units to pixels, the y flip, and TrueType's implied on-curve points.
 */

#include "ttf.h"
#include "raster.h"

struct target {
    struct ttf_bitmap *bm;
    int origin_x, origin_y;
};

static void glyph_row(void *ctx, int y, int x0, int w, const uint8_t *cov)
{
    struct target *t = (struct target *)ctx;
    int row = y - t->origin_y;
    int i;

    (void)x0;
    if (row < 0 || row >= t->bm->h) return;

    for (i = 0; i < w && i < t->bm->w; i++)
        t->bm->pixels[row * t->bm->w + i] = cov[i];
}

/*
 * One contour's worth of edges. TrueType's surprise lives here: a
 * contour may begin on a control point, and TWO CONTROL POINTS IN A ROW
 * imply an on-curve point exactly half way between them. A renderer
 * that does not insert those midpoints draws a shape close enough to
 * look like a bug in the font rather than in the renderer.
 *
 * SCALE IS ALREADY 16.16, so a font-unit coordinate multiplied by it IS
 * the 16.16 pixel coordinate. Shifting down by another sixteen - which
 * looks like the obvious companion to a fixed-point multiply - divides
 * every glyph by 65536 and renders nothing at all, silently.
 */
static void emit_contour(const struct ttf_outline *o, int first, int last,
                         int32_t scale)
{
    int32_t sx, sy, cx = 0, cy = 0;
    int have_ctrl = 0;
    int n = last - first + 1;
    int i, start = -1;

    if (n < 2) return;

    for (i = 0; i < n; i++)
        if (o->on[first + i]) { start = i; break; }

    if (start < 0) {
        /* An all-curve contour - a perfect circle, usually. The pen
           starts at a point invented between the two ends. */
        sx = (int32_t)((((int64_t)o->x[first] + o->x[last]) * scale) >> 1);
        sy = (int32_t)((((int64_t)o->y[first] + o->y[last]) * scale) >> 1);
        start = n - 1;
    } else {
        sx = (int32_t)((int64_t)o->x[first + start] * scale);
        sy = (int32_t)((int64_t)o->y[first + start] * scale);
    }

    {
        int32_t px = sx, py = -sy;
        int32_t fx = sx, fy = -sy;
        int k;

        for (k = 1; k <= n; k++) {
            int idx = first + (start + k) % n;
            int32_t x = (int32_t)((int64_t)o->x[idx] * scale);
            int32_t y = -(int32_t)((int64_t)o->y[idx] * scale);

            if (o->on[idx] == 2 && k + 2 <= n) {
                /* A Type 1 curve: two cubic control points, then the
                   point it ends on - see t1.h. */
                int i2 = first + (start + k + 1) % n;
                int i3 = first + (start + k + 2) % n;
                int32_t x3 = (int32_t)((int64_t)o->x[i3] * scale);
                int32_t y3 = -(int32_t)((int64_t)o->y[i3] * scale);

                raster_cubic(px, py, x, y,
                             (int32_t)((int64_t)o->x[i2] * scale),
                             -(int32_t)((int64_t)o->y[i2] * scale), x3, y3);
                px = x3;
                py = y3;
                k += 2;
                continue;
            }
            if (o->on[idx]) {
                if (have_ctrl) {
                    raster_quad(px, py, cx, cy, x, y);
                    have_ctrl = 0;
                } else {
                    raster_line(px, py, x, y);
                }
                px = x;
                py = y;
            } else {
                if (have_ctrl) {
                    int32_t mx = (cx + x) / 2;
                    int32_t my = (cy + y) / 2;

                    raster_quad(px, py, cx, cy, mx, my);
                    px = mx;
                    py = my;
                }
                cx = x;
                cy = y;
                have_ctrl = 1;
            }
        }

        /* Close it. A contour is a loop whether or not it says so. */
        if (have_ctrl) raster_quad(px, py, cx, cy, fx, fy);
        else if (px != fx || py != fy) raster_line(px, py, fx, fy);
    }
}

/*
 * The glyph's edges, scaled to `px` and with the pen at the origin, y
 * down; and the whole-pixel box they cover. -1 for a broken outline, 0
 * for no ink - a space, whose advance still counts - and 1 for edges.
 */
static struct ttf_outline g_o;

/* The edges of an outline already loaded into g_o: in font units with
   `scale` 16.16 pixels a unit, or in 26.6 pixels with `scale` 1024,
   which is what makes 26.6 into 16.16. */
static int outline_edges(int32_t scale, int *minx, int *miny, int *w, int *h)
{
    struct ttf_outline *o = &g_o;
    int32_t bx0, by0, bx1, by1;
    int i, first = 0;

    if (!o->npoints || !o->ncontours) return 0;

    raster_begin();
    for (i = 0; i < o->ncontours; i++) {
        int last = o->end[i];

        if (last >= o->npoints) return -1;
        emit_contour(o, first, last, scale);
        first = last + 1;
    }
    if (!raster_edges()) return 0;

    raster_bounds(&bx0, &by0, &bx1, &by1);

    /* Whole pixels either side, so nothing is clipped by rounding. */
    *minx = bx0 >> 16;
    *miny = by0 >> 16;
    *w = ((bx1 + 65535) >> 16) - *minx;
    *h = ((by1 + 65535) >> 16) - *miny;
    return *w > 0 && *h > 0;
}

static int glyph_edges(const struct ttf *f, uint16_t glyph, int px,
                       int *minx, int *miny, int *w, int *h)
{
    if (ttf_outline(f, glyph, &g_o) != 0) return -1;
    return outline_edges((int32_t)(((int64_t)px << 16) / f->units_per_em),
                         minx, miny, w, h);
}

/*
 * **A GLYPH TOO BIG FOR A BITMAP IS SWEPT STRAIGHT TO ITS DESTINATION.**
 * A 600 dpi printer page asks for 36 points at 300 pixels, past the 256
 * a ttf_bitmap holds; so the coverage rows go to the caller as they are
 * made, in the glyph's own space - the pen at 0,0 and y down.
 */
int ttf_sweep(const struct ttf *f, uint16_t glyph, int px,
              raster_row_fn fn, void *ctx)
{
    int r, w, h, minx, miny;

    if (px <= 0) return -1;
    r = glyph_edges(f, glyph, px, &minx, &miny, &w, &h);
    if (r <= 0) return r;
    if (w > RASTER_MAX_W) return -1;
    raster_sweep(minx, miny, w, h, 0, fn, ctx);
    return 0;
}

static int render(const struct ttf *f, uint16_t glyph, int px,
                  struct ttf_bitmap *out, int hinted)
{
    struct target t;
    int r, i, w, h, minx, miny;

    if (px <= 0 || px > TTF_MAX_H) return -1;

    out->w = 0;
    out->h = 0;
    out->left = 0;
    out->top = 0;
    out->advance = (ttf_advance(f, glyph) * px + f->units_per_em / 2)
                   / f->units_per_em;

    if (hinted && ttf_hinted(f, glyph, px, &g_o) == 0)
        r = outline_edges(1024, &minx, &miny, &w, &h);
    else
        r = glyph_edges(f, glyph, px, &minx, &miny, &w, &h);
    if (r <= 0) return r;
    if (w > TTF_MAX_W || h > TTF_MAX_H) return -1;

    out->w = w;
    out->h = h;
    out->left = minx;
    out->top = -miny;                   /* y grew downward, so negate */

    for (i = 0; i < w * h; i++) out->pixels[i] = 0;

    t.bm = out;
    t.origin_x = minx;
    t.origin_y = miny;
    raster_sweep(minx, miny, w, h, 0, glyph_row, &t);

    return 0;
}

int ttf_render(const struct ttf *f, uint16_t glyph, int px,
               struct ttf_bitmap *out)
{
    return render(f, glyph, px, out, 0);
}

/*
 * **HINTED WHERE THE FONT CAN BE, AND UNHINTED WHERE IT CANNOT.** A face
 * with no programs, a Type 1 face, and a glyph whose program fails all
 * come out exactly as ttf_render draws them - see ttfhint.c.
 */
int ttf_render_hinted(const struct ttf *f, uint16_t glyph, int px,
                      struct ttf_bitmap *out)
{
    return render(f, glyph, px, out, 1);
}
