/*
 * jpeg.c - baseline JPEG.
 *
 * A file is a series of markers. Two of them carry tables - the
 * quantisation steps and the Huffman codes - one describes the image,
 * and then one enormous run of entropy-coded bits holds the picture.
 *
 * The picture is stored as 8x8 blocks that have been through a discrete
 * cosine transform, so each block is not sixty-four pixels but
 * sixty-four FREQUENCIES: how much of each ripple pattern that block
 * contains. Almost all of them round to zero once divided by the
 * quantisation table, which is where the compression comes from and
 * also where the loss does. Decoding is that in reverse - undo the
 * Huffman coding, multiply the steps back, and run the transform
 * backwards to get pixels.
 *
 * FOUR THINGS ABOUT THE FORMAT ARE SURPRISING and each is a bug if
 * missed:
 *
 * - The DC coefficient of every block is stored as a DIFFERENCE from
 *   the previous block of the same component, so one wrong block makes
 *   every block after it wrong rather than one square.
 * - Coefficients are in ZIGZAG order, not raster order, because that
 *   puts the frequencies most likely to be zero last.
 * - A 0xFF byte in the entropy data is followed by a stuffed 0x00, so
 *   that a real marker is still findable in the middle of the stream.
 * - Colour is subsampled: the two chroma planes are usually a quarter
 *   of the size of the luma one, and have to be stretched back.
 *
 * NO PROGRESSIVE MODE. A progressive file sends the coefficients in
 * several passes rather than one, which is a different decoder around
 * the same arithmetic. It is refused rather than half-decoded, and it
 * is the next thing to add: a good half of the photographs on the web
 * are progressive.
 */

#include "image.h"
#include "kalloc.h"

static const char *g_jerror = "no error";

static int joops(const char *why)
{
    g_jerror = why;
    return -1;
}

const char *jpeg_error(void) { return g_jerror; }

/* ------------------------------------------------------------------ */

/*
 * The cosine table, COMPUTED rather than written down. The alternative
 * is a dozen magic fixed-point constants copied from somewhere, which
 * is both unverifiable by eye and the kind of thing this project
 * derives instead - see the AES S-box for the same argument.
 *
 * cos by Taylor series, after reducing the angle into the first
 * quadrant where it converges in six terms.
 */
#define FIX     14
#define ONE     (1 << FIX)

static int64_t fix_mul(int64_t a, int64_t b) { return (a * b) >> 16; }

/* 16.16 radians in, 16.16 out. */
static int32_t taylor_cos(int64_t x)
{
    int64_t x2 = fix_mul(x, x);
    int64_t term = 65536, sum = 65536;
    int i;

    for (i = 1; i <= 6; i++) {
        term = fix_mul(term, x2) / ((2 * i - 1) * (2 * i));
        sum += (i & 1) ? -term : term;
    }

    return (int32_t)sum;
}

static int32_t fix_cos(int64_t x)
{
    static const int64_t PI2 = 411775;          /* 2*pi in 16.16 */
    static const int64_t PI  = 205887;
    static const int64_t HALF = 102944;         /* pi/2 */
    int neg = 0;

    while (x < 0) x += PI2;
    while (x >= PI2) x -= PI2;

    if (x > PI) x = PI2 - x;                    /* cos is even about pi */
    if (x > HALF) { x = PI - x; neg = 1; }      /* and odd about pi/2 */

    {
        int32_t v = taylor_cos(x);

        return neg ? -v : v;
    }
}

static int32_t g_cos[8][8];
static int     g_cos_ready;

static void cos_init(void)
{
    static const int64_t PI = 205887;
    int x, u;

    if (g_cos_ready) return;

    for (x = 0; x < 8; x++)
        for (u = 0; u < 8; u++) {
            int64_t angle = ((int64_t)(2 * x + 1) * u * PI) / 16;
            int64_t c = fix_cos(angle);

            /* c(u)/2, with c(0) = 1/sqrt(2). Two passes of this give
               the 1/4 the two-dimensional transform wants. */
            c = c * ONE / 65536 / 2;
            if (!u) c = c * 46341 / 65536;      /* 1/sqrt(2) in 16.16 */

            g_cos[x][u] = (int32_t)c;
        }

    g_cos_ready = 1;
}

