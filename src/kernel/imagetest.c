/*
 * imagetest.c - the acceptance check for decompression and images.
 *
 * Both halves are round trips through somebody else's encoder. Python's
 * zlib compressed the streams and Pillow wrote the images, and in each
 * case the expected answer is what went IN - so a decoder that is wrong
 * cannot agree with it. That is a stronger position than comparing
 * against a reference decoder, because it needs no second decoder to be
 * trusted.
 *
 * The negative cases matter as much as the positive ones. A decompressor
 * that follows a corrupted stream wherever it leads is how a decoder
 * turns a downloaded image into a way of reading this kernel's memory,
 * and every check below that expects a refusal is aimed at that.
 */

#include "image.h"
#include "serial.h"

struct deflate_case {
    const char *what;
    const uint8_t *in;  uint32_t inlen;
    const uint8_t *out; uint32_t outlen;
};

struct png_case {
    const char *what;
    const uint8_t *data; uint32_t len;
    const uint32_t *pixels;
    int w, h;
};

extern const struct deflate_case deflate_cases[];
extern const int deflate_ncases;
extern const struct png_case png_cases[];
extern const int png_ncases;
extern const uint8_t *const png_big_data;
extern const uint32_t png_big_len;
extern const int png_big_w, png_big_h;
extern const uint32_t png_big_hash;

struct jpeg_case {
    const char *what;
    const uint8_t *data; uint32_t len;
    const uint32_t *pixels;
    int w, h, tolerance;
};

extern const struct jpeg_case jpeg_cases[];
extern const int jpeg_ncases;

#define SCRATCH   (96 * 96 + 64)

static uint8_t  g_raw[4096];
static uint32_t g_px[SCRATCH];
static uint8_t  g_broken[2048];

static int g_pass, g_fail;

static void ok(const char *what, int cond)
{
    if (cond) g_pass++;
    else {
        kprintf("img: %s, FAILED\n", what);
        g_fail++;
    }
}

