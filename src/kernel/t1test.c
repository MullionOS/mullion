/*
 * t1test.c - t1.c checked at boot, against a font whose every outline is
 * arithmetic.
 *
 * Adobe's own Type 1 fonts are checked against fontTools on the host by
 * tools/t1check.sh, and cannot be in this tree. What the boot asks is the
 * same questions of tools/mkt1.py's MullionTest, which uses on purpose the
 * operators Symbol and Zapf Dingbats never do - flex, hint replacement,
 * div, a multiple master blend and seac - so that each is asked SOMEWHERE
 * a fault in it costs a bit.
 */

#include "t1.h"
#include "ttf.h"
#include "serial.h"

extern const uint8_t t1test_font[];
extern const uint32_t t1test_font_len;

static struct ttf_outline g_o;
static struct ttf_bitmap g_bm;

static uint16_t named(const struct ttf *f, const char *want)
{
    int g, i, len;

    for (g = 0; g < f->num_glyphs; g++) {
        const char *n = t1_glyph_name(f, (uint16_t)g, &len);

        if (!n) continue;
        for (i = 0; i < len && want[i] && n[i] == want[i]; i++) ;
        if (i == len && !want[i]) return (uint16_t)g;
    }
    return 0xFFFF;
}

/* Whether the outline is exactly these points, x y on, in order. */
static int is(const struct ttf_outline *o, const int *pts, int n)
{
    int i;

    if (o->npoints != n) return 0;
    for (i = 0; i < n; i++)
        if (o->x[i] != pts[3 * i] || o->y[i] != pts[3 * i + 1] ||
            o->on[i] != pts[3 * i + 2]) return 0;
    return 1;
}

static int outline_of(const struct ttf *f, const char *name)
{
    uint16_t g = named(f, name);

    return g != 0xFFFF && t1_outline(f, g, &g_o) == 0;
}

/* Ink at `px`, in whole pixels. */
static int area(const struct ttf *f, const char *name, int px)
{
    uint32_t sum = 0;
    int i;

    if (ttf_render(f, named(f, name), px, &g_bm) != 0) return -1;
    for (i = 0; i < g_bm.w * g_bm.h; i++) sum += g_bm.pixels[i];
    return (int)((sum + 127) / 255);
}

void t1_selftest(void)
{
    static struct ttf f;
    static const int square[] = { 50, 0, 1, 450, 0, 1, 450, 400, 1, 50, 400, 1 };
    static const int flex[] = { 100, 0, 1, 150, 50, 2, 250, 50, 2, 300, 50, 1,
                                350, 50, 2, 450, 50, 2, 500, 0, 1, 100, 0, 1 };
    static const int hint[] = { 100, 0, 1, 300, 0, 1, 300, 200, 1, 100, 200, 1 };
    static const int aacute[] = { 20, 0, 1, 580, 0, 1, 580, 700, 1, 20, 700, 1,
                                  200, 800, 1, 333, 800, 1, 333, 900, 1 };
    int bits = 0, score = 0, a;

    /* 0: it opens, as a symbol font of ten glyphs at 1000 to the em. */
    bits++;
    if (t1_open(&f, t1test_font, t1test_font_len) != 0) {
        kprintf("t1: selftest WRONG, the test font did not open\n");
        return;
    }
    if (f.units_per_em == 1000 && f.num_glyphs == 10 && f.symbol &&
        f.win_ascent == 900 && f.win_descent == 100) score |= 1 << 0;

    /* 1: its own encoding maps a code to the glyph it names, and a code
       it leaves alone to .notdef. */
    bits++;
    if (t1_glyph(&f, 68) == named(&f, "square") && t1_glyph(&f, 90) == 0)
        score |= 1 << 1;

    /* 2: lines, from the hsbw's sidebearing, and the width. */
    bits++;
    if (outline_of(&f, "square") && is(&g_o, square, 4) &&
        g_o.ncontours == 1 && t1_advance(&f, named(&f, "square")) == 500)
        score |= 1 << 2;

    /* 3: flex, through OtherSubrs 1, 2 and 0: two curves out of seven
       points, the first of them the reference point and not drawn. */
    bits++;
    if (outline_of(&f, "flex") && is(&g_o, flex, 8)) score |= 1 << 3;

    /* 4: hint replacement through OtherSubr 3, whose result `pop` hands
       to callsubr - a wrong count is a subroutine that never returns. */
    bits++;
    if (outline_of(&f, "hint") && is(&g_o, hint, 4)) score |= 1 << 4;

    /* 5: div, 2000 over 3, kept in fractions and rounded once - which
       is 667 where an integer quotient is 666. */
    bits++;
    if (outline_of(&f, "divide") && g_o.npoints == 3 && g_o.x[1] == 667)
        score |= 1 << 5;

    /* 6: a blend, OtherSubr 14, at the WeightVector [0.25 0.75]:
       100 + 0.75 x 200. */
    bits++;
    if (outline_of(&f, "blend") && g_o.npoints >= 1 && g_o.x[0] == 250)
        score |= 1 << 6;

    /* 7: seac: the base where it is, and the accent's sidebearing point
       adx from the composite's - 180 + 20 - 100 to its origin. */
    bits++;
    if (outline_of(&f, "Aacute") && g_o.ncontours == 2 &&
        is(&g_o, aacute, 7) && t1_advance(&f, named(&f, "Aacute")) == 600)
        score |= 1 << 7;

    /* 8: rasterised, a square 400 units on a side at 100 pixels to the
       em is 1600 pixels of ink. */
    bits++;
    a = area(&f, "square", 100);
    if (a >= 1584 && a <= 1616) score |= 1 << 8;

    /* 9: and a circle of radius 400 is pi x 40 x 40, 5027 - its cubics
       drawn as lines would be a diamond of 3200. */
    bits++;
    a = area(&f, "disc", 100);
    if (a >= 4927 && a <= 5127) score |= 1 << 9;

    /* 10: ttf.c asks t1.c for a Type 1 face's widths and outlines. */
    bits++;
    if (ttf_advance(&f, named(&f, "disc")) == 1000 &&
        ttf_outline(&f, named(&f, "disc"), &g_o) == 0 && g_o.npoints == 13)
        score |= 1 << 10;

    t1_close(&f);
    if (score == (1 << bits) - 1)
        kprintf("t1: selftest OK, %d of %d\n", score, (1 << bits) - 1);
    else
        kprintf("t1: selftest WRONG, %d of %d\n", score, (1 << bits) - 1);
}