/* Separable: eight one-dimensional transforms across, then eight down. */
static void idct8x8(const int32_t *in, uint8_t *out, int stride)
{
    int32_t tmp[64];
    int x, y, u;

    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++) {
            int64_t s = 0;

            for (u = 0; u < 8; u++) s += (int64_t)g_cos[x][u] * in[y * 8 + u];
            tmp[y * 8 + x] = (int32_t)(s >> FIX);
        }

    for (x = 0; x < 8; x++)
        for (y = 0; y < 8; y++) {
            int64_t s = 0;
            int v;

            for (v = 0; v < 8; v++) s += (int64_t)g_cos[y][v] * tmp[v * 8 + x];

            {
                int32_t p = (int32_t)(s >> FIX) + 128;  /* the level shift */

                if (p < 0) p = 0;
                if (p > 255) p = 255;
                out[y * stride + x] = (uint8_t)p;
            }
        }
}

/* ------------------------------------------------------------------ */

/*
 * Where each stored coefficient belongs in the block. The order walks
 * the block diagonally from the top left, which puts the frequencies
 * most likely to be zero at the end - so a block that is mostly flat
 * ends early and costs almost nothing.
 */
static const uint8_t zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

struct jhuff {
    uint8_t  counts[17];
    uint8_t  symbols[256];
    int      mincode[17], maxcode[18], valptr[17];
};

struct jcomp {
    int id, h, v, tq, td, ta;
    int dc;                             /* the running DC predictor */
    uint8_t *plane;
    int pw, ph;                         /* the plane's own size */
};

struct jpeg {
    const uint8_t *data;
    uint32_t len, at;

    uint16_t quant[4][64];
    struct jhuff dc[4], ac[4];
    struct jcomp comp[3];
    int ncomp, w, h, hmax, vmax;
    int mcux, mcuy;
    int restart;

    uint32_t bits;
    int nbits;
    int eof;
};

static void build_huff(struct jhuff *h)
{
    int code = 0, k = 0, i;

    for (i = 1; i <= 16; i++) {
        h->valptr[i] = k;
        h->mincode[i] = code;
        code += h->counts[i];
        k += h->counts[i];
        h->maxcode[i] = code - 1;
        code <<= 1;
        if (!h->counts[i]) h->maxcode[i] = -1;
    }

    h->maxcode[17] = 0x7FFFFFFF;
}

/*
 * One bit of entropy-coded data. A 0xFF in the stream is followed by a
 * stuffed 0x00; a 0xFF followed by anything else is a marker and the
 * data has ended.
 */
static int jbit(struct jpeg *j)
{
    if (!j->nbits) {
        uint8_t b;

        if (j->at >= j->len) { j->eof = 1; return 0; }
        b = j->data[j->at++];

        if (b == 0xFF) {
            if (j->at < j->len && j->data[j->at] == 0x00) j->at++;
            else { j->eof = 1; j->at--; return 0; }
        }

        j->bits = b;
        j->nbits = 8;
    }

    j->nbits--;
    return (int)((j->bits >> j->nbits) & 1);
}

static int jbits(struct jpeg *j, int n)
{
    int v = 0;

    while (n-- > 0) v = (v << 1) | jbit(j);
    return v;
}

static int jdecode(struct jpeg *j, const struct jhuff *h)
{
    int code = jbit(j);
    int len = 1;

    while (len <= 16) {
        if (h->maxcode[len] >= 0 && code <= h->maxcode[len])
            return h->symbols[h->valptr[len] + code - h->mincode[len]];
        code = (code << 1) | jbit(j);
        len++;
    }

    return -1;
}

