/*
 * iv3.c - Indeo Video 3, decoded as IR32.DLL 3.22.01.43 decodes it.
 * See include/iv3.h, and docs/notes/indeo3.md for where in the driver
 * each rule below was read: the addresses in the comments are
 * segment:offset in IR32.DLL.
 *
 * **THE ARITHMETIC IS THE DRIVER'S.** Pixels are seven bits, four to a
 * dword, and every delta is added as a whole dword - so a codebook entry
 * that carries into a neighbouring pixel does here what it did there,
 * and the decoder agrees with the driver by construction rather than by
 * care. The same goes for memory: a strip is the driver's segment, laid
 * out as its setup lays it out (seg3:0000), so a vector or a re-quantised
 * index that reaches somewhere odd reads what the driver's read.
 */
#include "iv3.h"

static const char *g_err = "";

const char *iv3_error(void) { return g_err; }

#define FAIL(m) do { g_err = (m); return -1; } while (0)

/* ---- the codebooks (seg3:0360) ---------------------------------- */

/*
 * The driver's generated block, 18000h bytes as dwords: 24 codebooks of
 * 800h bytes from nought, two halves of 256 entries each, and from
 * C000h the pixel-doubled set mode 10 reads. Before generating, the
 * driver writes every dword its own byte offset, and entries past a
 * codebook's last keep that - the encoder relies on it.
 */
#define GEN_DWORDS 0x6000
static uint32_t g_gen[GEN_DWORDS];
static int g_gen_done;

/* The definitions and tables in use: the rules', until iv3_tables takes
   a driver's. The driver's definitions are 1483h bytes. */
#define CBDEFS_MAX 0x1600
static uint8_t g_cbdefs[CBDEFS_MAX];
static uint8_t g_requant[1024];
static int g_have_tables;       /* g_cbdefs and g_requant filled in      */
static int g_from_driver;       /* and they are a driver's               */

static void tables_rules(void)
{
    uint32_t i;

    for (i = 0; i < sizeof(iv3_rule_cbdefs); i++) g_cbdefs[i] = iv3_rule_cbdefs[i];
    for (i = 0; i < 1024; i++) g_requant[i] = iv3_rule_requant[i];
    g_have_tables = 1;
    g_from_driver = 0;
    g_gen_done = 0;
}

static uint32_t sx(int8_t v) { return (uint32_t)(int32_t)v; }

static void gen_tables(void)
{
    const uint8_t *e;
    uint32_t edi = 0, i;

    if (!g_have_tables) tables_rules();
    e = g_cbdefs;
    for (i = 1; i < GEN_DWORDS; i++) g_gen[i] = i * 4;
    while (*e) {
        uint32_t n = *e, k, ebp, bl, cl;
        int8_t m;

        for (k = n; k >= 1; k--) {
            int8_t a = (int8_t)e[2 * k - 1], b = (int8_t)e[2 * k];
            uint32_t v = sx(a), d;

            v = (v & 0xFFFF00FFu)
              | ((((v >> 8) + (uint32_t)(uint8_t)b) & 0xFF) << 8);
            v ^= 0x8000;
            v <<= 16;
            g_gen[edi + k - 1] = v;
            g_gen[edi + 0x100 + k - 1] = v;
            d = sx(b);
            d = (d << 8) + sx(b);
            d = (d << 8) + sx(a);
            d = (d << 8) + sx(a);
            g_gen[edi + 0x3000 + k - 1] = d;
            g_gen[edi + 0x3100 + k - 1] = d ^ 0x80000000u;
        }
        e += 2 * n + 2;
        m = (int8_t)e[-1];
        ebp = edi + n;
        if (m >= 0) {
            for (bl = 0; bl < (uint32_t)m; bl++)
                for (cl = 0; cl < (uint32_t)m; cl++) {
                    uint32_t v = (uint32_t)((int32_t)(g_gen[edi + bl]
                                 ^ 0x80000000u) >> 16);

                    v += g_gen[edi + cl] ^ 0x80000000u;
                    g_gen[ebp] = v;
                    g_gen[ebp + 0x100] = v;
                    g_gen[ebp + 0x3000] = g_gen[edi + 0x3000 + bl];
                    g_gen[ebp + 0x3100] = g_gen[edi + 0x3000 + cl];
                    ebp++;
                }
        } else {
            uint32_t mm = (uint32_t)-m;

            for (cl = 0; cl < mm; cl++)
                for (bl = 0; bl < mm; bl++) {
                    uint32_t v = (uint32_t)((int32_t)(g_gen[edi + bl]
                                 ^ 0x80000000u) >> 16);

                    v += g_gen[edi + cl] ^ 0x80000000u;
                    g_gen[ebp] = v;
                    g_gen[ebp + 0x100] = v;
                    g_gen[ebp + 0x3000] = g_gen[edi + 0x3000 + bl];
                    g_gen[ebp + 0x3100] = g_gen[edi + 0x3100 + cl];
                    ebp++;
                }
        }
        edi += 0x200;
    }
    g_gen_done = 1;
}

/* ---- cell geometry (seg14:0000) ---------------------------------- */

static int split_first(int s)
{
    if (s > 8) {
        int q = s + 8;

        if (q < 0) q += 15;
        return ((q >> 4) << 3) & 0xFF;
    }
    return s - (s >> 1);
}

