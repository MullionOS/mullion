/*
 * t1check.c - src/kernel/t1.c on the host, every glyph of a font dumped.
 *
 *   sh tools/t1check.sh FONT.PFB ...
 *
 * Prints, per glyph, its name, its width and its outline as segments in
 * font units - M for a contour's first point, L a line, C a cubic - which
 * tools/t1check.py compares with what fontTools' own Type 1 interpreter
 * draws for the same glyph. No font is in this tree: they are Adobe's,
 * and whoever runs this supplies their own.
 */

#include <stdio.h>
#include <stdlib.h>
#include "../include/t1.h"

void *kalloc(size_t n) { return malloc(n ? n : 1); }
void kfree(void *p) { free(p); }

static struct ttf_outline g_o;

int main(int argc, char **argv)
{
    int a;

    for (a = 1; a < argc; a++) {
        FILE *fp = fopen(argv[a], "rb");
        static uint8_t data[1 << 20];
        size_t n;
        struct ttf f;
        int g;

        if (!fp) { printf("%s: cannot open\n", argv[a]); return 1; }
        n = fread(data, 1, sizeof data, fp);
        fclose(fp);
        if (t1_open(&f, data, (uint32_t)n) != 0) {
            printf("%s: t1_open refused it\n", argv[a]);
            return 1;
        }
        printf("FONT %s upem %d glyphs %d symbol %d asc %d desc %d\n",
               argv[a], f.units_per_em, f.num_glyphs, f.symbol,
               f.win_ascent, f.win_descent);
        for (g = 0; g < 256; g++) {
            int len;
            const char *nm = t1_glyph_name(&f, t1_glyph(&f, (uint32_t)g), &len);

            if (nm) printf("MAP %d %.*s\n", g, len, nm);
        }
        for (g = 0; g < f.num_glyphs; g++) {
            int len, i, c, first = 0;
            const char *nm = t1_glyph_name(&f, (uint16_t)g, &len);

            if (!nm) continue;
            if (t1_outline(&f, (uint16_t)g, &g_o) != 0) {
                printf("GLYPH %.*s FAILED\n", len, nm);
                continue;
            }
            printf("GLYPH %.*s %d\n", len, nm, t1_advance(&f, (uint16_t)g));
            for (c = 0; c < g_o.ncontours; c++) {
                int last = g_o.end[c];

                printf("M %d %d\n", g_o.x[first], g_o.y[first]);
                for (i = first + 1; i <= last; i++) {
                    if (g_o.on[i] == 2 && i + 2 <= last) {
                        printf("C %d %d %d %d %d %d\n", g_o.x[i], g_o.y[i],
                               g_o.x[i + 1], g_o.y[i + 1],
                               g_o.x[i + 2], g_o.y[i + 2]);
                        i += 2;
                    } else {
                        printf("L %d %d\n", g_o.x[i], g_o.y[i]);
                    }
                }
                printf("Z\n");
                first = last + 1;
            }
        }
        t1_close(&f);
    }
    return 0;
}
