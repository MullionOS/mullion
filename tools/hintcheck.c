/*
 * hintcheck.c - src/kernel/ttfhint.c on the host.
 *
 *   build/hintcheck FONT.TTF PPEM [PPEM ...]
 *
 * Every glyph of the font hinted at each size, one line a glyph:
 *
 *   G glyph ppem npoints x,y,on x,y,on ...     (26.6, pen at 0,0)
 *   F glyph ppem                                (hinting refused)
 *
 * which tools/hintcheck.py compares with FreeType's own interpreter.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "ttf.h"

void *kalloc(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }

void kprintf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

/* ttf.c hands a Type 1 face to t1.c, which this never opens. */
uint16_t t1_glyph(const struct ttf *f, uint32_t c) { (void)f; (void)c; return 0; }
int t1_advance(const struct ttf *f, uint16_t g) { (void)f; (void)g; return 0; }
int t1_outline(const struct ttf *f, uint16_t g, struct ttf_outline *o)
{
    (void)f; (void)g; (void)o;
    return -1;
}

static struct ttf_outline g_o;

int main(int argc, char **argv)
{
    static struct ttf f;
    FILE *fp;
    uint8_t *data;
    long len;
    int a, g, i;

    if (argc < 3) {
        fprintf(stderr, "usage: hintcheck FONT.TTF PPEM ...\n");
        return 2;
    }
    fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 2; }
    fseek(fp, 0, SEEK_END);
    len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    data = malloc((size_t)len);
    if (!data || fread(data, 1, (size_t)len, fp) != (size_t)len) return 2;
    fclose(fp);
    if (ttf_open(&f, data, (uint32_t)len) != 0) {
        fprintf(stderr, "%s: not a font ttf.c opens\n", argv[1]);
        return 2;
    }

    for (a = 2; a < argc; a++) {
        int ppem = atoi(argv[a]);

        for (g = 0; g < f.num_glyphs; g++) {
#ifdef HINT_TRACE
            extern int g_trace;
            g_trace = getenv("TRACE") && atoi(getenv("TRACE")) == g;
            if (getenv("TRACE") && !g_trace) continue;
#endif
            if (ttf_hinted(&f, (uint16_t)g, ppem, &g_o) != 0) {
                printf("F %d %d\n", g, ppem);
                continue;
            }
            printf("G %d %d %d", g, ppem, g_o.npoints);
            for (i = 0; i < g_o.npoints; i++)
                printf(" %d,%d,%d", g_o.x[i], g_o.y[i], g_o.on[i]);
            printf("\n");
        }
    }
    return 0;
}
