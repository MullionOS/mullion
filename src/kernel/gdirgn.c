/*
 * gdirgn.c - the region as a GDI object: the handle, the fills, and
 * the polygons that share its scan conversion.
 *
 * **THE ALGEBRA IS NOT IN HERE**, and that split is deliberate rather
 * than tidy. `region.c` knows about rectangles and set operations and
 * nothing else - no handle, no DC, no brush - which is what let it be
 * compiled against a brute-force pixel grid on the host and checked
 * exhaustively before a line of this file existed. A region that is
 * wrong is wrong in the algebra; a region that is in the wrong place is
 * wrong here; and keeping them apart is what stops one looking like the
 * other.
 */

#include "gdiobj.h"
#include "prdc.h"
#include "metafile.h"
#include "region.h"
#include "serial.h"

/* ------------------------------------------------------------------ */
/* The handle                                                          */
/* ------------------------------------------------------------------ */

struct region *gdi_region_of(HRGN h)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)h, OBJ_REGION);

    return o ? &o->u.rgn : NULL;
}

static HRGN rgn_new(struct region **out)
{
    struct gdi_obj *o;
    HGDIOBJ h = obj_alloc(OBJ_REGION, &o);

    if (!h) { *out = NULL; return 0; }
    rgn_init(&o->u.rgn);
    *out = &o->u.rgn;
    return (HRGN)h;
}

HRGN CreateRectRgn(int l, int t, int r, int b)
{
    struct region *rg;
    HRGN h = rgn_new(&rg);

    if (!h) return 0;
    if (!rgn_set_rect(rg, l, t, r, b)) { DeleteObject((HGDIOBJ)h); return 0; }
    return h;
}

HRGN CreateRectRgnIndirect(const RECT *rc)
{
    if (!rc) return 0;
    return CreateRectRgn(rc->left, rc->top, rc->right, rc->bottom);
}

HRGN CreatePolygonRgn(const POINT *pts, int n, int mode)
{
    struct region *rg;
    HRGN h = rgn_new(&rg);

    if (!h) return 0;
    if (!rgn_from_polygon(rg, pts, n, mode)) {
        DeleteObject((HGDIOBJ)h);
        return 0;
    }
    return h;
}

/*
 * **SetRectRgn REPLACES A REGION IN PLACE AND DOES NOT MAKE ONE**,
 * which is the whole reason it exists: a program that narrows a clip on
 * every WM_PAINT would otherwise create and destroy a handle per paint.
 * MSHEARTS and PROGMAN both use it that way.
 */
BOOL SetRectRgn(HRGN h, int l, int t, int r, int b)
{
    struct region *rg = gdi_region_of(h);

    return rg ? (BOOL)rgn_set_rect(rg, l, t, r, b) : 0;
}

int CombineRgn(HRGN hdst, HRGN ha, HRGN hb, int op)
{
    struct region *dst = gdi_region_of(hdst);
    struct region *a = gdi_region_of(ha);
    struct region *b = gdi_region_of(hb);
    struct region empty;
    int rc;

    if (!dst || !a) return RGN_ERROR;

    /*
     * **THE SECOND SOURCE MAY BE NULL FOR RGN_COPY**, which is how a
     * program duplicates a region, and passing it on as a null pointer
     * would be a fault rather than a copy. An empty region is the right
     * stand-in and costs nothing, because nothing in the algebra treats
     * "no rectangles" as a special case.
     */
    if (!b) {
        rgn_init(&empty);
        rc = rgn_combine(dst, a, &empty, op);
        rgn_free(&empty);
        return rc;
    }

    return rgn_combine(dst, a, b, op);
}

int OffsetRgn(HRGN h, int dx, int dy)
{
    struct region *rg = gdi_region_of(h);

    if (!rg) return RGN_ERROR;
    rgn_offset(rg, dx, dy);
    return rgn_kind(rg);
}

BOOL PtInRegion(HRGN h, int x, int y)
{
    struct region *rg = gdi_region_of(h);

    return rg ? (BOOL)rgn_pt_in(rg, x, y) : 0;
}

