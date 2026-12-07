/*
 * pwgcheck.c - src/kernel/pwg.c on the host.
 *
 *   sh tools/pwgcheck.sh
 *
 * Writes pages chosen to reach every branch of the encoder - runs longer
 * than 128, single literals, literals running into a white tail, rows
 * repeated past 256, widths that are not a multiple of 128, colours that
 * must come out as the right grey - each as a .pwg and as the .pgm it
 * should decode to. tools/pwgdecode.py then decodes every .pwg with
 * CUPS's OWN raster reader, out of libcups, and compares: so the check is
 * against an implementation written elsewhere rather than against this
 * project's reading of the standard.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pwg.h"

static uint32_t rnd = 12345;
static uint32_t next_rnd(void) { rnd = rnd * 1103515245u + 12345u; return rnd >> 8; }

/*
 * A page through the incremental encoder, a few rows at a time into a
 * buffer only just large enough - which is how the kernel drives it -
 * and the .pgm of what it should decode to, doubled when scaled.
 */
/* Set for a landscape surface sent turned to portrait; and for a
   duplex back page reversed across the feed and along it. */
static int g_rot, g_cross, g_feed;

static void write_case(const char *dir, const char *name, int sw, int sh,
                       const uint32_t *px, int total, int scale)
{
    struct pwg_page pg;
    struct pwg_enc e;
    int w = (g_rot ? sh : sw) * scale, h = (g_rot ? sw : sh) * scale;
    uint32_t cap = PWG_SYNC_LEN + pwg_bound(w, h), n, k, calls = 0;
    uint8_t *out = malloc(cap), *scr = malloc(2 * (size_t)w);
    char path[256];
    FILE *f;
    int x, y;

    memset(&pg, 0, sizeof pg);
    pg.w = w; pg.h = h; pg.dpi = 600; pg.scale = scale; pg.rotate = g_rot;
    pg.pts_w = w * 72 / 600; pg.pts_h = h * 72 / 600;
    pg.media = "iso_a4_210x297mm"; pg.copies = 1; pg.total = total;
    pg.duplex = g_cross || g_feed;
    pg.cross_rev = g_cross; pg.feed_rev = g_feed;
    n = pwg_sync(out);
    n += pwg_begin(&e, out + n, &pg, px, sw, scr);
    while ((k = pwg_rows(&e, out + n, 3 * pwg_row_bound(w))) != 0) {
        n += k;
        calls++;
    }
    if (n > cap) { printf("%s: past the bound\n", name); exit(1); }
    snprintf(path, sizeof path, "%s/%s.pwg", dir, name);
    f = fopen(path, "wb"); fwrite(out, 1, n, f); fclose(f);
    snprintf(path, sizeof path, "%s/%s.pgm", dir, name);
    f = fopen(path, "wb");
    fprintf(f, "P5 %d %d 255\n", w, h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int sx = g_cross ? w - 1 - x : x, sy = g_feed ? h - 1 - y : y;

            fputc(pwg_grey(g_rot ? px[(sx / scale) * sw + sw - 1 - sy / scale]
                                 : px[(sy / scale) * sw + sx / scale]), f);
        }
    fclose(f);
    printf("%-10s %5dx%-5d %8u bytes in %u calls, bound %u\n", name, w, h,
           n, calls, cap);
    free(out); free(scr);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "build/pwgcheck";
    int w, h, x, y;
    uint32_t *p;

    /* 1. Everything at once: an awkward width, noise, long runs, a white
       tail, a single dark pixel at the end of a row, colour. */
    w = 333; h = 700;
    p = malloc((size_t)w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint32_t v = 0xFFFFFF;
            if (y < 50) v = (next_rnd() & 0xFF) * 0x010101;       /* noise */
            else if (y < 100) v = x < 300 ? 0x000000 : 0xFFFFFF;   /* runs */
            else if (y < 400) v = 0xFFFFFF;                        /* >256 */
            else if (y < 450) v = (x == w - 1) ? 0 : 0xFFFFFF;
            else if (y < 500) v = (x & 1) ? 0x808080 : 0x404040;   /* lits */
            else if (y < 550) v = x < 10 ? (uint32_t)(x * 0x111111) : 0xFFFFFF;
            else if (y < 600) v = (x / 40) % 3 == 0 ? 0xFF0000 :
                                  (x / 40) % 3 == 1 ? 0x00FF00 : 0x0000FF;
            else v = (y * 7 + x * 3) % 5 == 0 ? 0xFFFFFE : 0xFFFFFF;
            p[y * w + x] = v;
        }
    write_case(dir, "mixed", w, h, p, 1, 1);
    free(p);

    /* 2. An A4 page at 600 dpi that is all white: whole rows by repeat. */
    w = 4960; h = 7016;
    p = malloc((size_t)w * h * 4);
    for (x = 0; x < w * h; x++) p[x] = 0xFFFFFF;
    write_case(dir, "blank", w, h, p, 0, 1);

    /* 3. The same page with text-like strokes. */
    for (y = 400; y < 6600; y += 90)
        for (x = 400; x < 4500; x++)
            if ((x / 7) % 9 != 0 && ((x * 13 + y) % 11) < 6) {
                int k;
                for (k = 0; k < 40; k++) p[(y + k) * w + x] = 0x101010;
            }
    write_case(dir, "text", w, h, p, 0, 1);
    free(p);

    /* 4. Exactly 128 and 129 wide, and one pixel. */
    for (w = 127; w <= 129; w++) {
        char name[16];
        h = 3;
        p = malloc((size_t)w * h * 4);
        for (x = 0; x < w * h; x++) p[x] = (x % w) * 2 * 0x010101;
        snprintf(name, sizeof name, "w%d", w);
        write_case(dir, name, w, h, p, 1, 1);
        free(p);
    }
    /* 5. A different row straight after exactly 256 repeats, which is
       the one place the encoder has to read a row it has not compared. */
    w = 50; h = 300;
    p = malloc((size_t)w * h * 4);
    for (x = 0; x < w * h; x++) p[x] = x / w == 256 ? 0 : 0xFFFFFF;
    write_case(dir, "edge256", w, h, p, 1, 1);
    free(p);

    /* 6. A page drawn at half the resolution it is sent at: text and a
       row change right at the halved repeat limit, 128 source rows. */
    w = 301; h = 400;
    p = malloc((size_t)w * h * 4);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            p[y * w + x] = y == 128 || (y > 200 && (x * 7 + y) % 13 < 4)
                         ? 0x303030 : (y > 300 ? 0xFF8000 : 0xFFFFFF);
    write_case(dir, "half", w, h, p, 1, 2);
    /* 7. The same surface as landscape, turned, at both scales: an
       asymmetric picture, so a turn the wrong way cannot pass. */
    g_rot = 1;
    write_case(dir, "rot1", w, h, p, 1, 1);
    write_case(dir, "rot2", w, h, p, 1, 2);
    g_rot = 0;

    /* 8. A duplex sheet's back, reversed along the feed ("flipped", long
       edge), across it ("flipped", short edge) and both ("rotated"), at
       both scales - the asymmetric picture again. */
    g_feed = 1;
    write_case(dir, "backf1", w, h, p, 1, 1);
    g_feed = 0; g_cross = 1;
    write_case(dir, "backc1", w, h, p, 1, 1);
    g_feed = 1;
    write_case(dir, "backr1", w, h, p, 1, 1);
    write_case(dir, "backr2", w, h, p, 1, 2);
    g_feed = g_cross = 0;
    free(p);

    p = malloc(4); p[0] = 0x123456;
    write_case(dir, "one", 1, 1, p, 1, 1);
    free(p);
    return 0;
}
