/*
 * gfxtest.c - the acceptance check for the software rasteriser.
 *
 * An antialiased pixel has no single right answer - two correct
 * rasterisers disagree about the edge of a shape - so this checks the
 * things that ARE exactly defined and are wrong for every wrong
 * implementation:
 *
 * - THE AREA. Total coverage over a shape is its area, whatever the
 *   antialiasing does at the boundary, and it does not care where the
 *   shape sits relative to the pixel grid. A rectangle 4 by 3 covers
 *   twelve pixels' worth of ink at any offset, and a fill rule that
 *   leaks or a coordinate scaled twice fails that immediately.
 * - THE COMPOSITE. Half-transparent red over opaque blue is one
 *   specific number, worked out by hand below rather than by running
 *   the code being tested.
 * - THE FILL RULE. Two overlapping squares cover different areas under
 *   nonzero and under even-odd, and both areas are arithmetic.
 * - THE CLIP. Nothing outside it may be touched, which is checked by
 *   looking at what is still untouched afterwards.
 */

#include "gfx.h"
#include "serial.h"

#define W   64
#define H   64

static uint32_t g_bits[W * H];
static struct surface g_surf;
static struct gfx_path g_path;

static int g_pass, g_fail;

static void ok(const char *what, int cond)
{
    if (cond) g_pass++;
    else {
        kprintf("gfx: %s, FAILED\n", what);
        g_fail++;
    }
}

static void clear(void)
{
    int i;

    for (i = 0; i < W * H; i++) g_bits[i] = 0;
    g_surf.pixels = g_bits;
    g_surf.w = W;
    g_surf.h = H;
    g_surf.stride = W;
}

/* Total alpha, in whole pixels: the area of whatever was drawn. */
static int ink(void)
{
    uint32_t sum = 0;
    int i;

    for (i = 0; i < W * H; i++) sum += (g_bits[i] >> 24) & 0xFF;
    return (int)(sum / 255);
}

static int near(int got, int want, int slack)
{
    int d = got - want;

    if (d < 0) d = -d;
    if (d <= slack) return 1;

    kprintf("gfx: got %d, wanted %d give or take %d\n", got, want, slack);
    return 0;
}

#define FX(v)   ((int32_t)((v) * 65536))

/* ------------------------------------------------------------------ */

static void test_fill(void)
{
    /* A rectangle on whole pixels: every pixel inside is the colour,
       every pixel outside is untouched, and nothing is in between. */
    clear();
    gfx_begin(&g_path);
    gfx_add_rect(&g_path, FX(8), FX(10), FX(20), FX(12));
    gfx_fill(&g_surf, &g_path, NULL, 0xFF204080, 0, NULL);

    ok("a whole-pixel rectangle has exactly the right area",
       ink() == 20 * 12);
    ok("a pixel inside it is the colour asked for",
       g_bits[15 * W + 15] == 0xFF204080);
    ok("a pixel outside it is untouched", g_bits[9 * W + 15] == 0);
    ok("the pixel just inside the edge is solid",
       ((g_bits[10 * W + 8] >> 24) & 0xFF) == 255);

    /*
     * The same rectangle moved half a pixel. The area is identical -
     * that is the point - and the edges are now partly covered, which
     * is the antialiasing doing its job. A rasteriser that rounds
     * coordinates to whole pixels passes the first test and fails this
     * one.
     */
    clear();
    gfx_begin(&g_path);
    gfx_add_rect(&g_path, FX(8) + 32768, FX(10) + 32768, FX(20), FX(12));
    gfx_fill(&g_surf, &g_path, NULL, 0xFF204080, 0, NULL);

    ok("a half-pixel offset does not change the area",
       near(ink(), 20 * 12, 1));
    ok("an edge pixel is half covered",
       near((int)((g_bits[15 * W + 8] >> 24) & 0xFF), 128, 3));

    /* A circle, whose area is known to anybody with a ruler. */
    clear();
    gfx_begin(&g_path);
    gfx_add_circle(&g_path, FX(32), FX(32), FX(20));
    gfx_fill(&g_surf, &g_path, NULL, 0xFF000000, 0, NULL);

    /* pi * 400 = 1256.6 */
    ok("a circle encloses pi r squared", near(ink(), 1257, 12));
    ok("the middle of the circle is solid",
       ((g_bits[32 * W + 32] >> 24) & 0xFF) == 255);
    ok("the corner of the surface is not", g_bits[0] == 0);
}

