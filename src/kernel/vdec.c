/*
 * vdec.c - one video frame decoded, whichever codec wrote it, milestone
 * 32. See vdec.h. Every decoder here is checked on the host against
 * ffmpeg's decoding of films ffmpeg itself encoded in that codec -
 * tools/avicheck.sh - because the one film on the Office 4.3 disc is
 * Cinepak and the others have to come from somewhere.
 */

#include "vdec.h"
#include "avi.h"

#define BI_RGB  0
#define BI_RLE8 1
#define BI_RLE4 2

static uint32_t lpal(const struct vdec *v, uint32_t i)
{
    const uint8_t *q;

    if (!v->palette || i >= v->colours) return 0;
    q = v->palette + 4u * i;
    return ((uint32_t)q[2] << 16) | ((uint32_t)q[1] << 8) | q[0];
}

/* A 16-bit colour is 5-5-5, each widened by repeating its top bits, so
   that 31 is 255 rather than 248. */
static uint32_t rgb555(uint32_t s)
{
    uint32_t r = (s >> 10) & 31, g = (s >> 5) & 31, b = s & 31;

    return ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8)
           | (b << 3 | b >> 2);
}

static int is_cc(uint32_t c, char a, char b, char d, char e)
{
    return c == AVI_FOURCC(a, b, d, e);
}

static int is_cinepak(uint32_t c)
{
    return is_cc(c, 'c', 'v', 'i', 'd') || is_cc(c, 'C', 'V', 'I', 'D');
}

static int is_video1(uint32_t c)
{
    return is_cc(c, 'C', 'R', 'A', 'M') || is_cc(c, 'c', 'r', 'a', 'm') ||
           is_cc(c, 'M', 'S', 'V', 'C') || is_cc(c, 'm', 's', 'v', 'c');
}

static int is_indeo3(uint32_t c)
{
    return is_cc(c, 'I', 'V', '3', '2') || is_cc(c, 'i', 'v', '3', '2') ||
           is_cc(c, 'I', 'V', '3', '1') || is_cc(c, 'i', 'v', '3', '1');
}

static int is_indeo2(uint32_t c)
{
    return is_cc(c, 'R', 'T', '2', '1') || is_cc(c, 'r', 't', '2', '1');
}

static int is_rle(uint32_t c)
{
    return c == BI_RLE8 || c == BI_RLE4 || is_cc(c, 'm', 'r', 'l', 'e') ||
           is_cc(c, 'M', 'R', 'L', 'E');
}

int vdec_supported(uint32_t c, uint16_t bits)
{
    if (is_cinepak(c)) return 1;
    if (is_indeo3(c)) return 1;
    if (is_indeo2(c)) return 1;
    if (is_video1(c)) return bits == 16;
    if (is_rle(c)) return bits == 8 || bits == 4;
    if (c == BI_RGB) return bits == 8 || bits == 16 || bits == 24 || bits == 32;
    return 0;
}

void vdec_reset(struct vdec *v)
{
    uint32_t i;

    for (i = 0; i < v->w * v->h; i++) v->pic[i] = 0;
    if (v->cv) cvid_init(v->cv, (int)v->w, (int)v->h);
    if (v->iv && v->ivmem) iv3_init(v->iv, v->ivmem, v->w, v->h);
    if (v->rt && v->rtmem) rt21_init(v->rt, v->rtmem, v->w, v->h);
}

/* YVU9 to RGB, BT.601 with the usual 16 to 235 range, each chroma
   sample over its 4x4 of luma, for both Indeos. Not the drivers' own
   converters, which are tables built at their setup - recorded as not
   yet emulated. */
