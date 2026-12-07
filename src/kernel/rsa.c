/*
 * rsa.c - big integers, and the two signature formats certificates use.
 *
 * Only verification, which is a much smaller job than it sounds: the
 * public exponent is 65537 in essentially every certificate ever issued,
 * so the whole of RSA here is sixteen squarings and one multiplication
 * modulo a number a few thousand bits wide. There is no private key, no
 * blinding, and nothing secret - a signature and a public key are both
 * things the whole world may see, which is why this file can be written
 * without worrying about timing at all.
 *
 * MONTGOMERY FORM is why there is no division anywhere below. Reducing
 * a 8192-bit product modulo a 4096-bit modulus the obvious way means
 * long division, which is the single most error-prone routine in
 * big-integer arithmetic. Montgomery replaces it with a multiplication
 * and a shift, at the cost of working in a representation where every
 * value carries an extra factor of R - and since that factor is
 * introduced once, preserved by multiplication, and removed once, it
 * never has to be thought about in between.
 */

#include "x509.h"
#include "crypto.h"

#define LIMBS   (RSA_MAX_BYTES / 8)     /* 64 limbs of 64 bits */

struct bn {
    uint64_t v[LIMBS];
    uint32_t n;                         /* limbs in use */
};

/* ------------------------------------------------------------------ */

static void bn_zero(struct bn *a, uint32_t n)
{
    uint32_t i;

    a->n = n;
    for (i = 0; i < LIMBS; i++) a->v[i] = 0;
}

/* Big-endian bytes in, little-endian limbs out, which is the swap that
   has to happen exactly once and is easiest to get wrong here. */
static int bn_from_bytes(struct bn *a, const uint8_t *p, uint32_t len,
                         uint32_t limbs)
{
    uint32_t i;

    if (len > limbs * 8) return -1;
    bn_zero(a, limbs);

    for (i = 0; i < len; i++) {
        uint32_t byte = len - 1 - i;             /* from the least end */

        a->v[byte / 8] |= (uint64_t)p[i] << ((byte % 8) * 8);
    }

    return 0;
}

static void bn_to_bytes(const struct bn *a, uint8_t *p, uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len; i++) {
        uint32_t byte = len - 1 - i;

        p[i] = (byte / 8 < a->n) ? (uint8_t)(a->v[byte / 8] >> ((byte % 8) * 8))
                                 : 0;
    }
}

static int bn_cmp(const struct bn *a, const struct bn *b)
{
    int i;

    for (i = (int)a->n - 1; i >= 0; i--) {
        if (a->v[i] < b->v[i]) return -1;
        if (a->v[i] > b->v[i]) return 1;
    }

    return 0;
}

/* a -= b, assuming a >= b. */
static void bn_sub(struct bn *a, const struct bn *b)
{
    unsigned __int128 borrow = 0;
    uint32_t i;

    for (i = 0; i < a->n; i++) {
        unsigned __int128 d = (unsigned __int128)a->v[i]
                            - b->v[i] - (uint64_t)borrow;

        a->v[i] = (uint64_t)d;
        borrow = (d >> 64) ? 1 : 0;
    }
}

/* a = a * 2 mod n, which is all the shifting the R^2 setup needs. */
static void bn_dbl_mod(struct bn *a, const struct bn *n)
{
    uint64_t carry = 0;
    uint32_t i;

    for (i = 0; i < a->n; i++) {
        uint64_t next = a->v[i] >> 63;

        a->v[i] = (a->v[i] << 1) | carry;
        carry = next;
    }

    if (carry || bn_cmp(a, n) >= 0) bn_sub(a, n);
}

/* ------------------------------------------------------------------ */

/*
 * -n^-1 mod 2^64, by Newton's iteration: each step doubles the number
 * of correct bits, so five steps from a one-bit seed covers 64. It only
 * exists for odd n, which every RSA modulus is.
 */
static uint64_t n0inv_of(uint64_t n0)
{
    uint64_t x = 1;
    int i;

    for (i = 0; i < 6; i++) x *= 2 - n0 * x;
    return (uint64_t)0 - x;
}

/*
 * Montgomery multiplication: out = a * b * R^-1 mod n, interleaving the
 * multiply with the reduction so no intermediate wider than the modulus
 * plus two limbs is ever held.
 *
 * The trick in one sentence: adding a multiple of n changes nothing
 * modulo n, and there is exactly one multiple that makes the bottom
 * limb zero - so the bottom limb can be shifted away for free, and
 * doing that once per limb divides by R.
 */
