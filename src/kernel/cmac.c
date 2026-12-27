/*
 * cmac.c - AES-CMAC, RFC 4493, and the SP 800-108 key derivation SMB 3
 * builds its keys with. Milestone 42.
 *
 * AES-CMAC is what signs every SMB 3 message, so a share's files are only
 * as safe as this function: a wrong CMAC is not a weaker signature but a
 * server refusing every request, or - if both ends were wrong the same
 * way, which they cannot be here - no protection at all. Checked at boot
 * in cryptotest.c against RFC 4493's four cases, which OpenSSL computed
 * on the development host as well.
 */

#include "crypto.h"

/* Doubling in GF(2^128): a left shift, and the reduction constant 0x87
   where a bit fell off the top. */
static void dbl(uint8_t b[16])
{
    int carry = b[0] >> 7, i;

    for (i = 0; i < 15; i++) b[i] = (uint8_t)(b[i] << 1 | b[i + 1] >> 7);
    b[15] = (uint8_t)(b[15] << 1);
    if (carry) b[15] ^= 0x87;
}

void aes_cmac(const uint8_t key[16], const void *msg, uint32_t len,
              uint8_t out[16])
{
    const uint8_t *m = msg;
    struct aes a;
    uint8_t k1[16], x[16], last[16];
    uint32_t n, i, j, rem;

    aes_init(&a, key, 16);
    for (i = 0; i < 16; i++) k1[i] = 0;
    aes_encrypt_block(&a, k1, k1);
    dbl(k1);                        /* K1 */

    n = len ? (len + 15) / 16 : 1;
    rem = len - (n - 1) * 16;       /* bytes in the last block */
    if (rem == 16) {
        for (i = 0; i < 16; i++) last[i] = m[(n - 1) * 16 + i] ^ k1[i];
    } else {
        dbl(k1);                    /* K2, for a padded last block */
        for (i = 0; i < 16; i++) {
            uint8_t v = i < rem ? m[(n - 1) * 16 + i] : i == rem ? 0x80 : 0;
            last[i] = v ^ k1[i];
        }
    }

    for (i = 0; i < 16; i++) x[i] = 0;
    for (j = 0; j + 1 < n; j++) {
        for (i = 0; i < 16; i++) x[i] ^= m[j * 16 + i];
        aes_encrypt_block(&a, x, x);
    }
    for (i = 0; i < 16; i++) x[i] ^= last[i];
    aes_encrypt_block(&a, x, out);
}

/*
 * SP 800-108 in counter mode with HMAC-SHA256, as MS-SMB2 3.1.4.2 uses
 * it: one iteration, i = 1, the label, a zero byte, the context and the
 * length in bits, and the first sixteen bytes of the result. The label
 * SMB passes INCLUDES its own terminating zero, so there are two zeros
 * between label and context - which is what every implementation does
 * and what a reading of the label as a C string would lose.
 */
void smb_kdf(const uint8_t key[16], const void *label, uint32_t llen,
             const void *ctx, uint32_t clen, uint8_t out[16])
{
    static uint8_t buf[4 + 64 + 1 + 64 + 4];
    uint8_t h[SHA256_LEN];
    uint32_t n = 0, i;

    if (llen > 64 || clen > 64) {
        for (i = 0; i < 16; i++) out[i] = 0;
        return;
    }
    buf[n++] = 0; buf[n++] = 0; buf[n++] = 0; buf[n++] = 1;
    for (i = 0; i < llen; i++) buf[n++] = ((const uint8_t *)label)[i];
    buf[n++] = 0;
    for (i = 0; i < clen; i++) buf[n++] = ((const uint8_t *)ctx)[i];
    buf[n++] = 0; buf[n++] = 0; buf[n++] = 0; buf[n++] = 128;
    hmac_sha256(key, 16, (const uint8_t *)buf, n, h);
    for (i = 0; i < 16; i++) out[i] = h[i];
}
