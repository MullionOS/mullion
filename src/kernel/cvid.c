/*
 * cvid.c - Cinepak decoding, milestone 32. See cvid.h.
 *
 * A Cinepak frame is a vector quantiser. The picture is cut into 4x4
 * blocks, and each block is drawn from one of two codebooks of 256
 * entries, each entry four luminances and one colour pair:
 *
 *   - a V1 block is one entry blown up: each of its four luminances
 *     covers a 2x2 square, under the entry's one colour;
 *   - a V4 block is four entries, one a 2x2 square, each its own colour.
 *
 * The frame is cut into horizontal strips, each with its own codebooks,
 * which a strip may replace whole, update entry by entry, or inherit -
 * from the same strip of the frame before, or from the strip above when
 * the frame header's low bit is clear. Then each strip's blocks follow:
 * a key frame says per block V1 or V4, an inter frame first says whether
 * the block changed at all. Every big-endian field and every flag bit is
 * read most significant first.
 *
 * Colour is Cinepak's own: R = Y + 2V, G = Y - U/2 - V, B = Y + 2U,
 * with U and V signed bytes and each result clamped.
 *
 * Checked on the host against ffmpeg's decoding of the same file, frame
 * by frame and pixel by pixel - tools/avicheck.sh.
 */

#include "cvid.h"