static void mont_mul(struct bn *out, const struct bn *a, const struct bn *b,
                     const struct bn *n, uint64_t n0inv)
{
    uint64_t t[LIMBS + 2];
    uint32_t k = n->n;
    uint32_t i, j;

    for (i = 0; i < k + 2; i++) t[i] = 0;

    for (i = 0; i < k; i++) {
        unsigned __int128 c = 0;
        uint64_t m;

        for (j = 0; j < k; j++) {
            unsigned __int128 s = (unsigned __int128)t[j]
                                + (unsigned __int128)a->v[j] * b->v[i] + c;

            t[j] = (uint64_t)s;
            c = s >> 64;
        }
        {
            unsigned __int128 s = (unsigned __int128)t[k] + c;

            t[k] = (uint64_t)s;
            t[k + 1] = (uint64_t)(s >> 64);
        }

        /* The multiple of n that clears the bottom limb. */
        m = t[0] * n0inv;

        c = ((unsigned __int128)t[0] + (unsigned __int128)m * n->v[0]) >> 64;

        for (j = 1; j < k; j++) {
            unsigned __int128 s = (unsigned __int128)t[j]
                                + (unsigned __int128)m * n->v[j] + c;

            t[j - 1] = (uint64_t)s;
            c = s >> 64;
        }
        {
            unsigned __int128 s = (unsigned __int128)t[k] + c;

            t[k - 1] = (uint64_t)s;
            t[k] = t[k + 1] + (uint64_t)(s >> 64);
        }
    }

    bn_zero(out, k);
    for (i = 0; i < k; i++) out->v[i] = t[i];

    /* One conditional subtraction is enough: the result is under 2n. */
    if (t[k] || bn_cmp(out, n) >= 0) bn_sub(out, n);
}

/*
 * out = base^e mod n, for the small public exponents certificates use.
 * Square and multiply over the bits of e, in Montgomery form throughout
 * so that the conversion in and out happens once each.
 */
static void mod_exp(struct bn *out, const struct bn *base,
                    const uint8_t *e, uint32_t elen, const struct bn *n)
{
    struct bn r2, x, acc, one;
    uint64_t n0inv = n0inv_of(n->v[0]);
    uint32_t k = n->n;
    uint32_t i;
    int started = 0;

    /*
     * R^2 mod n, by doubling one 2k*64 times. Slower than a division
     * would be and it happens once per signature, where a wrong
     * division would happen everywhere.
     */
    bn_zero(&r2, k);
    r2.v[0] = 1;
    for (i = 0; i < 2 * k * 64; i++) bn_dbl_mod(&r2, n);

    mont_mul(&x, base, &r2, n, n0inv);           /* into Montgomery form */

    bn_zero(&acc, k);
    for (i = 0; i < elen * 8; i++) {
        uint32_t bit = elen * 8 - 1 - i;

        /* The exponent arrives big-endian, so bit number `bit` counting
           up from the least significant lives in the byte that far from
           the END of the buffer - not that far from the start. */
        int set = (e[elen - 1 - bit / 8] >> (bit % 8)) & 1;

        if (!started) {
            if (!set) continue;
            acc = x;
            started = 1;
            continue;
        }

        mont_mul(&acc, &acc, &acc, n, n0inv);
        if (set) mont_mul(&acc, &acc, &x, n, n0inv);
    }

    if (!started) { bn_zero(out, k); out->v[0] = 1; return; }

    bn_zero(&one, k);
    one.v[0] = 1;
    mont_mul(out, &acc, &one, n, n0inv);         /* and back out of it */
}

/* ------------------------------------------------------------------ */

/*
 * The raw operation both formats start with: recover the padded block
 * the signer encrypted. A signature must be exactly as long as the
 * modulus - a shorter one that happened to verify would mean the length
 * check somewhere else was the only thing holding.
 */