BOOL RectInRegion(HRGN h, const RECT *rc)
{
    struct region *rg = gdi_region_of(h);

    return (rg && rc) ? (BOOL)rgn_rect_in(rg, rc) : 0;
}

BOOL EqualRgn(HRGN a, HRGN b)
{
    struct region *ra = gdi_region_of(a), *rb = gdi_region_of(b);

    return (ra && rb) ? (BOOL)rgn_equal(ra, rb) : 0;
}

int GetRgnBox(HRGN h, RECT *out)
{
    struct region *rg = gdi_region_of(h);

    if (!rg || !out) return RGN_ERROR;
    *out = rg->box;
    return rgn_kind(rg);
}

/* ------------------------------------------------------------------ */
/* Drawing one                                                         */
/* ------------------------------------------------------------------ */

/*
 * A region's rectangles are filled through the ordinary logical path,
 * so the mapping, the clip and the raster operation all apply exactly
 * as they do to FillRect. The rectangles are disjoint by the canonical
 * form, so no pixel is painted twice - which matters for R2_XORPEN,
 * where painting twice is painting nothing.
 */
static int fill_region(struct dc *d, struct region *rg, struct gdi_obj *brush)
{
    int i, x, y;

    if (d->pr_vec) { prdc_fill_rgn(d, rg, brush); return 1; }

    for (i = 0; i < rg->count; i++) {
        const RECT *q = &rg->rects[i];

        for (y = q->top; y < q->bottom; y++)
            for (x = q->left; x < q->right; x++) {
                int32_t pat = brush_pixel(d, brush, x, y);
                if (pat >= 0) dc_plot(d, x, y, (uint32_t)pat);
            }
    }
    return 1;
}

BOOL FillRgn(HDC hdc, HRGN h, HBRUSH hbr)
{
    struct dc *d = dc_get(hdc);
    struct region *rg = gdi_region_of(h);
    struct gdi_obj *brush = obj_get(hbr, OBJ_BRUSH);

    if (!d || !rg || !brush) return 0;
    return (BOOL)fill_region(d, rg, brush);
}

BOOL PaintRgn(HDC hdc, HRGN h)
{
    struct dc *d = dc_get(hdc);

    return d ? FillRgn(hdc, h, d->brush) : 0;
}

BOOL InvertRgn(HDC hdc, HRGN h)
{
    struct dc *d = dc_get(hdc);
    struct region *rg = gdi_region_of(h);
    int i;

    if (!d || !rg) return 0;

    for (i = 0; i < rg->count; i++) {
        const RECT *q = &rg->rects[i];

        PatBlt(hdc, q->left, q->top, q->right - q->left,
               q->bottom - q->top, DSTINVERT);
    }
    return 1;
}

/*
 * **THE FRAME IS THE REGION MINUS ITS EROSION**, and the erosion is
 * computed honestly rather than by the two-translate trick that looks
 * equivalent and is not.
 *
 * Eroding horizontally by w ought to be "intersect the region with
 * itself shifted left by w and right by w". That is right for a single
 * span and WRONG for two: spans [0,10) and [12,20) eroded by 3 give
 * [3,7) and [15,17), but the two extreme translates also agree on
 * [9,13), which is inside the gap. So every offset in the range is
 * intersected, not only the ends - which for the widths FrameRgn is
 * actually called with is a handful of combines and is exactly right.
 */
