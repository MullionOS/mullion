/*
 * iv3check.c - src/kernel/iv3.c on the host, every frame of a film
 * compared plane by plane with ffmpeg's decoding of it as yuv410p. Run by
 * tools/iv3check.sh; ffmpeg is the instrument, as it is for avicheck.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include "avi.h"
#include "iv3.h"

int kprintf(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

static uint8_t *slurp(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b;

    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((size_t)*len + 1);
    if (!b || fread(b, 1, (size_t)*len, f) != (size_t)*len) return NULL;
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    long len, rlen;
    uint8_t *img, *ref, *y, *v, *u;
    struct avi a;
    struct avi_chunk *c;
    static struct iv3 s;
    uint32_t f, fs, bad = 0, refused = 0, cw, chh;
    int err;

    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: iv3check FILE.AVI REFERENCE.YUV [IR32.DLL]\n");
        return 2;
    }
    if (argc == 4) {
        long dlen;
        uint8_t *dll = slurp(argv[3], &dlen);

        if (!dll || iv3_tables(dll, (uint32_t)dlen)) {
            printf("%s: %s\n", argv[3], dll ? iv3_error() : "cannot read it");
            return 1;
        }
        printf("tables: the rules, checked, with %s's codebooks 16 to 19 and eight values\n",
               argv[3]);
    } else
        printf("tables: the rules alone\n");
    img = slurp(argv[1], &len);
    ref = slurp(argv[2], &rlen);
    if (!img || !ref) { printf("cannot read the files\n"); return 1; }
    err = avi_parse(img, (uint32_t)len, &a);
    if (err) { printf("%s: %s\n", argv[1], avi_error(err)); return 1; }
    printf("%s: %ux%u, %u frames, codec %.4s\n", argv[1], a.width,
           a.height, a.frames, (char *)&a.compression);
    if (iv3_init(&s, malloc(iv3_size(a.width, a.height)), a.width,
                 a.height)) {
        printf("  %s\n", iv3_error());
        return 1;
    }
    cw = a.width / 4;
    chh = a.height / 4;
    fs = a.width * a.height + 2 * cw * chh;
    if ((uint32_t)rlen != a.frames * fs)
        printf("  the reference holds %ld bytes, not %u frames\n", rlen,
               a.frames);
    c = calloc(a.frames, sizeof *c);
    avi_index(img, &a, c, a.frames, NULL, 0);
    y = malloc(a.width * a.height);
    v = malloc(cw * chh);
    u = malloc(cw * chh);

    for (f = 0; f < a.frames && (f + 1) * fs <= (uint32_t)rlen; f++) {
        const uint8_t *r = ref + (size_t)f * fs;
        uint32_t i, dy = 0, dv = 0, du = 0;

        if (c[f].len && iv3_frame(&s, img + c[f].off, c[f].len)) {
            if (refused++ < 10)
                printf("  frame %u refused: %s\n", f, iv3_error());
        }
        iv3_planes(&s, y, v, u);
        for (i = 0; i < a.width * a.height; i++) dy += y[i] != r[i];
        r += a.width * a.height;
        for (i = 0; i < cw * chh; i++) du += u[i] != r[i];
        r += cw * chh;
        for (i = 0; i < cw * chh; i++) dv += v[i] != r[i];
        if (dy || du || dv) {
            if (bad++ < 10)
                printf("  frame %u: %u Y, %u U, %u V pixels differ\n", f,
                       dy, du, dv);
        }
    }
    printf("  %u of %u frames identical to ffmpeg's, %u refused\n",
           f - bad, f, refused);
    return bad ? 1 : 0;
}
