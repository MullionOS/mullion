/*
 * ed25519.c - checking an Ed25519 signature, RFC 8032 section 5.1.
 *
 * What the updater will check every release against, with the public
 * half of a key the project keeps offline. Verification only: Mullion
 * never signs anything, so no secret ever passes through this file, and
 * that is why it can be written for clarity rather than for constant
 * time - every input here is public.
 *
 * THE CURVE is the twisted Edwards form of Curve25519, -x^2 + y^2 = 1 +
 * d x^2 y^2 over the same field as X25519, which is why the arithmetic is
 * fe25519.h rather than a copy. A point is kept in extended coordinates,
 * (X:Y:Z:T) with x = X/Z, y = Y/Z and xy = T/Z, where the addition
 * formula is COMPLETE: it is right for every pair of points, doubling
 * included, so there is one formula and no special cases to get wrong.
 *
 * THE CHECK is RFC 8032's: S below the group order L, A a point that
 * decodes canonically, k = SHA-512(R || A || M) mod L, and [S]B = R +
 * [k]A. It is done the way ref10 and libsodium do it - compute [S]B -
 * [k]A, encode it, and compare the bytes with R - which also refuses an
 * R that is not the canonical encoding of its point.
 *
 * The constants - d, 2d, the square root of -1, L and the base point -
 * were computed from RFC 8032's definitions on the host, and the vectors
 * at boot are RFC 8032's own and OpenSSL's, which no constant typed wrong
 * survives.
 */

#include "fe25519.h"

struct ge {
    fe X, Y, Z, T;
};

/* d = -121665/121666, its double, sqrt(-1) = 2^((p-1)/4), as 32 bytes
   little-endian. */
static const uint8_t D_BYTES[32] = {
    0xa3, 0x78, 0x59, 0x13, 0xca, 0x4d, 0xeb, 0x75, 0xab, 0xd8, 0x41, 0x41,
    0x4d, 0x0a, 0x70, 0x00, 0x98, 0xe8, 0x79, 0x77, 0x79, 0x40, 0xc7, 0x8c,
    0x73, 0xfe, 0x6f, 0x2b, 0xee, 0x6c, 0x03, 0x52
};
static const uint8_t D2_BYTES[32] = {
    0x59, 0xf1, 0xb2, 0x26, 0x94, 0x9b, 0xd6, 0xeb, 0x56, 0xb1, 0x83, 0x82,
    0x9a, 0x14, 0xe0, 0x00, 0x30, 0xd1, 0xf3, 0xee, 0xf2, 0x80, 0x8e, 0x19,
    0xe7, 0xfc, 0xdf, 0x56, 0xdc, 0xd9, 0x06, 0x24
};
static const uint8_t SQRTM1_BYTES[32] = {
    0xb0, 0xa0, 0x0e, 0x4a, 0x27, 0x1b, 0xee, 0xc4, 0x78, 0xe4, 0x2f, 0xad,
    0x06, 0x18, 0x43, 0x2f, 0xa7, 0xd7, 0xfb, 0x3d, 0x99, 0x00, 0x4d, 0x2b,
    0x0b, 0xdf, 0xc1, 0x4f, 0x80, 0x24, 0x83, 0x2b
};

/* The base point: y = 4/5 with x even, which is how RFC 8032 encodes it. */
static const uint8_t B_BYTES[32] = {
    0x58, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
    0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66
};

/* The group order L = 2^252 + 27742317777372353535851937790883648493,
   as four 64-bit words, least significant first. */
static const uint64_t L_WORDS[4] = {
    0x5812631a5cf5d3edULL, 0x14def9dea2f79cd6ULL,
    0x0000000000000000ULL, 0x1000000000000000ULL
};

/* ------------------------------------------------------------------ */
/* The field, as the curve code uses it                                */
/* ------------------------------------------------------------------ */

/* A sum or a difference carried at once, so that whatever it feeds - a
   product, or the second operand of another subtraction - stays inside
   fsub's precondition. */
static void add(fe h, const fe f, const fe g) { fadd(h, f, g); fcarry(h); }
static void sub(fe h, const fe f, const fe g) { fsub(h, f, g); fcarry(h); }

