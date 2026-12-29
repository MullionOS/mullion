/*
 * The Toeplitz hash a card uses to spread received flows over queues,
 * which needs a key: OpenBSD derives one from a random seed shared by
 * every driver. With one queue (sys/intrmap.h) the hash chooses nothing,
 * so the key is only bytes the card is given - random, as OpenBSD's is,
 * from the kernel's own generator.
 */
#ifndef MULLION_COMPAT_NET_TOEPLITZ_H
#define MULLION_COMPAT_NET_TOEPLITZ_H
#include "bsd.h"

void crypto_random(void *out, uint32_t len);

static inline void stoeplitz_to_key(void *key, size_t klen)
{
    crypto_random(key, (uint32_t)klen);
}

#endif