static uint32_t fnv(const uint32_t *p, int n)
{
    uint32_t h = 2166136261u;
    int i;

    for (i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* ------------------------------------------------------------------ */

static void test_deflate(void)
{
    int i;

    for (i = 0; i < deflate_ncases; i++) {
        const struct deflate_case *c = &deflate_cases[i];
        uint32_t got = 0;
        uint32_t k;

        if (c->outlen > sizeof(g_raw)) continue;

        if (inflate_zlib(c->in, c->inlen, g_raw, sizeof(g_raw), &got) != 0) {
            kprintf("img: %s would not inflate: %s, FAILED\n",
                    c->what, inflate_error());
            g_fail++;
            continue;
        }

        if (got != c->outlen) {
            kprintf("img: %s gave %u bytes, wanted %u, FAILED\n",
                    c->what, got, c->outlen);
            g_fail++;
            continue;
        }

        for (k = 0; k < got; k++)
            if (g_raw[k] != c->out[k]) break;

        if (k != got) {
            kprintf("img: %s differs at byte %u, FAILED\n", c->what, k);
            g_fail++;
        } else {
            g_pass++;
        }
    }

    /*
     * And the refusals. A decompressor that never refuses anything
     * passes every case above, and is exactly the thing that turns a
     * downloaded file into a way of writing wherever it likes.
     */
    {
        const struct deflate_case *c = &deflate_cases[2];
        uint32_t got = 0, k;

        for (k = 0; k < c->inlen && k < sizeof(g_broken); k++)
            g_broken[k] = c->in[k];

        /* A byte flipped in the middle of the compressed data. The
           Adler-32 at the end is what catches this when the Huffman
           decoding happens to stay in step. */
        g_broken[c->inlen / 2] ^= 0x40;
        ok("a corrupted stream is refused",
           inflate_zlib(g_broken, c->inlen, g_raw, sizeof(g_raw), &got) != 0);

        /* Put it back, then break the header instead. */
        g_broken[c->inlen / 2] ^= 0x40;
        g_broken[0] = 0x78 ^ 0x0F;
        ok("a bad zlib header is refused",
           inflate_zlib(g_broken, c->inlen, g_raw, sizeof(g_raw), &got) != 0);

        g_broken[0] = c->in[0];
        g_broken[c->inlen - 1] ^= 0xFF;
        ok("a wrong checksum is refused",
           inflate_zlib(g_broken, c->inlen, g_raw, sizeof(g_raw), &got) != 0);

        /* And an output buffer too small for what the stream produces,
           which must stop rather than write past the end. */
        g_broken[c->inlen - 1] = c->in[c->inlen - 1];
        ok("a stream larger than the buffer is refused",
           inflate_zlib(g_broken, c->inlen, g_raw, 16, &got) != 0);
    }
}

static void test_png(void)
{
    struct image img;
    int i;

    for (i = 0; i < png_ncases; i++) {
        const struct png_case *c = &png_cases[i];
        int w = 0, h = 0, n, k;

        if (png_size(c->data, c->len, &w, &h) != 0 || w != c->w ||
            h != c->h) {
            kprintf("img: %s is %dx%d, wanted %dx%d, FAILED\n",
                    c->what, w, h, c->w, c->h);
            g_fail++;
            continue;
        }
        g_pass++;

        img.pixels = g_px;
        if (png_decode(c->data, c->len, &img, SCRATCH) != 0) {
            kprintf("img: %s would not decode: %s, FAILED\n",
                    c->what, image_error());
            g_fail++;
            continue;
        }

        n = c->w * c->h;
        for (k = 0; k < n; k++)
            if (g_px[k] != c->pixels[k]) break;

        if (k != n) {
            kprintf("img: %s differs at pixel %d: %08x, wanted %08x, "
                    "FAILED\n", c->what, k, g_px[k], c->pixels[k]);
            g_fail++;
        } else {
            g_pass++;
        }
    }

    /* Something big enough that the encoder used every filter it has,
       which is what exercises Paeth and the line-to-line dependency. */
    img.pixels = g_px;
    if (png_decode(png_big_data, png_big_len, &img, SCRATCH) != 0) {
        kprintf("img: the large image would not decode: %s, FAILED\n",
                image_error());
        g_fail++;
    } else {
        ok("a large image decodes exactly",
           img.w == png_big_w && img.h == png_big_h &&
           fnv(g_px, png_big_w * png_big_h) == png_big_hash);
    }

    /* The refusals. */
    {
        const struct png_case *c = &png_cases[1];
        uint32_t k;

        for (k = 0; k < c->len && k < sizeof(g_broken); k++)
            g_broken[k] = c->data[k];

        g_broken[1] = 'X';
        img.pixels = g_px;
        ok("a file that is not a PNG is refused",
           png_decode(g_broken, c->len, &img, SCRATCH) != 0);

        g_broken[1] = c->data[1];
        g_broken[c->len / 2] ^= 0x55;
        ok("a chunk that fails its CRC is refused",
           png_decode(g_broken, c->len, &img, SCRATCH) != 0);

        g_broken[c->len / 2] ^= 0x55;
        ok("a decode with nowhere to put it is refused",
           png_decode(g_broken, c->len, &img, 4) != 0);

        ok("a truncated file is refused",
           png_decode(g_broken, c->len / 2, &img, SCRATCH) != 0);
    }
}

/*
 * JPEG throws information away, so there is no single right answer for
 * a pixel and no exact comparison to make. What IS true is that two
 * correct decoders agree closely: they run the same inverse transform
 * on the same coefficients and differ only in rounding and in how they
 * stretch the chroma planes back. So the check is a bound on the
 * difference from libjpeg's answer, and the bound is tightest where
 * there is least to disagree about - greyscale has no colour
 * conversion and no upsampling at all.
 *
 * The MEAN error is checked as well as the worst pixel, because a
 * decoder that is subtly wrong everywhere and a decoder that is badly
 * wrong at one edge are different faults and only one of them shows up
 * in a maximum.
 */
static void test_jpeg(void)
{
    struct image img;
    int i;

    for (i = 0; i < jpeg_ncases; i++) {
        const struct jpeg_case *c = &jpeg_cases[i];
        int w = 0, h = 0, n, k;
        int worst = 0;
        int64_t total = 0;

        if (jpeg_size(c->data, c->len, &w, &h) != 0 || w != c->w ||
            h != c->h) {
            kprintf("img: jpeg %s is %dx%d, wanted %dx%d, FAILED\n",
                    c->what, w, h, c->w, c->h);
            g_fail++;
            continue;
        }
        g_pass++;

        img.pixels = g_px;
        if (jpeg_decode(c->data, c->len, &img, SCRATCH) != 0) {
            kprintf("img: jpeg %s would not decode: %s, FAILED\n",
                    c->what, jpeg_error());
            g_fail++;
            continue;
        }

        n = c->w * c->h;
        for (k = 0; k < n; k++) {
            int ch;

            for (ch = 0; ch < 3; ch++) {
                int a = (int)((g_px[k] >> (ch * 8)) & 0xFF);
                int b = (int)((c->pixels[k] >> (ch * 8)) & 0xFF);
                int d = a > b ? a - b : b - a;

                if (d > worst) worst = d;
                total += d;
            }
        }

        if (worst > c->tolerance || total > (int64_t)n * 3 * 2) {
            kprintf("img: jpeg %s is off by up to %d and %d on average, "
                    "FAILED\n", c->what, worst, (int)(total / (n * 3)));
            g_fail++;
        } else {
            g_pass++;
        }
    }

    /* And the refusals. */
    {
        const struct jpeg_case *c = &jpeg_cases[0];
        struct image bad;
        uint32_t k;

        for (k = 0; k < c->len && k < sizeof(g_broken); k++)
            g_broken[k] = c->data[k];

        bad.pixels = g_px;

        g_broken[1] = 0xD9;
        ok("a file that is not a JPEG is refused",
           jpeg_decode(g_broken, c->len, &bad, SCRATCH) != 0);

        g_broken[1] = c->data[1];
        ok("a decode with nowhere to put it is refused",
           jpeg_decode(g_broken, c->len, &bad, 16) != 0);

        ok("a truncated file is refused",
           jpeg_decode(g_broken, 24, &bad, SCRATCH) != 0);
    }
}

void image_selftest(void)
{
    g_pass = 0;
    g_fail = 0;

    test_deflate();
    test_png();
    test_jpeg();

    kprintf("img: %d of %d checks passed\n", g_pass, g_pass + g_fail);
}
