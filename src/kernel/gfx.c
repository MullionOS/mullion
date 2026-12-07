/*
 * gfx.c - the software rasteriser.
 *
 * Paths in, pixels out, through the shared scanline core in raster.c.
 * The whole file is about two things: getting the geometry into device
 * space, and compositing coverage onto a surface.
 *
 * COMPOSITING, since it is four lines that are easy to get subtly
 * wrong. Everything is premultiplied, so a pixel already carries its
 * colour scaled by its own alpha. Source-over is then
 *
 *      dst = src + dst * (1 - src_alpha)
 *
 * with no divide anywhere. Coverage from the rasteriser scales the
 * source first - a pixel half covered by an opaque red contributes
 * exactly as much as a fully covered half-transparent red, which is
 * what makes antialiasing and transparency the same mechanism.
 */

#include "gfx.h"
#include "raster.h"

/* ------------------------------------------------------------------ */

void gfx_identity(struct gfx_matrix *m)
{
    m->a = 65536; m->b = 0;
    m->c = 0;     m->d = 65536;
    m->e = 0;     m->f = 0;
}

void gfx_translate(struct gfx_matrix *m, int32_t x, int32_t y)
{
    m->e += x;
    m->f += y;
}

void gfx_scale(struct gfx_matrix *m, int32_t sx, int32_t sy)
{
    m->a = (int32_t)(((int64_t)m->a * sx) >> 16);
    m->b = (int32_t)(((int64_t)m->b * sx) >> 16);
    m->c = (int32_t)(((int64_t)m->c * sy) >> 16);
    m->d = (int32_t)(((int64_t)m->d * sy) >> 16);
}

/*
 * Degrees rather than radians, and a table rather than a series,
 * because the only angles anything here asks for are whole degrees and
 * ninety of them is a small table. The values are computed once at
 * first use from the same Taylor series jpeg.c uses.
 */
static int32_t g_sin[91];
static int     g_trig_ready;

static int64_t fmul16(int64_t a, int64_t b) { return (a * b) >> 16; }

static int32_t taylor_sin(int64_t x)
{
    int64_t x2 = fmul16(x, x);
    int64_t term = x, sum = x;
    int i;

    for (i = 1; i <= 6; i++) {
        term = fmul16(term, x2) / ((2 * i) * (2 * i + 1));
        sum += (i & 1) ? -term : term;
    }

    return (int32_t)sum;
}

static void trig_init(void)
{
    static const int64_t PI = 205887;
    int d;

    if (g_trig_ready) return;

    for (d = 0; d <= 90; d++)
        g_sin[d] = taylor_sin((int64_t)d * PI / 180);

    g_trig_ready = 1;
}

static int32_t sin_deg(int d)
{
    trig_init();

    d = ((d % 360) + 360) % 360;
    if (d <= 90)  return g_sin[d];
    if (d <= 180) return g_sin[180 - d];
    if (d <= 270) return -g_sin[d - 180];
    return -g_sin[360 - d];
}

static int32_t cos_deg(int d) { return sin_deg(d + 90); }

void gfx_rotate(struct gfx_matrix *m, int degrees)
{
    int32_t s = sin_deg(degrees), c = cos_deg(degrees);
    struct gfx_matrix r, out;

    r.a = c;  r.b = s;
    r.c = -s; r.d = c;
    r.e = 0;  r.f = 0;

    gfx_concat(&out, &r, m);
    *m = out;
}

void gfx_concat(struct gfx_matrix *out, const struct gfx_matrix *a,
                const struct gfx_matrix *b)
{
    struct gfx_matrix r;

    r.a = (int32_t)((((int64_t)a->a * b->a) + ((int64_t)a->b * b->c)) >> 16);
    r.b = (int32_t)((((int64_t)a->a * b->b) + ((int64_t)a->b * b->d)) >> 16);
    r.c = (int32_t)((((int64_t)a->c * b->a) + ((int64_t)a->d * b->c)) >> 16);
    r.d = (int32_t)((((int64_t)a->c * b->b) + ((int64_t)a->d * b->d)) >> 16);
    r.e = (int32_t)((((int64_t)a->e * b->a) + ((int64_t)a->f * b->c)) >> 16)
          + b->e;
    r.f = (int32_t)((((int64_t)a->e * b->b) + ((int64_t)a->f * b->d)) >> 16)
          + b->f;

    *out = r;
}

