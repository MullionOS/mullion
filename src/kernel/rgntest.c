/*
 * rgntest.c - regions, against a brute-force pixel grid.
 *
 * **THE GRID IS THE POINT.** A region operation can be wrong in two
 * ways that look nothing alike: it can cover the wrong pixels, or it can
 * cover the right ones in a form that is not canonical - overlapping
 * pieces, bands that should have merged, rectangles out of order. The
 * second kind draws correctly and then makes `EqualRgn` answer no to two
 * equal regions and `XOR` count a pixel twice.
 *
 * So every case here is checked twice: against a grid of booleans built
 * by ordinary set operations, and against the invariants region.h lists.
 * That pair is what a picture cannot give you, and it is the same
 * reasoning gfxtest.c uses for coverage - **the answer is arithmetic,
 * so compare it with arithmetic.**
 *
 * The algebra at the end is worth as much as the pictures: `a XOR b XOR
 * b == a` and `a AND a == a` hold for any a and b, and a combine that is
 * subtly wrong fails them without anybody having to draw the shape that
 * would have shown it.
 */

#include "region.h"
#include "serial.h"

#define G    48                 /* the grid is -G/2 .. G/2 on both axes */
#define OFF  (G / 2)

static uint8_t g_a[G][G], g_b[G][G], g_c[G][G];
static int g_pass, g_fail;

static void grid_clear(uint8_t g[G][G])
{
    int x, y;
    for (y = 0; y < G; y++) for (x = 0; x < G; x++) g[y][x] = 0;
}

static void grid_rect(uint8_t g[G][G], int l, int t, int r, int b)
{
    int x, y;
    for (y = 0; y < G; y++)
        for (x = 0; x < G; x++) {
            int px = x - OFF, py = y - OFF;
            g[y][x] = (uint8_t)(px >= l && px < r && py >= t && py < b);
        }
}

static void grid_op(uint8_t o[G][G], const uint8_t a[G][G],
                    const uint8_t b[G][G], int op)
{
    int x, y;
    for (y = 0; y < G; y++)
        for (x = 0; x < G; x++) {
            int ia = a[y][x], ib = b[y][x];
            switch (op) {
            case RGN_AND:  o[y][x] = (uint8_t)(ia && ib);  break;
            case RGN_OR:   o[y][x] = (uint8_t)(ia || ib);  break;
            case RGN_XOR:  o[y][x] = (uint8_t)(ia != ib);  break;
            default:       o[y][x] = (uint8_t)(ia && !ib); break;
            }
        }
}

/* The invariants region.h promises. A region that breaks one of these is
   drawing correctly and lying about everything else. */
static const char *canonical(const struct region *r)
{
    int i, i0 = 0;

    for (i = 0; i < r->count; i++) {
        const RECT *q = &r->rects[i];

        if (q->right <= q->left || q->bottom <= q->top)
            return "an empty rectangle is in the list";
        if (i) {
            const RECT *p = &r->rects[i - 1];

            if (q->top < p->top) return "not y-major";
            if (q->top == p->top) {
                if (q->bottom != p->bottom) return "one band, two bottoms";
                if (q->left < p->right) return "spans overlap or touch";
            } else if (q->top < p->bottom) {
                return "bands overlap in y";
            }
        }
    }

    while (i0 < r->count) {
        int i1 = i0, j0, j1, k, same = 1;

        while (i1 < r->count && r->rects[i1].top == r->rects[i0].top) i1++;
        j0 = i1;
        if (j0 >= r->count) break;
        j1 = j0;
        while (j1 < r->count && r->rects[j1].top == r->rects[j0].top) j1++;

        if (r->rects[i0].bottom == r->rects[j0].top && i1 - i0 == j1 - j0) {
            for (k = 0; k < i1 - i0; k++)
                if (r->rects[i0 + k].left  != r->rects[j0 + k].left
                 || r->rects[i0 + k].right != r->rects[j0 + k].right) same = 0;
            if (same) return "two adjacent bands with identical spans";
        }
        i0 = i1;
    }
    return NULL;
}

