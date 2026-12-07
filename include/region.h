#ifndef WIN311_REGION_H
#define WIN311_REGION_H

#include "types.h"

/*
 * Regions: a shape that is not a rectangle, as a set of rectangles.
 *
 * **THIS IS THE OLDEST DEFERRED DECISION IN THE PROJECT.** Milestone 4
 * shipped one clip rectangle and said so: "promote to a y-sorted band
 * list only when overlapping windows force it". Milestone 5 named what
 * that costs - "an invalidated window also invalidates the windows above
 * it and everything repaints back to front; that is the redundancy the
 * band list would remove" - and 16.10's RoundRect leaned on it again,
 * filling spans "because there is nothing to flood into".
 *
 * What finally forced it was neither of those. It was the measurement:
 * **eight of the twenty-four shipped applications want a region and
 * cannot have one**, which is level with the registry on applications
 * and larger in entry points. Counting entry points ranks the registry
 * first because it is five calls with one name each; counting
 * SUBSYSTEMS puts regions beside it. That is the same width-versus-depth
 * distinction this file has recorded three times, arriving from the
 * direction that favours the thing already deferred twelve milestones.
 *
 * ---------------------------------------------------------------------
 *
 * **THE CANONICAL FORM IS THE WHOLE DESIGN**, and every operation here
 * exists to re-establish it rather than merely to produce a correct set
 * of pixels:
 *
 *   - Rectangles are sorted y-major, then x.
 *   - They are grouped into BANDS: every rectangle in a band has the
 *     same top and the same bottom.
 *   - Within a band they are disjoint, sorted, and never touch - two
 *     that met at an edge are one rectangle.
 *   - Two vertically adjacent bands never have identical span lists -
 *     those are one band.
 *
 * A set of rectangles covering the right pixels is not enough. Without
 * the invariant `EqualRgn` has to compare areas rather than bytes,
 * `PtInRegion` cannot stop early, and XOR produces overlapping pieces
 * that count twice. **The canonical form is what makes the operations
 * cheap AND what makes them agree with each other.**
 */

/* CombineRgn's modes, with the SDK's numbering. */
#define RGN_AND     1
#define RGN_OR      2
#define RGN_XOR     3
#define RGN_DIFF    4
#define RGN_COPY    5

/* What CombineRgn and the clip calls answer. */
#define RGN_ERROR       0
#define NULLREGION      1
#define SIMPLEREGION    2
#define COMPLEXREGION   3

/* SetPolyFillMode. */
#define ALTERNATE   1
#define WINDING     2

/*
 * **THE CEILING IS ANNOUNCED RATHER THAN SILENT**, which is this
 * project's rule for a limit chosen here: a polygon with a thousand
 * self-intersections is a region with thousands of rectangles, and a
 * region that grew without bound would take the heap with it. Refusing
 * with a line in the log is what lets the failure be read.
 */
#define RGN_MAX_RECTS   4096

struct region {
    int   count;                /* rectangles in use */
    int   cap;                  /* rectangles allocated */
    RECT *rects;
    RECT  box;                  /* the bounding box, empty when count is 0 */
};

/* A region owns its rectangles. `rgn_free` gives them back; a region
   with no rectangles is empty and is legal. */
void rgn_init(struct region *r);
void rgn_free(struct region *r);

/* Replace the region with one rectangle, or with nothing when the
   rectangle is empty. Zero when there was no memory. */
int  rgn_set_rect(struct region *r, int l, int t, int rt, int b);

/* dst = a OP b. `dst` may alias `a` or `b`. Answers one of the
   NULLREGION / SIMPLEREGION / COMPLEXREGION codes, or RGN_ERROR. */
int  rgn_combine(struct region *dst, const struct region *a,
                 const struct region *b, int op);

int  rgn_copy(struct region *dst, const struct region *src);
void rgn_offset(struct region *r, int dx, int dy);

int  rgn_pt_in(const struct region *r, int x, int y);
int  rgn_rect_in(const struct region *r, const RECT *rc);
int  rgn_equal(const struct region *a, const struct region *b);

/* The complexity code for a region as it stands. */
int  rgn_kind(const struct region *r);

/*
 * A polygon, scan-converted into a region. `mode` is ALTERNATE or
 * WINDING, and the difference is visible on any self-intersecting
 * shape - a five-pointed star is a ring under ALTERNATE and solid
 * under WINDING, which is the pair 12.14's rasteriser already had to get
 * right for glyphs.
 */
int  rgn_from_polygon(struct region *r, const POINT *pts, int n, int mode);

/* The boot check: the algebra against a brute-force grid, and the
   canonical form against the invariants above. */
void rgn_selftest(void);

#endif