static uint8_t clamp8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static void yvu9_rgb(struct vdec *v)
{
    uint32_t cw = v->w / 4, chh = v->h / 4, x, y;
    const uint8_t *yy = v->yvu, *vv = yy + v->w * v->h, *uu = vv + cw * chh;

    for (y = 0; y < v->h; y++)
        for (x = 0; x < v->w; x++) {
            uint32_t ci = (y / 4 < chh ? y / 4 : chh - 1) * cw
                        + (x / 4 < cw ? x / 4 : cw - 1);
            int c = 298 * ((int)yy[y * v->w + x] - 16);
            int d = (int)uu[ci] - 128, e = (int)vv[ci] - 128;
            v->pic[y * v->w + x] =
                (uint32_t)clamp8((c + 409 * e + 128) >> 8) << 16 |
                (uint32_t)clamp8((c - 100 * d - 208 * e + 128) >> 8) << 8 |
                clamp8((c + 516 * d + 128) >> 8);
        }
}

static int indeo3(struct vdec *v, const uint8_t *p, uint32_t len)
{
    uint32_t cw = v->w / 4, chh = v->h / 4;
    int r;

    if (!cw || !chh || !v->iv || !v->ivmem || !v->yvu) return -1;
    r = iv3_frame(v->iv, p, len);
    iv3_planes(v->iv, v->yvu, v->yvu + v->w * v->h,
               v->yvu + v->w * v->h + cw * chh);
    yvu9_rgb(v);
    return r;
}

static int indeo2(struct vdec *v, const uint8_t *p, uint32_t len)
{
    uint32_t cw = v->w / 4, chh = v->h / 4;
    int r;

    if (!cw || !chh || !v->rt || !v->rtmem || !v->yvu) return -1;
    r = rt21_frame(v->rt, p, len);
    rt21_planes(v->rt, v->yvu, v->yvu + v->w * v->h,
                v->yvu + v->w * v->h + cw * chh);
    yvu9_rgb(v);
    return r;
}

/* ------------------------------------------------------------------ */
/* Uncompressed: a DIB's rows, bottom up, padded to four bytes         */
/* ------------------------------------------------------------------ */