static void test_fill_rule(void)
{
    /*
     * Two squares overlapping in a 5 by 5 patch. Under the nonzero rule
     * the result is their union, 175 pixels. Under even-odd the overlap
     * is crossed twice and so is outside the shape, leaving 150.
     *
     * This is the one test that would pass with the rules swapped if it
     * only checked one of them.
     */
    clear();
    gfx_begin(&g_path);
    gfx_add_rect(&g_path, FX(10), FX(10), FX(10), FX(10));
    gfx_add_rect(&g_path, FX(15), FX(15), FX(10), FX(10));
    gfx_fill(&g_surf, &g_path, NULL, 0xFF000000, 0, NULL);
    ok("nonzero fills the union of two squares", near(ink(), 175, 1));

    clear();
    gfx_fill(&g_surf, &g_path, NULL, 0xFF000000, 1, NULL);
    ok("even-odd leaves the overlap empty", near(ink(), 150, 1));
    ok("the overlap really is empty", g_bits[17 * W + 17] == 0);
}

static void test_composite(void)
{
    /*
     * Half-transparent red over opaque blue, worked out by hand:
     *
     *   the source premultiplies to alpha 128, red 128
     *   the inverse alpha is 127
     *   alpha   128 + 255*127/255 = 255
     *   red     128 + 0
     *   green   0
     *   blue    0   + 255*127/255 = 127
     *
     * so the answer is 0xFF80007F and nothing else.
     */
    clear();
    gfx_fill_rect(&g_surf, 0, 0, W, H, 0xFF0000FF, NULL);

    gfx_begin(&g_path);
    gfx_add_rect(&g_path, FX(10), FX(10), FX(20), FX(20));
    gfx_fill(&g_surf, &g_path, NULL, 0x80FF0000, 0, NULL);

    ok("half-transparent red over blue is exactly right",
       g_bits[20 * W + 20] == 0xFF80007F);
    ok("outside the shape the blue is untouched",
       g_bits[5 * W + 5] == 0xFF0000FF);

    /* Fully transparent paint must change nothing at all. */
    gfx_fill(&g_surf, &g_path, NULL, 0x00FF0000, 0, NULL);
    ok("a fully transparent fill changes nothing",
       g_bits[20 * W + 20] == 0xFF80007F);
}

static void test_clip(void)
{
    struct gfx_rect clip;

    clip.x0 = 20; clip.y0 = 20;
    clip.x1 = 30; clip.y1 = 30;

    clear();
    gfx_begin(&g_path);
    gfx_add_rect(&g_path, FX(0), FX(0), FX(64), FX(64));
    gfx_fill(&g_surf, &g_path, NULL, 0xFF000000, 0, &clip);

    ok("a clipped fill covers exactly the clip", ink() == 100);
    ok("inside the clip is painted",
       ((g_bits[25 * W + 25] >> 24) & 0xFF) == 255);
    ok("one pixel outside the clip is not", g_bits[19 * W + 25] == 0);
    ok("the far corner is not", g_bits[63 * W + 63] == 0);

    /* And the rectangle fast path has to honour it too. */
    clear();
    gfx_fill_rect(&g_surf, 0, 0, W, H, 0xFF000000, &clip);
    ok("the rectangle fast path honours the clip", ink() == 100);
}

static void test_transform(void)
{
    struct gfx_matrix m;

    /*
     * A ten by ten square, rotated. Rotation preserves area, so the
     * answer is a hundred whichever angle is used - which catches a
     * transform applied to one axis and not the other, or applied
     * twice.
     */
    clear();
    gfx_begin(&g_path);
    gfx_add_rect(&g_path, FX(-5), FX(-5), FX(10), FX(10));

    gfx_identity(&m);
    gfx_rotate(&m, 30);
    gfx_translate(&m, FX(32), FX(32));
    gfx_fill(&g_surf, &g_path, &m, 0xFF000000, 0, NULL);
    ok("rotation preserves area", near(ink(), 100, 4));

    /* And scaling multiplies it by the square of the factor. */
    clear();
    gfx_identity(&m);
    gfx_scale(&m, FX(2), FX(2));
    gfx_translate(&m, FX(32), FX(32));
    gfx_fill(&g_surf, &g_path, &m, 0xFF000000, 0, NULL);
    ok("scaling by two quadruples the area", near(ink(), 400, 4));
}

