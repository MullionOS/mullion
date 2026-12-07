/*
 * raster.c - the scanline rasteriser, shared by glyphs and by paths.
 *
 * See raster.h for the method. What is worth knowing here is the one
 * structural decision: edges are bucketed by the row they start in, and
 * the sweep maintains an ACTIVE LIST of the edges that could cross the
 * scanline it is on. The obvious implementation tests every edge
 * against every scanline, which is fine for a glyph - a dozen rows and
 * fifty edges - and quadratic for a path covering a screen. Since this
 * is now the rendering path for everything rather than a font detail,
 * it does the bookkeeping.
 */

#include "raster.h"

#define SUBROWS     4
#define MAX_EDGES   4096
#define MAX_ROWS    4096
#define MAX_HITS    256

struct edge {
    int32_t x0, y0, x1, y1;         /* 16.16, y already downward */
    int32_t ytop, ybot;             /* y0 and y1 sorted, for bucketing */
};

static struct edge g_edges[MAX_EDGES];
static int         g_nedges;
static int         g_next[MAX_EDGES];
static int         g_bucket[MAX_ROWS];
static int         g_active[MAX_EDGES];
static uint32_t    g_acc[RASTER_MAX_W];
static uint8_t     g_cov[RASTER_MAX_W];

void raster_begin(void)
{
    g_nedges = 0;
}

int raster_edges(void)
{
    return g_nedges;
}

void raster_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    struct edge *e;

    if (y0 == y1) return;                       /* horizontal: no crossing */
    if (g_nedges >= MAX_EDGES) return;

    e = &g_edges[g_nedges++];
    e->x0 = x0; e->y0 = y0;
    e->x1 = x1; e->y1 = y1;

    if (y0 < y1) { e->ytop = y0; e->ybot = y1; }
    else         { e->ytop = y1; e->ybot = y0; }
}

/*
 * How many straight pieces a curve is worth: the length of its control
 * polygon in pixels. The same curve gets two segments at eight pixels
 * and twenty at eighty, which is what keeps small text cheap and large
 * shapes smooth.
 */
static int steps_for(int32_t d)
{
    int n = (d >> 16) / 3 + 2;

    return n > 64 ? 64 : n;
}

static int32_t absdiff(int32_t a, int32_t b)
{
    return a > b ? a - b : b - a;
}

void raster_quad(int32_t x0, int32_t y0, int32_t cx, int32_t cy,
                 int32_t x1, int32_t y1)
{
    int32_t px = x0, py = y0;
    int n = steps_for(absdiff(cx, x0) + absdiff(cy, y0)
                      + absdiff(x1, cx) + absdiff(y1, cy));
    int i;

    for (i = 1; i <= n; i++) {
        int32_t t  = (int32_t)(((int64_t)i << 16) / n);
        int32_t mt = 65536 - t;
        int64_t a  = ((int64_t)mt * mt) >> 16;
        int64_t b  = ((int64_t)2 * mt * t) >> 16;
        int64_t c  = ((int64_t)t * t) >> 16;
        int32_t nx = (int32_t)((a * x0 + b * cx + c * x1) >> 16);
        int32_t ny = (int32_t)((a * y0 + b * cy + c * y1) >> 16);

        raster_line(px, py, nx, ny);
        px = nx;
        py = ny;
    }
}

/*
 * Cubics, which TrueType does not have and which everything else does:
 * PostScript outlines, SVG paths, CSS borders and every drawing program
 * ever written use them.
 */
void raster_cubic(int32_t x0, int32_t y0, int32_t c1x, int32_t c1y,
                  int32_t c2x, int32_t c2y, int32_t x1, int32_t y1)
{
    int32_t px = x0, py = y0;
    int n = steps_for(absdiff(c1x, x0) + absdiff(c1y, y0)
                      + absdiff(c2x, c1x) + absdiff(c2y, c1y)
                      + absdiff(x1, c2x) + absdiff(y1, c2y));
    int i;

    for (i = 1; i <= n; i++) {
        int32_t t  = (int32_t)(((int64_t)i << 16) / n);
        int32_t mt = 65536 - t;
        int64_t mt2 = ((int64_t)mt * mt) >> 16;
        int64_t t2  = ((int64_t)t * t) >> 16;
        int64_t a = (mt2 * mt) >> 16;
        int64_t b = (3 * mt2 * t) >> 16;
        int64_t c = (3 * t2 * mt) >> 16;
        int64_t d = (t2 * t) >> 16;
        int32_t nx = (int32_t)((a * x0 + b * c1x + c * c2x + d * x1) >> 16);
        int32_t ny = (int32_t)((a * y0 + b * c1y + c * c2y + d * y1) >> 16);

        raster_line(px, py, nx, ny);
        px = nx;
        py = ny;
    }
}

void raster_bounds(int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1)
{
    int32_t ax = 0x7FFFFFFF, ay = 0x7FFFFFFF;
    int32_t bx = -0x7FFFFFFF, by = -0x7FFFFFFF;
    int i;

    for (i = 0; i < g_nedges; i++) {
        const struct edge *e = &g_edges[i];

        if (e->x0 < ax) ax = e->x0;
        if (e->x1 < ax) ax = e->x1;
        if (e->x0 > bx) bx = e->x0;
        if (e->x1 > bx) bx = e->x1;
        if (e->ytop < ay) ay = e->ytop;
        if (e->ybot > by) by = e->ybot;
    }

    if (!g_nedges) { ax = ay = bx = by = 0; }

    *x0 = ax; *y0 = ay; *x1 = bx; *y1 = by;
}