static void geometry(struct iv3_geo *g, int h, int sw, int w, int stripw,
                     int flag)
{
    int16_t size[256];
    int nstr = (w + stripw - 1) / stripw, p = 1, q = 1, i;

    while (p < nstr) p += p;
    for (i = 0; i < 256; i++) g->strip[i] = 0;
    for (i = 1; i < p; i++) g->strip[i] = 2;
    for (i = p; i < 2 * p && i < 256; i++) {
        g->strip[i] = (uint8_t)(i - p);
        if (flag && i - p == 3) g->strip[i] = 2;
    }
    for (i = 2 * p; i < 256; i += 2) {
        g->strip[i] = g->strip[i >> 1];
        if (i + 1 < 256) g->strip[i + 1] = g->strip[i >> 1];
    }

    /* across: the strips are the first levels */
    if (flag) nstr = 2;
    while (q < nstr) q += q;
    for (i = 0; i < 256; i++) size[i] = 0;
    for (i = q; i < 2 * q && i < 256; i++) size[i] = (int16_t)sw;
    for (i = 2 * q; i < 256; i += 2) {
        int par = size[i >> 1], f = split_first(par);

        size[i] = (int16_t)f;
        size[i + 1] = (int16_t)(par - f);
    }
    g->xoff[1] = 0;
    g->wq[1] = (uint8_t)(size[1] >> 2);
    g->wq[0] = 0;
    for (i = 2; i < 256; i++) {
        int32_t x = (int32_t)g->xoff[i - 1] + size[i - 1];

        if (x == sw) x = 0;
        g->xoff[i] = (uint32_t)x;
        if (size[i] < 4) { g->xoff[i] = 0; g->wq[i] = 0x63; }
        else g->wq[i] = (uint8_t)(size[i] >> 2);
    }

    /* down: the whole height, split by the same rule */
    for (i = 0; i < 256; i++) size[i] = 0;
    size[1] = (int16_t)h;
    for (i = 2; i < 256; i += 2) {
        int par = size[i >> 1], f = split_first(par);

        size[i] = (int16_t)f;
        size[i + 1] = (int16_t)(par - f);
    }
    g->yoff[1] = 0;
    g->hq[1] = (uint8_t)(size[1] >> 2);
    g->hq[0] = 0;
    for (i = 2; i < 256; i++) {
        int32_t y = (int32_t)g->yoff[i - 1]
                  + (int32_t)size[i - 1] * IV3_PITCH;

        if (y == h * IV3_PITCH) y = 0;
        g->yoff[i] = (uint32_t)y;
        if (size[i] < 4) { g->yoff[i] = 0xF423F; g->hq[i] = 0x63; }
        else g->hq[i] = (uint8_t)(size[i] >> 2);
    }
}

/* ---- memory (seg3:0000) ------------------------------------------ */

/*
 * One segment per strip: a guard row of 40h, the four chroma buffers
 * side by side 44 bytes apart (V and U, each twice), four rows of gap,
 * then each luma buffer behind a guard row of its own. PAD in front
 * keeps a vector reaching above the first guard inside the allocation.
 */
#define PAD (8 * IV3_PITCH)

static uint32_t layout(struct iv3 *s, uint32_t h)
{
    uint32_t g1 = 176 + h * 44 + 0x2C0, a, b;

    s->base[1] = PAD + 180;
    s->base[4] = PAD + 180 + 44;
    s->base[2] = PAD + 180 + 88;
    s->base[5] = PAD + 180 + 132;
    a = PAD + g1 + 184;
    b = a + (h + 2) * IV3_PITCH;
    s->base[0] = a;
    s->base[3] = b;
    return b + (h + 8) * IV3_PITCH + PAD;
}

uint32_t iv3_size(uint32_t w, uint32_t h)
{
    struct iv3 t;

    if (!w || !h || w > IV3_MAXW || h > IV3_MAXH) return 0;
    return ((w + 159) / 160) * layout(&t, h);
}

int iv3_init(struct iv3 *s, void *mem, uint32_t w, uint32_t h)
{
    uint8_t *m = mem;
    uint32_t i, j, flag, lw, clw;

    if (!iv3_size(w, h)) FAIL("a picture larger than 640 by 480");
    if (!g_gen_done) gen_tables();
    s->w = w; s->h = h;
    s->cw = ((w / 4) + 3) & ~3u;
    s->ch = ((h / 4) + 3) & ~3u;
    s->nstrips = (w + 159) / 160;
    s->seglen = layout(s, h);
    for (i = 0; i < s->nstrips; i++) {
        uint8_t *g = m + i * s->seglen;

        s->seg[i] = g;
        for (j = 0; j < s->seglen; j++) g[j] = 0;
        for (j = 0; j < 176; j++) g[PAD + j] = 0x40;
        for (j = 0; j < 176; j++) {
            g[s->base[0] - 184 + j] = 0x40;
            g[s->base[3] - 184 + j] = 0x40;
        }
    }
    for (i = 0; i < 16; i++)
        for (j = 0; j < 0x200; j++) s->slot[i][j] = 0;

    flag = w > 0x140 && w <= 0x1E0;
    lw = (w - 1) % 160 + 1;
    clw = (((w / 4) + 3) & ~3u);
    clw = (clw - 1) % 40 + 1;
    geometry(&s->geo[0][0], (int)h, 160, (int)w, 160, (int)flag);
    geometry(&s->geo[0][1], (int)h, (int)lw, (int)w, 160, (int)flag);
    geometry(&s->geo[1][0], (int)s->ch, 40, (int)s->cw, 40, (int)flag);
    geometry(&s->geo[1][1], (int)s->ch, (int)clw, (int)s->cw, 40,
             (int)flag);
    s->shown = 0;
    return 0;
}

/* ---- one plane --------------------------------------------------- */

