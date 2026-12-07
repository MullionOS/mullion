/*
 * font.c - the system font as a resource: metrics and glyph lookup.
 *
 * Nothing here draws. TextOut in shape.c does the blitting, because that is
 * where the DC is and the DC is what says which colours to use, whether the
 * background is opaque, and what the clipping rectangle is.
 */

#include "font.h"
#include "serial.h"

int font_glyph_index(char c)
{
    unsigned char u = (unsigned char)c;

    if (u < FONT_FIRST || u > FONT_LAST)
        u = FONT_MISSING;
    return (int)u - FONT_FIRST;
}

int font_height(void)
{
    return FONT_HEIGHT;
}

int font_char_width(char c)
{
    return g_sysfont_adv[font_glyph_index(c)];
}

/*
 * The average and the widest advance. Computed from the table rather
 * than written down beside it, because the table is generated from the
 * artwork and a constant would be a second answer to the same question
 * - see the note in font.h for who both callers are.
 */
int font_avg_width(void)
{
    static const char alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                "abcdefghijklmnopqrstuvwxyz";
    int i, total = 0;

    for (i = 0; i < 52; i++)
        total += g_sysfont_adv[font_glyph_index(alpha[i])];

    /*
     * **ROUNDED, NOT TRUNCATED.** The 52 letters sum to 307, an average
     * of 5.9, and truncating reported 5 - so every dialog built from a
     * template came out a sixth narrower than this font needs, and a
     * label sized in a 1993 program's dialog units clipped its last
     * letter. Found in 17.8 by Write's Page Layout reading "Lef" and
     * "Botto". The documented computation rounds: ((cx / 26) + 1) / 2.
     */
    total = (total + 26) / 52;
    return total > 0 ? total : 1;
}

int font_max_width(void)
{
    int i, widest = 0;

    for (i = 0; i < FONT_COUNT; i++)
        if (g_sysfont_adv[i] > widest) widest = g_sysfont_adv[i];

    return widest;
}

static int text_width(const char *s, int n, int bold)
{
    int w = 0, i;

    for (i = 0; (n < 0 || i < n) && s[i]; i++)
        w += g_sysfont_adv[font_glyph_index(s[i])] + bold;
    return w;
}

int font_text_width(const char *s, int n)
{
    return text_width(s, n, 0);
}

int font_text_width_bold(const char *s, int n)
{
    return text_width(s, n, 1);
}

void font_init(void)
{
    kprintf("fnt: system font %ux%u cell, %u glyphs, 0x%02x to 0x%02x\n",
            (uint32_t)8, (uint32_t)FONT_HEIGHT, (uint32_t)FONT_COUNT,
            (uint32_t)FONT_FIRST, (uint32_t)FONT_LAST);
}
