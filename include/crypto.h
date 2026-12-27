#ifndef CRYPTO_H
#define CRYPTO_H

#include "types.h"

/*
 * The cryptography TLS 1.3 needs, written here because there is nothing
 * to link against and will not be until milestone 12.15 decides how
 * third-party code gets built.
 *
 * ONE RULE GOVERNS EVERYTHING IN THESE FILES: it is either exactly
 * right or it is worthless. A network stack that is subtly wrong drops
 * a packet and retries. A cipher that is subtly wrong produces output
 * that looks exactly like correct output - random bytes either way -
 * and the only thing that can tell the difference is a value somebody
 * else computed. So every primitive here is checked against published
 * test vectors at boot, and the vectors were cross-checked against a
 * reference implementation before being written down, because a wrong
 * vector makes correct code look broken.
 *
 * What this is NOT: constant-time. The AES substitution is a table
 * lookup and the big-integer code branches on nothing secret but was
 * not written with a cache-timing adversary in mind. That is a real
 * gap and it is the difference between "can fetch a page over HTTPS"
 * and "can be trusted against an attacker who shares your hardware".
 */

#define SHA256_LEN      32
#define SHA256_BLOCK    64

struct sha256 {
    uint32_t h[8];
    uint8_t  buf[SHA256_BLOCK];
    uint32_t used;
    uint64_t total;                 /* bytes, for the length padding */
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *data, uint32_t len);
void sha256_final(struct sha256 *s, uint8_t out[SHA256_LEN]);
void sha256_hash(const void *data, uint32_t len, uint8_t out[SHA256_LEN]);

void hmac_sha256(const uint8_t *key, uint32_t keylen,
                 const uint8_t *msg, uint32_t msglen,
                 uint8_t out[SHA256_LEN]);

/* HKDF, RFC 5869. Extract is one HMAC; expand is the counter loop. */
void hkdf_extract(const uint8_t *salt, uint32_t saltlen,
                  const uint8_t *ikm, uint32_t ikmlen,
                  uint8_t out[SHA256_LEN]);
int  hkdf_expand(const uint8_t prk[SHA256_LEN],
                 const uint8_t *info, uint32_t infolen,
                 uint8_t *out, uint32_t outlen);

/*
 * TLS 1.3's own wrapper round HKDF-Expand, RFC 8446 section 7.1. The
 * label is prefixed with "tls13 " so that a key derived for one purpose
 * cannot collide with a key derived for another, which is the whole
 * point of it.
 */
void hkdf_expand_label(const uint8_t secret[SHA256_LEN], const char *label,
                       const uint8_t *ctx, uint32_t ctxlen,
                       uint8_t *out, uint32_t outlen);
void derive_secret(const uint8_t secret[SHA256_LEN], const char *label,
                   const uint8_t transcript[SHA256_LEN],
                   uint8_t out[SHA256_LEN]);

/*
 * SHA-512, and SHA-384, which is the same machine started from other
 * values and cut to 48 bytes. Wanted first by certificates - GitHub's
 * chain is signed with SHA-384 at two links - and then by Ed25519, which
 * is built on SHA-512.
 */
#define SHA384_LEN      48
#define SHA512_LEN      64
#define SHA512_BLOCK    128

struct sha512 {
    uint64_t h[8];
    uint8_t  buf[SHA512_BLOCK];
    uint32_t used;
    uint64_t total;                 /* bytes; a 128-bit length's low half */
};

void sha512_init(struct sha512 *s);
void sha384_init(struct sha512 *s);
void sha512_update(struct sha512 *s, const void *data, uint32_t len);
void sha512_final(struct sha512 *s, uint8_t out[SHA512_LEN]);
void sha384_final(struct sha512 *s, uint8_t out[SHA384_LEN]);
void sha512_hash(const void *data, uint32_t len, uint8_t out[SHA512_LEN]);
void sha384_hash(const void *data, uint32_t len, uint8_t out[SHA384_LEN]);

/* ------------------------------------------------------------------ */

#define AES_MAX_ROUNDS  14

struct aes {
    uint32_t rk[4 * (AES_MAX_ROUNDS + 1)];
    int      rounds;
};

/*
 * Encryption only, which is not an omission: GCM is counter mode, and
 * counter mode encrypts a counter and exclusive-ors the result, in both
 * directions. The decryption tables are never needed.
 */