static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
         | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* The driver's two packed averages, which agree for seven-bit pixels and
   differ when a pixel has overflowed: the left half of a mode 10 block
   shifts and masks with 7F7F7F7Fh, the right half masks with FEFEFEFEh
   and then shifts (seg3:1EF7 to 1F0D). */
static uint32_t avgl(uint32_t a, uint32_t b)
{
    return (uint32_t)((int32_t)(a + b) >> 1) & 0x7F7F7F7Fu;
}

static uint32_t avgr(uint32_t a, uint32_t b)
{
    return ((a + b) & 0xFEFEFEFEu) >> 1;
}

struct plane {
    struct iv3 *s;
    const uint8_t *d;           /* the frame data                    */
    uint32_t len, p;            /* EBP                               */
    uint8_t bl;                 /* the bit byte and its sentinel     */
    int cur, ref, luma;
    uint32_t altq;
    int32_t mv[256];
    uint32_t nmv;
};

static int byte_at(struct plane *q, uint32_t at, uint32_t *v)
{
    if (at >= q->len) return -1;
    *v = q->d[at];
    return 0;
}

static int bit(struct plane *q, int refill)
{
    int c = q->bl >> 7;

    q->bl = (uint8_t)(q->bl << 1);
    if (refill && c && !q->bl) {
        uint32_t b;

        if (byte_at(q, q->p, &b)) return -1;
        q->p++;
        c = (int)(b >> 7);
        q->bl = (uint8_t)((b << 1) | 1);
    }
    return c;
}

/* A cell's region of a segment, checked once: rows from -1 (the row
   above) to h, and the width plus the reach of a vector. */
static int inside(const struct plane *q, int32_t at, int32_t lo,
                  int32_t hi)
{
    return at + lo >= 0 && at + hi <= (int32_t)q->s->seglen;
}

static int copy_mc(struct plane *q, uint8_t *g, uint32_t dst, int32_t off,
                   int w, int h)
{
    int32_t src = (int32_t)(q->s->base[q->ref] - q->s->base[q->cur])
                + (int32_t)dst + (off >> 2);
    int vh = off & 1, hh = off & 2, r, c;

    if (!inside(q, src, -IV3_PITCH, (h + 1) * IV3_PITCH + w + 4)
        || !inside(q, (int32_t)dst, 0, h * IV3_PITCH + w))
        FAIL("a motion vector outside the strip");
    for (r = 0; r < h; r++)
        for (c = 0; c < w; c++) {
            const uint8_t *a = g + src + r * IV3_PITCH + c;
            uint32_t v;

            if (vh && hh) {
                uint32_t t = (uint32_t)(a[0] + a[1]) >> 1;
                uint32_t u = (uint32_t)(a[IV3_PITCH] + a[IV3_PITCH + 1]) >> 1;

                v = (t + u) >> 1;
            } else if (vh) {
                v = (uint32_t)(a[0] + a[IV3_PITCH]) >> 1;
            } else if (hh) {
                v = (uint32_t)(a[0] + a[1]) >> 1;
            } else {
                v = a[0];
            }
            g[dst + r * IV3_PITCH + c] = (uint8_t)v;
        }
    return 0;
}

/* Modes 0 and 1 (seg3:0E8C to 1408): four-pixel columns in bands of four
   rows, a byte a row, the special codes emulated as the driver keeps its
   pointer and its toggle. */
static int mode01(struct plane *q, uint8_t *g, uint32_t cell, int w4,
                  int h4, const uint32_t *h0, const uint32_t *h1, int inter)
{
    int nb = w4 * h4, i = 0, t = 0;

    while (i < nb) {
        uint32_t at = cell + (uint32_t)(i / w4) * 4 * IV3_PITCH
                    + (uint32_t)(i % w4) * 4;
        uint32_t eax = rd32(g + at - IV3_PITCH), code, c2, n;
        int r = 0, done = 0;

        i++;
        while (r < 4) {
            if (inter) eax = rd32(g + at + r * IV3_PITCH);
            if (byte_at(q, q->p + (uint32_t)r, &code))
                FAIL("a frame that runs off its end");
            if (code >= 0xF8) {
                if (r == 0 && code == 0xFB) {
                    if (byte_at(q, q->p + 1, &n))
                        FAIL("a frame that runs off its end");
                    q->p += 2;
                    i--;
                    if (n >= 1 && n <= 31) {
                        if (t) { t = 0; n--; }
                        while (n-- && i < nb) {
                            uint32_t a2 = cell
                                + (uint32_t)(i / w4) * 4 * IV3_PITCH
                                + (uint32_t)(i % w4) * 4;
                            uint32_t v = rd32(g + a2 - IV3_PITCH);
                            int k;

                            if (!inter)
                                for (k = 0; k < 4; k++)
                                    wr32(g + a2 + k * IV3_PITCH, v);
                            i++;
                        }
                    } else if (n >= 33 && n <= 63) {
                        i += (int)n - 32;
                        if (i > nb) i = nb;
                    } else {
                        FAIL("a run code the driver has no case for");
                    }
                    done = 1;
                    break;
                }
                if (r == 0 && (code == 0xFC || code == 0xFD)) {
                    int k;

                    if (code == 0xFC) t ^= 1;
                    if (!t) q->p++;
                    if (!inter)
                        for (k = 0; k < 4; k++)
                            wr32(g + at + k * IV3_PITCH, eax);
                    done = 1;
                    break;
                }
                if (r == 0 && (code == 0xF9 || code == 0xFA)) {
                    if (code == 0xF9) t ^= 1;
                    if (!t) q->p++;
                    done = 1;
                    break;
                }
                if ((r == 0 || r == 1) && code == 0xFE) {
                    int k;

                    if (!inter)
                        for (k = r; k < 3; k++)
                            wr32(g + at + k * IV3_PITCH, eax);
                    q->p -= (uint32_t)(2 - r);
                    r = 3;
                    continue;
                }
                if (r == 0 && code == 0xFF) {
                    if (!inter) {
                        wr32(g + at, eax);
                        wr32(g + at + IV3_PITCH, eax);
                    }
                    q->p -= 1;
                    r = 2;
                    continue;
                }
                if ((r == 1 || r == 2)
                    && (code == 0xFB || code == 0xFC || code == 0xFD)) {
                    int k;

                    if (code != 0xFD) { t ^= 1; q->p--; }
                    if (!inter)
                        for (k = r; k < 4; k++)
                            wr32(g + at + k * IV3_PITCH, eax);
                    q->p += (uint32_t)r + 1;
                    done = 1;
                    break;
                }
                if (r == 3 && (code == 0xFB || code == 0xFC)) {
                    t ^= 1;
                    if (!inter) wr32(g + at + 3 * IV3_PITCH, eax);
                    q->p += 3;
                    done = 1;
                    break;
                }
                FAIL("a special code not decoded here");
            }
            {
                const uint32_t *tab = (r & 1) ? h0 : h1;

                eax += tab[code];
                if (eax & 0x80000000u) {
                    eax ^= 0x80008000u;
                    if (byte_at(q, q->p + (uint32_t)r + 1, &c2))
                        FAIL("a frame that runs off its end");
                    q->p++;
                    eax = (eax & 0xFFFF0000u)
                        | ((eax + (tab[c2] >> 16)) & 0xFFFF);
                }
            }
            wr32(g + at + r * IV3_PITCH, eax);
            r++;
        }
        if (!done) q->p += 4;
    }
    return 0;
}