/* ------------------------------------------------------------------ */

void gfx_begin(struct gfx_path *p)
{
    p->nverbs = 0;
    p->npoints = 0;
}

static int push(struct gfx_path *p, uint8_t verb, int n)
{
    if (p->nverbs >= GFX_MAX_VERBS) return 0;
    if (p->npoints + n > GFX_MAX_POINTS) return 0;
    p->verb[p->nverbs++] = verb;
    return 1;
}

static void pt(struct gfx_path *p, int32_t x, int32_t y)
{
    p->x[p->npoints] = x;
    p->y[p->npoints] = y;
    p->npoints++;
}

void gfx_move_to(struct gfx_path *p, int32_t x, int32_t y)
{
    if (push(p, GFX_MOVE, 1)) pt(p, x, y);
}

void gfx_line_to(struct gfx_path *p, int32_t x, int32_t y)
{
    if (push(p, GFX_LINE, 1)) pt(p, x, y);
}

void gfx_quad_to(struct gfx_path *p, int32_t cx, int32_t cy,
                 int32_t x, int32_t y)
{
    if (push(p, GFX_QUAD, 2)) { pt(p, cx, cy); pt(p, x, y); }
}

void gfx_cubic_to(struct gfx_path *p, int32_t c1x, int32_t c1y,
                  int32_t c2x, int32_t c2y, int32_t x, int32_t y)
{
    if (push(p, GFX_CUBIC, 3)) {
        pt(p, c1x, c1y);
        pt(p, c2x, c2y);
        pt(p, x, y);
    }
}

void gfx_close(struct gfx_path *p)
{
    push(p, GFX_CLOSE, 0);
}

void gfx_add_rect(struct gfx_path *p, int32_t x, int32_t y,
                  int32_t w, int32_t h)
{
    gfx_move_to(p, x, y);
    gfx_line_to(p, x + w, y);
    gfx_line_to(p, x + w, y + h);
    gfx_line_to(p, x, y + h);
    gfx_close(p);
}

/*
 * A circle from four cubics. The magic number is the one that makes the
 * curve touch the circle at the ends and the midpoint: 4/3 times the
 * tangent of a quarter of the arc, which for a quarter circle is
 * 0.5522847. The error is under a fiftieth of a per cent of the radius,
 * which at any size this will draw is far under a pixel.
 */
#define KAPPA   36195                   /* 0.5522847 in 16.16 */

void gfx_add_circle(struct gfx_path *p, int32_t cx, int32_t cy, int32_t r)
{
    int32_t k = (int32_t)(((int64_t)r * KAPPA) >> 16);

    gfx_move_to(p, cx + r, cy);
    gfx_cubic_to(p, cx + r, cy + k, cx + k, cy + r, cx, cy + r);
    gfx_cubic_to(p, cx - k, cy + r, cx - r, cy + k, cx - r, cy);
    gfx_cubic_to(p, cx - r, cy - k, cx - k, cy - r, cx, cy - r);
    gfx_cubic_to(p, cx + k, cy - r, cx + r, cy - k, cx + r, cy);
    gfx_close(p);
}

/* ------------------------------------------------------------------ */

static uint32_t mul255(uint32_t a, uint32_t b)
{
    uint32_t t = a * b + 128;

    return (t + (t >> 8)) >> 8;
}

static uint32_t premultiply(uint32_t argb)
{
    uint32_t a = (argb >> 24) & 0xFF;

    if (a == 255) return argb;
    if (!a) return 0;

    return (a << 24)
         | (mul255((argb >> 16) & 0xFF, a) << 16)
         | (mul255((argb >> 8) & 0xFF, a) << 8)
         | mul255(argb & 0xFF, a);
}

static uint32_t over(uint32_t s, uint32_t d, uint32_t cov)
{
    uint32_t sa, ia;

    if (!cov) return d;

    if (cov != 255)
        s = (mul255((s >> 24) & 0xFF, cov) << 24)
          | (mul255((s >> 16) & 0xFF, cov) << 16)
          | (mul255((s >> 8) & 0xFF, cov) << 8)
          | mul255(s & 0xFF, cov);

    sa = (s >> 24) & 0xFF;
    if (sa == 255) return s;
    if (!sa) return d;

    ia = 255 - sa;

    return (((sa + mul255((d >> 24) & 0xFF, ia)) & 0xFF) << 24)
         | (((((s >> 16) & 0xFF) + mul255((d >> 16) & 0xFF, ia)) & 0xFF) << 16)
         | (((((s >> 8) & 0xFF) + mul255((d >> 8) & 0xFF, ia)) & 0xFF) << 8)
         | ((((s & 0xFF) + mul255(d & 0xFF, ia)) & 0xFF));
}