static void test_image(void)
{
    static uint32_t src[4];
    struct image img;

    /* Four pixels, blown up to sixteen. Each quadrant must be one
       source pixel, and which one says whether the sampling is right
       way up and right way round. */
    src[0] = 0xFF112233;
    src[1] = 0xFF445566;
    src[2] = 0xFF778899;
    src[3] = 0xFFAABBCC;
    img.pixels = src;
    img.w = 2;
    img.h = 2;

    clear();
    gfx_draw_image(&g_surf, &img, 10, 10, 4, 4, NULL);

    ok("the top left of a scaled image is the top left pixel",
       g_bits[10 * W + 10] == 0xFF112233 && g_bits[11 * W + 11] == 0xFF112233);
    ok("the top right is the second pixel",
       g_bits[10 * W + 12] == 0xFF445566);
    ok("the bottom left is the third",
       g_bits[12 * W + 10] == 0xFF778899);
    ok("the bottom right is the fourth",
       g_bits[13 * W + 13] == 0xFFAABBCC);
    ok("nothing outside the destination was touched",
       g_bits[10 * W + 14] == 0 && g_bits[9 * W + 10] == 0);
}

static void test_stroke(void)
{
    /*
     * A line twenty long and four wide, with a round cap at each end.
     * The rectangle is eighty pixels and the two half-discs together
     * make one disc of radius two, so the answer is 80 + pi*4 = 92.6.
     */
    clear();
    gfx_begin(&g_path);
    gfx_move_to(&g_path, FX(20), FX(32));
    gfx_line_to(&g_path, FX(40), FX(32));
    gfx_stroke(&g_surf, &g_path, NULL, FX(4), 0xFF000000, NULL);

    ok("a stroked line has the area of its rectangle plus its caps",
       near(ink(), 93, 5));
    ok("the middle of the stroke is solid",
       ((g_bits[32 * W + 30] >> 24) & 0xFF) == 255);
    ok("well away from it is untouched", g_bits[20 * W + 30] == 0);

    /* Overlapping strokes must merge rather than cancel, which is what
       the nonzero rule is for and what an even-odd fill would ruin. */
    clear();
    gfx_begin(&g_path);
    gfx_move_to(&g_path, FX(20), FX(32));
    gfx_line_to(&g_path, FX(40), FX(32));
    gfx_move_to(&g_path, FX(30), FX(22));
    gfx_line_to(&g_path, FX(30), FX(42));
    gfx_stroke(&g_surf, &g_path, NULL, FX(4), 0xFF000000, NULL);

    ok("crossing strokes do not cancel where they overlap",
       ((g_bits[32 * W + 30] >> 24) & 0xFF) == 255);
}

/* A shape in the log, which is the check that can be read by eye. */
static void show(void)
{
    static const char shades[] = " .:-=+*#%@";
    char line[W + 1];
    int y, x;

    clear();
    gfx_begin(&g_path);
    gfx_add_circle(&g_path, FX(16), FX(9), FX(8));
    gfx_add_rect(&g_path, FX(4), FX(4), FX(24), FX(10));
    gfx_fill(&g_surf, &g_path, NULL, 0xFF000000, 1, NULL);

    for (y = 0; y < 18; y++) {
        for (x = 0; x < 32; x++)
            line[x] = shades[((g_bits[y * W + x] >> 24) & 0xFF) * 9 / 255];
        line[32] = 0;
        kprintf("gfx: |%s|\n", line);
    }
}

void gfx_selftest(void)
{
    g_pass = 0;
    g_fail = 0;

    test_fill();
    test_fill_rule();
    test_composite();
    test_clip();
    test_transform();
    test_image();
    test_stroke();

    kprintf("gfx: a circle punched out of a rectangle, even-odd:\n");
    show();

    kprintf("gfx: %d of %d checks passed\n", g_pass, g_pass + g_fail);
}