/* Mode 10 (seg3:1BB1 intra, 2299 inter): 8x8 blocks, one byte a pair of
   rows, with the pixel-doubled tables. */
static int mode10(struct plane *q, uint8_t *g, uint32_t cell, int w4,
                  int h4, const uint32_t *c0, const uint32_t *c4,
                  int inter, int top)
{
    int bw = w4 / 2, nb = bw * (h4 / 2), i = 0, t = 0;

    while (i < nb) {
        int band = i / bw;
        uint32_t at = cell + (uint32_t)band * 8 * IV3_PITCH
                    + (uint32_t)(i % bw) * 8;
        const uint8_t *ab = g + at - IV3_PITCH;
        uint32_t pa = rd32(ab), pb = rd32(ab + 4), eax, ebx, code, c2, n;
        int k = 0, done = 0, r;

        i++;
        if (band == 0) {
            eax = ab[0] * 0x0101u | ab[2] * 0x01010000u;
            ebx = ab[4] * 0x0101u | ab[6] * 0x01010000u;
        } else {
            eax = pa;
            ebx = pb;
        }
        while (k < 4) {
            if (byte_at(q, q->p + (uint32_t)k, &code))
                FAIL("a frame that runs off its end");
            if (code >= 0xF8) {
                if (k == 0 && code == 0xFB) {
                    if (byte_at(q, q->p + 1, &n))
                        FAIL("a frame that runs off its end");
                    q->p += 2;
                    i--;
                    if (n >= 1 && n <= 31) {
                        if (t) { t = 0; n--; }
                        while (n-- && i < nb) {
                            int b2 = i / bw;
                            uint32_t a2 = cell
                                + (uint32_t)b2 * 8 * IV3_PITCH
                                + (uint32_t)(i % bw) * 8;
                            const uint8_t *x = g + a2 - IV3_PITCH;
                            uint32_t e, f;

                            i++;
                            if (inter) continue;
                            if (b2 == 0) {
                                e = x[0] * 0x0101u | x[2] * 0x01010000u;
                                f = x[4] * 0x0101u | x[6] * 0x01010000u;
                            } else {
                                e = rd32(x);
                                f = rd32(x + 4);
                            }
                            wr32(g + a2, avgl(e, rd32(x)));
                            wr32(g + a2 + 4, avgr(f, rd32(x + 4)));
                            for (r = 1; r < 8; r++) {
                                wr32(g + a2 + r * IV3_PITCH, e);
                                wr32(g + a2 + r * IV3_PITCH + 4, f);
                            }
                        }
                    } else if (n >= 33 && n <= 63) {
                        i += (int)n - 32;
                        if (i > nb) i = nb;
                    } else {
                        FAIL("a run code the driver has no case for");
                    }
                    done = 1;
                    break;
                }
                if (k == 0 && (code == 0xF9 || code == 0xFA)) {
                    if (code == 0xF9) t ^= 1;
                    if (!t) q->p++;
                    done = 1;
                    break;
                }
                if ((code == 0xFC || code == 0xFD)
                    || (code == 0xFB && k > 0)) {
                    if (k == 0) {
                        if (code == 0xFC) t ^= 1;
                        if (!t) q->p++;
                    } else {
                        if (code != 0xFD) { t ^= 1; q->p--; }
                        q->p += (uint32_t)k + 1;
                    }
                    if (!inter) {
                        for (r = k ? 2 * k : 1; r < 8; r++) {
                            wr32(g + at + r * IV3_PITCH, eax);
                            wr32(g + at + r * IV3_PITCH + 4, ebx);
                        }
                        if (k == 0) {
                            wr32(g + at, avgl(eax, pa));
                            wr32(g + at + 4, avgr(ebx, pb));
                        }
                    }
                    done = 1;
                    break;
                }
                if ((k == 0 && (code == 0xFE || code == 0xFF))
                    || (k == 1 && code == 0xFE)) {
                    int last = code == 0xFF ? 2 : 3;

                    if (!inter) {
                        if (k == 0) {
                            wr32(g + at, avgl(eax, pa));
                            wr32(g + at + 4, avgr(ebx, pb));
                        }
                        for (r = k ? 2 * k : 1; r < 2 * last; r++) {
                            wr32(g + at + r * IV3_PITCH, eax);
                            wr32(g + at + r * IV3_PITCH + 4, ebx);
                        }
                    }
                    pa = eax;
                    pb = ebx;
                    q->p -= (uint32_t)(last - k - 1);
                    k = last;
                    continue;
                }
                FAIL("a special code not decoded here");
            }
            if (inter) {
                uint8_t *r0 = g + at + 2 * k * IV3_PITCH;
                uint8_t *r1 = r0 + IV3_PITCH;
                uint32_t d4 = c4[code], a = rd32(r0 + 4) + d4;
                uint32_t b = rd32(r1 + 4) + d4;

                c2 = code;
                if (a & 0x80000000u) {
                    if (byte_at(q, q->p + (uint32_t)k + 1, &c2))
                        FAIL("a frame that runs off its end");
                    q->p++;
                    a ^= 0x80000000u;
                    b ^= 0x80000000u;
                }
                wr32(r0 + 4, a);
                wr32(r1 + 4, b);
                wr32(r0, rd32(r0) + c0[c2]);
                wr32(r1, rd32(r1) + c0[c2]);
            } else {
                uint8_t *re = g + at + 2 * k * IV3_PITCH;
                uint8_t *ro = re + IV3_PITCH;

                ebx += c4[code];
                c2 = code;
                if (ebx & 0x80000000u) {
                    if (byte_at(q, q->p + (uint32_t)k + 1, &c2))
                        FAIL("a frame that runs off its end");
                    q->p++;
                    ebx ^= 0x80000000u;
                }
                eax += c0[c2];
                wr32(ro, eax);
                wr32(ro + 4, ebx);
                if (k == 0 && top && band == 0) {
                    wr32(re, eax);
                    wr32(re + 4, ebx);
                } else {
                    wr32(re, avgl(eax, pa));
                    wr32(re + 4, avgr(ebx, pb));
                }
                pa = eax;
                pb = ebx;
            }
            k++;
        }
        if (!done) q->p += 4;
    }
    return 0;
}

