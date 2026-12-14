#ifndef TTF_H
#define TTF_H

#include "types.h"

/*
 * Scalable fonts: TrueType outlines, and an antialiased rasteriser for
 * them.
 *
 * WHY THIS IS WRITTEN RATHER THAN PORTED. Milestone 12.13 says "FreeType
 * and HarfBuzz", and those are the right answer for a general-purpose
 * system. They are also about a million lines between them, with a
 * build system each, and porting them is the question milestone 12.15
 * exists to decide rather than something to prejudge here. What is
 * actually needed to put a web page on the screen is much smaller than
 * FreeType and is bounded work against a public specification - the
 * same judgement that produced our own TCP and our own TLS.
 *
 * WHAT THIS DOES: parses a real TrueType font, maps Unicode code points
 * to glyphs through cmap formats 4 and 12, reads advance widths and
 * kerning pairs, decodes simple and composite glyph outlines, and
 * rasterises them antialiased at any pixel size.
 *
 * WHAT IT DOES NOT, each of which is a real difference from FreeType
 * and HarfBuzz rather than a rounding error:
 *
 * - HINTING IS ttfhint.c, written in December 2026, and only the
 *   bilevel text programs ask for draws through it: ttf_render is the
 *   outline as designed, which is what an antialiased page wants.
 * - NO COMPLEX SHAPING. Latin, Greek and Cyrillic lay out correctly
 *   with cmap lookup and kerning. Arabic and the Indic scripts need
 *   contextual substitution from GSUB - which is what HarfBuzz is FOR -
 *   and will come out as unjoined letters in visual order until that
 *   exists.
 * - NO CFF OUTLINES, so OpenType fonts with PostScript curves are
 *   refused rather than mangled. No colour fonts, no variable fonts.
 *
 * A FONT IS UNTRUSTED INPUT. A web page chooses it. Every offset read
 * out of one is checked against the length of the file it came from,
 * and every array is bounded, because the alternative is a font that
 * reads this kernel's memory on request.
 */

struct ttf {
    const uint8_t *data;
    uint32_t len;

    uint32_t glyf, glyf_len;
    uint32_t loca, loca_len;
    uint32_t hmtx, hmtx_len;
    uint32_t cmap4;                 /* the BMP subtable, or 0 */
    uint32_t cmap12;                /* the full-range subtable, or 0 */
    int      symbol;                /* cmap4 is a (3,0) symbol subtable */
    uint32_t kern0;                 /* a format 0 kerning subtable, or 0 */
    uint32_t kern0_pairs;

    uint16_t num_glyphs;
    uint16_t units_per_em;
    uint16_t num_hmetrics;
    int16_t  ascender, descender, line_gap;
    int      long_loca;

    /*
     * What GDI reports a TrueType face AS, which is the OS/2 table and
     * not hhea: Windows' tmAscent and tmDescent are usWinAscent and
     * usWinDescent scaled, and tmAveCharWidth is xAvgCharWidth. A font
     * with no OS/2 table falls back to hhea, which is what a Mac font
     * of the era had. All in font units; zero where the font is silent.
     */
    int16_t  avg_width;
    uint16_t weight;                /* usWeightClass, 400 regular */
    uint16_t win_ascent, win_descent;
    int16_t  strike_pos, strike_size;
    int16_t  under_pos, under_size;
    uint16_t max_advance;           /* hhea advanceWidthMax */

    /* A Type 1 font opened by t1.c into this same structure, and then
       none of the tables above: see t1.h. */
    void    *t1;
};

int ttf_open(struct ttf *f, const uint8_t *data, uint32_t len);

/* Zero is the "missing glyph" box, which is a real answer and not an
   error - it is what a font says when it has no such character. */
uint16_t ttf_glyph(const struct ttf *f, uint32_t codepoint);

/* A table by its tag, checked to lie inside the file: 0 and its offset
   and length, or -1. For a reader of a table this file does not parse -
   the PDF printer reads head and post for a font descriptor. */
int ttf_table(const struct ttf *f, const char *tag, uint32_t *off,
              uint32_t *len);

