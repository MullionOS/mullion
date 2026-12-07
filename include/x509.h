#ifndef X509_H
#define X509_H

#include "types.h"

/*
 * Certificates, and the RSA that checks their signatures.
 *
 * This is the part of TLS that actually provides security, and it is
 * worth being blunt about why. The key exchange produces a channel
 * nobody else can read - and an attacker sitting in the middle gets
 * exactly such a channel too, one to us and one to the real server.
 * Encryption alone buys nothing against them. What defeats them is that
 * they cannot produce a signature chaining to a certificate authority
 * we decided to trust before the connection started.
 *
 * So every refusal in x509.c is load-bearing, and none of them may be
 * downgraded to a warning.
 *
 * WHAT IS CHECKED: the chain's signatures, that each issuer is a CA,
 * that the leaf's name matches the host asked for, and that the dates
 * are current. WHAT IS NOT: revocation, in any form. No CRLs, no OCSP.
 * A certificate withdrawn after issue is still accepted here, and that
 * is a real gap rather than a technicality - it is also the one every
 * browser struggles with, and it needs a fetch of its own to close.
 */

#define RSA_MAX_BYTES   512             /* 4096-bit moduli */

struct x509_key {
    uint8_t  n[RSA_MAX_BYTES];          /* modulus, big-endian */
    uint32_t nlen;
    uint8_t  e[8];                      /* public exponent, big-endian */
    uint32_t elen;
};

/*
 * RSASSA-PKCS1-v1_5, which is what certificates are signed with - over
 * SHA-256, which every chain measured in 12.12 used, or over SHA-384 or
 * SHA-512 by the digest's length, which GitHub's needs - and RSASSA-PSS,
 * which is what TLS 1.3 requires for CertificateVerify. All return zero
 * only on a good signature.
 */
int rsa_pkcs1_verify(const struct x509_key *k, const uint8_t hash[32],
                     const uint8_t *sig, uint32_t siglen);
int rsa_pkcs1_verify_digest(const struct x509_key *k, const uint8_t *hash,
                            uint32_t hashlen, const uint8_t *sig,
                            uint32_t siglen);
int rsa_pss_verify(const struct x509_key *k, const uint8_t *msg,
                   uint32_t msglen, const uint8_t *sig, uint32_t siglen);

/*
 * The whole job: a TLS Certificate message's entry list, the host it is
 * supposed to be for, and the time now. Zero means the chain verified,
 * reached a root this kernel was built trusting, and names this host -
 * and only then is the leaf's public key written to `leaf`, because a
 * key extracted from an unverified certificate is worse than no key.
 *
 * `now` is seconds since 1970. Zero means the clock is unreadable, and
 * that is treated as a failure rather than as permission: a machine
 * that does not know the date cannot tell a current certificate from
 * one that expired years ago.
 */
int x509_verify_chain(const uint8_t *entries, uint32_t len, const char *host,
                      int64_t now, struct x509_key *leaf);

/*
 * A trusted root, as generated into roots_gen.c: the DER bytes of its
 * subject name - which is what a certificate's issuer field is compared
 * against - and its RSA public key. The whole certificate is not kept,
 * because nothing else in it is ever consulted.
 */
struct root_ca {
    const char    *name;
    const uint8_t *subject;
    uint32_t       subject_len;
    const uint8_t *n;
    uint32_t       n_len;
    const uint8_t *e;
    uint32_t       e_len;
};

extern const struct root_ca g_roots[];
extern const int g_root_count;

const char *x509_error(void);

void x509_selftest(void);

#endif