/* A VQ leaf over a cell (seg3:07BB). */
static int leaf(struct plane *q, int cl, int ch, int32_t mv, int hasmv)
{
    struct iv3 *s = q->s;
    const struct iv3_geo *g0 = &s->geo[q->luma ? 0 : 1][0];
    uint32_t st = g0->strip[ch];
    const struct iv3_geo *g;
    uint8_t *mem;
    uint32_t cell;
    int w4, h4, top, b;

    if (st >= s->nstrips) FAIL("a cell outside the picture");
    g = st == s->nstrips - 1 ? &s->geo[q->luma ? 0 : 1][1] : g0;
    h4 = g->hq[cl];
    w4 = g->wq[ch];
    if (h4 == 0x63 || w4 == 0x63 || !h4 || !w4)
        FAIL("a cell the driver has no size for");
    mem = s->seg[st];
    top = g->yoff[cl] == 0;
    cell = s->base[q->cur] + g->yoff[cl] + g->xoff[ch];
    if (!inside(q, (int32_t)cell, -IV3_PITCH - 4,
                h4 * 4 * IV3_PITCH + w4 * 4 + 4))
        FAIL("a cell outside its strip");

    if (hasmv && copy_mc(q, mem, cell, mv, w4 * 4, h4 * 4)) return -1;

    b = bit(q, 0);
    if (b < 0) FAIL("a frame that runs off its end");
    if (!b) {
        int b3 = bit(q, 1), b4 = bit(q, 0), r;

        if (b3 < 0 || b4 < 0) FAIL("a frame that runs off its end");
        if (b4 || hasmv) return 0;            /* marked, or the copy */
        for (r = 0; r < h4 * 4; r++) {       /* the row above, down */
            int c;

            for (c = 0; c < w4 * 4; c++)
                mem[cell + r * IV3_PITCH + c] =
                    mem[cell + (r - 1) * IV3_PITCH + c];
        }
        return 0;
    }

    {
        uint32_t v, mode, cb, ix;

        if (byte_at(q, q->p, &v)) FAIL("a frame that runs off its end");
        q->p++;
        mode = v >> 4;
        cb = v & 15;
        if ((cb & 8) && (mode == 0 || mode == 3 || mode == 10)) {
            int c;

            for (c = w4 * 4 - 1; c >= 0; c--) {
                uint32_t at = cell - IV3_PITCH + (uint32_t)c;
                uint32_t k = (cb & 7) * 128 + mem[at];

                if (k >= 1024)
                    FAIL("a pixel past the re-quantisation tables");
                mem[at] = g_requant[k];
            }
        }
        ix = (q->altq + cb) * 0x200;
        if ((mode == 0 || mode == 10) && q->altq + cb >= 16
            && q->altq + cb < 20 && !g_from_driver)
            FAIL("codebooks 16 to 19, which only IR32.DLL has");
        if (mode == 0) {
            if (ix + 0x200 > 0x3000) FAIL("a codebook past the last");
            return mode01(q, mem, cell, w4, h4, g_gen + ix,
                          g_gen + ix + 0x100, hasmv);
        }
        if (mode == 1)
            return mode01(q, mem, cell, w4, h4, s->slot[cb],
                          s->slot[cb] + 0x100, hasmv);
        if (mode == 10) {
            if (ix + 0x200 > 0x3000) FAIL("a codebook past the last");
            if ((w4 & 1) || (h4 & 1)) FAIL("a mode 10 cell not 8 aligned");
            return mode10(q, mem, cell, w4, h4, g_gen + 0x3000 + ix,
                          g_gen + 0x3100 + ix, hasmv, top);
        }
        FAIL("a coding mode not decoded here");
    }
}