/* ------------------------------------------------------------------ */

struct fill_ctx {
    struct surface *s;
    uint32_t colour;                    /* already premultiplied */
    struct gfx_rect clip;
};

static void fill_row(void *ctx, int y, int x0, int w, const uint8_t *cov)
{
    struct fill_ctx *f = (struct fill_ctx *)ctx;
    uint32_t *dst;
    int i;

    if (y < f->clip.y0 || y >= f->clip.y1) return;

    dst = f->s->pixels + (uint32_t)y * f->s->stride;

    for (i = 0; i < w; i++) {
        int x = x0 + i;

        if (x < f->clip.x0 || x >= f->clip.x1) continue;
        if (!cov[i]) continue;
        dst[x] = over(f->colour, dst[x], cov[i]);
    }
}

static void clip_of(const struct surface *s, const struct gfx_rect *clip,
                    struct gfx_rect *out)
{
    out->x0 = 0;
    out->y0 = 0;
    out->x1 = s->w;
    out->y1 = s->h;

    if (!clip) return;

    if (clip->x0 > out->x0) out->x0 = clip->x0;
    if (clip->y0 > out->y0) out->y0 = clip->y0;
    if (clip->x1 < out->x1) out->x1 = clip->x1;
    if (clip->y1 < out->y1) out->y1 = clip->y1;
}

/* A point through the transform, into 16.16 device space. */
static void xform(const struct gfx_matrix *m, int32_t x, int32_t y,
                  int32_t *ox, int32_t *oy)
{
    if (!m) { *ox = x; *oy = y; return; }

    *ox = (int32_t)((((int64_t)m->a * x) + ((int64_t)m->c * y)) >> 16) + m->e;
    *oy = (int32_t)((((int64_t)m->b * x) + ((int64_t)m->d * y)) >> 16) + m->f;
}

/* Feed a path through the transform into the rasteriser's edge list. */
static void feed(const struct gfx_path *p, const struct gfx_matrix *m)
{
    int32_t cx = 0, cy = 0, sx = 0, sy = 0;
    int v, at = 0;

    for (v = 0; v < p->nverbs; v++) {
        int32_t a, b, c, d, e, f;

        switch (p->verb[v]) {
        case GFX_MOVE:
            /* An unclosed subpath is closed anyway: a fill has no
               meaning otherwise, and every library does the same. */
            if (cx != sx || cy != sy) raster_line(cx, cy, sx, sy);
            xform(m, p->x[at], p->y[at], &cx, &cy);
            at++;
            sx = cx; sy = cy;
            break;

        case GFX_LINE:
            xform(m, p->x[at], p->y[at], &a, &b);
            at++;
            raster_line(cx, cy, a, b);
            cx = a; cy = b;
            break;

        case GFX_QUAD:
            xform(m, p->x[at], p->y[at], &a, &b);
            xform(m, p->x[at + 1], p->y[at + 1], &c, &d);
            at += 2;
            raster_quad(cx, cy, a, b, c, d);
            cx = c; cy = d;
            break;

        case GFX_CUBIC:
            xform(m, p->x[at], p->y[at], &a, &b);
            xform(m, p->x[at + 1], p->y[at + 1], &c, &d);
            xform(m, p->x[at + 2], p->y[at + 2], &e, &f);
            at += 3;
            raster_cubic(cx, cy, a, b, c, d, e, f);
            cx = e; cy = f;
            break;

        default:                        /* GFX_CLOSE */
            if (cx != sx || cy != sy) raster_line(cx, cy, sx, sy);
            cx = sx; cy = sy;
            break;
        }
    }

    if (cx != sx || cy != sy) raster_line(cx, cy, sx, sy);
}

