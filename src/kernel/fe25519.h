#ifndef FE25519_H
#define FE25519_H

/*
 * fe25519.h - the field under both of this kernel's curves: the integers
 * modulo 2^255 - 19, shared by x25519.c, the key exchange, and ed25519.c,
 * which checks the updater's signatures. One copy, because two copies of
 * field arithmetic are two places for the same quiet error.
 *
 * AN ELEMENT is five 64-bit limbs of 51 bits each, which leaves thirteen
 * spare bits per limb to absorb carries - so additions can be done
 * without normalising and only multiplication has to propagate. The
 * whole reason the representation works is that 2^255 = 19 (mod p), so
 * anything that overflows the top comes back in at the bottom multiplied
 * by 19.
 *
 * **ONE PRECONDITION, and the curve code has to keep it**: fsub adds 2p
 * before subtracting, so its SECOND operand must have every limb below
 * 2^52 - 38. A product out of fmul, or anything that has been through
 * fcarry, is; the sum of two such is not. The X25519 ladder only ever
 * subtracts products; Ed25519's formulas carry first.
 */

#include "crypto.h"

#define MASK51  (((uint64_t)1 << 51) - 1)

typedef uint64_t fe[5];

/* ------------------------------------------------------------------ */

static inline void fzero(fe h)  { int i; for (i = 0; i < 5; i++) h[i] = 0; }
static inline void fcopy(fe h, const fe f) { int i; for (i = 0; i < 5; i++) h[i] = f[i]; }

static inline void fone(fe h)
{
    fzero(h);
    h[0] = 1;
}

static inline void fadd(fe h, const fe f, const fe g)
{
    int i;
    for (i = 0; i < 5; i++) h[i] = f[i] + g[i];
}

/*
 * Subtraction, by adding a multiple of p first so the limbs never go
 * negative. 2p in this representation is (2^52 - 38) in the bottom limb
 * and (2^52 - 2) in each of the others; adding it changes nothing modulo
 * p and guarantees every limb of f exceeds the corresponding limb of g.
 */
static inline void fsub(fe h, const fe f, const fe g)
{
    h[0] = f[0] + 0xFFFFFFFFFFFDAull - g[0];
    h[1] = f[1] + 0xFFFFFFFFFFFFEull - g[1];
    h[2] = f[2] + 0xFFFFFFFFFFFFEull - g[2];
    h[3] = f[3] + 0xFFFFFFFFFFFFEull - g[3];
    h[4] = f[4] + 0xFFFFFFFFFFFFEull - g[4];
}

/*
 * The schoolbook product, with the wrap-around folded in. Limb j of one
 * operand times limb k of the other lands at position j+k; when that is
 * five or more it has passed 2^255, which is 19 modulo p, so it comes
 * back at position j+k-5 with a factor of 19. Writing the index algebra
 * out as a loop rather than twenty-five expanded terms is the difference
 * between a bug you can see and a bug you cannot.
 */
static inline void fmul(fe h, const fe f, const fe g)
{
    unsigned __int128 t[5];
    uint64_t g19[5], r[5], c;
    int i, j;

    for (i = 0; i < 5; i++) g19[i] = g[i] * 19;

    for (i = 0; i < 5; i++) {
        t[i] = 0;
        for (j = 0; j < 5; j++) {
            int k = i - j;

            if (k >= 0) t[i] += (unsigned __int128)f[j] * g[k];
            else        t[i] += (unsigned __int128)f[j] * g19[k + 5];
        }
    }

    r[0] = (uint64_t)t[0] & MASK51; c = (uint64_t)(t[0] >> 51);
    t[1] += c;
    r[1] = (uint64_t)t[1] & MASK51; c = (uint64_t)(t[1] >> 51);
    t[2] += c;
    r[2] = (uint64_t)t[2] & MASK51; c = (uint64_t)(t[2] >> 51);
    t[3] += c;
    r[3] = (uint64_t)t[3] & MASK51; c = (uint64_t)(t[3] >> 51);
    t[4] += c;
    r[4] = (uint64_t)t[4] & MASK51; c = (uint64_t)(t[4] >> 51);

    /*
     * The final carry out of the top limb comes back in at the bottom
     * times 19, and it is done in 128 bits because c can be wide enough
     * that multiplying it by 19 in 64 would wrap - which would be a
     * once-in-a-blue-moon wrong answer rather than a failure.
     */
    {
        unsigned __int128 w = (unsigned __int128)c * 19 + r[0];

        r[0] = (uint64_t)w & MASK51;
        r[1] += (uint64_t)(w >> 51);
        c = r[1] >> 51; r[1] &= MASK51;
        r[2] += c;
    }

    for (i = 0; i < 5; i++) h[i] = r[i];
}

