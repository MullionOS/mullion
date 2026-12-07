/*
 * region.c - a shape that is not a rectangle.
 *
 * See region.h for why this waited twelve milestones and for the
 * canonical form every function here maintains. What follows is how the
 * combine actually works, because it is the only part that is not
 * obvious.
 *
 * **THE COMBINE IS DONE IN Y-STRIPS, NOT BY WALKING BANDS IN STEP.**
 * The classic algorithm walks both operands' band lists together,
 * splitting a band of one against a band of the other as it goes, and
 * it is fast and famously fiddly - the splitting, the coalescing and
 * the operator all interleave, so a mistake in one shows up as a wrong
 * answer in another.
 *
 * Here it is three separable steps instead:
 *
 *   1. Collect every band edge of BOTH operands. Those y values cut the
 *      plane into strips inside which neither region changes.
 *   2. For each strip, take the x-spans each operand has there and
 *      apply the operator to those two lists. That is a ONE-DIMENSIONAL
 *      problem, and a one-dimensional problem is one that can be
 *      checked on paper.
 *   3. Coalesce: a strip whose spans are identical to the strip above
 *      it is the same band, so the two merge.
 *
 * Step 2 is where the operator lives and it is the only place it lives.
 * Step 3 is where the canonical form is re-established and it is the
 * only place that is. Neither can be wrong in a way that looks like the
 * other, which is the whole reason for splitting them.
 *
 * The cost is O(bands_a + bands_b) strips times the spans in each, which
 * for the regions a 1993 application builds - a few dozen rectangles -
 * is nothing at all.
 */

#include "region.h"
#include "kalloc.h"
#include "serial.h"

#define SPAN_MAX  256           /* x-spans in one strip, per operand */

/* ------------------------------------------------------------------ */
/* The store                                                           */
/* ------------------------------------------------------------------ */

void rgn_init(struct region *r)
{
    r->count = 0;
    r->cap   = 0;
    r->rects = NULL;
    r->box.left = r->box.top = r->box.right = r->box.bottom = 0;
}

void rgn_free(struct region *r)
{
    if (r->rects) kfree(r->rects);
    rgn_init(r);
}

static int rgn_room(struct region *r, int need)
{
    RECT *bigger;
    int cap, i;

    if (need <= r->cap) return 1;
    if (need > RGN_MAX_RECTS) {
        kprintf("gdi: a region of %d rectangles is past the %d ceiling\n",
                need, RGN_MAX_RECTS);
        return 0;
    }

    cap = r->cap ? r->cap * 2 : 8;
    while (cap < need) cap *= 2;
    if (cap > RGN_MAX_RECTS) cap = RGN_MAX_RECTS;

    bigger = (RECT *)kalloc((size_t)cap * sizeof(RECT));
    if (!bigger) return 0;

    for (i = 0; i < r->count; i++) bigger[i] = r->rects[i];
    if (r->rects) kfree(r->rects);
    r->rects = bigger;
    r->cap   = cap;
    return 1;
}

/* The bounding box, recomputed from the rectangles. Kept rather than
   derived on demand because every operation starts by asking whether two
   regions can possibly meet, and that question is the box. */
static void rgn_rebox(struct region *r)
{
    int i;

    if (!r->count) {
        r->box.left = r->box.top = r->box.right = r->box.bottom = 0;
        return;
    }

    r->box = r->rects[0];
    for (i = 1; i < r->count; i++) {
        const RECT *q = &r->rects[i];

        if (q->left   < r->box.left)   r->box.left   = q->left;
        if (q->top    < r->box.top)    r->box.top    = q->top;
        if (q->right  > r->box.right)  r->box.right  = q->right;
        if (q->bottom > r->box.bottom) r->box.bottom = q->bottom;
    }
}

