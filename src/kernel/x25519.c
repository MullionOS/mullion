/*
 * x25519.c - the key exchange, RFC 7748.
 *
 * Chosen over the NIST curves for one reason: it is the elliptic curve
 * that can be implemented correctly in three hundred lines. A Montgomery
 * ladder needs only the u coordinate, so there is no point decompression
 * and no addition formula with special cases; every 32-byte string is a
 * valid public key, so there is no validation to forget; and there is
 * exactly one modular inversion, at the very end.
 *
 * P-256 would need all of that plus a second prime field, and would be
 * the largest single piece of arithmetic in this project. X25519 is
 * enough: RFC 8446 requires a TLS 1.3 implementation to support it, so a
 * client offering only X25519 can talk to any conforming server.
 *
 * THE FIELD is the integers modulo 2^255 - 19, in fe25519.h since 24.2,
 * because ed25519.c is built on the same arithmetic.
 */

#include "fe25519.h"

/*
 * Exchange two field elements if the flag is set, without branching on
 * it. The flag is one bit of the private key, so a branch here is a
 * branch on a secret - the thing side-channel attacks are made of.
 */
static void cswap(fe a, fe b, uint64_t swap)
{
    uint64_t mask = 0 - swap;
    int i;

    for (i = 0; i < 5; i++) {
        uint64_t t = mask & (a[i] ^ b[i]);

        a[i] ^= t;
        b[i] ^= t;
    }
}

/* ------------------------------------------------------------------ */

int x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t k[32];
    fe x1, x2, z2, x3, z3;
    fe a, aa, b, bb, e, c, d, da, cb, tmp;
    uint64_t swap = 0;
    int i, zero;

    /*
     * Clamping. Clearing the bottom three bits puts the scalar in the
     * prime-order subgroup, which is what stops a small-subgroup attack
     * leaking bits of the key; setting bit 254 and clearing bit 255
     * fixes the position of the leading one, which is what lets the
     * ladder run a fixed number of iterations rather than a number that
     * depends on the key.
     */
    for (i = 0; i < 32; i++) k[i] = scalar[i];
    k[0]  &= 248;
    k[31] &= 127;
    k[31] |= 64;

    fexpand(x1, point);
    fone(x2); fzero(z2);
    fcopy(x3, x1); fone(z3);

    for (i = 254; i >= 0; i--) {
        uint64_t bit = (uint64_t)((k[i >> 3] >> (i & 7)) & 1);

        swap ^= bit;
        cswap(x2, x3, swap);
        cswap(z2, z3, swap);
        swap = bit;

        fadd(a, x2, z2);
        fsqr(aa, a);
        fsub(b, x2, z2);
        fsqr(bb, b);
        fsub(e, aa, bb);
        fadd(c, x3, z3);
        fsub(d, x3, z3);
        fmul(da, d, a);
        fmul(cb, c, b);

        fadd(tmp, da, cb);
        fsqr(x3, tmp);
        fsub(tmp, da, cb);
        fsqr(tmp, tmp);
        fmul(z3, tmp, x1);

        fmul(x2, aa, bb);
        fmul_small(tmp, e, 121665);      /* a24 = (486662 - 2) / 4 */
        fadd(tmp, tmp, aa);
        fmul(z2, e, tmp);
    }

    cswap(x2, x3, swap);
    cswap(z2, z3, swap);

    finvert(tmp, z2);
    fmul(x2, x2, tmp);
    fcontract(out, x2);

    /*
     * An all-zero result means the peer sent a point of small order and
     * the "shared" secret is one they could have chosen in advance.
     * RFC 8446 requires this be an error rather than a curiosity.
     */
    zero = 0;
    for (i = 0; i < 32; i++) zero |= out[i];
    return zero ? 0 : -1;
}

int x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    uint8_t nine[32];
    int i;

    for (i = 0; i < 32; i++) nine[i] = 0;
    nine[0] = 9;

    return x25519(out, scalar, nine);
}
