#ifndef TLS_H
#define TLS_H

#include "types.h"

/*
 * TLS 1.3, client side, RFC 8446. On top of the TCP from 12.11 and the
 * primitives from earlier in 12.12.
 *
 * ONE OF EVERYTHING, deliberately. One cipher suite
 * (TLS_AES_128_GCM_SHA256), one group (X25519), one signature algorithm
 * (rsa_pss_rsae_sha256). That is not a stub: it was measured against
 * real servers first, and example.com, deb.debian.org, www.kernel.org
 * and ftp.debian.org all serve an RSA chain over X25519 when that is
 * all a client will accept - including the ones that prefer ECDSA by
 * default. So this reaches real sites today, and ECDSA and
 * ChaCha20-Poly1305 are additions rather than prerequisites.
 *
 * Only 1.3. There is no fallback to 1.2 and there should not be: the
 * older protocol's negotiation is where a decade of downgrade attacks
 * lived, and a client that cannot be talked down cannot be talked down.
 *
 * NOT IMPLEMENTED, and each is a refusal rather than an oversight:
 * session resumption and pre-shared keys, early data, client
 * certificates, key updates, and HelloRetryRequest - which a server
 * only sends when it does not like the group offered, and X25519 is
 * never that.
 */

/*
 * A handle, like TCP's. Blocking, thread context only, and a negative
 * return is the error. tls_recv returning zero means the peer closed.
 *
 * tls_connect FAILS IF THE CERTIFICATE DOES NOT VERIFY. There is no
 * flag to turn that off and there should never be one: encryption
 * without authentication is encryption to whoever answered, which is
 * exactly what an attacker in the middle arranges to be.
 */
int tls_connect(uint32_t ip, uint16_t port, const char *host,
                uint32_t timeout_ms);
int tls_send(int handle, const void *data, uint32_t len, uint32_t timeout_ms);
int tls_recv(int handle, void *buf, uint32_t len, uint32_t timeout_ms);
int tls_close(int handle);

/* What the last failure was, as a sentence, for the log. */
const char *tls_error(void);

/*
 * Whether the last tls_connect got as far as a TCP connection. A failure
 * before that is a host that could not be reached; a failure after it is
 * a server that answered and a handshake or a chain that did not hold -
 * which a caller must never report as merely unreachable, since that is
 * exactly what an attacker in the middle produces.
 */
int tls_reached(void);

#endif