static void neg(fe h, const fe f)
{
    fe z;

    fzero(z);
    sub(h, z, f);
}

static int feq(const fe f, const fe g)
{
    uint8_t a[32], b[32];
    int i, diff = 0;

    fcontract(a, f);
    fcontract(b, g);
    for (i = 0; i < 32; i++) diff |= a[i] ^ b[i];
    return diff == 0;
}

static int fiszero(const fe f)
{
    uint8_t a[32];
    int i, any = 0;

    fcontract(a, f);
    for (i = 0; i < 32; i++) any |= a[i];
    return any == 0;
}

/* Whether f is "negative", which for this curve means odd. */
static int fisodd(const fe f)
{
    uint8_t a[32];

    fcontract(a, f);
    return a[0] & 1;
}

/*
 * z^((p-5)/8), which is how a square root is taken in this field.
 * (p-5)/8 = 2^252 - 3: two hundred and fifty ones, a nought and a one.
 */
static void pow22523(fe out, const fe z)
{
    fe t;
    int i;

    fcopy(t, z);                        /* bit 251, which is set */
    for (i = 250; i >= 0; i--) {
        fsqr(t, t);
        if (i >= 2 || i == 0) fmul(t, t, z);
    }
    fcopy(out, t);
}

/* ------------------------------------------------------------------ */
/* Points                                                              */
/* ------------------------------------------------------------------ */

static void ge_identity(struct ge *p)
{
    fzero(p->X);
    fone(p->Y);
    fone(p->Z);
    fzero(p->T);
}

/* RFC 8032 section 5.1.4, for a = -1. Complete: right for P + P too. */
static void ge_add(struct ge *r, const struct ge *p, const struct ge *q)
{
    fe a, b, c, d, e, f, g, h, t, d2;

    fexpand(d2, D2_BYTES);

    sub(a, p->Y, p->X);
    sub(t, q->Y, q->X);
    fmul(a, a, t);
    add(b, p->Y, p->X);
    add(t, q->Y, q->X);
    fmul(b, b, t);
    fmul(c, p->T, q->T);
    fmul(c, c, d2);
    fmul(d, p->Z, q->Z);
    add(d, d, d);
    sub(e, b, a);
    sub(f, d, c);
    add(g, d, c);
    add(h, b, a);
    fmul(r->X, e, f);
    fmul(r->Y, g, h);
    fmul(r->T, e, h);
    fmul(r->Z, f, g);
}

/* [s]P for a 256-bit little-endian scalar. Variable time, which is fine:
   in verification every scalar and every point is public. */
static void ge_mul(struct ge *r, const struct ge *p, const uint8_t s[32])
{
    struct ge q;
    int i;

    ge_identity(&q);
    for (i = 255; i >= 0; i--) {
        ge_add(&q, &q, &q);
        if ((s[i >> 3] >> (i & 7)) & 1) ge_add(&q, &q, p);
    }
    *r = q;
}

static void ge_encode(uint8_t out[32], const struct ge *p)
{
    fe zi, x, y;

    finvert(zi, p->Z);
    fmul(x, p->X, zi);
    fmul(y, p->Y, zi);
    fcontract(out, y);
    out[31] |= (uint8_t)(fisodd(x) << 7);
}

/*
 * RFC 8032 section 5.1.3. The y coordinate must be canonical - below p -
 * and x is recovered as a square root of (y^2 - 1) / (d y^2 + 1), the
 * one whose low bit is the sign bit. An encoding with no such x is not a
 * point, and a sign bit set on x = 0 names nothing; both are refused.
 */