BOOL FrameRgn(HDC hdc, HRGN h, HBRUSH hbr, int w, int hgt)
{
    struct region *rg = gdi_region_of(h);
    struct dc *d = dc_get(hdc);
    struct gdi_obj *brush = obj_get(hbr, OBJ_BRUSH);
    struct region eroded, shifted, frame;
    int k, ok = 1;

    if (!d || !rg || !brush) return 0;
    if (w < 0) w = -w;
    if (hgt < 0) hgt = -hgt;
    if (!w && !hgt) return 1;

    rgn_init(&eroded);
    rgn_init(&shifted);
    rgn_init(&frame);

    if (!rgn_copy(&eroded, rg)) ok = 0;

    for (k = -w; ok && k <= w; k++) {
        if (!k) continue;
        if (!rgn_copy(&shifted, rg)) { ok = 0; break; }
        rgn_offset(&shifted, k, 0);
        if (rgn_combine(&eroded, &eroded, &shifted, RGN_AND) == RGN_ERROR)
            ok = 0;
    }
    for (k = -hgt; ok && k <= hgt; k++) {
        if (!k) continue;
        if (!rgn_copy(&shifted, rg)) { ok = 0; break; }
        rgn_offset(&shifted, 0, k);
        if (rgn_combine(&eroded, &eroded, &shifted, RGN_AND) == RGN_ERROR)
            ok = 0;
    }

    if (ok && rgn_combine(&frame, rg, &eroded, RGN_DIFF) != RGN_ERROR)
        fill_region(d, &frame, brush);
    else
        ok = 0;

    rgn_free(&eroded);
    rgn_free(&shifted);
    rgn_free(&frame);
    return (BOOL)ok;
}

/* ------------------------------------------------------------------ */
/* Polygons                                                            */
/* ------------------------------------------------------------------ */

/*
 * **A POLYGON IS FILLED THROUGH A REGION AND OUTLINED WITH THE PEN**,
 * which is what makes it one function rather than two: the interior is
 * exactly `CreatePolygonRgn` of the same points, so there is one scan
 * conversion in this kernel and not a second one that eventually
 * disagrees with the first about a vertex.
 *
 * The fill mode is DC state, because SetPolyFillMode says so - it is
 * not an argument, and a program sets it once and draws many.
 */
BOOL Polygon(HDC hdc, const POINT *pts, int n)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *brush;
    struct region rg;
    int i;

    if (!d || !pts || n < 2) return 0;

    /*
     * **A POLYGON RECORDS AS A POLYGON.** Letting it fall through to
     * the MoveTo and LineTo pair below would record an OUTLINE and
     * nothing else: the fill happens above those calls, so a metafile
     * built that way plays back hollow. The points go in forwards,
     * because an array is copied rather than pushed.
     */
    if (d->meta) {
        uint16_t head[1];

        head[0] = (uint16_t)n;
        meta_record_parts(d->meta, META_POLYGON, head, 1,
                          pts, n * (int)sizeof(POINT), NULL, 0);
        return 1;
    }

    if (d->pr_vec) { prdc_polygon(d, pts, n); return 1; }

    brush = obj_get(d->brush, OBJ_BRUSH);
    if (brush) {
        rgn_init(&rg);
        if (rgn_from_polygon(&rg, pts, n, d->poly_fill))
            fill_region(d, &rg, brush);
        rgn_free(&rg);
    }

    /* The outline closes, which is the whole difference from Polyline. */
    MoveTo(hdc, pts[n - 1].x, pts[n - 1].y);
    for (i = 0; i < n; i++) LineTo(hdc, pts[i].x, pts[i].y);
    return 1;
}

BOOL Polyline(HDC hdc, const POINT *pts, int n)
{
    struct dc *d = dc_get(hdc);
    int i;

    if (!pts || n < 2) return 0;

    if (d && d->meta) {
        uint16_t head[1];

        head[0] = (uint16_t)n;
        meta_record_parts(d->meta, META_POLYLINE, head, 1,
                          pts, n * (int)sizeof(POINT), NULL, 0);
        return 1;
    }
    if (d && d->pr_vec) {
        prdc_polyline(d, pts, n);
        d->pos.x = pts[n - 1].x;
        d->pos.y = pts[n - 1].y;
        return 1;
    }

    MoveTo(hdc, pts[0].x, pts[0].y);
    for (i = 1; i < n; i++) LineTo(hdc, pts[i].x, pts[i].y);
    return 1;
}

int SetPolyFillMode(HDC hdc, int mode)
{
    struct dc *d = dc_get(hdc);
    int prev;

    if (!d || (mode != ALTERNATE && mode != WINDING)) return 0;
    prev = d->poly_fill;
    d->poly_fill = mode;
    rec1(d, META_SETPOLYFILLMODE, mode);
    return prev;
}

int GetPolyFillMode(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    return d ? d->poly_fill : 0;
}