static int rsa_recover(const struct x509_key *k, const uint8_t *sig,
                       uint32_t siglen, uint8_t *em, uint32_t emlen)
{
    struct bn n, s, m;
    uint32_t limbs;

    if (k->nlen == 0 || k->nlen > RSA_MAX_BYTES) return -1;
    if (siglen != k->nlen || emlen != k->nlen) return -1;

    limbs = (k->nlen + 7) / 8;
    if (bn_from_bytes(&n, k->n, k->nlen, limbs) != 0) return -1;
    if (bn_from_bytes(&s, sig, siglen, limbs) != 0) return -1;

    if ((n.v[0] & 1) == 0) return -1;            /* an even modulus is not one */
    if (bn_cmp(&s, &n) >= 0) return -1;          /* out of range */

    mod_exp(&m, &s, k->e, k->elen, &n);
    bn_to_bytes(&m, em, emlen);
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * The fixed DER that says "what follows is a SHA-256 digest" - and its
 * SHA-384 and SHA-512 forms, which differ in three bytes: the lengths and
 * the last arc of the hash's identifier.
 */
#define PREFIX_LEN 19

static const uint8_t sha256_prefix[PREFIX_LEN] = {
    0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
    0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20
};
static const uint8_t sha384_prefix[PREFIX_LEN] = {
    0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
    0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30
};
static const uint8_t sha512_prefix[PREFIX_LEN] = {
    0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
    0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40
};

int rsa_pkcs1_verify(const struct x509_key *k, const uint8_t hash[32],
                     const uint8_t *sig, uint32_t siglen)
{
    return rsa_pkcs1_verify_digest(k, hash, 32, sig, siglen);
}

int rsa_pkcs1_verify_digest(const struct x509_key *k, const uint8_t *hash,
                            uint32_t hashlen, const uint8_t *sig,
                            uint32_t siglen)
{
    uint8_t em[RSA_MAX_BYTES];
    uint32_t emlen = k->nlen;
    uint32_t at, i;
    const uint8_t *prefix;

    if (hashlen == 32) prefix = sha256_prefix;
    else if (hashlen == 48) prefix = sha384_prefix;
    else if (hashlen == 64) prefix = sha512_prefix;
    else return -1;

    if (rsa_recover(k, sig, siglen, em, emlen) != 0) return -1;

    /*
     * EM = 00 01 FF..FF 00 T, and every byte of it is checked. The
     * classic catastrophe here is accepting a block because the digest
     * matched SOMEWHERE in it rather than at the exact position the
     * padding puts it - which lets a forger with a small exponent
     * construct a signature without the key at all.
     */
    if (emlen < 11 + PREFIX_LEN + hashlen) return -1;
    if (em[0] != 0x00 || em[1] != 0x01) return -1;

    for (at = 2; at < emlen && em[at] == 0xFF; at++) { }
    if (at < 10) return -1;                      /* too little padding */
    if (at >= emlen || em[at] != 0x00) return -1;
    at++;

    if (emlen - at != PREFIX_LEN + hashlen) return -1;

    for (i = 0; i < PREFIX_LEN; i++)
        if (em[at + i] != prefix[i]) return -1;
    at += PREFIX_LEN;

    for (i = 0; i < hashlen; i++)
        if (em[at + i] != hash[i]) return -1;

    return 0;
}

/* ------------------------------------------------------------------ */

/* MGF1 with SHA-256: the hash of the seed and a counter, concatenated
   until there are enough bytes. */
static void mgf1(const uint8_t *seed, uint32_t seedlen,
                 uint8_t *out, uint32_t outlen)
{
    uint32_t done = 0, counter = 0;

    while (done < outlen) {
        struct sha256 s;
        uint8_t block[32], c[4];
        uint32_t n, i;

        c[0] = (uint8_t)(counter >> 24); c[1] = (uint8_t)(counter >> 16);
        c[2] = (uint8_t)(counter >> 8);  c[3] = (uint8_t)counter;
        counter++;

        sha256_init(&s);
        sha256_update(&s, seed, seedlen);
        sha256_update(&s, c, 4);
        sha256_final(&s, block);

        n = outlen - done;
        if (n > 32) n = 32;
        for (i = 0; i < n; i++) out[done + i] = block[i];
        done += n;
    }
}

int rsa_pss_verify(const struct x509_key *k, const uint8_t *msg,
                   uint32_t msglen, const uint8_t *sig, uint32_t siglen)
{
    uint8_t em[RSA_MAX_BYTES];
    uint8_t db[RSA_MAX_BYTES], mask[RSA_MAX_BYTES];
    uint8_t mhash[32], hprime[32];
    const uint8_t *h;
    uint32_t emlen = k->nlen;
    uint32_t dblen, modbits, embits, unused;
    uint32_t i, at;
    struct sha256 s;

    if (rsa_recover(k, sig, siglen, em, emlen) != 0) return -1;

    sha256_hash(msg, msglen, mhash);

    /*
     * emBits is one less than the modulus size in bits, so on the
     * common 2048-bit key the encoded message is 2047 bits inside 256
     * bytes and the very top bit must be zero. Skipping that check is
     * the difference between PSS and PSS-shaped.
     */
    modbits = 0;
    for (i = 0; i < k->nlen; i++) {
        if (k->n[i]) {
            uint8_t b = k->n[i];
            uint32_t bits = 0;

            while (b) { bits++; b >>= 1; }
            modbits = (k->nlen - i - 1) * 8 + bits;
            break;
        }
    }
    if (!modbits) return -1;
    embits = modbits - 1;
    unused = emlen * 8 - embits;

    if (emlen < 32 + 32 + 2) return -1;
    if (em[emlen - 1] != 0xBC) return -1;
    if (unused && (em[0] >> (8 - unused))) return -1;

    dblen = emlen - 32 - 1;
    h = em + dblen;

    mgf1(h, 32, mask, dblen);
    for (i = 0; i < dblen; i++) db[i] = (uint8_t)(em[i] ^ mask[i]);
    if (unused) db[0] &= (uint8_t)(0xFF >> unused);

    /* DB is zeroes, then a single 0x01, then the salt. */
    for (at = 0; at < dblen && db[at] == 0; at++) { }
    if (at >= dblen || db[at] != 0x01) return -1;
    at++;

    /*
     * The salt length is whatever is left, and for
     * rsa_pss_rsae_sha256 it has to be the hash length: RFC 8446
     * fixes it, and accepting any length would accept a signature
     * made under a different scheme.
     */
    if (dblen - at != 32) return -1;

    sha256_init(&s);
    {
        uint8_t eight[8];

        for (i = 0; i < 8; i++) eight[i] = 0;
        sha256_update(&s, eight, 8);
    }
    sha256_update(&s, mhash, 32);
    sha256_update(&s, db + at, 32);
    sha256_final(&s, hprime);

    for (i = 0; i < 32; i++) if (hprime[i] != h[i]) return -1;
    return 0;
}
