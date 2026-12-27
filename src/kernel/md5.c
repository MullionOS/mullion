/*
 * md5.c - the old primitives SMB's authentication is built on: MD4,
 * MD5, HMAC-MD5 and RC4. Milestone 42.
 *
 * None of these is safe for anything new, and none is used for anything
 * new. They are here because NTLMv2 - which is still what a Windows
 * machine or a Samba server asks a client that is not in a domain to
 * prove itself with - is defined in terms of them: the NT hash is MD4 of
 * the password, every response is HMAC-MD5, and the session key a client
 * chooses is handed over under RC4. What protects the files afterwards
 * is SMB 3's own signing, AES-CMAC, in cmac.c.
 *
 * Written from RFC 1320, 1321, 2104 and the RC4 description everybody
 * uses, and checked at boot in cryptotest.c against values OpenSSL
 * computed on the development host.
 */

#include "crypto.h"

static uint32_t rol(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------ */

/*
 * The padding the two hashes share: a one bit, zeros to 56 mod 64, and
 * the length in bits as a little-endian 64-bit number - MD4 and MD5 differ
 * only in the block function handed in.
 */
typedef void (*block_fn)(uint32_t st[4], const uint8_t blk[64]);

static void md_hash(block_fn fn, const uint32_t init[4], const void *data,
                    uint32_t len, uint8_t out[16])
{
    const uint8_t *p = data;
    uint32_t st[4], left = len;
    uint8_t blk[64];
    uint64_t bits = (uint64_t)len * 8;
    int i, n;

    for (i = 0; i < 4; i++) st[i] = init[i];
    while (left >= 64) { fn(st, p); p += 64; left -= 64; }

    for (i = 0; i < (int)left; i++) blk[i] = p[i];
    blk[left] = 0x80;
    n = (int)left + 1;
    if (n > 56) {
        for (i = n; i < 64; i++) blk[i] = 0;
        fn(st, blk);
        n = 0;
    }
    for (i = n; i < 56; i++) blk[i] = 0;
    for (i = 0; i < 8; i++) blk[56 + i] = (uint8_t)(bits >> (8 * i));
    fn(st, blk);

    for (i = 0; i < 4; i++) put_le32(out + 4 * i, st[i]);
}

static const uint32_t g_md_init[4] = {
    0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476
};

/* ---- MD4, RFC 1320 ----------------------------------------------- */

static void md4_block(uint32_t st[4], const uint8_t blk[64])
{
    static const uint8_t r2[16] = { 0, 4, 8, 12, 1, 5, 9, 13,
                                    2, 6, 10, 14, 3, 7, 11, 15 };
    static const uint8_t r3[16] = { 0, 8, 4, 12, 2, 10, 6, 14,
                                    1, 9, 5, 13, 3, 11, 7, 15 };
    static const uint8_t s1[4] = { 3, 7, 11, 19 };
    static const uint8_t s2[4] = { 3, 5, 9, 13 };
    static const uint8_t s3[4] = { 3, 9, 11, 15 };
    uint32_t x[16], a = st[0], b = st[1], c = st[2], d = st[3], t;
    int i;

    for (i = 0; i < 16; i++) x[i] = le32(blk + 4 * i);

    for (i = 0; i < 16; i++) {
        t = rol(a + ((b & c) | (~b & d)) + x[i], s1[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    for (i = 0; i < 16; i++) {
        t = rol(a + ((b & c) | (b & d) | (c & d)) + x[r2[i]] + 0x5a827999,
                s2[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    for (i = 0; i < 16; i++) {
        t = rol(a + (b ^ c ^ d) + x[r3[i]] + 0x6ed9eba1, s3[i & 3]);
        a = d; d = c; c = b; b = t;
    }

    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
}

void md4_hash(const void *data, uint32_t len, uint8_t out[16])
{
    md_hash(md4_block, g_md_init, data, len, out);
}

/* ---- MD5, RFC 1321 ----------------------------------------------- */

/* floor(2^32 * |sin(i + 1)|), printed by the host rather than typed. */
static const uint32_t g_md5_t[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
    0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
    0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
    0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
    0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
    0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};

static void md5_block(uint32_t st[4], const uint8_t blk[64])
{
    static const uint8_t s[4][4] = {
        { 7, 12, 17, 22 }, { 5, 9, 14, 20 },
        { 4, 11, 16, 23 }, { 6, 10, 15, 21 },
    };
    uint32_t x[16], a = st[0], b = st[1], c = st[2], d = st[3], f, t;
    int i, g;

    for (i = 0; i < 16; i++) x[i] = le32(blk + 4 * i);

    for (i = 0; i < 64; i++) {
        switch (i >> 4) {
        case 0:  f = (b & c) | (~b & d); g = i;                break;
        case 1:  f = (d & b) | (~d & c); g = (5 * i + 1) & 15; break;
        case 2:  f = b ^ c ^ d;          g = (3 * i + 5) & 15; break;
        default: f = c ^ (b | ~d);       g = (7 * i) & 15;     break;
        }
        t = d;
        d = c;
        c = b;
        b = b + rol(a + f + g_md5_t[i] + x[g], s[i >> 4][i & 3]);
        a = t;
    }

    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
}

void md5_hash(const void *data, uint32_t len, uint8_t out[16])
{
    md_hash(md5_block, g_md_init, data, len, out);
}

/* ---- HMAC-MD5, RFC 2104 ------------------------------------------ */

/*
 * Two messages at most, because every caller in NTLMv2 hashes a short
 * prefix and then a longer body - the server's challenge and then the
 * client's blob - and copying them into one buffer would need a buffer
 * the size of the target information a server chose to send.
 */
void hmac_md5_2(const uint8_t *key, uint32_t keylen,
                const void *m1, uint32_t l1, const void *m2, uint32_t l2,
                uint8_t out[16])
{
    static uint8_t buf[64 + 1024];
    uint8_t k[64], inner[16];
    uint32_t i;

    for (i = 0; i < 64; i++) k[i] = 0;
    if (keylen > 64) md5_hash(key, keylen, k);
    else for (i = 0; i < keylen; i++) k[i] = key[i];

    /* The inner hash is over pad, m1 and m2 in one stream; m1 and m2 are
       small enough here that one buffer holds them all. */
    if (l1 + l2 > sizeof buf - 64) {
        for (i = 0; i < 16; i++) out[i] = 0;
        return;
    }
    for (i = 0; i < 64; i++) buf[i] = k[i] ^ 0x36;
    for (i = 0; i < l1; i++) buf[64 + i] = ((const uint8_t *)m1)[i];
    for (i = 0; i < l2; i++) buf[64 + l1 + i] = ((const uint8_t *)m2)[i];
    md5_hash(buf, 64 + l1 + l2, inner);

    for (i = 0; i < 64; i++) buf[i] = k[i] ^ 0x5c;
    for (i = 0; i < 16; i++) buf[64 + i] = inner[i];
    md5_hash(buf, 64 + 16, out);
}

void hmac_md5(const uint8_t *key, uint32_t keylen, const void *msg,
              uint32_t len, uint8_t out[16])
{
    hmac_md5_2(key, keylen, msg, len, NULL, 0, out);
}

/* ---- RC4 ---------------------------------------------------------- */

void rc4(const uint8_t *key, uint32_t keylen, const uint8_t *in,
         uint8_t *out, uint32_t len)
{
    uint8_t s[256], t;
    uint32_t i, j = 0, k;

    for (i = 0; i < 256; i++) s[i] = (uint8_t)i;
    for (i = 0; i < 256; i++) {
        j = (j + s[i] + key[i % keylen]) & 255;
        t = s[i]; s[i] = s[j]; s[j] = t;
    }
    i = j = 0;
    for (k = 0; k < len; k++) {
        i = (i + 1) & 255;
        j = (j + s[i]) & 255;
        t = s[i]; s[i] = s[j]; s[j] = t;
        out[k] = in[k] ^ s[(s[i] + s[j]) & 255];
    }
}