/* The cell trees (seg3:0733 to 0C6A), walked as the driver walks them:
   two bits a level in the path, a marker for the VQ tree. */
static int plane(struct plane *q)
{
    uint32_t edi = 1, esi = 0, steps = 0;
    uint8_t cl = 1, ch = 1;
    int32_t mv = 0;
    int hasmv = 0;

    q->bl = 0x80;
    for (;;) {
        int b1 = bit(q, 1), b2;

        if (b1 < 0) FAIL("a frame that runs off its end");
        if (++steps > 200000) FAIL("a cell tree that does not end");
        if (!b1) {
            edi <<= 2;
            esi <<= 1;
            b2 = bit(q, 0);
            if (!b2) { cl = (uint8_t)(cl + cl); edi += 2; }
            else ch = (uint8_t)(ch + ch);
            if (edi >> 30) FAIL("a cell tree too deep");
            continue;
        }
        if (!esi) {
            uint32_t v;

            edi = (edi << 2) | 1;
            esi = 1;
            b2 = bit(q, 0);
            hasmv = b2;
            if (b2) {
                if (byte_at(q, q->p, &v))
                    FAIL("a frame that runs off its end");
                q->p++;
                if (v >= q->nmv) FAIL("a motion vector not in the table");
                mv = q->mv[v];
            }
            continue;
        }
        if (leaf(q, cl, ch, mv, hasmv)) return -1;
        for (;;) {
            if (edi & 1) {
                if (esi == 1) {
                    esi = 0;
                    hasmv = 0;
                } else {
                    esi >>= 1;
                    if (edi & 2) cl >>= 1;
                    else ch >>= 1;
                }
                edi >>= 2;
                if (!edi) return 0;
                continue;
            }
            edi++;
            if (edi & 2) cl++;
            else ch++;
            break;
        }
    }
}

/* What the driver does after each plane (seg3:0C71 to 0D73): each strip's
   neighbours' edge pixels into its margins, and the luma's outer edges
   one pixel wider. */
static void margins(struct iv3 *s, int idx)
{
    int luma = idx == 0 || idx == 3;
    uint32_t b = s->base[idx], st, r;
    uint32_t rows = luma ? s->h : s->h / 4;
    uint32_t sw = luma ? 160 : 40;
    uint32_t lw = luma ? (s->w - 1) % 160 + 1 : ((s->w - 1) % 160 + 1) / 4;

    if (luma)
        for (r = 0; r < rows; r++)
            s->seg[0][b + r * IV3_PITCH - 1] = s->seg[0][b + r * IV3_PITCH];
    for (st = 0; st + 1 < s->nstrips; st++)
        for (r = 0; r < rows; r++) {
            uint8_t *c = s->seg[st] + b + r * IV3_PITCH;
            uint8_t *n = s->seg[st + 1] + b + r * IV3_PITCH;
            uint32_t e = rd32(n), f = rd32(c + sw - 4);

            wr32(n - 4, f);
            wr32(c + sw, e);
        }
    {
        uint8_t *c = s->seg[s->nstrips - 1] + b;

        for (r = 0; r < rows; r++)
            c[r * IV3_PITCH + lw] = c[r * IV3_PITCH + lw - 1];
    }
}

/* ---- a frame ----------------------------------------------------- */

int iv3_frame(struct iv3 *s, const uint8_t *p, uint32_t len)
{
    const uint8_t *d;
    uint32_t dlen, flags, i, pl;
    static struct plane q;

    if (len < 16 + 0x30) FAIL("a frame shorter than its header");
    if ((rd32(p) ^ rd32(p + 4) ^ rd32(p + 12) ^ 0x46524D48u) != rd32(p + 8))
        FAIL("a frame whose header does not check");
    d = p + 16;
    dlen = len - 16;
    if ((d[0] | d[1] << 8) != 0x20) FAIL("a frame of another version");
    flags = d[2] | (uint32_t)d[3] << 8;
    if (rd32(d + 4) == 0x80) return 0;          /* nothing changed */
    if (d[2] & 2) FAIL("a frame the driver refuses (seg5:0784)");
    for (i = 0; i < 16; i++) {
        uint32_t v = d[0x20 + i], j;

        if (!v) continue;
        for (j = 0; j < 0x100; j++) {
            s->slot[i][j] = g_gen[(v >> 4) * 0x200 + j];
            s->slot[i][0x100 + j] = g_gen[(v & 15) * 0x200 + j];
        }
    }
    for (pl = 3; pl-- > 0; ) {
        uint32_t off = rd32(d + 0x10 + 4 * pl), n, k;

        q.s = s;
        q.d = d;
        q.len = dlen;
        q.luma = pl == 0;
        q.altq = d[8];
        if (d[3] & 2) { q.cur = (int)pl + 3; q.ref = (int)pl; }
        else { q.cur = (int)pl; q.ref = (int)pl + 3; }
        if (off + 4 > dlen) FAIL("a plane outside the frame");
        n = d[off] | (uint32_t)d[off + 1] << 8;
        if (n > 256 || off + 4 + 2 * n > dlen)
            FAIL("a motion vector table outside the frame");
        q.nmv = n;
        for (k = 0; k < n; k++) {
            int a = (int8_t)d[off + 4 + 2 * k];
            int b = (int8_t)d[off + 5 + 2 * k];
            int ha = (flags & 0x20) != 0, hb = (flags & 0x10) != 0;
            int a2 = ha ? a >> 1 : a, b2 = hb ? b >> 1 : b;
            int32_t o = (a2 * 176 + b2) * 4;

            if (ha) o += a2 & 1;
            if (hb) o += 2 * (b2 & 1);
            q.mv[k] = o;
        }
        q.p = off + 4 + 2 * n;
        if (plane(&q)) return -1;
        margins(s, q.cur);
    }
    s->shown = (d[3] & 2) ? 3 : 0;
    return 0;
}