void gfx_fill(struct surface *s, const struct gfx_path *p,
              const struct gfx_matrix *m, uint32_t colour, int even_odd,
              const struct gfx_rect *clip)
{
    struct fill_ctx ctx;
    int32_t bx0, by0, bx1, by1;
    int x0, y0, x1, y1;

    ctx.s = s;
    ctx.colour = premultiply(colour);
    clip_of(s, clip, &ctx.clip);

    if (ctx.clip.x0 >= ctx.clip.x1 || ctx.clip.y0 >= ctx.clip.y1) return;

    raster_begin();
    feed(p, m);
    if (!raster_edges()) return;

    raster_bounds(&bx0, &by0, &bx1, &by1);

    /* Sweep only where the shape and the clip overlap: a path far off
       the surface should cost nothing at all. */
    x0 = bx0 >> 16;
    y0 = by0 >> 16;
    x1 = ((bx1 + 65535) >> 16);
    y1 = ((by1 + 65535) >> 16);

    if (x0 < ctx.clip.x0) x0 = ctx.clip.x0;
    if (y0 < ctx.clip.y0) y0 = ctx.clip.y0;
    if (x1 > ctx.clip.x1) x1 = ctx.clip.x1;
    if (y1 > ctx.clip.y1) y1 = ctx.clip.y1;
    if (x0 >= x1 || y0 >= y1) return;

    raster_sweep(x0, y0, x1 - x0, y1 - y0, even_odd, fill_row, &ctx);
}

/* ------------------------------------------------------------------ */

/*
 * Stroking, by building a shape and filling it. Each segment becomes a
 * quadrilateral of the right width and each joint a disc, all in one
 * path filled with the nonzero rule so the overlaps merge rather than
 * cancelling. That is round joins and round caps and nothing else -
 * which is the one combination with no special case at a corner, and
 * the one a mitre limit exists to rescue you from.
 */
static void stroke_segment(struct gfx_path *out, int32_t x0, int32_t y0,
                           int32_t x1, int32_t y1, int32_t half)
{
    int64_t dx = x1 - x0, dy = y1 - y0;
    int64_t len2 = dx * dx + dy * dy;
    int64_t len;
    int32_t nx, ny;

    if (!len2) return;

    /* An integer square root, by Newton. Three iterations from a
       shift-based guess is plenty at these magnitudes. */
    {
        int64_t g = len2, prev = 0;
        int i;

        if (g > 1) {
            for (i = 0; i < 40 && g != prev; i++) {
                prev = g;
                g = (g + len2 / g) / 2;
            }
        }
        len = g ? g : 1;
    }

    nx = (int32_t)((-dy * half) / len);
    ny = (int32_t)((dx * half) / len);

    /*
     * THE DIRECTION MATTERS. Every piece of a stroke - each segment's
     * quadrilateral and each joint's disc - has to wind the same way,
     * because the nonzero rule adds windings and two pieces running
     * opposite ways CANCEL where they overlap. Get it wrong and the
     * caps and joins subtract themselves from the line instead of
     * merging into it, which looks like they were never drawn.
     *
     * This order matches gfx_add_circle's.
     */
    gfx_move_to(out, x0 - nx, y0 - ny);
    gfx_line_to(out, x1 - nx, y1 - ny);
    gfx_line_to(out, x1 + nx, y1 + ny);
    gfx_line_to(out, x0 + nx, y0 + ny);
    gfx_close(out);
}