static uint32_t be16(const uint8_t *p) { return (uint32_t)(p[0] << 8 | p[1]); }
static uint32_t be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}
static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static int clamp(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static uint32_t rgb(int y, int u, int v)
{
    int r = clamp(y + 2 * v);
    int g = clamp(y - u / 2 - v);
    int b = clamp(y + 2 * u);

    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

void cvid_init(struct cvid *c, int w, int h)
{
    int s, i, k;

    c->w = w;
    c->h = h;
    for (s = 0; s < CVID_STRIPS; s++)
        for (i = 0; i < 256; i++)
            for (k = 0; k < 4; k++) c->v4[s][i][k] = c->v1[s][i][k] = 0;
}

/*
 * A codebook chunk. Bit 0x0400 of its id says mono - four bytes an
 * entry, no colour - and bit 0x0100 says it updates some entries rather
 * than all, with a 32-bit word of flags ahead of every 32 entries.
 */
static void codebook(uint32_t (*cb)[4], uint32_t id, const uint8_t *p,
                     const uint8_t *end)
{
    int mono = (id & 0x0400) != 0, partial = (id & 0x0100) != 0;
    int step = mono ? 4 : 6, i;
    uint32_t flags = 0;
    int bits = 0;

    for (i = 0; i < 256; i++) {
        if (partial) {
            if (!bits) {
                if (end - p < 4) return;
                flags = be32(p);
                p += 4;
                bits = 32;
            }
            bits--;
            if (!(flags & (1u << bits))) continue;
        }
        if (end - p < step) return;
        {
            int u = mono ? 0 : (int8_t)p[4], v = mono ? 0 : (int8_t)p[5];
            int k;

            for (k = 0; k < 4; k++) cb[i][k] = rgb(p[k], u, v);
        }
        p += step;
    }
}

/* Draw one block at (x, y) of the picture, clipped to it. */
static void put4(uint32_t *out, int w, int h, int x, int y,
                 const uint32_t px[4][4])
{
    int r, c;

    for (r = 0; r < 4; r++) {
        if (y + r >= h) break;
        for (c = 0; c < 4; c++)
            if (x + c < w) out[(y + r) * w + x + c] = px[r][c];
    }
}

static void block_v1(const uint32_t e[4], uint32_t px[4][4])
{
    int r, c;

    /* Each luminance a 2x2 square: top left, top right, bottom left,
       bottom right. */
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++) px[r][c] = e[(r / 2) * 2 + c / 2];
}

static void block_v4(const uint32_t *e0, const uint32_t *e1,
                     const uint32_t *e2, const uint32_t *e3,
                     uint32_t px[4][4])
{
    const uint32_t *q[4] = { e0, e1, e2, e3 };
    int r, c;

    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            px[r][c] = q[(r / 2) * 2 + c / 2][(r % 2) * 2 + c % 2];
}

/* The blocks of one strip. `id` 0x3000 is a key frame's, 0x3100 an
   inter frame's, 0x3200 V1 throughout with no flags at all. */
static void blocks(struct cvid *c, int s, uint32_t id, const uint8_t *p,
                   const uint8_t *end, int y0, int y1, uint32_t *out)
{
    uint32_t flags = 0;
    int bits = 0, x, y;

#define NEXT_BIT(var)                                           \
    do {                                                        \
        if (!bits) {                                            \
            if (end - p < 4) return;                            \
            flags = be32(p); p += 4; bits = 32;                 \
        }                                                       \
        bits--;                                                 \
        (var) = (flags >> bits) & 1;                            \
    } while (0)

    for (y = y0; y < y1; y += 4)
        for (x = 0; x < c->w; x += 4) {
            uint32_t px[4][4];
            int v4;

            if (id == 0x3100) {
                int changed;

                NEXT_BIT(changed);
                if (!changed) continue;
                NEXT_BIT(v4);
            } else if (id == 0x3000) {
                NEXT_BIT(v4);
            } else {
                v4 = 0;
            }

            if (v4) {
                if (end - p < 4) return;
                block_v4(c->v4[s][p[0]], c->v4[s][p[1]],
                         c->v4[s][p[2]], c->v4[s][p[3]], px);
                p += 4;
            } else {
                if (end - p < 1) return;
                block_v1(c->v1[s][p[0]], px);
                p += 1;
            }
            put4(out, c->w, c->h, x, y, px);
        }
#undef NEXT_BIT
}

int cvid_decode(struct cvid *c, const uint8_t *in, uint32_t len,
                uint32_t *out)
{
    const uint8_t *p, *end;
    uint32_t flen, strips, s;
    int y = 0;

    if (!in || len < 10) return -1;
    flen = be24(in + 1);
    if (flen > len || flen < 10) flen = len;   /* the chunk bounds it */
    end = in + flen;
    strips = be16(in + 8);
    p = in + 10;

    for (s = 0; s < strips && s < CVID_STRIPS; s++) {
        const uint8_t *se;
        uint32_t ssize, top, bottom;
        int h;

        if (end - p < 12) return -1;
        ssize = be16(p + 2);
        if (ssize < 12 || ssize > (uint32_t)(end - p)) return -1;
        se = p + ssize;
        top = be16(p + 4);
        bottom = be16(p + 8);
        /*
         * **A STRIP'S HEIGHT IS ITS BOTTOM LESS ITS TOP**, whichever way
         * its encoder wrote them: some write a strip's place in the
         * frame and some write nought and its height, and the difference
         * is the height either way. Where it goes is the running total.
         */
        h = bottom > top ? (int)(bottom - top) : 0;

        /* Inherited from the strip above unless the frame says each
           strip carries its own. */
        if (s > 0 && !(in[0] & 1)) {
            int i, k;

            for (i = 0; i < 256; i++)
                for (k = 0; k < 4; k++) {
                    c->v4[s][i][k] = c->v4[s - 1][i][k];
                    c->v1[s][i][k] = c->v1[s - 1][i][k];
                }
        }

        p += 12;
        while (se - p >= 4) {
            uint32_t id = be16(p), size = be16(p + 2);
            const uint8_t *ce;

            if (size < 4 || size > (uint32_t)(se - p)) break;
            ce = p + size;
            switch (id & 0xFF00) {
            case 0x2000: case 0x2100: case 0x2400: case 0x2500:
                codebook(c->v4[s], id, p + 4, ce);
                break;
            case 0x2200: case 0x2300: case 0x2600: case 0x2700:
                codebook(c->v1[s], id, p + 4, ce);
                break;
            case 0x3000: case 0x3100: case 0x3200:
                blocks(c, (int)s, id & 0xFF00, p + 4, ce, y,
                       y + h > c->h ? c->h : y + h, out);
                break;
            default:
                break;
            }
            p = ce;
        }
        y += h;
        p = se;
    }
    return 0;
}