static int raw(struct vdec *v, const uint8_t *p, uint32_t len)
{
    uint32_t w = v->w, h = v->h, x, y;
    uint32_t stride = ((w * v->bits + 31) / 32) * 4;

    if ((uint64_t)stride * h > len) return -1;
    for (y = 0; y < h; y++) {
        const uint8_t *row = p + (v->topdown ? y : h - 1 - y) * stride;
        uint32_t *out = v->pic + y * w;

        for (x = 0; x < w; x++) {
            switch (v->bits) {
            case 8:  out[x] = lpal(v, row[x]); break;
            case 16: out[x] = rgb555((uint32_t)row[2 * x]
                                     | ((uint32_t)row[2 * x + 1] << 8));
                     break;
            case 24: out[x] = ((uint32_t)row[3 * x + 2] << 16)
                              | ((uint32_t)row[3 * x + 1] << 8) | row[3 * x];
                     break;
            case 32: out[x] = ((uint32_t)row[4 * x + 2] << 16)
                              | ((uint32_t)row[4 * x + 1] << 8) | row[4 * x];
                     break;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* RLE: the DIB run lengths, bottom up, over the frame before          */
/*                                                                    */
/* A pair of a count and a value is a run; a nought count is an escape */
/* - 0 the end of a line, 1 the end of the picture, 2 a jump right and  */
/* up, and 3 or more that many literal pixels, padded to a word. In an  */
/* AVI only the key frame draws every pixel: a delta frame leaves what  */
/* it jumps over as the frame before had it.                           */
/* ------------------------------------------------------------------ */

static void rle_put(struct vdec *v, uint32_t x, uint32_t y, uint32_t i)
{
    if (x < v->w && y < v->h) v->pic[(v->h - 1 - y) * v->w + x] = lpal(v, i);
}

static int rle(struct vdec *v, const uint8_t *p, uint32_t len)
{
    const uint8_t *end = p + len;
    uint32_t x = 0, y = 0;
    int four = v->bits == 4;

    while (end - p >= 2) {
        uint32_t n = p[0], c = p[1], k;

        p += 2;
        if (n) {
            for (k = 0; k < n; k++, x++)
                rle_put(v, x, y, four ? ((k & 1) ? c & 15 : c >> 4) : c);
            continue;
        }
        if (c == 0) { x = 0; y++; continue; }
        if (c == 1) return 0;
        if (c == 2) {
            if (end - p < 2) return -1;
            x += p[0];
            y += p[1];
            p += 2;
            continue;
        }
        /* c literal pixels, then pad to a word. */
        {
            uint32_t bytes = four ? (c + 1) / 2 : c;

            if ((uint32_t)(end - p) < bytes) return -1;
            for (k = 0; k < c; k++, x++)
                rle_put(v, x, y, four ? ((k & 1) ? p[k / 2] & 15
                                                 : p[k / 2] >> 4)
                                      : p[k]);
            p += bytes + (bytes & 1);
        }
        if (y >= v->h) return 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Video 1: 4x4 blocks, the bottom row of blocks first                 */
/*                                                                    */
/* Each block opens with a 16-bit word. 0x84xx to 0x87xx skips that    */
/* many blocks, less 0x8400, leaving them as they were; under 0x8000    */
/* it is sixteen flag bits, one a pixel from the block's bottom row up  */
/* and each row left to right, choosing between two colours - or        */
/* between two of eight, one pair a quadrant, when the first colour has */
/* its top bit set; and anything else is one colour for all sixteen.    */
/* A set flag takes the first colour of its pair.                      */
/* ------------------------------------------------------------------ */

static int video1(struct vdec *v, const uint8_t *p, uint32_t len)
{
    const uint8_t *end = p + len;
    uint32_t bw = (v->w + 3) / 4, bh = (v->h + 3) / 4;
    uint32_t total = bw * bh, b = 0, skip = 0;

    for (b = 0; b < total; b++) {
        uint32_t bx = b % bw, by = b / bw;     /* by counts from the bottom */
        uint32_t col[8], flags = 0, k, x0 = bx * 4;
        int kind;                              /* 1, 2 or 8 colours */

        if (skip) { skip--; continue; }
        if (end - p < 2) return 0;              /* the rest unchanged */
        {
            uint32_t a = p[0], c = p[1];

            p += 2;
            if (a == 0 && c == 0) return 0;     /* the end of the frame */
            if ((c & 0xFC) == 0x84) {
                skip = ((c - 0x84) << 8) + a;
                if (skip) skip--;
                continue;
            }
            if (c < 0x80) {
                flags = (c << 8) | a;
                if (end - p < 4) return -1;
                col[0] = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
                col[1] = (uint32_t)p[2] | ((uint32_t)p[3] << 8);
                p += 4;
                if (col[0] & 0x8000) {
                    if (end - p < 12) return -1;
                    for (k = 2; k < 8; k++, p += 2)
                        col[k] = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
                    kind = 8;
                } else {
                    kind = 2;
                }
            } else {
                col[0] = (c << 8) | a;
                kind = 1;
            }
        }

        for (k = 0; k < 16; k++) {
            uint32_t py = k / 4, px = k % 4;   /* py from the block's bottom */
            uint32_t y = v->h - 1 - (by * 4 + py), x = x0 + px, s;

            if (kind == 1) s = col[0];
            else if (kind == 2) s = col[((flags >> k) & 1) ^ 1];
            else s = col[((py & 2) << 1) + (px & 2) + (((flags >> k) & 1) ^ 1)];
            if (x < v->w && by * 4 + py < v->h) v->pic[y * v->w + x] = rgb555(s);
        }
    }
    return 0;
}

int vdec_frame(struct vdec *v, const uint8_t *p, uint32_t len)
{
    uint32_t c = v->compression;

    if (!len) return 0;                 /* a repeat of the frame before */
    if (is_cinepak(c))
        return v->cv ? cvid_decode(v->cv, p, len, v->pic) : -1;
    if (is_indeo3(c)) return indeo3(v, p, len);
    if (is_indeo2(c)) return indeo2(v, p, len);
    if (is_video1(c) && v->bits == 16) return video1(v, p, len);
    if (is_rle(c) && (v->bits == 8 || v->bits == 4)) return rle(v, p, len);
    if (c == BI_RGB) return raw(v, p, len);
    return -1;
}