static void flatten_for_stroke(struct gfx_path *out, const struct gfx_path *p,
                               const struct gfx_matrix *m, int32_t half)
{
    int32_t cx = 0, cy = 0, sx = 0, sy = 0;
    int v, at = 0, started = 0;

    for (v = 0; v < p->nverbs; v++) {
        int32_t a, b, c, d, e, f;

        switch (p->verb[v]) {
        case GFX_MOVE:
            xform(m, p->x[at], p->y[at], &cx, &cy);
            at++;
            sx = cx; sy = cy;
            started = 1;
            gfx_add_circle(out, cx, cy, half);
            break;

        case GFX_LINE:
            xform(m, p->x[at], p->y[at], &a, &b);
            at++;
            if (started) {
                stroke_segment(out, cx, cy, a, b, half);
                gfx_add_circle(out, a, b, half);
            }
            cx = a; cy = b;
            break;

        case GFX_QUAD:
        case GFX_CUBIC: {
            /*
             * Curves are walked as a chain of short straight pieces.
             * Sixteen is enough that the joins are invisible at any
             * stroke width worth drawing.
             */
            int n = 16, i;
            int32_t px = cx, py = cy;

            if (p->verb[v] == GFX_QUAD) {
                xform(m, p->x[at], p->y[at], &a, &b);
                xform(m, p->x[at + 1], p->y[at + 1], &c, &d);
                at += 2;
                e = c; f = d;
            } else {
                xform(m, p->x[at], p->y[at], &a, &b);
                xform(m, p->x[at + 1], p->y[at + 1], &c, &d);
                xform(m, p->x[at + 2], p->y[at + 2], &e, &f);
                at += 3;
            }

            for (i = 1; i <= n; i++) {
                int32_t t  = (int32_t)(((int64_t)i << 16) / n);
                int32_t mt = 65536 - t;
                int32_t nx, ny;

                if (p->verb[v] == GFX_QUAD) {
                    int64_t A = ((int64_t)mt * mt) >> 16;
                    int64_t B = ((int64_t)2 * mt * t) >> 16;
                    int64_t C = ((int64_t)t * t) >> 16;

                    nx = (int32_t)((A * cx + B * a + C * e) >> 16);
                    ny = (int32_t)((A * cy + B * b + C * f) >> 16);
                } else {
                    int64_t mt2 = ((int64_t)mt * mt) >> 16;
                    int64_t t2  = ((int64_t)t * t) >> 16;
                    int64_t A = (mt2 * mt) >> 16;
                    int64_t B = (3 * mt2 * t) >> 16;
                    int64_t C = (3 * t2 * mt) >> 16;
                    int64_t D = (t2 * t) >> 16;

                    nx = (int32_t)((A * cx + B * a + C * c + D * e) >> 16);
                    ny = (int32_t)((A * cy + B * b + C * d + D * f) >> 16);
                }

                stroke_segment(out, px, py, nx, ny, half);
                gfx_add_circle(out, nx, ny, half);
                px = nx;
                py = ny;
            }

            cx = e; cy = f;
            break;
        }

        default:
            if (started && (cx != sx || cy != sy)) {
                stroke_segment(out, cx, cy, sx, sy, half);
                gfx_add_circle(out, sx, sy, half);
            }
            cx = sx; cy = sy;
            break;
        }
    }
}

static struct gfx_path g_stroke;

void gfx_stroke(struct surface *s, const struct gfx_path *p,
                const struct gfx_matrix *m, int32_t width, uint32_t colour,
                const struct gfx_rect *clip)
{
    struct gfx_matrix ident;

    if (width < 65536) width = 65536;           /* a hairline is one pixel */

    gfx_begin(&g_stroke);
    flatten_for_stroke(&g_stroke, p, m, width / 2);

    /* The outline is already in device space, so it is filled without
       a transform. Nonzero, always: the overlaps have to merge. */
    gfx_identity(&ident);
    gfx_fill(s, &g_stroke, &ident, colour, 0, clip);
}

/* ------------------------------------------------------------------ */

void gfx_fill_rect(struct surface *s, int x, int y, int w, int h,
                   uint32_t colour, const struct gfx_rect *clip)
{
    struct gfx_rect c;
    uint32_t src = premultiply(colour);
    int i, j;

    clip_of(s, clip, &c);

    if (x < c.x0) { w -= c.x0 - x; x = c.x0; }
    if (y < c.y0) { h -= c.y0 - y; y = c.y0; }
    if (x + w > c.x1) w = c.x1 - x;
    if (y + h > c.y1) h = c.y1 - y;
    if (w <= 0 || h <= 0) return;

    for (j = 0; j < h; j++) {
        uint32_t *dst = s->pixels + (uint32_t)(y + j) * s->stride + x;

        for (i = 0; i < w; i++) dst[i] = over(src, dst[i], 255);
    }
}

void gfx_draw_image(struct surface *s, const struct image *img,
                    int x, int y, int w, int h, const struct gfx_rect *clip)
{
    struct gfx_rect c;
    int i, j;

    if (!img->w || !img->h || w <= 0 || h <= 0) return;
    clip_of(s, clip, &c);

    for (j = 0; j < h; j++) {
        int dy = y + j;
        int sy;
        uint32_t *dst;
        const uint32_t *row;

        if (dy < c.y0 || dy >= c.y1) continue;

        sy = j * img->h / h;
        dst = s->pixels + (uint32_t)dy * s->stride;
        row = img->pixels + (uint32_t)sy * img->w;

        for (i = 0; i < w; i++) {
            int dx = x + i;

            if (dx < c.x0 || dx >= c.x1) continue;
            dst[dx] = over(row[i * img->w / w], dst[dx], 255);
        }
    }
}