/*
 * A value of n bits, sign-extended the way JPEG means it: the top half
 * of the range is positive and the bottom half is negative, so a
 * leading zero bit means a negative number.
 */
static int jextend(int v, int n)
{
    if (!n) return 0;
    return (v < (1 << (n - 1))) ? v - (1 << n) + 1 : v;
}

static int decode_block(struct jpeg *j, struct jcomp *c, int32_t *out)
{
    int i, t;

    for (i = 0; i < 64; i++) out[i] = 0;

    t = jdecode(j, &j->dc[c->td]);
    if (t < 0) return joops("an invalid DC code");
    if (t > 15) return joops("a DC magnitude that cannot exist");

    /* The DC is a difference from the previous block of this component.
       One wrong block therefore spoils every block after it. */
    c->dc += jextend(jbits(j, t), t);
    out[0] = c->dc * j->quant[c->tq][0];

    for (i = 1; i < 64; ) {
        int s = jdecode(j, &j->ac[c->ta]);
        int run, size;

        if (s < 0) return joops("an invalid AC code");

        run = s >> 4;
        size = s & 15;

        if (!size) {
            if (run != 15) break;               /* end of block */
            i += 16;                            /* sixteen zeroes */
            continue;
        }

        i += run;
        if (i > 63) return joops("a run past the end of a block");

        out[zigzag[i]] = jextend(jbits(j, size), size) * j->quant[c->tq][i];
        i++;
    }

    return 0;
}

/* ------------------------------------------------------------------ */