int rgn_set_rect(struct region *r, int l, int t, int rt, int b)
{
    if (l > rt) { int tmp = l; l = rt; rt = tmp; }
    if (t > b)  { int tmp = t; t = b;  b = tmp;  }

    if (l == rt || t == b) {            /* empty is a legal region */
        r->count = 0;
        rgn_rebox(r);
        return 1;
    }

    if (!rgn_room(r, 1)) return 0;
    r->rects[0].left   = (int16_t)l;
    r->rects[0].top    = (int16_t)t;
    r->rects[0].right  = (int16_t)rt;
    r->rects[0].bottom = (int16_t)b;
    r->count = 1;
    rgn_rebox(r);
    return 1;
}

int rgn_copy(struct region *dst, const struct region *src)
{
    int i;

    if (dst == src) return 1;
    if (!rgn_room(dst, src->count ? src->count : 1)) return 0;
    for (i = 0; i < src->count; i++) dst->rects[i] = src->rects[i];
    dst->count = src->count;
    dst->box   = src->box;
    return 1;
}

void rgn_offset(struct region *r, int dx, int dy)
{
    int i;

    for (i = 0; i < r->count; i++) {
        r->rects[i].left   = (int16_t)(r->rects[i].left   + dx);
        r->rects[i].top    = (int16_t)(r->rects[i].top    + dy);
        r->rects[i].right  = (int16_t)(r->rects[i].right  + dx);
        r->rects[i].bottom = (int16_t)(r->rects[i].bottom + dy);
    }
    if (r->count) {
        r->box.left   = (int16_t)(r->box.left   + dx);
        r->box.top    = (int16_t)(r->box.top    + dy);
        r->box.right  = (int16_t)(r->box.right  + dx);
        r->box.bottom = (int16_t)(r->box.bottom + dy);
    }
}

int rgn_kind(const struct region *r)
{
    if (!r->count) return NULLREGION;
    return r->count == 1 ? SIMPLEREGION : COMPLEXREGION;
}

/* ------------------------------------------------------------------ */
/* Asking                                                              */
/* ------------------------------------------------------------------ */

int rgn_pt_in(const struct region *r, int x, int y)
{
    int i;

    if (x < r->box.left || x >= r->box.right
        || y < r->box.top || y >= r->box.bottom) return 0;

    for (i = 0; i < r->count; i++) {
        const RECT *q = &r->rects[i];

        if (y < q->top) return 0;       /* y-major: past it already */
        if (y >= q->bottom) continue;
        if (x >= q->left && x < q->right) return 1;
    }
    return 0;
}

int rgn_rect_in(const struct region *r, const RECT *rc)
{
    int i;

    if (rc->right <= rc->left || rc->bottom <= rc->top) return 0;
    if (rc->right <= r->box.left || rc->left >= r->box.right
        || rc->bottom <= r->box.top || rc->top >= r->box.bottom) return 0;

    /* **ANY overlap, not containment**, which is what the call means and
       is the one thing about it that gets assumed the other way. */
    for (i = 0; i < r->count; i++) {
        const RECT *q = &r->rects[i];

        if (rc->right  <= q->left || rc->left >= q->right)  continue;
        if (rc->bottom <= q->top  || rc->top  >= q->bottom) continue;
        return 1;
    }
    return 0;
}