/* ------------------------------------------------------------------ */

/* Coverage of one span into the accumulator, exactly: a whole pixel is
   256, and each end gets the fraction it actually covers. */
static void add_span(int32_t x0, int32_t x1, int w)
{
    int i0, i1;

    if (x1 <= x0) return;
    if (x0 < 0) x0 = 0;
    if (x1 > (int32_t)((uint32_t)w << 16)) x1 = (int32_t)((uint32_t)w << 16);
    if (x1 <= x0) return;

    i0 = x0 >> 16;
    i1 = (x1 - 1) >> 16;

    if (i0 == i1) {
        g_acc[i0] += (uint32_t)((x1 - x0) >> 8);
        return;
    }

    g_acc[i0] += (uint32_t)((65536 - (x0 & 0xFFFF)) >> 8);
    for (i0++; i0 < i1; i0++) g_acc[i0] += 256;

    /*
     * How much of the LAST pixel is covered, as a distance from that
     * pixel's left edge rather than as the low bits of x1 - because
     * when a span ends exactly on a pixel boundary those low bits are
     * zero, and the pixel that is entirely covered gets none of it.
     * Every shape then loses its rightmost column, which is invisible
     * on anything organic and exactly one column wrong on a rectangle.
     */
    g_acc[i1] += (uint32_t)((x1 - (int32_t)((uint32_t)i1 << 16)) >> 8);
}

void raster_sweep(int x0, int y0, int w, int h, int even_odd,
                  raster_row_fn fn, void *ctx)
{
    int nactive = 0;
    int i, y;

    if (w <= 0 || h <= 0 || w > RASTER_MAX_W || h > MAX_ROWS) return;
    if (!g_nedges) return;

    /*
     * Bucket every edge by the row it starts in. Chaining through an
     * index array rather than sorting keeps this linear, which matters
     * because the alternative at four thousand edges is not.
     */
    for (i = 0; i < h; i++) g_bucket[i] = -1;

    for (i = 0; i < g_nedges; i++) {
        int row = (g_edges[i].ytop >> 16) - y0;

        if ((g_edges[i].ybot >> 16) - y0 < 0) continue;     /* above */
        if (row >= h) continue;                             /* below */
        if (row < 0) row = 0;

        g_next[i] = g_bucket[row];
        g_bucket[row] = i;
    }

    for (y = 0; y < h; y++) {
        int s;

        /* Whatever starts on this row joins the active list. */
        for (i = g_bucket[y]; i >= 0; i = g_next[i])
            if (nactive < MAX_EDGES) g_active[nactive++] = i;

        for (i = 0; i < w; i++) g_acc[i] = 0;

        for (s = 0; s < SUBROWS; s++) {
            int32_t sy = (int32_t)((((uint32_t)(y + y0)) << 16)
                                   + (uint32_t)((s * 65536 + 32768) / SUBROWS));
            int32_t hx[MAX_HITS];
            int      hd[MAX_HITS];
            int n = 0, k;

            for (k = 0; k < nactive && n < MAX_HITS; k++) {
                const struct edge *e = &g_edges[g_active[k]];
                int32_t ey0 = e->y0, ey1 = e->y1, ex0 = e->x0, ex1 = e->x1;
                int dir = 1;

                if (ey0 > ey1) {
                    int32_t t;

                    t = ey0; ey0 = ey1; ey1 = t;
                    t = ex0; ex0 = ex1; ex1 = t;
                    dir = -1;
                }

                /* Half-open, so a vertex shared by two edges is counted
                   once rather than twice or not at all. */
                if (sy < ey0 || sy >= ey1) continue;

                hx[n] = ex0 + (int32_t)(((int64_t)(ex1 - ex0) * (sy - ey0))
                                        / (ey1 - ey0));
                hx[n] -= (int32_t)((uint32_t)x0 << 16);
                hd[n] = dir;
                n++;
            }

            for (i = 1; i < n; i++) {
                int32_t vx = hx[i];
                int vd = hd[i];

                for (k = i - 1; k >= 0 && hx[k] > vx; k--) {
                    hx[k + 1] = hx[k];
                    hd[k + 1] = hd[k];
                }
                hx[k + 1] = vx;
                hd[k + 1] = vd;
            }

            {
                int wind = 0;
                int32_t start = 0;

                for (i = 0; i < n; i++) {
                    int was = wind;

                    /*
                     * Nonzero counts the directions and asks whether
                     * they cancel; even-odd only counts how many. The
                     * difference is a hole in an 'o' versus a hole in
                     * a five-pointed star, and both are wanted.
                     */
                    wind += even_odd ? 1 : hd[i];
                    if (even_odd) wind &= 1;

                    if (!was && wind) start = hx[i];
                    else if (was && !wind) add_span(start, hx[i], w);
                }
            }
        }

        for (i = 0; i < w; i++) {
            uint32_t v = g_acc[i] >> 2;         /* four sub-rows of 256 */

            g_cov[i] = (uint8_t)(v > 255 ? 255 : v);
        }

        fn(ctx, y + y0, x0, w, g_cov);

        /* Retire anything that ends before the next row begins. */
        {
            int keep = 0;
            int32_t next_y = (int32_t)((uint32_t)(y + y0 + 1) << 16);

            for (i = 0; i < nactive; i++)
                if (g_edges[g_active[i]].ybot > next_y)
                    g_active[keep++] = g_active[i];
            nactive = keep;
        }
    }
}
