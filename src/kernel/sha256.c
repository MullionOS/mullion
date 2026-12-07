/*
 * sha256.c - SHA-256, HMAC-SHA256, and the HKDF built on them.
 *
 * TLS 1.3 uses this hash for three separate jobs and it is worth
 * knowing they are separate: the running transcript of the handshake,
 * the key derivation schedule, and the message authentication inside
 * the AEAD's construction. All three are the same 64 lines of core.
 *
 * FIPS 180-4 for the hash, RFC 2104 for HMAC, RFC 5869 for HKDF, and
 * RFC 8446 section 7.1 for the label wrapper TLS puts round it.
 */

#include "crypto.h"

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define BSIG0(x) (ROR(x, 2) ^ ROR(x, 13) ^ ROR(x, 22))
#define BSIG1(x) (ROR(x, 6) ^ ROR(x, 11) ^ ROR(x, 25))
#define SSIG0(x) (ROR(x, 7) ^ ROR(x, 18) ^ ((x) >> 3))
#define SSIG1(x) (ROR(x, 17) ^ ROR(x, 19) ^ ((x) >> 10))

/* The first thirty-two bits of the fractional parts of the cube roots
   of the first sixty-four primes. Nothing is hidden in them. */
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static void sha256_block(struct sha256 *s, const uint8_t *p)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];

    for (i = 16; i < 64; i++)
        w[i] = SSIG1(w[i - 2]) + w[i - 7] + SSIG0(w[i - 15]) + w[i - 16];

    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];

    for (i = 0; i < 64; i++) {
        uint32_t t1 = h + BSIG1(e) + CH(e, f, g) + K[i] + w[i];
        uint32_t t2 = BSIG0(a) + MAJ(a, b, c);

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

void sha256_init(struct sha256 *s)
{
    s->h[0] = 0x6a09e667; s->h[1] = 0xbb67ae85;
    s->h[2] = 0x3c6ef372; s->h[3] = 0xa54ff53a;
    s->h[4] = 0x510e527f; s->h[5] = 0x9b05688c;
    s->h[6] = 0x1f83d9ab; s->h[7] = 0x5be0cd19;
    s->used  = 0;
    s->total = 0;
}

void sha256_update(struct sha256 *s, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    s->total += len;

    while (len) {
        uint32_t room = SHA256_BLOCK - s->used;
        uint32_t n = len < room ? len : room;
        uint32_t i;

        for (i = 0; i < n; i++) s->buf[s->used + i] = p[i];
        s->used += n;
        p += n;
        len -= n;

        if (s->used == SHA256_BLOCK) {
            sha256_block(s, s->buf);
            s->used = 0;
        }
    }
}

void sha256_final(struct sha256 *s, uint8_t out[SHA256_LEN])
{
    uint64_t bits = s->total * 8;
    int i;

    /*
     * A one bit, zeroes, then the length in bits as a 64-bit big-endian
     * number - and the length has to land in the last eight bytes of a
     * block, so when there is no room for it the padding runs into
     * another block. That second case is the one short test vectors
     * never reach.
     */
    s->buf[s->used++] = 0x80;

    if (s->used > SHA256_BLOCK - 8) {
        while (s->used < SHA256_BLOCK) s->buf[s->used++] = 0;
        sha256_block(s, s->buf);
        s->used = 0;
    }

    while (s->used < SHA256_BLOCK - 8) s->buf[s->used++] = 0;

    for (i = 7; i >= 0; i--) s->buf[s->used++] = (uint8_t)(bits >> (i * 8));
    sha256_block(s, s->buf);

    for (i = 0; i < 8; i++) {
        out[i * 4]     = (uint8_t)(s->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)s->h[i];
    }
}

void sha256_hash(const void *data, uint32_t len, uint8_t out[SHA256_LEN])
{
    struct sha256 s;

    sha256_init(&s);
    sha256_update(&s, data, len);
    sha256_final(&s, out);
}

/* ------------------------------------------------------------------ */

void hmac_sha256(const uint8_t *key, uint32_t keylen,
                 const uint8_t *msg, uint32_t msglen,
                 uint8_t out[SHA256_LEN])
{
    uint8_t k[SHA256_BLOCK];
    uint8_t pad[SHA256_BLOCK];
    uint8_t inner[SHA256_LEN];
    struct sha256 s;
    uint32_t i;

    /*
     * A key longer than the block is HASHED, not truncated. Getting
     * this wrong works for every key anyone tests with by hand and
     * fails on the one case RFC 4231 includes precisely because it is
     * the one people get wrong.
     */
    for (i = 0; i < SHA256_BLOCK; i++) k[i] = 0;

    if (keylen > SHA256_BLOCK) {
        sha256_hash(key, keylen, k);
    } else {
        for (i = 0; i < keylen; i++) k[i] = key[i];
    }

    for (i = 0; i < SHA256_BLOCK; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&s);
    sha256_update(&s, pad, SHA256_BLOCK);
    sha256_update(&s, msg, msglen);
    sha256_final(&s, inner);

    for (i = 0; i < SHA256_BLOCK; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&s);
    sha256_update(&s, pad, SHA256_BLOCK);
    sha256_update(&s, inner, SHA256_LEN);
    sha256_final(&s, out);
}

/* ------------------------------------------------------------------ */

void hkdf_extract(const uint8_t *salt, uint32_t saltlen,
                  const uint8_t *ikm, uint32_t ikmlen,
                  uint8_t out[SHA256_LEN])
{
    static const uint8_t zeroes[SHA256_LEN] = { 0 };

    /* No salt means a string of zeroes as long as the hash, which is
       what TLS 1.3 passes for the very first extract. */
    if (!salt || !saltlen) {
        salt = zeroes;
        saltlen = SHA256_LEN;
    }

    hmac_sha256(salt, saltlen, ikm, ikmlen, out);
}

int hkdf_expand(const uint8_t prk[SHA256_LEN],
                const uint8_t *info, uint32_t infolen,
                uint8_t *out, uint32_t outlen)
{
    uint8_t t[SHA256_LEN];
    uint8_t block[SHA256_LEN + 256 + 1];
    uint32_t done = 0;
    uint32_t tlen = 0;
    uint8_t counter = 1;

    if (outlen > 255 * SHA256_LEN) return -1;
    if (infolen > 256) return -1;

    while (done < outlen) {
        uint32_t at = 0, i, n;

        /* T(n) = HMAC(PRK, T(n-1) | info | n), and T(0) is empty - so
           the first round feeds in one byte less than every other. */
        for (i = 0; i < tlen; i++) block[at++] = t[i];
        for (i = 0; i < infolen; i++) block[at++] = info[i];
        block[at++] = counter++;

        hmac_sha256(prk, SHA256_LEN, block, at, t);
        tlen = SHA256_LEN;

        n = outlen - done;
        if (n > SHA256_LEN) n = SHA256_LEN;
        for (i = 0; i < n; i++) out[done + i] = t[i];
        done += n;
    }

    return 0;
}

static uint32_t cstr_len(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

void hkdf_expand_label(const uint8_t secret[SHA256_LEN], const char *label,
                       const uint8_t *ctx, uint32_t ctxlen,
                       uint8_t *out, uint32_t outlen)
{
    uint8_t info[2 + 1 + 255 + 1 + 255];
    uint32_t at = 0, i;
    uint32_t llen = cstr_len(label);

    /*
     * struct {
     *     uint16 length;
     *     opaque label<7..255>;      "tls13 " + Label
     *     opaque context<0..255>;
     * } HkdfLabel;
     *
     * The "tls13 " prefix is not decoration. It is what stops a secret
     * derived for one purpose from ever equalling one derived for
     * another, in this or any other protocol using the same HKDF.
     */
    info[at++] = (uint8_t)(outlen >> 8);
    info[at++] = (uint8_t)outlen;

    info[at++] = (uint8_t)(6 + llen);
    info[at++] = 't'; info[at++] = 'l'; info[at++] = 's';
    info[at++] = '1'; info[at++] = '3'; info[at++] = ' ';
    for (i = 0; i < llen; i++) info[at++] = (uint8_t)label[i];

    info[at++] = (uint8_t)ctxlen;
    for (i = 0; i < ctxlen; i++) info[at++] = ctx[i];

    hkdf_expand(secret, info, at, out, outlen);
}

void derive_secret(const uint8_t secret[SHA256_LEN], const char *label,
                   const uint8_t transcript[SHA256_LEN],
                   uint8_t out[SHA256_LEN])
{
    hkdf_expand_label(secret, label, transcript, SHA256_LEN, out, SHA256_LEN);
}