/* IF09 out (seg3:507B): each stored dword shifted left once, so a pixel
   that overflowed seven bits carries into its neighbour as it did there. */
static uint8_t px2(const uint8_t *row, uint32_t x)
{
    uint32_t b = x & ~3u, v = rd32(row + b) << 1;

    return (uint8_t)(v >> (8 * (x & 3)));
}

void iv3_planes(const struct iv3 *s, uint8_t *y, uint8_t *v, uint8_t *u)
{
    uint32_t r, c, cw = s->w / 4;

    for (r = 0; r < s->h; r++)
        for (c = 0; c < s->w; c++)
            y[r * s->w + c] = px2(s->seg[c / 160] + s->base[s->shown]
                                  + r * IV3_PITCH, c % 160);
    for (r = 0; r < s->h / 4; r++)
        for (c = 0; c < cw; c++) {
            const uint8_t *g = s->seg[c / 40] + r * IV3_PITCH;

            v[r * cw + c] = px2(g + s->base[1 + s->shown], c % 40);
            u[r * cw + c] = px2(g + s->base[2 + s->shown], c % 40);
        }
}

/* ---- the driver's own tables -------------------------------------- */

/* Where NEEDLE, LEN bytes, first occurs in HAY, or -1. */
static int32_t find(const uint8_t *hay, uint32_t hlen, const uint8_t *needle,
                    uint32_t len)
{
    uint32_t i, j;

    if (len > hlen) return -1;
    for (i = 0; i + len <= hlen; i++) {
        if (hay[i] != needle[0]) continue;
        for (j = 1; j < len && hay[i + j] == needle[j]; j++) {}
        if (j == len) return (int32_t)i;
    }
    return -1;
}

/* Codebook 8's four values the rules do not give: the driver clamps it
   at 118 where the other steps clamp at their largest multiple. */
static int clamp118(int8_t rule, int8_t drv)
{
    return drv == rule || ((rule > 118 || rule < -118)
                           && drv == (rule > 0 ? 118 : -118));
}

int iv3_tables(const uint8_t *dll, uint32_t len)
{
    static uint8_t rq[1024];
    uint32_t book0 = 2u * iv3_rule_cbdefs[0] + 2u, pr = 0, pd, start, k, i;
    uint32_t diff = 0;
    int32_t at;

    /* codebook 0 is the rules' exactly, so it is where to start */
    at = find(dll, len, iv3_rule_cbdefs, book0);
    if (at < 0) FAIL("no Indeo 3 codebooks in this IR32.DLL");
    start = pd = (uint32_t)at;
    for (k = 0; k < 24; k++) {
        uint32_t nr = iv3_rule_cbdefs[pr], nd, step = (k & 7) + 2;

        if (pd >= len) FAIL("IR32.DLL's codebooks run off its end");
        nd = dll[pd];
        if (pd + 2 * nd + 2 >= len || pd + 2 * nd + 3 - start > CBDEFS_MAX)
            FAIL("IR32.DLL's codebooks run off its end");
        if (k < 16 || k >= 20) {
            if (nd != nr || dll[pd + 2 * nd + 1] != iv3_rule_cbdefs[pr + 2 * nr + 1])
                FAIL("an IR32.DLL whose codebooks are not the ones the rules make");
            for (i = 1; i <= 2 * nr; i++) {
                int8_t r = (int8_t)iv3_rule_cbdefs[pr + i], d = (int8_t)dll[pd + i];

                if (r != d && !(k == 8 && step == 2 && clamp118(r, d)))
                    FAIL("an IR32.DLL whose codebooks are not the ones the rules make");
            }
        }
        pr += 2 * nr + 2;
        pd += 2 * nd + 2;
    }
    if (pd >= len || dll[pd] != 0) FAIL("IR32.DLL's codebooks do not end where they should");
    pd++;

    /* the re-quantisation tables: table 0 is the rules' exactly */
    at = find(dll, len, iv3_rule_requant, 128);
    if (at < 0 || (uint32_t)at + 1024 > len)
        FAIL("no Indeo 3 re-quantisation tables in this IR32.DLL");
    for (i = 0; i < 1024; i++) {
        uint32_t s = i / 128 + 2;
        int r = iv3_rule_requant[i], d = dll[(uint32_t)at + i];

        rq[i] = (uint8_t)d;
        if (d == r) continue;
        if (++diff > 8 || d > 127 || (d - 64 + 128 * (int)s) % (int)s
            || d - r > (int)s || r - d > (int)s)
            FAIL("an IR32.DLL whose re-quantisation tables are not the ones the rules make");
    }

    /* found and checked: the driver's from here on */
    for (i = 0; i < pd - start; i++) g_cbdefs[i] = dll[start + i];
    for (i = 0; i < 1024; i++) g_requant[i] = rq[i];
    g_have_tables = 1;
    g_from_driver = 1;
    g_gen_done = 0;
    return 0;
}

