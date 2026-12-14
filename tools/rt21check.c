/*
 * rt21check.c - src/kernel/rt21.c on the host, every frame of a film
 * compared plane by plane with ffmpeg's decoding of it as yuv410p. Run
 * by tools/rt21check.sh.
 *
 * Intel's driver rounds an inter-frame delta's three quarters toward
 * zero and ffmpeg rounds it down, so the two agree on key frames and
 * part ways on the rest; and the driver refuses a frame whose header
 * fails its check, which ffmpeg decodes. With --floor this decodes as
 * ffmpeg does, and then every frame has to be identical: that is what
 * says the bit reading, the code, the runs and the tables are right.
 * Without it, the key frames have to be, and the rest are counted.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include "avi.h"
#include "rt21.h"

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
    long len, rlen, dlen;
    uint8_t *img, *ref, *dll, *y, *v, *u;
    struct avi a;
    struct avi_chunk *c;
    static struct rt21 s;
    uint32_t f, fs, bad = 0, refused = 0, keys = 0, keybad = 0, cw, chh, empty = 0;
    int floor_r = 0, err;

    if (argc == 5 && !strcmp(argv[4], "--floor")) { floor_r = 1; argc--; }
    if (argc != 4) {
        fprintf(stderr, "usage: rt21check FILE.AVI REFERENCE.YUV IR21_R.DLL [--floor]\n");
        return 2;
    }
    img = slurp(argv[1], &len);
    ref = slurp(argv[2], &rlen);
    dll = slurp(argv[3], &dlen);
    if (!img || !ref || !dll) { printf("cannot read the files\n"); return 1; }
    if (rt21_tables(dll, (uint32_t)dlen)) { printf("%s: %s\n", argv[3], rt21_error()); return 1; }
    err = avi_parse(img, (uint32_t)len, &a);
    if (err) { printf("%s: %s\n", argv[1], avi_error(err)); return 1; }
    printf("%s: %ux%u, %u frames, codec %.4s, inter deltas %s\n", argv[1], a.width,
           a.height, a.frames, (char *)&a.compression,
           floor_r ? "decoded as ffmpeg does" : "decoded as the driver does");
    if (rt21_init(&s, malloc(rt21_size(a.width, a.height)), a.width, a.height)) {
        printf("  %s\n", rt21_error());
        return 1;
    }
    s.like_ffmpeg = floor_r;
    cw = a.width / 4;
    chh = a.height / 4;
    fs = a.width * a.height + 2 * cw * chh;
    c = calloc(a.frames, sizeof *c);
    avi_index(img, &a, c, a.frames, NULL, 0);
    y = malloc(a.width * a.height);
    v = malloc(cw * chh);
    u = malloc(cw * chh);

    for (f = 0; f < a.frames && (f + 1) * fs <= (uint32_t)rlen; f++) {
        const uint8_t *r = ref + (size_t)f * fs, *p = img + c[f].off;
        uint32_t i, dy = 0, dv = 0, du = 0;
        int key = c[f].len > 0x30 && (p[0x12] & 4);

        if (c[f].len && rt21_frame(&s, p, c[f].len)) {
            if (refused++ < 10) printf("  frame %u refused: %s\n", f, rt21_error());
        }
        rt21_planes(&s, y, v, u);
        for (i = 0; i < a.width * a.height; i++) dy += y[i] != r[i];
        r += a.width * a.height;
        for (i = 0; i < cw * chh; i++) du += u[i] != r[i];
        r += cw * chh;
        for (i = 0; i < cw * chh; i++) dv += v[i] != r[i];
        keys += key;
        /* an empty chunk repeats the frame before, and where ffmpeg's raw
           output puts one is its timing rather than decoding */
        if (!c[f].len) { empty++; continue; }
        if (dy || du || dv) {
            keybad += key;
            if (bad++ < 6)
                printf("  frame %u%s: %u Y, %u U, %u V pixels differ\n", f,
                       key ? " (key)" : "", dy, du, dv);
        }
    }
    printf("  %u of %u frames identical to ffmpeg's, %u of %u key frames, %u refused,"
           " %u empty left out\n", f - empty - bad, f - empty, keys - keybad, keys,
           refused, empty);
    if (floor_r) return bad || refused ? 1 : 0;
    return keybad || refused ? 1 : 0;
}
