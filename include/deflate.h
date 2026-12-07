#ifndef DEFLATE_H
#define DEFLATE_H

#include "types.h"

/*
 * DEFLATE in the other direction from inflate.c, for the PDF printer:
 * its fonts, images and page contents travel as FlateDecode streams.
 *
 * One fixed-Huffman block over a greedy LZ77 with hash chains - small,
 * and a long way from zlib's best, but a page's drawing commands and a
 * mostly white picture compress several times over with it. Wrapped as
 * zlib (RFC 1950), which is what FlateDecode means.
 *
 * Returns the bytes written, or 0 when `cap` is too small. A cap of
 * zlib_bound(n) is always enough.
 */
uint32_t zlib_bound(uint32_t n);
uint32_t zlib_compress(const uint8_t *in, uint32_t n, uint8_t *out,
                       uint32_t cap);

void deflate_selftest(void);

#endif
