/*
 * aes.c - AES-128 and AES-256, and GCM on top of them.
 *
 * AES-128-GCM is the one cipher suite TLS 1.3 requires everybody to
 * implement, which is exactly why it is the one implemented here: a
 * client that offers only it can talk to any conforming server, where a
 * client offering only ChaCha20-Poly1305 - which is a far nicer thing
 * to write - can be refused.
 *
 * Two things worth knowing about the shape of this file:
 *
 * ENCRYPTION ONLY, and that is not an omission. GCM is counter mode:
 * it encrypts a counter and exclusive-ors the result with the data, in
 * BOTH directions. The inverse cipher is never needed, so the inverse
 * S-box and the inverse MixColumns are not here.
 *
 * THE S-BOX IS COMPUTED, NOT TYPED. It is 256 constants that look like
 * noise, so a transcription error in one of them produces a cipher that
 * is wrong for about one input in 256 - which passes a careless test
 * and fails in the field. Deriving it from the multiplicative inverse
 * and the affine transform that define it is two dozen lines that
 * cannot be mistyped in a way that still builds.
 */

#include "crypto.h"

/* ------------------------------------------------------------------ */
/* GF(2^8), the field AES is built on.                                 */

static uint8_t xtime(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

static uint8_t g_sbox[256];
static int     g_sbox_ready;

static void build_sbox(void)
{
    uint8_t alog[256], log[256];
    uint8_t x = 1;
    int i;

    if (g_sbox_ready) return;

    /* Three generates the whole multiplicative group, so walking its
       powers gives a discrete log table and its inverse. */
    for (i = 0; i < 255; i++) {
        alog[i] = x;
        log[x]  = (uint8_t)i;
        x = (uint8_t)(x ^ xtime(x));            /* x *= 3 */
    }
    alog[255] = alog[0];
    log[0] = 0;

    for (i = 0; i < 256; i++) {
        uint8_t inv = (i == 0) ? 0 : alog[(255 - log[i]) % 255];
        uint8_t s = inv;
        int k;

        /* The affine transform: five rotations summed, plus 0x63. */
        for (k = 1; k <= 4; k++)
            s ^= (uint8_t)((inv << k) | (inv >> (8 - k)));

        g_sbox[i] = (uint8_t)(s ^ 0x63);
    }

    g_sbox_ready = 1;
}

/* ------------------------------------------------------------------ */

void aes_init(struct aes *a, const uint8_t *key, uint32_t keylen)
{
    uint32_t nk = keylen / 4;
    uint32_t total, i;
    uint8_t rcon = 1;

    build_sbox();

    a->rounds = (int)nk + 6;
    total = 4 * (uint32_t)(a->rounds + 1);

    for (i = 0; i < nk; i++)
        a->rk[i] = ((uint32_t)key[4 * i] << 24) |
                   ((uint32_t)key[4 * i + 1] << 16) |
                   ((uint32_t)key[4 * i + 2] << 8) |
                   (uint32_t)key[4 * i + 3];

    for (i = nk; i < total; i++) {
        uint32_t t = a->rk[i - 1];

        if (i % nk == 0) {
            /* Rotate a byte left, substitute, and add the round
               constant - which doubles in GF(2^8) each time round. */
            t = (t << 8) | (t >> 24);
            t = ((uint32_t)g_sbox[(t >> 24) & 0xFF] << 24) |
                ((uint32_t)g_sbox[(t >> 16) & 0xFF] << 16) |
                ((uint32_t)g_sbox[(t >> 8) & 0xFF] << 8) |
                (uint32_t)g_sbox[t & 0xFF];
            t ^= (uint32_t)rcon << 24;
            rcon = xtime(rcon);
        } else if (nk > 6 && i % nk == 4) {
            /* AES-256 only, and the single easiest thing in the key
               schedule to leave out - it costs nothing for 128-bit
               keys and everything for 256-bit ones. */
            t = ((uint32_t)g_sbox[(t >> 24) & 0xFF] << 24) |
                ((uint32_t)g_sbox[(t >> 16) & 0xFF] << 16) |
                ((uint32_t)g_sbox[(t >> 8) & 0xFF] << 8) |
                (uint32_t)g_sbox[t & 0xFF];
        }

        a->rk[i] = a->rk[i - nk] ^ t;
    }
}

static void add_round_key(uint8_t st[16], const uint32_t *rk)
{
    int c;

    for (c = 0; c < 4; c++) {
        st[4 * c]     ^= (uint8_t)(rk[c] >> 24);
        st[4 * c + 1] ^= (uint8_t)(rk[c] >> 16);
        st[4 * c + 2] ^= (uint8_t)(rk[c] >> 8);
        st[4 * c + 3] ^= (uint8_t)rk[c];
    }
}

void aes_encrypt_block(const struct aes *a, const uint8_t in[16],
                       uint8_t out[16])
{
    uint8_t st[16], tmp[16];
    int r, i, c;

    for (i = 0; i < 16; i++) st[i] = in[i];

    add_round_key(st, a->rk);

    for (r = 1; r <= a->rounds; r++) {
        for (i = 0; i < 16; i++) st[i] = g_sbox[st[i]];

        /*
         * ShiftRows. The state is column-major - byte 4c+r is row r of
         * column c - so shifting row r left by r means each byte comes
         * from the column r further along, wrapping.
         */
        for (c = 0; c < 4; c++)
            for (i = 0; i < 4; i++)
                tmp[4 * c + i] = st[4 * ((c + i) & 3) + i];
        for (i = 0; i < 16; i++) st[i] = tmp[i];

        /* MixColumns, on every round but the last. */
        if (r != a->rounds) {
            for (c = 0; c < 4; c++) {
                uint8_t a0 = st[4 * c], a1 = st[4 * c + 1];
                uint8_t a2 = st[4 * c + 2], a3 = st[4 * c + 3];
                uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);

                st[4 * c]     = (uint8_t)(a0 ^ all ^ xtime(a0 ^ a1));
                st[4 * c + 1] = (uint8_t)(a1 ^ all ^ xtime(a1 ^ a2));
                st[4 * c + 2] = (uint8_t)(a2 ^ all ^ xtime(a2 ^ a3));
                st[4 * c + 3] = (uint8_t)(a3 ^ all ^ xtime(a3 ^ a0));
            }
        }

        add_round_key(st, a->rk + 4 * r);
    }

    for (i = 0; i < 16; i++) out[i] = st[i];
}