static uint16_t rd16be(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static int parse_headers(struct jpeg *j, int *progressive)
{
    uint32_t at = 2;

    *progressive = 0;

    if (j->len < 4 || j->data[0] != 0xFF || j->data[1] != 0xD8)
        return joops("not a JPEG");

    while (at + 4 <= j->len) {
        uint8_t marker;
        uint32_t seglen;
        const uint8_t *p;

        if (j->data[at] != 0xFF) return joops("a byte where a marker "
                                              "should be");
        while (at < j->len && j->data[at] == 0xFF) at++;
        if (at >= j->len) return joops("a file that ends in padding");

        marker = j->data[at++];

        if (marker == 0xD9) return joops("a JPEG with no image data");
        if (marker >= 0xD0 && marker <= 0xD7) continue;

        if (at + 2 > j->len) return joops("a truncated segment");
        seglen = rd16be(j->data + at);
        if (seglen < 2 || at + seglen > j->len)
            return joops("a segment longer than the file");
        p = j->data + at + 2;
        seglen -= 2;

        switch (marker) {
        case 0xC0:                              /* baseline */
        case 0xC1: {                            /* extended sequential */
            int i;

            if (seglen < 6) return joops("a malformed frame header");
            if (p[0] != 8) return joops("a sample precision other than eight");
            j->h = rd16be(p + 1);
            j->w = rd16be(p + 3);
            j->ncomp = p[5];

            if (!j->w || !j->h) return joops("an image with no pixels");
            if (j->w > 8192 || j->h > 8192)
                return joops("an implausibly large image");
            if (j->ncomp != 1 && j->ncomp != 3)
                return joops("a component count that is not one or three");
            if (seglen < 6 + (uint32_t)j->ncomp * 3)
                return joops("a truncated frame header");

            j->hmax = 1;
            j->vmax = 1;
            for (i = 0; i < j->ncomp; i++) {
                j->comp[i].id = p[6 + i * 3];
                j->comp[i].h  = p[7 + i * 3] >> 4;
                j->comp[i].v  = p[7 + i * 3] & 15;
                j->comp[i].tq = p[8 + i * 3];

                if (j->comp[i].h < 1 || j->comp[i].h > 2 ||
                    j->comp[i].v < 1 || j->comp[i].v > 2)
                    return joops("a sampling factor other than one or two");
                if (j->comp[i].tq > 3)
                    return joops("a quantisation table that does not exist");

                if (j->comp[i].h > j->hmax) j->hmax = j->comp[i].h;
                if (j->comp[i].v > j->vmax) j->vmax = j->comp[i].v;
            }
            break;
        }

        case 0xC2:
            *progressive = 1;
            return joops("a progressive JPEG, which is not supported");

        case 0xC4: {                            /* Huffman tables */
            uint32_t k = 0;

            while (k + 17 <= seglen) {
                int cls = p[k] >> 4, id = p[k] & 15;
                struct jhuff *h;
                int i, total = 0;

                if (cls > 1 || id > 3)
                    return joops("a Huffman table that does not exist");
                h = cls ? &j->ac[id] : &j->dc[id];

                k++;
                for (i = 1; i <= 16; i++) {
                    h->counts[i] = p[k + i - 1];
                    total += h->counts[i];
                }
                k += 16;

                if (total > 256 || k + (uint32_t)total > seglen)
                    return joops("a Huffman table longer than its segment");

                for (i = 0; i < total; i++) h->symbols[i] = p[k + i];
                k += (uint32_t)total;

                build_huff(h);
            }
            break;
        }

        case 0xDB: {                            /* quantisation tables */
            uint32_t k = 0;

            while (k < seglen) {
                int prec = p[k] >> 4, id = p[k] & 15;
                int i;

                if (id > 3) return joops("a quantisation table that does "
                                         "not exist");
                k++;

                for (i = 0; i < 64; i++) {
                    if (prec) {
                        if (k + 2 > seglen) return joops("a truncated "
                                                         "quantisation table");
                        j->quant[id][i] = rd16be(p + k);
                        k += 2;
                    } else {
                        if (k >= seglen) return joops("a truncated "
                                                      "quantisation table");
                        j->quant[id][i] = p[k++];
                    }
                }
            }
            break;
        }

        case 0xDD:                              /* restart interval */
            if (seglen < 2) return joops("a malformed restart interval");
            j->restart = rd16be(p);
            break;

        case 0xDA: {                            /* start of scan */
            int ns, i;

            if (seglen < 1) return joops("a malformed scan header");
            ns = p[0];
            if (ns != j->ncomp)
                return joops("a scan that does not cover every component");
            if (seglen < 1 + (uint32_t)ns * 2 + 3)
                return joops("a truncated scan header");

            for (i = 0; i < ns; i++) {
                int id = p[1 + i * 2];
                int k;

                for (k = 0; k < j->ncomp; k++)
                    if (j->comp[k].id == id) break;
                if (k == j->ncomp) return joops("a scan naming a component "
                                                "the frame does not have");

                j->comp[k].td = p[2 + i * 2] >> 4;
                j->comp[k].ta = p[2 + i * 2] & 15;
                if (j->comp[k].td > 3 || j->comp[k].ta > 3)
                    return joops("a scan naming a table that does not exist");
            }

            /* The entropy-coded data starts where this segment ends,
               and runs to the next marker that is not a stuffed byte. */
            j->at = at + rd16be(j->data + at);
            return 0;
        }

        default:
            break;                              /* APPn, COM and the rest */
        }

        at += 2 + seglen;
    }

    return joops("a JPEG with no scan");
}

/* ------------------------------------------------------------------ */

int jpeg_size(const uint8_t *data, uint32_t len, int *w, int *h)
{
    static struct jpeg j;
    int prog;
    int i;

    g_jerror = "no error";
    for (i = 0; i < (int)sizeof(j); i++) ((uint8_t *)&j)[i] = 0;
    j.data = data;
    j.len = len;

    if (parse_headers(&j, &prog) != 0) return -1;
    *w = j.w;
    *h = j.h;
    return 0;
}

static uint32_t clamp8(int32_t v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint32_t)v;
}

