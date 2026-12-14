/*
 * hinttest.c - the boot's check of the hinting interpreter, ttfhint.c.
 *
 * Every glyph in hinttest_gen.c hinted here and its points hashed the way
 * tools/mkhinttest.py hashed FreeType's: the same text in the three
 * Liberation faces at six sizes, three composites among them. A hash
 * names every coordinate of every point, so one point a sixty-fourth of
 * a pixel from where FreeType put it fails its row - which is what makes
 * this a check rather than a count of glyphs that came back.
 *
 * tools/hintcheck.sh is the wider instrument - every glyph of all twelve
 * faces at ten sizes, against the library itself - and this is the
 * piece of it a kernel can carry.
 */

#include "hinttest.h"
#include "serial.h"

static struct ttf_outline g_o;

static uint32_t fnv_word(uint32_t h, int32_t v)
{
    uint32_t u = (uint32_t)v;
    int i;

    for (i = 0; i < 4; i++) {
        h ^= (u >> (8 * i)) & 0xFF;
        h *= 0x01000193u;
    }
    return h;
}

void hinttest_run(const struct ttf *face[TF_FAMILIES])
{
    int i, j, pass = 0, missing = 0;

    for (i = 0; i < hinttest_nrows; i++) {
        const struct hinttest_row *r = &hinttest_rows[i];
        const struct ttf *f = face[r->family];
        uint32_t h = 0x811C9DC5u;

        if (!f) { missing++; continue; }
        if (ttf_hinted(f, r->glyph, r->ppem, &g_o) != 0) {
            kprintf("ttfhint: glyph %u at %u ppem refused hinting\n",
                    r->glyph, r->ppem);
            continue;
        }
        for (j = 0; j < g_o.npoints; j++) {
            h = fnv_word(h, g_o.x[j]);
            h = fnv_word(h, g_o.y[j]);
            h = fnv_word(h, g_o.on[j]);
        }
        if (g_o.npoints == r->npoints && h == r->hash) pass++;
        else if (i - pass - missing < 4)
            kprintf("ttfhint: glyph %u of face %d at %u ppem is not where "
                    "FreeType put it\n", r->glyph, r->family, r->ppem);
    }
    if (missing == hinttest_nrows) {
        kprintf("ttfhint: no Liberation face on this boot, check skipped\n");
        return;
    }
    kprintf("ttfhint: selftest %s, %d of %d glyphs where FreeType's "
            "interpreter puts them\n",
            pass == hinttest_nrows - missing ? "OK" : "WRONG",
            pass, hinttest_nrows - missing);
}