/* ------------------------------------------------------------------ */
/* GHASH: multiplication in GF(2^128), with GCM's bit order.           */

/*
 * The convention here is the one thing about GCM that catches everyone.
 * The most significant coefficient of the polynomial is bit 7 of byte
 * 0 - the leftmost bit of the leftmost byte - so the shift that walks
 * the field is a shift RIGHT, and the reduction polynomial appears as
 * 0xe1 at the front rather than 0x87 at the back.
 *
 * This is the bit-at-a-time version: 128 iterations a block. A table of
 * sixteen precomputed multiples would be eight times faster and is the
 * obvious thing to do if this ever becomes the bottleneck.
 */
static void ghash_mul(uint8_t x[16], const uint8_t h[16])
{
    uint8_t z[16], v[16];
    int i, j, k;

    for (i = 0; i < 16; i++) { z[i] = 0; v[i] = h[i]; }

    for (i = 0; i < 16; i++) {
        for (j = 7; j >= 0; j--) {
            if ((x[i] >> j) & 1)
                for (k = 0; k < 16; k++) z[k] ^= v[k];

            {
                int lsb = v[15] & 1;

                for (k = 15; k > 0; k--)
                    v[k] = (uint8_t)((v[k] >> 1) | ((v[k - 1] & 1) << 7));
                v[0] >>= 1;
                if (lsb) v[0] ^= 0xe1;
            }
        }
    }

    for (i = 0; i < 16; i++) x[i] = z[i];
}

/* Each of the two inputs is padded to a block boundary SEPARATELY. */
static void ghash_update(uint8_t y[16], const uint8_t h[16],
                         const uint8_t *data, uint32_t len)
{
    while (len) {
        uint32_t n = len < 16 ? len : 16;
        uint32_t i;

        for (i = 0; i < n; i++) y[i] ^= data[i];
        ghash_mul(y, h);

        data += n;
        len  -= n;
    }
}