/* Font units. Divide by units_per_em and multiply by the pixel size. */
int ttf_advance(const struct ttf *f, uint16_t glyph);
int ttf_kern(const struct ttf *f, uint16_t left, uint16_t right);

/*
 * A decoded outline, in font units. Contours are closed implicitly and
 * a point that is not on the curve is a quadratic control point - two
 * of them in a row imply an on-curve point half way between, which is
 * the one piece of TrueType that is genuinely surprising.
 */
#define TTF_MAX_POINTS    1024
#define TTF_MAX_CONTOURS   256

/* `on` is 1 for a point on the curve and 0 for a quadratic control
   point; a Type 1 outline's cubic control points come in pairs with `on`
   2, which TrueType never makes. */
struct ttf_outline {
    int32_t  x[TTF_MAX_POINTS];
    int32_t  y[TTF_MAX_POINTS];
    uint8_t  on[TTF_MAX_POINTS];
    uint16_t end[TTF_MAX_CONTOURS];     /* last point index per contour */
    int      npoints;
    int      ncontours;
};

int ttf_outline(const struct ttf *f, uint16_t glyph, struct ttf_outline *out);

/* One glyph's bytes inside glyf, and a simple glyph's outline appended to
   `out` at its point count - the pieces ttf_outline is made of, for the
   hinting interpreter, which has to take a composite apart itself. */
int ttf_glyph_span(const struct ttf *f, uint16_t glyph,
                   uint32_t *off, uint32_t *len);
int ttf_simple_outline(const struct ttf *f, uint32_t off, uint32_t len,
                       int ncont, struct ttf_outline *out, int base,
                       int32_t dx, int32_t dy);

/*
 * HINTING, ttfhint.c: the glyph's outline at `ppem` pixels to the em
 * after the font's own bytecode has fitted it to the grid - coordinates
 * in 26.6 pixels, y up, the pen at 0,0. -1 when the font has no hinting
 * or its programs fail, and then the caller draws the outline unhinted,
 * which is what it did before this existed.
 */
int  ttf_hinted(const struct ttf *f, uint16_t glyph, int ppem,
                struct ttf_outline *out);
void ttf_hint_forget(const struct ttf *f);

/*
 * A rasterised glyph: coverage from 0 to 255, with the origin at the
 * pen position. `left` is how far right of the pen the bitmap starts
 * and `top` how far ABOVE the baseline its first row is, both in
 * pixels - the same convention FreeType uses, and the reason a glyph
 * with a descender has a negative bottom rather than a negative top.
 */
#define TTF_MAX_W   256
#define TTF_MAX_H   256

struct ttf_bitmap {
    int     w, h;
    int     left, top;
    int     advance;                    /* in whole pixels, rounded */
    uint8_t pixels[TTF_MAX_W * TTF_MAX_H];
};

int ttf_render(const struct ttf *f, uint16_t glyph, int px,
               struct ttf_bitmap *out);

/* The same with the outline hinted where the font can be - see
   ttf_hinted above. */
int ttf_render_hinted(const struct ttf *f, uint16_t glyph, int px,
                      struct ttf_bitmap *out);

/*
 * The same glyph at any size, its coverage rows handed to `fn` as they
 * are swept - y down from the baseline, x right from the pen - for a
 * glyph larger than a ttf_bitmap. `fn` is a raster_row_fn (raster.h).
 */
int ttf_sweep(const struct ttf *f, uint16_t glyph, int px,
              void (*fn)(void *ctx, int y, int x0, int w, const uint8_t *cov),
              void *ctx);

/* ------------------------------------------------------------------ */

/*
 * UTF-8. Returns the code point and advances the pointer, or -1 for a
 * malformed sequence - which is refused rather than repaired, because
 * the classic UTF-8 bug is a decoder that accepts several encodings of
 * the same character and lets a check on one form be bypassed with
 * another.
 */
int utf8_next(const char **p, const char *end);

int  text_width(const struct ttf *f, const char *utf8, int px);
void text_draw(const struct ttf *f, int x, int baseline, const char *utf8,
               int px, uint32_t colour);

void ttf_selftest(const uint8_t *font, uint32_t len);

#endif
