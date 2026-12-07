/*
 * DEFLATE, compressing - see deflate.h.
 *
 * **ONE FIXED-HUFFMAN BLOCK.** RFC 1951's block type 1 needs no code
 * tables in the stream and none built here: literals 0 to 143 are eight
 * bits from 0x30, 144 to 255 nine bits from 0x190, the end and lengths
 * 256 to 279 seven bits from 0, and 280 to 287 eight bits from 0xC0, and
 * every distance is five bits. A dynamic block would compress a page by
 * perhaps another fifth; the PDF printer's files are dominated by the
 * fonts it embeds, which this compresses well enough.
 *
 * **HUFFMAN CODES GO MOST SIGNIFICANT BIT FIRST, EVERYTHING ELSE LEAST**,
 * which is the one trap in the format: a code is reversed before it is
 * packed and an extra-bits field is not.
 *
 * The matcher is greedy over hash chains of three bytes, 32 links deep
 * in a 32K window. Its tables are static, because sixteen thousand
 * heads do not go on a kernel stack - and so one caller at a time,
 * which printing is.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "deflate.h"
#include "image.h"
#include "kalloc.h"
#include "serial.h"

#define WSIZE    32768u
#define WMASK    (WSIZE - 1)
#define HBITS    14
#define HSIZE    (1u << HBITS)
#define MAXCHAIN 32
#define MINMATCH 3
#define MAXMATCH 258

static int32_t g_head[HSIZE];
static int32_t g_prev[WSIZE];

static const uint16_t LBASE[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t LEXTRA[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t DBASE[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
    8193, 12289, 16385, 24577
};
static const uint8_t DEXTRA[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

struct bits {
    uint8_t *out;
    uint32_t cap, n;
    uint32_t acc;
    int      have;
    int      full;
};

static void put(struct bits *b, uint32_t v, int count)
{
    b->acc |= v << b->have;
    b->have += count;
    while (b->have >= 8) {
        if (b->n < b->cap) b->out[b->n++] = (uint8_t)b->acc;
        else b->full = 1;
        b->acc >>= 8;
        b->have -= 8;
    }
}

/* A Huffman code, reversed so that its first bit goes first. */
static void code(struct bits *b, uint32_t c, int len)
{
    uint32_t r = 0;
    int i;

    for (i = 0; i < len; i++) r |= ((c >> i) & 1u) << (len - 1 - i);
    put(b, r, len);
}

static void literal(struct bits *b, unsigned v)
{
    if (v < 144)      code(b, 0x30 + v, 8);
    else if (v < 256) code(b, 0x190 + (v - 144), 9);
    else if (v < 280) code(b, v - 256, 7);
    else              code(b, 0xC0 + (v - 280), 8);
}

static void match(struct bits *b, unsigned len, unsigned dist)
{
    int i;

    for (i = 28; i > 0 && LBASE[i] > len; i--) ;
    literal(b, 257 + (unsigned)i);
    if (LEXTRA[i]) put(b, len - LBASE[i], LEXTRA[i]);
    for (i = 29; i > 0 && DBASE[i] > dist; i--) ;
    code(b, (uint32_t)i, 5);
    if (DEXTRA[i]) put(b, dist - DBASE[i], DEXTRA[i]);
}

static uint32_t hash3(const uint8_t *p)
{
    return (((uint32_t)p[0] << 10) ^ ((uint32_t)p[1] << 5) ^ p[2]) & (HSIZE - 1);
}

static void insert(const uint8_t *in, uint32_t pos)
{
    uint32_t h = hash3(in + pos);

    g_prev[pos & WMASK] = g_head[h];
    g_head[h] = (int32_t)pos;
}

static uint32_t adler32(const uint8_t *p, uint32_t n)
{
    uint32_t a = 1, b = 0, i;

    for (i = 0; i < n; i++) {
        a += p[i];
        if (a >= 65521) a -= 65521;
        b += a;
        if (b >= 65521) b -= 65521;
    }
    return (b << 16) | a;
}

uint32_t zlib_bound(uint32_t n)
{
    return n + n / 8 + 16;
}