void aes_gcm_init(struct aes_gcm *g, const uint8_t *key, uint32_t keylen)
{
    uint8_t zero[16];
    int i;

    aes_init(&g->aes, key, keylen);

    for (i = 0; i < 16; i++) zero[i] = 0;
    aes_encrypt_block(&g->aes, zero, g->h);
}

/*
 * The counter block for a 96-bit nonce is the nonce followed by the
 * 32-bit integer one, and the FIRST data block uses two. One is
 * reserved for the tag, which is why the tag cannot simply be the last
 * keystream block.
 */
static void gcm_j0(const uint8_t nonce[12], uint8_t j0[16])
{
    int i;

    for (i = 0; i < 12; i++) j0[i] = nonce[i];
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
}

static void gcm_crypt(struct aes_gcm *g, const uint8_t j0[16],
                      const uint8_t *in, uint32_t len, uint8_t *out)
{
    uint8_t ctr[16], ks[16];
    uint32_t done = 0;
    int i;

    for (i = 0; i < 16; i++) ctr[i] = j0[i];

    while (done < len) {
        uint32_t n = len - done;

        for (i = 15; i >= 12; i--) if (++ctr[i]) break;   /* inc32 */
        aes_encrypt_block(&g->aes, ctr, ks);

        if (n > 16) n = 16;
        for (i = 0; i < (int)n; i++) out[done + i] = in[done + i] ^ ks[i];
        done += n;
    }
}

static void gcm_tag(struct aes_gcm *g, const uint8_t j0[16],
                    const uint8_t *aad, uint32_t aadlen,
                    const uint8_t *ct, uint32_t ctlen, uint8_t tag[16])
{
    uint8_t s[16], ek[16];
    uint64_t abits = (uint64_t)aadlen * 8;
    uint64_t cbits = (uint64_t)ctlen * 8;
    int i;

    for (i = 0; i < 16; i++) s[i] = 0;

    ghash_update(s, g->h, aad, aadlen);
    ghash_update(s, g->h, ct, ctlen);

    /* The lengths, as two 64-bit big-endian counts of BITS. Leaving
       this block out gives a tag that is right for every message of one
       particular length. */
    for (i = 0; i < 8; i++) s[i]     ^= (uint8_t)(abits >> (56 - i * 8));
    for (i = 0; i < 8; i++) s[8 + i] ^= (uint8_t)(cbits >> (56 - i * 8));
    ghash_mul(s, g->h);

    aes_encrypt_block(&g->aes, j0, ek);
    for (i = 0; i < 16; i++) tag[i] = (uint8_t)(s[i] ^ ek[i]);
}

void aes_gcm_seal(struct aes_gcm *g, const uint8_t nonce[12],
                  const uint8_t *aad, uint32_t aadlen,
                  const uint8_t *in, uint32_t len,
                  uint8_t *out, uint8_t tag[16])
{
    uint8_t j0[16];

    gcm_j0(nonce, j0);
    gcm_crypt(g, j0, in, len, out);
    gcm_tag(g, j0, aad, aadlen, out, len, tag);
}

int aes_gcm_open(struct aes_gcm *g, const uint8_t nonce[12],
                 const uint8_t *aad, uint32_t aadlen,
                 const uint8_t *in, uint32_t len,
                 uint8_t *out, const uint8_t tag[16])
{
    uint8_t j0[16], want[16];
    uint8_t diff = 0;
    int i;

    gcm_j0(nonce, j0);

    /*
     * THE TAG IS CHECKED BEFORE ANYTHING IS DECRYPTED, and the
     * comparison accumulates differences rather than returning at the
     * first one. Returning early leaks, through timing, how many
     * leading bytes of a guessed tag were right - which is enough to
     * forge one a byte at a time.
     */
    gcm_tag(g, j0, aad, aadlen, in, len, want);
    for (i = 0; i < 16; i++) diff |= (uint8_t)(want[i] ^ tag[i]);
    if (diff) return -1;

    gcm_crypt(g, j0, in, len, out);
    return 0;
}
