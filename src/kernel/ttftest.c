/*
 * ttftest.c - the acceptance check for the font engine.
 *
 * Checked against fontTools, which is somebody else's implementation of
 * the same specification, for the same reason the ciphers are checked
 * against published vectors: a parser checked against a second parser I
 * also wrote proves only that the same mistake was made twice.
 *
 * The outline hash is the sharp instrument here. It covers every
 * coordinate and every on-curve flag of a glyph, composites expanded,
 * so it catches a delta decoded with the wrong sign, a repeat count
 * misread, a composite offset applied to the wrong axis, or a point
 * dropped from the middle of a contour - none of which change the point
 * count and all of which would otherwise show up as a letter that looks
 * very slightly wrong at one size.
 *
 * The rasteriser is checked differently, because there is no single
 * right answer for an antialiased pixel: two correct rasterisers
 * disagree at the edges. What IS well defined is the area of the shape,
 * so the total coverage has to come out near the shoelace area of the
 * outline - which catches a fill rule that leaks, a winding direction
 * backwards, or a curve flattened to the wrong place.
 */

#include "ttf.h"
#include "serial.h"

struct ttftest_glyph {
    uint32_t codepoint;
    uint16_t glyph;
    int32_t  advance;
    int32_t  ncontours;
    int32_t  npoints;
    uint32_t hash;
    int32_t  area;
    int32_t  composite;
};

struct ttftest_kern { uint16_t left, right; int32_t value; };

extern const uint16_t ttftest_upem;
extern const uint16_t ttftest_num_glyphs;
extern const int16_t  ttftest_ascender;
extern const int16_t  ttftest_descender;
extern const struct ttftest_glyph ttftest_glyphs[];
extern const int ttftest_nglyphs;
extern const struct ttftest_kern ttftest_kerns[];
extern const int ttftest_nkerns;
extern const struct ttftest_kern ttftest_nokerns[];
extern const int ttftest_nnokerns;

static int g_pass, g_fail;

static void ok(const char *what, int cond)
{
    if (cond) g_pass++;
    else {
        kprintf("ttf: %s, FAILED\n", what);
        g_fail++;
    }
}

static void eq(const char *what, int32_t got, int32_t want)
{
    if (got == want) g_pass++;
    else {
        kprintf("ttf: %s is %d, wanted %d, FAILED\n", what, got, want);
        g_fail++;
    }
}

/* The same hash the generator computes, over what we parsed. */
static uint32_t outline_hash(const struct ttf_outline *o)
{
    uint32_t h = 2166136261u;
    int i;

    for (i = 0; i < o->npoints; i++) {
        uint32_t v[3];
        int k;

        v[0] = (uint32_t)o->x[i];
        v[1] = (uint32_t)o->y[i];
        v[2] = o->on[i] ? 1u : 0u;

        for (k = 0; k < 3; k++) h = (h ^ v[k]) * 16777619u;
    }

    return h;
}

static uint32_t ink_of(const struct ttf_bitmap *b)
{
    uint32_t sum = 0;
    int i, n = b->w * b->h;

    for (i = 0; i < n; i++) sum += b->pixels[i];
    return sum / 255;
}

/* ------------------------------------------------------------------ */

