#ifndef GFX_H
#define GFX_H

#include "types.h"
#include "image.h"

/*
 * The software rasteriser: the rendering path, not a fallback.
 *
 * There is no GPU driver in this kernel and there is not going to be
 * one - see "The GPU" in CLAUDE.md, where that is argued out. So this
 * is where every pixel a browser ever draws comes from, and the design
 * follows from that rather than from what a 1993 GDI needed:
 *
 * - ANTIALIASED. The chrome is aliased because 3.x was aliased and the
 *   chrome is a carbon copy. Page content is not chrome.
 * - PREMULTIPLIED ALPHA everywhere, which makes compositing a multiply
 *   and an add instead of a divide. See image.h.
 * - PATHS with lines, quadratics and cubics, under an affine
 *   transform. Cubics because everything except TrueType uses them.
 * - FIXED POINT, because the kernel touches no floating point register.
 *
 * What is not here yet, and each is a decision rather than an
 * oversight: gradients and image patterns as paint sources, the
 * Porter-Duff operators beyond source-over, non-rectangular clipping,
 * and filtered image sampling - scaling is nearest-neighbour, which is
 * visibly blocky when enlarging a photograph.
 */

struct surface {
    uint32_t *pixels;                   /* premultiplied ARGB */
    int       w, h;
    int       stride;                   /* in pixels, not bytes */
};

struct gfx_rect { int x0, y0, x1, y1; };

/*
 * An affine transform, 16.16 fixed point:
 *
 *      x' = a*x + c*y + e
 *      y' = b*x + d*y + f
 *
 * which is the order every 2D graphics library states it in, and the
 * transpose of the order a mathematician would.
 */
struct gfx_matrix { int32_t a, b, c, d, e, f; };

void gfx_identity(struct gfx_matrix *m);
void gfx_translate(struct gfx_matrix *m, int32_t x, int32_t y);
void gfx_scale(struct gfx_matrix *m, int32_t sx, int32_t sy);
void gfx_rotate(struct gfx_matrix *m, int degrees);
void gfx_concat(struct gfx_matrix *out, const struct gfx_matrix *a,
                const struct gfx_matrix *b);

#define GFX_MAX_VERBS   2048
#define GFX_MAX_POINTS  4096

#define GFX_MOVE    0
#define GFX_LINE    1
#define GFX_QUAD    2
#define GFX_CUBIC   3
#define GFX_CLOSE   4

struct gfx_path {
    uint8_t verb[GFX_MAX_VERBS];
    int32_t x[GFX_MAX_POINTS];          /* 16.16, in user space */
    int32_t y[GFX_MAX_POINTS];
    int     nverbs, npoints;
};

void gfx_begin(struct gfx_path *p);
void gfx_move_to(struct gfx_path *p, int32_t x, int32_t y);
void gfx_line_to(struct gfx_path *p, int32_t x, int32_t y);
void gfx_quad_to(struct gfx_path *p, int32_t cx, int32_t cy,
                 int32_t x, int32_t y);
void gfx_cubic_to(struct gfx_path *p, int32_t c1x, int32_t c1y,
                  int32_t c2x, int32_t c2y, int32_t x, int32_t y);
void gfx_close(struct gfx_path *p);

void gfx_add_rect(struct gfx_path *p, int32_t x, int32_t y,
                  int32_t w, int32_t h);
/* Four cubics, which is the standard approximation and is closer to a
   circle than a pixel at any size this will ever draw. */
void gfx_add_circle(struct gfx_path *p, int32_t cx, int32_t cy, int32_t r);

/*
 * Fill, antialiased, source-over. `colour` is straight ARGB - the
 * premultiply happens here, so callers name colours the way people do.
 * A NULL matrix means the identity and a NULL clip means the whole
 * surface.
 */
void gfx_fill(struct surface *s, const struct gfx_path *p,
              const struct gfx_matrix *m, uint32_t colour, int even_odd,
              const struct gfx_rect *clip);

/*
 * Stroke, by turning the outline into a fillable shape: a quadrilateral
 * along each segment and a disc at each join. That gives round caps and
 * round joins and nothing else, which is the one combination that needs
 * no special cases at a corner - mitres and bevels can come when
 * something asks for them.
 */
void gfx_stroke(struct surface *s, const struct gfx_path *p,
                const struct gfx_matrix *m, int32_t width, uint32_t colour,
                const struct gfx_rect *clip);

/* The fast path: no antialiasing to do, so no rasteriser to run. */
void gfx_fill_rect(struct surface *s, int x, int y, int w, int h,
                   uint32_t colour, const struct gfx_rect *clip);

/*
 * An image, scaled to fit the destination rectangle. Nearest neighbour,
 * which is honest about being the cheap one: enlarging a photograph
 * with it looks blocky, and a filtered sampler is the obvious next
 * thing here.
 */
void gfx_draw_image(struct surface *s, const struct image *img,
                    int x, int y, int w, int h, const struct gfx_rect *clip);

void gfx_selftest(void);

#endif