void aes_init(struct aes *a, const uint8_t *key, uint32_t keylen);
void aes_encrypt_block(const struct aes *a, const uint8_t in[16],
                       uint8_t out[16]);

struct aes_gcm {
    struct aes aes;
    uint8_t    h[16];               /* the GHASH subkey, E(K, 0) */
};

void aes_gcm_init(struct aes_gcm *g, const uint8_t *key, uint32_t keylen);
void aes_gcm_seal(struct aes_gcm *g, const uint8_t nonce[12],
                  const uint8_t *aad, uint32_t aadlen,
                  const uint8_t *in, uint32_t len,
                  uint8_t *out, uint8_t tag[16]);
/* Zero if the tag verified. Nothing is written to out unless it did. */
int  aes_gcm_open(struct aes_gcm *g, const uint8_t nonce[12],
                  const uint8_t *aad, uint32_t aadlen,
                  const uint8_t *in, uint32_t len,
                  uint8_t *out, const uint8_t tag[16]);

/* AES-CCM with an 11-byte nonce and a 16-byte tag, SMB 3.0's. Open is
   zero if the tag verified; its OUT is written either way. */
void aes_ccm_seal(const struct aes *a, const uint8_t nonce[11],
                  const uint8_t *aad, uint32_t aadlen,
                  const uint8_t *in, uint32_t len,
                  uint8_t *out, uint8_t tag[16]);
int  aes_ccm_open(const struct aes *a, const uint8_t nonce[11],
                  const uint8_t *aad, uint32_t aadlen,
                  const uint8_t *in, uint32_t len,
                  uint8_t *out, const uint8_t tag[16]);

/* ------------------------------------------------------------------ */

/*
 * X25519, RFC 7748. Chosen over the NIST curves because it is the one
 * that can be implemented correctly in a few hundred lines: a Montgomery
 * ladder over one prime field, no point decompression, no inversion
 * except at the end, and every 32-byte string is a valid public key.
 *
 * Returns non-zero if the result is all zeroes, which RFC 8446 requires
 * be treated as a failure: it means the peer sent a low-order point and
 * the "shared" secret is one both sides could have predicted.
 */
int x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
int x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/*
 * Ed25519, RFC 8032 - verification only, which is all the updater needs:
 * a release is signed with a key the project keeps offline, and Mullion
 * checks it with the public half. Zero only for a good signature; an S at
 * or above the group order, a key that is not a canonical point, and an
 * R that is not the canonical encoding of its point are all refused.
 */
int ed25519_verify(const uint8_t sig[64], const uint8_t *msg, uint32_t len,
                   const uint8_t pub[32]);

/* ------------------------------------------------------------------ */

/*
 * What SMB's authentication and signing are built on, milestone 42 -
 * md5.c and cmac.c. MD4, MD5 and RC4 are broken and used for nothing
 * new: NTLMv2 is defined in terms of them. HMAC-MD5 takes two messages
 * so that a challenge and a blob need not be copied together, and
 * refuses (an all-zero answer) past a kilobyte between them.
 */
void md4_hash(const void *data, uint32_t len, uint8_t out[16]);
void md5_hash(const void *data, uint32_t len, uint8_t out[16]);
void hmac_md5(const uint8_t *key, uint32_t keylen, const void *msg,
              uint32_t len, uint8_t out[16]);
void hmac_md5_2(const uint8_t *key, uint32_t keylen,
                const void *m1, uint32_t l1, const void *m2, uint32_t l2,
                uint8_t out[16]);
void rc4(const uint8_t *key, uint32_t keylen, const uint8_t *in,
         uint8_t *out, uint32_t len);

/* AES-128-CMAC, RFC 4493, and SMB 3's SP 800-108 key derivation: the
   label is passed with its own terminating zero counted in llen. */
void aes_cmac(const uint8_t key[16], const void *msg, uint32_t len,
              uint8_t out[16]);
void smb_kdf(const uint8_t key[16], const void *label, uint32_t llen,
             const void *ctx, uint32_t clen, uint8_t out[16]);

/* ------------------------------------------------------------------ */

/* Bytes nobody can predict. See rand.c for what this is and is not -
   and crypto_random_is_hardware, for the difference that matters. */
void crypto_random(void *out, uint32_t len);
int  crypto_random_is_hardware(void);

void crypto_selftest(void);

#endif