int jpeg_decode(const uint8_t *data, uint32_t len, struct image *out,
                uint32_t capacity)
{
    static struct jpeg j;
    int32_t block[64];
    int prog, i, rc = -1;
    int mx, my, x, y;
    int mcu_count = 0;

    g_jerror = "no error";
    cos_init();

    for (i = 0; i < (int)sizeof(j); i++) ((uint8_t *)&j)[i] = 0;
    j.data = data;
    j.len = len;

    if (parse_headers(&j, &prog) != 0) return -1;
    if ((uint32_t)(j.w * j.h) > capacity)
        return joops("no room for the decoded image");

    j.mcux = (j.w + j.hmax * 8 - 1) / (j.hmax * 8);
    j.mcuy = (j.h + j.vmax * 8 - 1) / (j.vmax * 8);

    for (i = 0; i < j.ncomp; i++) {
        struct jcomp *c = &j.comp[i];

        c->pw = j.mcux * c->h * 8;
        c->ph = j.mcuy * c->v * 8;
        c->plane = (uint8_t *)kalloc((uint32_t)c->pw * c->ph);
        if (!c->plane) { joops("not enough memory to decode the image");
                         goto done; }
        c->dc = 0;
    }

    for (my = 0; my < j.mcuy; my++) {
        for (mx = 0; mx < j.mcux; mx++) {
            /*
             * A restart marker resets the DC predictors and realigns to
             * a byte, so that a corrupted stream can recover instead of
             * ruining everything after it.
             */
            if (j.restart && mcu_count && !(mcu_count % j.restart)) {
                j.nbits = 0;
                while (j.at + 1 < j.len) {
                    if (j.data[j.at] == 0xFF && j.data[j.at + 1] >= 0xD0 &&
                        j.data[j.at + 1] <= 0xD7) { j.at += 2; break; }
                    j.at++;
                }
                for (i = 0; i < j.ncomp; i++) j.comp[i].dc = 0;
            }
            mcu_count++;

            for (i = 0; i < j.ncomp; i++) {
                struct jcomp *c = &j.comp[i];
                int by, bx;

                for (by = 0; by < c->v; by++)
                    for (bx = 0; bx < c->h; bx++) {
                        int px = (mx * c->h + bx) * 8;
                        int py = (my * c->v + by) * 8;

                        if (decode_block(&j, c, block) != 0) goto done;
                        idct8x8(block, c->plane + py * c->pw + px, c->pw);
                    }
            }

            if (j.eof && (my != j.mcuy - 1 || mx != j.mcux - 1)) {
                joops("the entropy data ended before the image did");
                goto done;
            }
        }
    }

    out->w = j.w;
    out->h = j.h;

    for (y = 0; y < j.h; y++) {
        uint32_t *dst = out->pixels + (uint32_t)y * j.w;

        for (x = 0; x < j.w; x++) {
            uint32_t r, g, b;

            if (j.ncomp == 1) {
                const struct jcomp *c = &j.comp[0];

                r = g = b = c->plane[y * c->pw + x];
            } else {
                /*
                 * Nearest-neighbour upsampling of the chroma planes.
                 * Bilinear would be smoother and this is what the
                 * standard's own sample decoder does; the difference is
                 * visible only at a hard colour edge.
                 */
                int Y, cb, cr;

                {
                    const struct jcomp *c = &j.comp[0];

                    Y = c->plane[(y * c->v / j.vmax) * c->pw
                                 + (x * c->h / j.hmax)];
                }
                {
                    const struct jcomp *c = &j.comp[1];

                    cb = c->plane[(y * c->v / j.vmax) * c->pw
                                  + (x * c->h / j.hmax)] - 128;
                }
                {
                    const struct jcomp *c = &j.comp[2];

                    cr = c->plane[(y * c->v / j.vmax) * c->pw
                                  + (x * c->h / j.hmax)] - 128;
                }

                /* The standard conversion, in fixed point. */
                r = clamp8(Y + ((91881 * cr) >> 16));
                g = clamp8(Y - ((22554 * cb + 46802 * cr) >> 16));
                b = clamp8(Y + ((116130 * cb) >> 16));
            }

            dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    rc = 0;

done:
    for (i = 0; i < 3; i++)
        if (j.comp[i].plane) kfree(j.comp[i].plane);
    return rc;
}
