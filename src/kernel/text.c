/*
 * text.c - UTF-8, and putting a run of it on the screen.
 *
 * This is the layer HarfBuzz would be, and it is honest about being
 * very much less than HarfBuzz: code point to glyph through cmap,
 * advance width from hmtx, kerning from the kern table, and left to
 * right. That is correct for Latin, Greek and Cyrillic and for the
 * punctuation between them, which is most of what a documentation
 * browser needs and is nowhere near everything a browser needs.
 *
 * What it is not is shaping. Arabic letters change form depending on
 * their neighbours, Devanagari reorders vowels around consonants, and
 * both of those are table-driven substitutions in GSUB that this does
 * not read. Those scripts will come out as separate letters in the
 * order they were stored - legible to somebody who knows what they are
 * looking at, and wrong.
 */

#include "ttf.h"
#include "fb.h"

/*
 * UTF-8, strictly. Every one of the refusals below is a real attack
 * rather than tidiness: an encoder that accepts overlong forms lets the
 * same character be written several ways, so a check performed on one
 * spelling is bypassed by another - which is how directory traversal
 * used to be smuggled past filters as an overlong slash.
 */
int utf8_next(const char **p, const char *end)
{
    const uint8_t *s = (const uint8_t *)*p;
    const uint8_t *e = (const uint8_t *)end;
    uint32_t c;
    int n, i;

    if (s >= e) return -1;

    c = *s++;

    if (c < 0x80) { *p = (const char *)s; return (int)c; }

    if (c >= 0xC2 && c <= 0xDF)      { n = 1; c &= 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 2; c &= 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 3; c &= 0x07; }
    else return -1;                 /* a continuation byte on its own, or
                                       0xC0/0xC1, which are only ever
                                       overlong, or 0xF5 and up, which
                                       are past the end of Unicode */

    if (s + n > e) return -1;

    for (i = 0; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return -1;
        c = (c << 6) | (s[i] & 0x3F);
    }
    s += n;

    /* The shortest form is the only legal one. */
    if (n == 2 && c < 0x800) return -1;
    if (n == 3 && c < 0x10000) return -1;

    /* Surrogates are a UTF-16 mechanism and are not characters; a
       code point above 0x10FFFF is not one either. */
    if (c >= 0xD800 && c <= 0xDFFF) return -1;
    if (c > 0x10FFFF) return -1;

    *p = (const char *)s;
    return (int)c;
}

static uint32_t cstr_end(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

int text_width(const struct ttf *f, const char *utf8, int px)
{
    const char *p = utf8;
    const char *end = utf8 + cstr_end(utf8);
    int64_t units = 0;
    uint16_t prev = 0;

    for (;;) {
        int c = utf8_next(&p, end);
        uint16_t g;

        if (c < 0) break;

        g = ttf_glyph(f, (uint32_t)c);
        if (prev) units += ttf_kern(f, prev, g);
        units += ttf_advance(f, g);
        prev = g;
    }

    return (int)((units * px + f->units_per_em / 2) / f->units_per_em);
}

/*
 * One pixel of antialiased text. The coverage is how much of the pixel
 * the glyph covers, so the result is that fraction of the text colour
 * over whatever was already there - which is why this reads the screen
 * before writing it, and why text drawn twice in the same place looks
 * heavier than text drawn once.
 */
static void blend(int x, int y, uint32_t colour, uint32_t a)
{
    uint32_t d, r, g, b;

    if (!a) return;

    if (a >= 255) {
        fb_pixel(x, y, colour);
        return;
    }

    d = fb_peek(x, y);

    r = (((colour >> 16) & 0xFF) * a + ((d >> 16) & 0xFF) * (255 - a)) / 255;
    g = (((colour >> 8) & 0xFF) * a + ((d >> 8) & 0xFF) * (255 - a)) / 255;
    b = ((colour & 0xFF) * a + (d & 0xFF) * (255 - a)) / 255;

    fb_pixel(x, y, (r << 16) | (g << 8) | b);
}

void text_draw(const struct ttf *f, int x, int baseline, const char *utf8,
               int px, uint32_t colour)
{
    static struct ttf_bitmap bm;
    const char *p = utf8;
    const char *end = utf8 + cstr_end(utf8);
    uint16_t prev = 0;
    int pen = x;

    for (;;) {
        int c = utf8_next(&p, end);
        uint16_t g;
        int row, col;

        if (c < 0) break;

        g = ttf_glyph(f, (uint32_t)c);

        /* Kerning moves the pen before the glyph is placed, and is
           almost always negative: it is the amount by which a pair
           looks too far apart at their nominal widths. */
        if (prev) {
            int k = ttf_kern(f, prev, g);

            if (k) pen += (k * px) / f->units_per_em;
        }

        if (ttf_render(f, g, px, &bm) == 0 && bm.w && bm.h) {
            for (row = 0; row < bm.h; row++)
                for (col = 0; col < bm.w; col++)
                    blend(pen + bm.left + col, baseline - bm.top + row,
                          colour, bm.pixels[row * bm.w + col]);
        }

        pen += bm.advance;
        prev = g;
    }
}