static void test_utf8(void)
{
    static const struct {
        const char *bytes;
        int len;
        int want;                   /* the code point, or -1 to refuse */
        const char *what;
    } cases[] = {
        { "A",                  1, 0x41,    "one byte" },
        { "\xC3\xA9",           2, 0xE9,    "two bytes" },
        { "\xE2\x82\xAC",       3, 0x20AC,  "three bytes" },
        { "\xF0\x90\x8C\x80",   4, 0x10300, "four bytes" },
        { "\xC0\x80",           2, -1,      "an overlong nul" },
        { "\xC1\xBF",           2, -1,      "an overlong seven-bit value" },
        { "\xE0\x80\x80",       3, -1,      "an overlong three-byte form" },
        { "\xF0\x80\x80\x80",   4, -1,      "an overlong four-byte form" },
        { "\xED\xA0\x80",       3, -1,      "a surrogate" },
        { "\xF5\x80\x80\x80",   4, -1,      "a code point past Unicode" },
        { "\xE2\x82",           2, -1,      "a truncated sequence" },
        { "\xE2\x41\x41",       3, -1,      "a bad continuation byte" },
        { "\x80",               1, -1,      "a lone continuation byte" },
        { "\xFE",               1, -1,      "a byte that never appears" },
    };
    int i;

    for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
        const char *p = cases[i].bytes;
        int got = utf8_next(&p, cases[i].bytes + cases[i].len);

        if (got == cases[i].want) {
            g_pass++;
        } else {
            kprintf("ttf: utf-8 %s gave %d, wanted %d, FAILED\n",
                    cases[i].what, got, cases[i].want);
            g_fail++;
        }
    }
}

/*
 * A letter, in the log. The font and the icons in this project are
 * ASCII art that generates C; this is the same idea run backwards, and
 * it is the one check whose result can be confirmed by looking at it.
 */
static void show_glyph(const struct ttf *f, uint32_t cp, int px)
{
    static struct ttf_bitmap bm;
    static const char shades[] = " .:-=+*#%@";
    char line[TTF_MAX_W + 1];
    int row, col;

    if (ttf_render(f, ttf_glyph(f, cp), px, &bm) != 0) return;
    if (!bm.w || !bm.h || bm.w >= TTF_MAX_W) return;

    kprintf("ttf: U+%04x at %d pixels, %dx%d, bearing %d %d\n",
            cp, px, bm.w, bm.h, bm.left, bm.top);

    for (row = 0; row < bm.h; row++) {
        for (col = 0; col < bm.w; col++)
            line[col] = shades[bm.pixels[row * bm.w + col] * 9 / 255];
        line[bm.w] = 0;
        kprintf("ttf: |%s|\n", line);
    }
}

