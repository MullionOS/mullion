#ifndef IMAGE_H
#define IMAGE_H

#include "types.h"

/*
 * Decompression and image decoding.
 *
 * DEFLATE first, because PNG is built on it and so is every HTTP
 * response worth fetching - Content-Encoding: gzip is not an
 * optimisation on the modern web, it is what servers send.
 *
 * All three decoders here read data somebody else chose. A web page
 * picks the image; an image picks the compressed stream. So every
 * length is checked against the buffer it indexes, every table index is
 * bounded, and a malformed file is refused rather than followed. The
 * history of image decoders is a history of that not being done.
 */

/*
 * Raw DEFLATE (RFC 1951) and the zlib wrapper round it (RFC 1950).
 * Zero on success, with *outlen set to how much was produced.
 *
 * inflate_zlib CHECKS THE ADLER-32 at the end, which is the one thing
 * that says the whole stream decompressed to what was compressed rather
 * than to something plausible.
 */
int inflate_raw(const uint8_t *in, uint32_t inlen,
                uint8_t *out, uint32_t outcap, uint32_t *outlen);
int inflate_zlib(const uint8_t *in, uint32_t inlen,
                 uint8_t *out, uint32_t outcap, uint32_t *outlen);

const char *inflate_error(void);

/* ------------------------------------------------------------------ */

/*
 * A decoded image, and every surface in this system: 32-bit pixels,
 * alpha in the top byte, and PREMULTIPLIED - each colour channel
 * already scaled by the alpha.
 *
 * Premultiplied is the right choice and worth knowing why: compositing
 * one image over another is then a multiply and an add per channel,
 * where straight alpha needs a divide to recover the colour and has no
 * answer at all for a pixel whose alpha is zero. The cost is that the
 * convention has to be kept everywhere, so the decoders premultiply on
 * the way out and nothing downstream has to ask.
 */
struct image {
    uint32_t *pixels;
    int       w, h;
};

/*
 * PNG. Bit depths 8 and 16, all five colour types, transparency, and
 * every one of the five scanline filters. Interlaced images are refused
 * rather than half-decoded - Adam7 is a different loop over the same
 * code and is rare enough on the web to be worth a clear refusal.
 *
 * `out->pixels` must already point at room for w*h words; png_size
 * answers how big that is without decoding the image.
 */
int png_size(const uint8_t *data, uint32_t len, int *w, int *h);
int png_decode(const uint8_t *data, uint32_t len, struct image *out,
               uint32_t capacity);

/*
 * Baseline JPEG: Huffman, not arithmetic; sequential, not progressive.
 * Greyscale and YCbCr, with 4:4:4, 4:2:2 and 4:2:0 subsampling.
 * Progressive files are refused, which matters because a good half of
 * the photographs on the web are progressive - it is the next thing to
 * add rather than an edge case.
 */
int jpeg_size(const uint8_t *data, uint32_t len, int *w, int *h);
int jpeg_decode(const uint8_t *data, uint32_t len, struct image *out,
                uint32_t capacity);

const char *image_error(void);
const char *jpeg_error(void);

void image_selftest(void);

#endif