int rgn_equal(const struct region *a, const struct region *b)
{
    int i;

    /* **THE CANONICAL FORM IS WHAT MAKES THIS A COMPARISON.** Two
       regions covering the same pixels have the same rectangles in the
       same order, so there is nothing to compute. */
    if (a->count != b->count) return 0;
    for (i = 0; i < a->count; i++) {
        if (a->rects[i].left   != b->rects[i].left)   return 0;
        if (a->rects[i].top    != b->rects[i].top)    return 0;
        if (a->rects[i].right  != b->rects[i].right)  return 0;
        if (a->rects[i].bottom != b->rects[i].bottom) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* The combine                                                         */
/* ------------------------------------------------------------------ */

/* The x-spans a region occupies in the strip [top, bottom), which is
   assumed not to cross any band edge. Sorted and disjoint, because the
   source is. */
static int spans_at(const struct region *r, int top, int16_t *out, int max)
{
    int i, n = 0;

    for (i = 0; i < r->count && n + 2 <= max; i++) {
        const RECT *q = &r->rects[i];

        if (q->top > top) break;        /* y-major */
        if (q->bottom <= top) continue;
        out[n++] = q->left;
        out[n++] = q->right;
    }
    return n / 2;
}

/*
 * **THE OPERATOR, AND IT IS ONE DIMENSION.** Walk the two span lists
 * together over the union of their edges; at each step the interval
 * between one edge and the next is either in A, in B, both or neither,
 * and the operator says whether it is in the answer. Adjacent intervals
 * that are both in are emitted as one span, which is where "two that
 * met at an edge are one rectangle" comes from.
 */
static int span_combine(const int16_t *a, int na, const int16_t *b, int nb,
                        int op, int16_t *out, int max)
{
    int ia = 0, ib = 0, n = 0;
    int open = 0;                       /* a span is being accumulated */
    int16_t start = 0;

    for (;;) {
        int16_t edge;
        int in_a, in_b, want;

        /* The next edge of either list. */
        if (ia < na * 2 && ib < nb * 2)
            edge = a[ia] < b[ib] ? a[ia] : b[ib];
        else if (ia < na * 2) edge = a[ia];
        else if (ib < nb * 2) edge = b[ib];
        else break;

        while (ia < na * 2 && a[ia] == edge) ia++;
        while (ib < nb * 2 && b[ib] == edge) ib++;

        /* After consuming the edges at this x, an odd index means the
           list is inside a span. */
        in_a = ia & 1;
        in_b = ib & 1;

        switch (op) {
        case RGN_AND:  want = in_a && in_b;  break;
        case RGN_OR:   want = in_a || in_b;  break;
        case RGN_XOR:  want = in_a != in_b;  break;
        case RGN_DIFF: want = in_a && !in_b; break;
        default:       want = in_a;          break;
        }

        if (want && !open) { start = edge; open = 1; }
        else if (!want && open) {
            if (n + 2 > max) return -1;
            out[n++] = start;
            out[n++] = edge;
            open = 0;
        }
    }

    return n / 2;
}

int rgn_combine(struct region *dst, const struct region *a,
                const struct region *b, int op)
{
    static int16_t sa[SPAN_MAX * 2], sb[SPAN_MAX * 2], so[SPAN_MAX * 2];
    static int16_t prev[SPAN_MAX * 2];
    /*
     * **STATIC FOR THE REASON ITS FOUR NEIGHBOURS ARE**, which this one
     * was left out of: 4096 rectangles of two edges each is sixteen
     * kilobytes, and thread 0's boot stack is sixteen kilobytes. It
     * overflowed by about five hundred bytes on every boot since 16.22
     * and nothing noticed, because what sat under the stack was the
     * LAST entry of the direct map's page directory - the top two
     * megabytes of a four gigabyte map, which is memory no machine
     * here has and nothing ever touches.
     *
     * 16.53's stack guard is what found it, on its first boot, having
     * been added for a different overflow entirely. See "The stack that
     * ran into the page tables".
     */
    static int16_t ys[RGN_MAX_RECTS * 2];
    struct region tmp;
    int nprev = 0, prev_top = 0, i, ok = 1;
    int ny = 0;

    if (op == RGN_COPY) return rgn_copy(dst, a) ? rgn_kind(dst) : RGN_ERROR;

    /*
     * **THE RESULT IS BUILT SEPARATELY BECAUSE dst MAY BE a OR b.**
     * `CombineRgn(h, h, other, RGN_AND)` is the ordinary way a program
     * accumulates a clip, so writing into dst as we read from it is not
     * a corner case to refuse - it is the common call.
     */
    rgn_init(&tmp);

    /* ---- 1. every band edge of both operands ---------------------- */
    for (i = 0; i < a->count; i++) {
        ys[ny++] = a->rects[i].top;
        ys[ny++] = a->rects[i].bottom;
    }
    for (i = 0; i < b->count && ny + 2 <= (int)(sizeof ys / sizeof ys[0]);
         i++) {
        ys[ny++] = b->rects[i].top;
        ys[ny++] = b->rects[i].bottom;
    }

    /* Sort and unique. Insertion sort: the lists arrive nearly ordered
       and are short, and a comparison sort here would be the only
       function in this file with a second failure mode. */
    for (i = 1; i < ny; i++) {
        int16_t v = ys[i];
        int j = i - 1;

        while (j >= 0 && ys[j] > v) { ys[j + 1] = ys[j]; j--; }
        ys[j + 1] = v;
    }
    {
        int w = 0;
        for (i = 0; i < ny; i++)
            if (!w || ys[w - 1] != ys[i]) ys[w++] = ys[i];
        ny = w;
    }

    /* ---- 2 and 3. a strip at a time, coalescing as we go ---------- */
    for (i = 0; i + 1 < ny && ok; i++) {
        int top = ys[i];
        int nsa = spans_at(a, top, sa, SPAN_MAX * 2);
        int nsb = spans_at(b, top, sb, SPAN_MAX * 2);
        int nso = span_combine(sa, nsa, sb, nsb, op, so, SPAN_MAX * 2);
        int same, k;

        if (nso < 0) { ok = 0; break; }

        /*
         * **COALESCING IS WHY THE PREVIOUS STRIP IS HELD BACK.** A strip
         * is only emitted once something different follows it, because
         * until then it might still be growing downwards - and two bands
         * with identical spans are one band by the canonical form.
         */
        same = (nprev == nso * 2);
        for (k = 0; same && k < nso * 2; k++)
            if (prev[k] != so[k]) same = 0;

        if (same && nprev) continue;    /* the band just got taller */

        if (nprev) {
            for (k = 0; k < nprev; k += 2) {
                if (!rgn_room(&tmp, tmp.count + 1)) { ok = 0; break; }
                tmp.rects[tmp.count].left   = prev[k];
                tmp.rects[tmp.count].top    = (int16_t)prev_top;
                tmp.rects[tmp.count].right  = prev[k + 1];
                tmp.rects[tmp.count].bottom = (int16_t)top;
                tmp.count++;
            }
        }

        for (k = 0; k < nso * 2; k++) prev[k] = so[k];
        nprev = nso * 2;
        prev_top = top;
    }

    /* The last strip, which nothing followed. */
    if (ok && nprev) {
        int k;
        for (k = 0; k < nprev; k += 2) {
            if (!rgn_room(&tmp, tmp.count + 1)) { ok = 0; break; }
            tmp.rects[tmp.count].left   = prev[k];
            tmp.rects[tmp.count].top    = (int16_t)prev_top;
            tmp.rects[tmp.count].right  = prev[k + 1];
            tmp.rects[tmp.count].bottom = ys[ny - 1];
            tmp.count++;
        }
    }

    if (!ok) { rgn_free(&tmp); return RGN_ERROR; }

    rgn_rebox(&tmp);

    /* Now dst may be overwritten: nothing reads a or b again. */
    rgn_free(dst);
    *dst = tmp;
    return rgn_kind(dst);
}

/* ------------------------------------------------------------------ */
/* A polygon                                                           */
/* ------------------------------------------------------------------ */

/*
 * Scan-converted a row at a time, which is what makes the fill mode a
 * property of the crossing count rather than of the shape.
 *
 * **ALTERNATE AND WINDING DIFFER ONLY IN HOW A CROSSING IS COUNTED**,
 * and the difference is visible on anything self-intersecting: a
 * five-pointed star is a ring under ALTERNATE and solid under WINDING.
 * 12.14's rasteriser had to get the same pair right for glyph outlines,
 * where the nonzero rule is what makes the counter of an 'o' a hole.
 *
 * One row of the region per scanline, coalesced by the same rule the
 * combine uses - so a polygon with parallel sides comes out as few
 * rectangles rather than one per row.
 */
struct crossing {
    int16_t x;
    int16_t dir;
};

int rgn_from_polygon(struct region *r, const POINT *pts, int n, int mode)
{
    struct crossing cross[SPAN_MAX * 2];
    int16_t so[SPAN_MAX * 2], prev[SPAN_MAX * 2];
    int nprev = 0, prev_top = 0;
    int top = 0, bottom = 0, i, y, ok = 1;

    r->count = 0;
    rgn_rebox(r);
    if (n < 3 || !pts) return 1;        /* not a polygon; empty is legal */

    top = bottom = pts[0].y;
    for (i = 1; i < n; i++) {
        if (pts[i].y < top)    top = pts[i].y;
        if (pts[i].y > bottom) bottom = pts[i].y;
    }

    for (y = top; y < bottom && ok; y++) {
        int nc = 0, nso = 0, k, wind = 0;

        /*
         * Every edge crossing the horizontal line through the CENTRE of
         * this row. The half is what stops a vertex landing exactly on
         * a row boundary from being counted twice - the same reason a
         * scanline rasteriser samples between the lines rather than on
         * them.
         */
        for (i = 0; i < n; i++) {
            const POINT *p0 = &pts[i];
            const POINT *p1 = &pts[(i + 1) % n];
            int y0 = p0->y, y1 = p1->y, dir = 1;
            int x;

            if (y0 == y1) continue;     /* horizontal edges never cross */
            if (y0 > y1) {
                const POINT *sw = p0; p0 = p1; p1 = sw;
                y0 = p0->y; y1 = p1->y;
                dir = -1;
            }
            if (y < y0 || y >= y1) continue;

            /* x where the edge meets this row, rounded down. */
            x = p0->x + (int)(((long)(p1->x - p0->x) * (y - y0))
                              / (y1 - y0));

            if (nc >= SPAN_MAX * 2) { ok = 0; break; }
            cross[nc].x   = (int16_t)x;
            cross[nc].dir = (int16_t)dir;
            nc++;
        }
        if (!ok) break;

        /* Sort the crossings by x. */
        for (i = 1; i < nc; i++) {
            struct crossing v = cross[i];
            int j = i - 1;

            while (j >= 0 && cross[j].x > v.x) { cross[j + 1] = cross[j]; j--; }
            cross[j + 1] = v;
        }

        /* Turn crossings into spans, by the fill rule. */
        for (i = 0; i + 1 < nc; i++) {
            int inside;

            if (mode == WINDING) {
                wind += cross[i].dir;
                inside = wind != 0;
            } else {
                inside = (i & 1) == 0;
            }

            if (!inside || cross[i].x == cross[i + 1].x) continue;
            if (nso + 2 > SPAN_MAX * 2) { ok = 0; break; }

            /* Merge with the span before it when they touch, which is
               the canonical form's "two that met at an edge are one". */
            if (nso && so[nso - 1] == cross[i].x)
                so[nso - 1] = cross[i + 1].x;
            else {
                so[nso++] = cross[i].x;
                so[nso++] = cross[i + 1].x;
            }
        }
        if (!ok) break;

        /* Coalesce with the row above, exactly as the combine does. */
        {
            int same = (nprev == nso);

            for (k = 0; same && k < nso; k++)
                if (prev[k] != so[k]) same = 0;
            if (same && nprev) continue;

            if (nprev) {
                for (k = 0; k < nprev; k += 2) {
                    if (!rgn_room(r, r->count + 1)) { ok = 0; break; }
                    r->rects[r->count].left   = prev[k];
                    r->rects[r->count].top    = (int16_t)prev_top;
                    r->rects[r->count].right  = prev[k + 1];
                    r->rects[r->count].bottom = (int16_t)y;
                    r->count++;
                }
            }
            for (k = 0; k < nso; k++) prev[k] = so[k];
            nprev = nso;
            prev_top = y;
        }
    }

    if (ok && nprev) {
        int k;
        for (k = 0; k < nprev; k += 2) {
            if (!rgn_room(r, r->count + 1)) { ok = 0; break; }
            r->rects[r->count].left   = prev[k];
            r->rects[r->count].top    = (int16_t)prev_top;
            r->rects[r->count].right  = prev[k + 1];
            r->rects[r->count].bottom = (int16_t)bottom;
            r->count++;
        }
    }

    if (!ok) { r->count = 0; rgn_rebox(r); return 0; }
    rgn_rebox(r);
    return 1;
}