void ttf_selftest(const uint8_t *data, uint32_t len)
{
    static struct ttf f;
    static struct ttf_outline o;
    static struct ttf_bitmap bm;
    int i;

    g_pass = 0;
    g_fail = 0;

    if (!data || !len) {
        kprintf("ttf: no font module, text check skipped\n");
        return;
    }

    if (ttf_open(&f, data, len) != 0) {
        kprintf("ttf: the font would not open, FAILED\n");
        return;
    }

    eq("units per em", f.units_per_em, ttftest_upem);
    eq("glyph count", f.num_glyphs, ttftest_num_glyphs);
    eq("ascender", f.ascender, ttftest_ascender);
    eq("descender", f.descender, ttftest_descender);

    for (i = 0; i < ttftest_nglyphs; i++) {
        const struct ttftest_glyph *want = &ttftest_glyphs[i];
        uint16_t g = ttf_glyph(&f, want->codepoint);

        if (g != want->glyph) {
            kprintf("ttf: U+%04x is glyph %u, wanted %u, FAILED\n",
                    want->codepoint, g, want->glyph);
            g_fail++;
            continue;
        }
        g_pass++;

        if (ttf_advance(&f, g) != want->advance) {
            kprintf("ttf: U+%04x advance %d, wanted %d, FAILED\n",
                    want->codepoint, ttf_advance(&f, g), want->advance);
            g_fail++;
        } else {
            g_pass++;
        }

        if (!want->npoints) continue;           /* a space has no outline */

        if (ttf_outline(&f, g, &o) != 0) {
            kprintf("ttf: U+%04x would not decode, FAILED\n",
                    want->codepoint);
            g_fail++;
            continue;
        }

        if (o.ncontours != want->ncontours || o.npoints != want->npoints) {
            kprintf("ttf: U+%04x has %d contours and %d points, wanted "
                    "%d and %d, FAILED\n", want->codepoint,
                    o.ncontours, o.npoints, want->ncontours, want->npoints);
            g_fail++;
            continue;
        }
        g_pass++;

        if (outline_hash(&o) != want->hash) {
            kprintf("ttf: U+%04x outline hash %08x, wanted %08x, FAILED\n",
                    want->codepoint, outline_hash(&o), want->hash);
            g_fail++;
        } else {
            g_pass++;
        }

        /*
         * And the area. Coverage is in pixels; the reference is in
         * square font units, so it scales by the square of the size.
         */
        if (want->area && ttf_render(&f, g, 64, &bm) == 0) {
            int64_t expect = (int64_t)want->area * 64 * 64
                           / ((int64_t)ttftest_upem * ttftest_upem);
            int64_t got = ink_of(&bm);
            int64_t diff = got - expect;

            if (diff < 0) diff = -diff;

            /* Five per cent. Two correct rasterisers differ at the
               edges of a shape, and a glyph at this size has a lot of
               edge relative to its area. */
            if (expect > 0 && diff * 20 <= expect) {
                g_pass++;
            } else {
                kprintf("ttf: U+%04x inked %d pixels, the outline encloses "
                        "%d, FAILED\n", want->codepoint,
                        (int)got, (int)expect);
                g_fail++;
            }
        }
    }

    for (i = 0; i < ttftest_nkerns; i++) {
        const struct ttftest_kern *k = &ttftest_kerns[i];
        int got = ttf_kern(&f, k->left, k->right);

        if (got == k->value) {
            g_pass++;
        } else {
            kprintf("ttf: kern %u/%u is %d, wanted %d, FAILED\n",
                    k->left, k->right, got, k->value);
            g_fail++;
        }
    }

    for (i = 0; i < ttftest_nnokerns; i++)
        ok("a pair with no kerning returns zero",
           ttf_kern(&f, ttftest_nokerns[i].left,
                    ttftest_nokerns[i].right) == 0);

    /*
     * Ink should grow with the square of the size. This catches a
     * scale applied once instead of twice, or applied to the outline
     * but not the bitmap - neither of which any fixed-size check would
     * notice.
     */
    {
        uint16_t g = ttf_glyph(&f, 'A');
        int64_t small, large;

        ttf_render(&f, g, 24, &bm);
        small = ink_of(&bm);
        ttf_render(&f, g, 48, &bm);
        large = ink_of(&bm);

        ok("ink grows with the square of the size",
           large > small * 7 / 2 && large < small * 9 / 2);
    }

    /*
     * A counter is a hole, and it has to actually be empty. The
     * nonzero winding rule is what makes the inner contour of an 'o'
     * subtract rather than add; get it wrong and the letter fills in,
     * which is a bug every fill routine has had at least once.
     */
    {
        uint16_t g = ttf_glyph(&f, 'o');

        if (ttf_render(&f, g, 48, &bm) == 0 && bm.w > 4 && bm.h > 4) {
            ok("the counter of an 'o' is empty",
               bm.pixels[(bm.h / 2) * bm.w + bm.w / 2] == 0);
            ok("the stem of an 'o' is not",
               bm.pixels[(bm.h / 2) * bm.w + 1] > 128);
        }
    }

    /* Kerning has to actually move the pen: "AV" is narrower than the
       two advances added up, and that is the whole point of it. */
    {
        int kerned = text_width(&f, "AV", 32);
        int plain = (ttf_advance(&f, ttf_glyph(&f, 'A'))
                     + ttf_advance(&f, ttf_glyph(&f, 'V'))) * 32
                    / f.units_per_em;

        ok("kerning pulls 'AV' together", kerned < plain);
    }

    test_utf8();

    show_glyph(&f, 'A', 16);
    show_glyph(&f, 0x00E9, 16);         /* a composite, accent and all */

    kprintf("ttf: %d of %d checks passed\n", g_pass, g_pass + g_fail);
}