static int ge_decode(struct ge *p, const uint8_t s[32])
{
    fe one, d, u, v, v3, x, vxx, t;
    int sign = s[31] >> 7, i;

    /* y >= p: the low byte at least 0xED, every middle byte 0xFF, and
       the top byte 0x7F once the sign is taken off */
    if (s[0] >= 0xED && (s[31] & 0x7F) == 0x7F) {
        for (i = 1; i < 31 && s[i] == 0xFF; i++) { }
        if (i == 31) return -1;
    }

    fexpand(p->Y, s);                   /* takes the sign bit off */
    fone(p->Z);
    fone(one);
    fexpand(d, D_BYTES);

    fsqr(u, p->Y);
    fmul(v, u, d);
    sub(u, u, one);                     /* u = y^2 - 1 */
    add(v, v, one);                     /* v = d y^2 + 1 */

    fsqr(v3, v);
    fmul(v3, v3, v);                    /* v^3 */
    fsqr(t, v3);
    fmul(t, t, v);                      /* v^7 */
    fmul(t, t, u);                      /* u v^7 */
    pow22523(t, t);
    fmul(t, t, v3);
    fmul(x, t, u);                      /* u v^3 (u v^7)^((p-5)/8) */

    fsqr(vxx, x);
    fmul(vxx, vxx, v);
    if (!feq(vxx, u)) {
        neg(t, u);
        if (!feq(vxx, t)) return -1;
        fexpand(t, SQRTM1_BYTES);
        fmul(x, x, t);
    }

    if (fiszero(x) && sign) return -1;
    if (fisodd(x) != sign) neg(x, x);

    fcopy(p->X, x);
    fmul(p->T, p->X, p->Y);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Scalars modulo L                                                    */
/* ------------------------------------------------------------------ */

static int lt_L(const uint64_t w[4])
{
    int i;

    for (i = 3; i >= 0; i--)
        if (w[i] != L_WORDS[i]) return w[i] < L_WORDS[i];
    return 0;
}

static void sub_L(uint64_t w[4])
{
    uint64_t borrow = 0;
    int i;

    for (i = 0; i < 4; i++) {
        uint64_t a = w[i], b = L_WORDS[i] + borrow;

        borrow = (b < borrow) || (a < b);
        w[i] = a - b;
    }
}

static void words_from(uint64_t w[4], const uint8_t s[32])
{
    int i, j;

    for (i = 0; i < 4; i++) {
        w[i] = 0;
        for (j = 7; j >= 0; j--) w[i] = (w[i] << 8) | s[i * 8 + j];
    }
}

/*
 * A 64-byte hash modulo L, by long division a bit at a time: shift the
 * remainder up, bring in the next bit, and take L off whenever it fits.
 * Five hundred and twelve steps of four-word arithmetic - slower than
 * Barrett's method and easy to see is right.
 */
static void reduce512(uint8_t out[32], const uint8_t h[64])
{
    uint64_t r[4] = { 0, 0, 0, 0 };
    int i, j;

    for (i = 511; i >= 0; i--) {
        r[3] = (r[3] << 1) | (r[2] >> 63);
        r[2] = (r[2] << 1) | (r[1] >> 63);
        r[1] = (r[1] << 1) | (r[0] >> 63);
        r[0] = (r[0] << 1) | ((h[i >> 3] >> (i & 7)) & 1);
        if (!lt_L(r)) sub_L(r);
    }
    for (i = 0; i < 4; i++)
        for (j = 0; j < 8; j++) out[i * 8 + j] = (uint8_t)(r[i] >> (8 * j));
}

/* ------------------------------------------------------------------ */

int ed25519_verify(const uint8_t sig[64], const uint8_t *msg, uint32_t len,
                   const uint8_t pub[32])
{
    struct ge A, B, sb, ka;
    struct sha512 s;
    uint8_t h[SHA512_LEN], k[32], r[32];
    uint64_t sw[4];
    int i, diff = 0;

    /* S at or above L would let one signature be written several ways;
       RFC 8032 requires it be refused. */
    words_from(sw, sig + 32);
    if (!lt_L(sw)) return -1;

    if (ge_decode(&A, pub) != 0) return -1;
    if (ge_decode(&B, B_BYTES) != 0) return -1;

    sha512_init(&s);
    sha512_update(&s, sig, 32);
    sha512_update(&s, pub, 32);
    sha512_update(&s, msg, len);
    sha512_final(&s, h);
    reduce512(k, h);

    /* [S]B - [k]A, by adding [k] times A negated */
    neg(A.X, A.X);
    neg(A.T, A.T);
    ge_mul(&sb, &B, sig + 32);
    ge_mul(&ka, &A, k);
    ge_add(&sb, &sb, &ka);
    ge_encode(r, &sb);

    for (i = 0; i < 32; i++) diff |= r[i] ^ sig[i];
    return diff ? -1 : 0;
}