static void check(const char *what, const struct region *r,
                  const uint8_t want[G][G])
{
    const char *bad;
    int x, y;

    for (y = 0; y < G; y++)
        for (x = 0; x < G; x++)
            if (!!rgn_pt_in(r, x - OFF, y - OFF) != !!want[y][x]) {
                kprintf("rgn: FAIL %s - pixel %d,%d\n", what,
                        x - OFF, y - OFF);
                g_fail++;
                return;
            }

    bad = canonical(r);
    if (bad) {
        kprintf("rgn: FAIL %s - %s\n", what, bad);
        g_fail++;
        return;
    }
    g_pass++;
}

static int area_of(const struct region *r)
{
    int i, a = 0;

    for (i = 0; i < r->count; i++)
        a += (r->rects[i].right - r->rects[i].left)
           * (r->rects[i].bottom - r->rects[i].top);
    return a;
}

static void want(const char *what, int got, int expect)
{
    if (got == expect) { g_pass++; return; }
    kprintf("rgn: FAIL %s - got %d, wanted %d\n", what, got, expect);
    g_fail++;
}

void rgn_selftest(void)
{
    struct region a, b, c;
    int op;

    g_pass = g_fail = 0;
    rgn_init(&a); rgn_init(&b); rgn_init(&c);

    /* ---- every operator on two overlapping rectangles ------------- */
    rgn_set_rect(&a, -10, -10, 6, 6);
    rgn_set_rect(&b, -2, -2, 14, 14);
    grid_rect(g_a, -10, -10, 6, 6);
    grid_rect(g_b, -2, -2, 14, 14);
    for (op = RGN_AND; op <= RGN_DIFF; op++) {
        grid_op(g_c, g_a, g_b, op);
        rgn_combine(&c, &a, &b, op);
        check("overlapping rectangles", &c, g_c);
    }

    /* ---- and on two that do not touch ----------------------------- */
    rgn_set_rect(&b, 18, 18, 22, 22);
    grid_rect(g_b, 18, 18, 22, 22);
    for (op = RGN_AND; op <= RGN_DIFF; op++) {
        grid_op(g_c, g_a, g_b, op);
        rgn_combine(&c, &a, &b, op);
        check("disjoint rectangles", &c, g_c);
    }

    /*
     * **THE TWO COALESCING RULES, WHICH ARE THE CANONICAL FORM.** Two
     * rectangles that meet at an edge are ONE rectangle afterwards, side
     * by side or stacked - and a combine that merely covers the right
     * pixels gets both of these wrong while looking perfect.
     */
    rgn_set_rect(&a, 0, 0, 10, 10);
    rgn_set_rect(&b, 10, 0, 20, 10);
    rgn_combine(&c, &a, &b, RGN_OR);
    want("two rectangles side by side merge into one", c.count, 1);

    rgn_set_rect(&b, 0, 10, 10, 20);
    rgn_combine(&c, &a, &b, RGN_OR);
    want("two rectangles stacked merge into one", c.count, 1);

    /* ---- a hole, and dst aliasing a source ------------------------ */
    rgn_set_rect(&a, -16, -16, 16, 16);
    rgn_set_rect(&b, -4, -4, 4, 4);
    grid_rect(g_a, -16, -16, 16, 16);
    grid_rect(g_b, -4, -4, 4, 4);
    grid_op(g_c, g_a, g_b, RGN_DIFF);
    rgn_combine(&c, &a, &b, RGN_DIFF);
    check("a rectangle with a hole in it", &c, g_c);
    want("a hole is four bands", c.count, 4);

    /* `CombineRgn(h, h, other, op)` is how a program accumulates a clip,
       so writing into a source is the common call rather than a corner. */
    rgn_set_rect(&c, -16, -16, 16, 16);
    rgn_combine(&c, &c, &b, RGN_DIFF);
    check("the destination aliases a source", &c, g_c);

    /* ---- the algebra --------------------------------------------- */
    rgn_set_rect(&b, -4, -4, 20, 4);
    rgn_combine(&c, &a, &b, RGN_XOR);
    rgn_combine(&c, &c, &b, RGN_XOR);
    grid_rect(g_a, -16, -16, 16, 16);
    check("a XOR b XOR b is a", &c, g_a);

    rgn_combine(&c, &a, &a, RGN_AND);
    check("a AND a is a", &c, g_a);

    rgn_combine(&c, &a, &a, RGN_DIFF);
    grid_clear(g_c);
    check("a DIFF a is empty", &c, g_c);

    /* ---- many spans in one strip, which is what the operator is for */
    {
        struct region tooth;
        int k;

        rgn_init(&tooth);
        rgn_set_rect(&a, 0, 0, 0, 0);
        grid_clear(g_a);
        for (k = 0; k < 5; k++) {
            rgn_set_rect(&tooth, k * 4 - 12, -14, k * 4 - 10, 14);
            rgn_combine(&a, &a, &tooth, RGN_OR);
            grid_rect(g_b, k * 4 - 12, -14, k * 4 - 10, 14);
            grid_op(g_a, g_a, g_b, RGN_OR);
        }
        check("a comb of five teeth", &a, g_a);

        rgn_set_rect(&b, -16, -2, 16, 2);
        grid_rect(g_b, -16, -2, 16, 2);
        grid_op(g_c, g_a, g_b, RGN_AND);
        rgn_combine(&c, &a, &b, RGN_AND);
        check("the comb AND a bar", &c, g_c);

        grid_op(g_c, g_a, g_b, RGN_XOR);
        rgn_combine(&c, &a, &b, RGN_XOR);
        check("the comb XOR a bar", &c, g_c);
        rgn_free(&tooth);
    }

    /* ---- the scan conversion -------------------------------------- */
    {
        POINT tri[3];
        POINT star[5];
        static const int sx[5] = {   0, 13,  -8,   8, -13 };
        static const int sy[5] = { -14, 11,  -4,  -4,  11 };
        int alt, wind, k;

        tri[0].x = 0;  tri[0].y = 0;
        tri[1].x = 20; tri[1].y = 0;
        tri[2].x = 0;  tri[2].y = 20;
        rgn_from_polygon(&a, tri, 3, ALTERNATE);

        /*
         * 210, not 200. At row y the span is [0, 20-y), so the total is
         * 20+19+...+1 - the MATHEMATICAL area is 200 and the extra ten
         * are the half-open convention every other rectangle in GDI
         * already uses. A fill that agreed with geometry here would
         * disagree with Rectangle.
         */
        want("a right triangle covers 210", area_of(&a), 210);
        if (canonical(&a)) {
            kprintf("rgn: FAIL the triangle - %s\n", canonical(&a));
            g_fail++;
        } else g_pass++;

        /*
         * **THE TWO FILL RULES DIFFER ONLY ON A SHAPE THAT CROSSES
         * ITSELF**, which is why the check is a star and an inequality
         * rather than a number: under ALTERNATE the middle of a
         * five-pointed star is a hole and under WINDING it is solid, so
         * one area must be strictly smaller than the other. A test that
         * asked for a single number would pass with the rules swapped.
         */
        for (k = 0; k < 5; k++) {
            star[k].x = (int16_t)sx[k];
            star[k].y = (int16_t)sy[k];
        }
        rgn_from_polygon(&a, star, 5, ALTERNATE);
        alt = area_of(&a);
        rgn_from_polygon(&b, star, 5, WINDING);
        wind = area_of(&b);

        if (alt > 0 && alt < wind && !canonical(&a) && !canonical(&b))
            g_pass++;
        else {
            kprintf("rgn: FAIL a star - ALTERNATE %d, WINDING %d\n",
                    alt, wind);
            g_fail++;
        }
    }

    rgn_free(&a); rgn_free(&b); rgn_free(&c);
    kprintf("rgn: %d of %d checks passed\n", g_pass, g_pass + g_fail);
}
