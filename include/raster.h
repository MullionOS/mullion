#ifndef RASTER_H
#define RASTER_H

#include "types.h"

/*
 * The scanline rasteriser, shared.
 *
 * Milestone 12.13 wrote one of these for glyphs. 12.14 needs the same thing
 * for paths, and a second copy of a fill rule is the kind of
 * duplication that ends with the two disagreeing about a corner case
 * nobody looks at - so the algorithm lives here once and both use it.
 * The font tests from 12.13 are what make that refactor safe: if this
 * still passes them, the glyphs still come out the same.
 *
 * EVERYTHING IS 16.16 FIXED POINT, y increasing downward, because the
 * kernel touches no floating point register anywhere. See cpu.c.
 *
 * The method: flatten curves to edges, then for each row of pixels take
 * four sub-scanlines, find where the edges cross each, and accumulate
 * coverage along the row with EXACT horizontal overlap. Sampling both
 * directions would need sixteen samples for the same result and would
 * still quantise a vertical edge to four levels; the horizontal
 * overlap is arithmetic and free.
 */

#define RASTER_MAX_W    4096

void raster_begin(void);
void raster_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1);
void raster_quad(int32_t x0, int32_t y0, int32_t cx, int32_t cy,
                 int32_t x1, int32_t y1);
void raster_cubic(int32_t x0, int32_t y0, int32_t c1x, int32_t c1y,
                  int32_t c2x, int32_t c2y, int32_t x1, int32_t y1);

int  raster_edges(void);
void raster_bounds(int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1);

/* One row of coverage, 0 to 255, covering x in [x0, x0 + w). */
typedef void (*raster_row_fn)(void *ctx, int y, int x0, int w,
                              const uint8_t *cov);

/*
 * Sweep the edges over a rectangle given in whole pixels. The edges are
 * used exactly as given, so the caller decides where the origin is: a
 * glyph translates them to its own bitmap, a path leaves them in
 * surface coordinates.
 *
 * `even_odd` picks the fill rule. Nonzero is what fonts and most
 * drawing want - it is what makes the inner contour of an 'o' a hole
 * only when it runs the opposite way round. Even-odd is what SVG and
 * PostScript offer as an alternative and what a self-intersecting star
 * needs.
 */
void raster_sweep(int x0, int y0, int w, int h, int even_odd,
                  raster_row_fn fn, void *ctx);

#endif