uint32_t zlib_compress(const uint8_t *in, uint32_t n, uint8_t *out,
                       uint32_t cap)
{
    struct bits b;
    uint32_t pos = 0, i, ad;

    if (cap < 6) return 0;
    b.out = out;
    b.cap = cap;
    b.n = 0;
    b.acc = 0;
    b.have = 0;
    b.full = 0;

    /* CMF 0x78 is deflate with a 32K window; FLG 0x01 makes the pair a
       multiple of 31 and says "fastest", which is honest. */
    out[b.n++] = 0x78;
    out[b.n++] = 0x01;

    for (i = 0; i < HSIZE; i++) g_head[i] = -1;

    put(&b, 1, 1);              /* BFINAL */
    put(&b, 1, 2);              /* BTYPE 01, fixed codes */

    while (pos < n) {
        unsigned best = 0, bestd = 0;

        if (pos + MINMATCH <= n) {
            int32_t cand = g_head[hash3(in + pos)];
            int chain = MAXCHAIN;
            unsigned room = n - pos < MAXMATCH ? n - pos : MAXMATCH;

            while (cand >= 0 && chain-- > 0 &&
                   pos - (uint32_t)cand <= WSIZE - 1) {
                const uint8_t *a = in + cand, *c = in + pos;
                unsigned l = 0;

                if (a[best] == c[best]) {
                    while (l < room && a[l] == c[l]) l++;
                    if (l > best) {
                        best = l;
                        bestd = pos - (uint32_t)cand;
                        if (l == room) break;
                    }
                }
                cand = g_prev[(uint32_t)cand & WMASK];
            }
        }

        if (best >= MINMATCH) {
            match(&b, best, bestd);
            for (i = 0; i < best; i++, pos++)
                if (pos + MINMATCH <= n) insert(in, pos);
        } else {
            literal(&b, in[pos]);
            if (pos + MINMATCH <= n) insert(in, pos);
            pos++;
        }
        if (b.full) return 0;
    }

    literal(&b, 256);
    if (b.have) put(&b, 0, 8 - b.have);
    if (b.full || b.n + 4 > cap) return 0;

    ad = adler32(in, n);
    out[b.n++] = (uint8_t)(ad >> 24);
    out[b.n++] = (uint8_t)(ad >> 16);
    out[b.n++] = (uint8_t)(ad >> 8);
    out[b.n++] = (uint8_t)ad;
    return b.n;
}

/* ------------------------------------------------------------------ */

/*
 * Round trips through inflate.c, which was checked against zlib's own
 * encoder in 12.14 - so a stream this writes wrongly is one somebody
 * else's decoder refuses, rather than one ours agrees with itself about.
 * The cases are the ones a compressor gets wrong: nothing, one byte, a
 * run longer than the longest match, a match overlapping itself, data
 * with nothing to match, and a match exactly at the window's edge.
 */
static int round_trip(const uint8_t *in, uint32_t n, uint32_t *packed)
{
    uint32_t cap = zlib_bound(n), got = 0, z;
    uint8_t *z_buf = kalloc(cap), *back = kalloc(n + 16);
    int ok = 0;

    if (!z_buf || !back) goto done;
    z = zlib_compress(in, n, z_buf, cap);
    if (!z) goto done;
    if (packed) *packed = z;
    if (inflate_zlib(z_buf, z, back, n + 16, &got) != 0) goto done;
    ok = got == n;
    for (uint32_t i = 0; ok && i < n; i++) ok = back[i] == in[i];
done:
    if (z_buf) kfree(z_buf);
    if (back) kfree(back);
    return ok;
}

void deflate_selftest(void)
{
    enum { N = 70000 };
    uint8_t *buf = kalloc(N);
    uint32_t i, seed = 12345, z = 0, zeros = 0;
    int pass = 0, total = 0;
    static const char text[] =
        "BT /F1 12 Tf 72 720 Td (The quick brown fox) Tj ET "
        "BT /F1 12 Tf 72 706 Td (jumps over the lazy dog) Tj ET ";

    if (!buf) { kprintf("deflate: selftest skipped, no memory\n"); return; }

    total++; pass += round_trip(buf, 0, NULL);
    buf[0] = 'x';
    total++; pass += round_trip(buf, 1, NULL);

    for (i = 0; i < N; i++) buf[i] = 0;
    total++; pass += round_trip(buf, N, &zeros);
    total++; pass += zeros < N / 100;           /* it did compress */

    for (i = 0; i < N; i++) buf[i] = (uint8_t)text[i % (sizeof text - 1)];
    total++; pass += round_trip(buf, N, &z);
    total++; pass += z < N / 10;

    for (i = 0; i < N; i++) {
        seed = seed * 1103515245u + 12345u;
        buf[i] = (uint8_t)(seed >> 16);
    }
    total++; pass += round_trip(buf, N, NULL);

    /* abcabcabc...: every match overlaps itself at distance 3 */
    for (i = 0; i < 1000; i++) buf[i] = (uint8_t)('a' + i % 3);
    total++; pass += round_trip(buf, 1000, NULL);

    /* A block repeated exactly one window apart. */
    for (i = 0; i < 40; i++) buf[WSIZE - 1 + i] = buf[i];
    total++; pass += round_trip(buf, WSIZE + 39, NULL);

    kfree(buf);
    kprintf("deflate: selftest %s, %d of %d\n",
            pass == total ? "OK" : "WRONG", pass, total);
}