int iv3_tables_loaded(void)
{
    return g_from_driver;
}

/* ---- the boot check ---------------------------------------------- */

/*
 * A frame built by hand, 160x16, so that every expected pixel is worked
 * out on paper rather than read off this decoder. Luma: one cell, coded
 * in mode 0 with codebook 0 - its first column's row 0 is entry 203,
 * the whole entry of pairs 1 and 1, (2,2)+(2,2), so 40h + 2 = 42h; FD
 * gives rows 1 to 3 the same; then FB runs of 31, 31, 31, 31, 31 and 4
 * fill the other 159 blocks each from the row above it - so column 0
 * is 42h all the way down and everything else the guard row's 40h.
 * Chroma: one cell each with no data, filled from the guard row.
 */
static const uint8_t g_frame[16 + 0x4E] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x5E, 0x00, 0x00, 0x00,     /* size 5Eh  */
    0x20, 0x00, 0x05, 0x00, 0x5E, 0x00, 0x00, 0x00,     /* version   */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x30, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00,     /* Y, V      */
    0x49, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     /* U         */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,     /* slots     */
    0x00, 0x00, 0x00, 0x00, 0xB0, 0x00, 0xCB, 0xFD,     /* Y at 30h  */
    0xFB, 0x1F, 0xFB, 0x1F, 0xFB, 0x1F, 0xFB, 0x1F,
    0xFB, 0x1F, 0xFB, 0x04,
    0x00, 0x00, 0x00, 0x00, 0xA0,                       /* V at 44h  */
    0x00, 0x00, 0x00, 0x00, 0xA0,                       /* U at 49h  */
};

int iv3_selftest_bits(void)
{
    static struct iv3 s;
    static uint8_t mem[200000];
    static uint8_t y[160 * 16], v[40 * 4], u[40 * 4];
    uint8_t f[sizeof g_frame];
    int score = 0, ok, i;

    for (i = 0; i < (int)sizeof f; i++) f[i] = g_frame[i];
    wr32(f + 8, rd32(f) ^ rd32(f + 4) ^ rd32(f + 12) ^ 0x46524D48u);
    if (iv3_size(160, 16) > sizeof mem) return -1;
    if (iv3_init(&s, mem, 160, 16)) return -1;

    /* 1-4: codebook 0 as worked out from its first two pairs */
    if (g_gen[1] == 0x82020000u) score |= 1;          /* half (2,2)  */
    if (g_gen[0x100 + 203] == 0x02020202u) score |= 2; /* whole 1,1  */
    if (g_gen[0x3000 + 1] == 0x02020202u
        && g_gen[0x3100 + 1] == 0x82020202u) score |= 4; /* doubled  */
    if (g_gen[250] == 1000) score |= 8;           /* past the last   */

    /* 5: the frame decodes */
    if (iv3_frame(&s, f, sizeof f) == 0) score |= 16;
    iv3_planes(&s, y, v, u);

    /* 6: column 0 is 84h all the way down, the rest 80h */
    ok = 1;
    for (i = 0; i < 160 * 16; i++)
        if (y[i] != ((i % 160) < 4 ? 0x84 : 0x80)) ok = 0;
    if (ok) score |= 32;

    /* 7: both chroma planes the guard row's 80h */
    ok = 1;
    for (i = 0; i < 40 * 4; i++)
        if (v[i] != 0x80 || u[i] != 0x80) ok = 0;
    if (ok) score |= 64;

    /* 8, 9: a made-up driver image - the rules' tables with codebook 16
       given three pairs and one re-quantisation value moved a step - is
       taken and used; the same with one byte of codebook 3 damaged is
       refused. Then the rules again. */
    {
        static uint8_t img[7000];
        uint32_t n = 0, pr = 0, k, j, cb3 = 0;

        for (j = 0; j < 40; j++) img[n++] = (uint8_t)(0x90 + j);
        for (k = 0; k < 24; k++) {
            uint32_t nr = iv3_rule_cbdefs[pr];

            if (k == 3) cb3 = n + 5;
            if (k == 16) {
                static const uint8_t b16[] = { 3, 0, 0, 5, 7, 0xFB, 0xF9, 0xFF };
                for (j = 0; j < sizeof(b16); j++) img[n++] = b16[j];
            } else {
                for (j = 0; j < 2 * nr + 2; j++) img[n++] = iv3_rule_cbdefs[pr + j];
            }
            pr += 2 * nr + 2;
        }
        img[n++] = 0;
        for (j = 0; j < 30; j++) img[n++] = (uint8_t)(0x60 + j);
        for (j = 0; j < 1024; j++) img[n + j] = iv3_rule_requant[j];
        img[n + 128 + 7] = 10;             /* table 1 at 7: one step up */
        n += 1024;

        img[cb3] ^= 2;
        if (iv3_tables(img, n) != 0 && !iv3_tables_loaded()) score |= 256;
        img[cb3] ^= 2;
        if (iv3_tables(img, n) == 0 && iv3_tables_loaded()
            && g_requant[128 + 7] == 10) {
            gen_tables();
            if (g_gen[16 * 0x200 + 1] == 0x87050000u) score |= 128;
        }
        tables_rules();
        gen_tables();
    }
    return score;
}

void kprintf(const char *fmt, ...);   /* serial.h; the host tools define it */

void iv3_selftest(void)
{
    int b = iv3_selftest_bits();

    kprintf("iv3: selftest %s, %d of 511\n", b == 511 ? "OK" : "WRONG", b);
}