static inline void fsqr(fe h, const fe f)
{
    fmul(h, f, f);
}

/* Multiplication by a small constant - a24 in the ladder, and nothing
   else. Small enough that no folding beyond one carry pass is needed. */
static inline void fmul_small(fe h, const fe f, uint64_t s)
{
    uint64_t r[5], c = 0;
    int i;

    for (i = 0; i < 5; i++) {
        unsigned __int128 t = (unsigned __int128)f[i] * s + c;

        r[i] = (uint64_t)t & MASK51;
        c = (uint64_t)(t >> 51);
    }

    r[0] += c * 19;
    c = r[0] >> 51; r[0] &= MASK51;
    r[1] += c;

    for (i = 0; i < 5; i++) h[i] = r[i];
}

/*
 * The inverse, as z^(p-2) by Fermat. p-2 is 2^255 - 21, which in binary
 * is two hundred and fifty ones followed by 01011 - so the square and
 * multiply loop multiplies on every bit except two. An addition chain
 * would save about fifty multiplications and would be one more thing
 * that could be silently wrong.
 */
static inline void finvert(fe out, const fe z)
{
    fe t;
    int i;

    fcopy(t, z);                        /* bit 254, which is set */

    for (i = 253; i >= 0; i--) {
        fsqr(t, t);
        if (i >= 5 || i == 3 || i == 1 || i == 0) fmul(t, t, z);
    }

    fcopy(out, t);
}

/* ------------------------------------------------------------------ */

static inline uint64_t load64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;

    for (i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static inline void store64(uint8_t *p, uint64_t v)
{
    int i;

    for (i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (i * 8));
}

/*
 * Bytes to limbs. The mask on the top limb is not tidiness: RFC 7748
 * says the most significant bit of a received u coordinate MUST be
 * ignored, and this is where that happens.
 */
static inline void fexpand(fe h, const uint8_t in[32])
{
    h[0] = load64(in) & MASK51;
    h[1] = (load64(in + 6) >> 3) & MASK51;
    h[2] = (load64(in + 12) >> 6) & MASK51;
    h[3] = (load64(in + 19) >> 1) & MASK51;
    h[4] = (load64(in + 24) >> 12) & MASK51;
}

static inline void fcontract(uint8_t out[32], const fe in)
{
    uint64_t t[5], c;
    int i, pass;

    for (i = 0; i < 5; i++) t[i] = in[i];

    /* Twice, because the 19 that comes back into the bottom limb on the
       first pass can push it over again. */
    for (pass = 0; pass < 2; pass++) {
        c = t[0] >> 51; t[0] &= MASK51; t[1] += c;
        c = t[1] >> 51; t[1] &= MASK51; t[2] += c;
        c = t[2] >> 51; t[2] &= MASK51; t[3] += c;
        c = t[3] >> 51; t[3] &= MASK51; t[4] += c;
        c = t[4] >> 51; t[4] &= MASK51; t[0] += c * 19;
    }

    /*
     * The value is now under 2^255, which is p + 19 - so it may still be
     * one p too large. Adding 19 and watching for a carry out of bit 255
     * is how to find out without a comparison: if it carries, the value
     * was at least p, and adding 19 while dropping that bit IS the
     * subtraction.
     */
    c = (t[0] + 19) >> 51;
    c = (t[1] + c) >> 51;
    c = (t[2] + c) >> 51;
    c = (t[3] + c) >> 51;
    c = (t[4] + c) >> 51;

    t[0] += 19 * c;
    c = t[0] >> 51; t[0] &= MASK51; t[1] += c;
    c = t[1] >> 51; t[1] &= MASK51; t[2] += c;
    c = t[2] >> 51; t[2] &= MASK51; t[3] += c;
    c = t[3] >> 51; t[3] &= MASK51; t[4] += c;
    t[4] &= MASK51;

    store64(out,      t[0]        | (t[1] << 51));
    store64(out + 8,  (t[1] >> 13) | (t[2] << 38));
    store64(out + 16, (t[2] >> 26) | (t[3] << 25));
    store64(out + 24, (t[3] >> 39) | (t[4] << 12));
}

/* One carry pass, with the top limb's overflow folded back in times 19:
   every limb below 2^51 plus a little, which is what fsub needs. */
static inline void fcarry(fe h)
{
    uint64_t c;

    c = h[0] >> 51; h[0] &= MASK51; h[1] += c;
    c = h[1] >> 51; h[1] &= MASK51; h[2] += c;
    c = h[2] >> 51; h[2] &= MASK51; h[3] += c;
    c = h[3] >> 51; h[3] &= MASK51; h[4] += c;
    c = h[4] >> 51; h[4] &= MASK51; h[0] += c * 19;
}

#endif
