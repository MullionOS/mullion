/*
 * png.c - PNG, which is a container round a zlib stream.
 *
 * The file is a signature and then a series of chunks, each with a
 * length, a four-letter type, its data and a CRC. IHDR says how big the
 * image is and how its pixels are stored; the IDAT chunks, concatenated,
 * are one zlib stream; IEND ends it.
 *
 * THE INTERESTING PART IS THE FILTERS. Before compression each scanline
 * is transformed by one of five predictors - none, the byte to the
 * left, the byte above, the average of those two, or Paeth's choice
 * between three neighbours - and the filter byte at the start of the
 * line says which. That is why PNG compresses photographs at all, and
 * it is why the decoder has to keep the previous line: every line
 * depends on the one before it, so one wrong byte corrupts everything
 * below it rather than one pixel.
 *
 * The output is premultiplied ARGB, which is the convention every
 * surface in this system uses. See image.h.
 */

#include "image.h"
#include "kalloc.h"

static const char *g_error = "no error";

const char *image_error(void) { return g_error; }

static int oops(const char *why)
{
    g_error = why;
    return -1;
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | p[3];
}

static const uint8_t png_magic[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A,
                                      0x1A, 0x0A };

/* ------------------------------------------------------------------ */

/*
 * CRC-32, computed rather than typed for the same reason the AES S-box
 * is: 256 constants that look like noise, where one transcription error
 * is wrong for one input in 256 and passes a careless test.
 */
static uint32_t g_crc_table[256];
static int      g_crc_ready;

static void crc_init(void)
{
    uint32_t i, j, c;

    if (g_crc_ready) return;

    for (i = 0; i < 256; i++) {
        c = i;
        for (j = 0; j < 8; j++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc_table[i] = c;
    }

    g_crc_ready = 1;
}

static uint32_t crc32_of(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    uint32_t i;

    crc_init();
    for (i = 0; i < n; i++) c = g_crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ------------------------------------------------------------------ */

struct png_hdr {
    uint32_t w, h;
    int depth, colour, interlace;
    int channels;
};

static int read_header(const uint8_t *data, uint32_t len, struct png_hdr *hd)
{
    uint32_t at = 8;
    const uint8_t *p;
    int i;

    if (len < 8 + 25) return oops("a file too short to be a PNG");
    for (i = 0; i < 8; i++)
        if (data[i] != png_magic[i]) return oops("not a PNG");

    if (rd32(data + at) != 13) return oops("an IHDR of the wrong size");
    p = data + at + 8;
    if (data[at + 4] != 'I' || data[at + 5] != 'H' ||
        data[at + 6] != 'D' || data[at + 7] != 'R')
        return oops("a PNG that does not start with IHDR");

    hd->w = rd32(p);
    hd->h = rd32(p + 4);
    hd->depth = p[8];
    hd->colour = p[9];
    hd->interlace = p[12];

    if (!hd->w || !hd->h) return oops("an image with no pixels");
    if (hd->w > 16384 || hd->h > 16384) return oops("an implausibly large "
                                                    "image");
    if (p[10] || p[11]) return oops("an unknown compression or filter method");

    /* Adam7 is the same decode over seven smaller passes. Refusing it
       is honest; half-decoding it would not be. */
    if (hd->interlace) return oops("an interlaced PNG, which is not "
                                   "supported");

    switch (hd->colour) {
    case 0: hd->channels = 1; break;            /* grey */
    case 2: hd->channels = 3; break;            /* rgb */
    case 3: hd->channels = 1; break;            /* palette index */
    case 4: hd->channels = 2; break;            /* grey + alpha */
    case 6: hd->channels = 4; break;            /* rgba */
    default: return oops("an unknown colour type");
    }

    if (hd->colour == 3) {
        if (hd->depth != 1 && hd->depth != 2 && hd->depth != 4 &&
            hd->depth != 8)
            return oops("a palette depth that does not exist");
    } else if (hd->colour == 0) {
        if (hd->depth != 1 && hd->depth != 2 && hd->depth != 4 &&
            hd->depth != 8 && hd->depth != 16)
            return oops("a grey depth that does not exist");
    } else {
        if (hd->depth != 8 && hd->depth != 16)
            return oops("a colour depth that does not exist");
    }

    return 0;
}

int png_size(const uint8_t *data, uint32_t len, int *w, int *h)
{
    struct png_hdr hd;

    g_error = "no error";
    if (read_header(data, len, &hd) != 0) return -1;
    *w = (int)hd.w;
    *h = (int)hd.h;
    return 0;
}

/* ------------------------------------------------------------------ */

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;

    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

static int unfilter(uint8_t *rows, uint32_t h, uint32_t stride, int bpp)
{
    uint32_t y;

    for (y = 0; y < h; y++) {
        uint8_t *line = rows + y * (stride + 1);
        int filter = line[0];
        uint8_t *cur = line + 1;
        const uint8_t *prev = y ? (rows + (y - 1) * (stride + 1) + 1) : NULL;
        uint32_t i;

        switch (filter) {
        case 0:
            break;
        case 1:
            for (i = bpp; i < stride; i++)
                cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
            break;
        case 2:
            if (prev)
                for (i = 0; i < stride; i++)
                    cur[i] = (uint8_t)(cur[i] + prev[i]);
            break;
        case 3:
            for (i = 0; i < stride; i++) {
                int a = i >= (uint32_t)bpp ? cur[i - bpp] : 0;
                int b = prev ? prev[i] : 0;

                cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1));
            }
            break;
        case 4:
            for (i = 0; i < stride; i++) {
                int a = i >= (uint32_t)bpp ? cur[i - bpp] : 0;
                int b = prev ? prev[i] : 0;
                int c = (prev && i >= (uint32_t)bpp) ? prev[i - bpp] : 0;

                cur[i] = (uint8_t)(cur[i] + paeth(a, b, c));
            }
            break;
        default:
            return oops("an unknown scanline filter");
        }
    }

    return 0;
}

/* One sample, whatever the bit depth, scaled to eight bits. */
static uint32_t sample(const uint8_t *line, uint32_t index, int depth)
{
    switch (depth) {
    case 16: return line[index * 2];            /* the high byte is enough */
    case 8:  return line[index];
    case 4:  return ((line[index >> 1] >> (index & 1 ? 0 : 4)) & 0x0F) * 17;
    case 2:  return ((line[index >> 2] >> (6 - 2 * (index & 3))) & 0x03) * 85;
    default: return ((line[index >> 3] >> (7 - (index & 7))) & 1) * 255;
    }
}

static uint32_t raw_index(const uint8_t *line, uint32_t index, int depth)
{
    switch (depth) {
    case 8: return line[index];
    case 4: return (line[index >> 1] >> (index & 1 ? 0 : 4)) & 0x0F;
    case 2: return (line[index >> 2] >> (6 - 2 * (index & 3))) & 0x03;
    default: return (line[index >> 3] >> (7 - (index & 7))) & 1;
    }
}

static uint32_t premul(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    if (a == 255) return 0xFF000000u | (r << 16) | (g << 8) | b;
    if (!a) return 0;

    r = (r * a + 127) / 255;
    g = (g * a + 127) / 255;
    b = (b * a + 127) / 255;

    return (a << 24) | (r << 16) | (g << 8) | b;
}

int png_decode(const uint8_t *data, uint32_t len, struct image *out,
               uint32_t capacity)
{
    struct png_hdr hd;
    uint8_t palette[256 * 3];
    uint8_t alpha[256];
    int have_palette = 0, npal = 0, ntrns = 0;
    uint8_t *idat = NULL, *rows = NULL;
    uint32_t idat_len = 0, idat_cap = 0;
    uint32_t stride, rows_len, got = 0;
    uint32_t at;
    int bpp, rc = -1;
    uint32_t x, y;

    g_error = "no error";
    if (read_header(data, len, &hd) != 0) return -1;

    if (capacity < hd.w * hd.h) return oops("no room for the decoded image");

    for (x = 0; x < 256; x++) alpha[x] = 255;

    stride = (hd.w * (uint32_t)hd.channels * (uint32_t)hd.depth + 7) / 8;
    rows_len = (stride + 1) * hd.h;
    bpp = (hd.channels * hd.depth + 7) / 8;
    if (bpp < 1) bpp = 1;

    /*
     * The compressed data is split across however many IDAT chunks the
     * encoder felt like, and the zlib stream runs across the joins - so
     * they have to be concatenated before anything can be decompressed.
     */
    idat_cap = len;
    idat = (uint8_t *)kalloc(idat_cap);
    rows = (uint8_t *)kalloc(rows_len);
    if (!idat || !rows) { oops("not enough memory to decode the image");
                          goto done; }

    at = 8;
    for (;;) {
        uint32_t clen, ctype_at;

        if (at + 12 > len) { oops("a PNG that ends without IEND");
                             goto done; }
        clen = rd32(data + at);
        ctype_at = at + 4;

        if (clen > len || at + 12 + clen > len) {
            oops("a chunk longer than the file");
            goto done;
        }

        if (crc32_of(data + ctype_at, clen + 4) != rd32(data + ctype_at + 4
                                                        + clen)) {
            oops("a chunk that fails its CRC");
            goto done;
        }

        {
            const uint8_t *t = data + ctype_at;
            const uint8_t *body = t + 4;

            if (t[0] == 'P' && t[1] == 'L' && t[2] == 'T' && t[3] == 'E') {
                if (clen > 256 * 3 || clen % 3) {
                    oops("a malformed palette");
                    goto done;
                }
                for (x = 0; x < clen; x++) palette[x] = body[x];
                npal = (int)(clen / 3);
                have_palette = 1;
            } else if (t[0] == 't' && t[1] == 'R' && t[2] == 'N' &&
                       t[3] == 'S') {
                /* For a palette image this is one alpha per entry; for
                   the others it names a single transparent colour,
                   which is not supported and is ignored rather than
                   guessed at. */
                if (hd.colour == 3) {
                    if (clen > 256) { oops("a malformed transparency chunk");
                                      goto done; }
                    for (x = 0; x < clen; x++) alpha[x] = body[x];
                    ntrns = (int)clen;
                }
            } else if (t[0] == 'I' && t[1] == 'D' && t[2] == 'A' &&
                       t[3] == 'T') {
                if (idat_len + clen > idat_cap) {
                    oops("more compressed data than the file holds");
                    goto done;
                }
                for (x = 0; x < clen; x++) idat[idat_len + x] = body[x];
                idat_len += clen;
            } else if (t[0] == 'I' && t[1] == 'E' && t[2] == 'N' &&
                       t[3] == 'D') {
                break;
            }
        }

        at += 12 + clen;
    }

    if (!idat_len) { oops("a PNG with no image data"); goto done; }
    if (hd.colour == 3 && !have_palette) {
        oops("a palette image with no palette");
        goto done;
    }

    if (inflate_zlib(idat, idat_len, rows, rows_len, &got) != 0) {
        oops(inflate_error());
        goto done;
    }

    if (got != rows_len) { oops("the image data is the wrong length");
                           goto done; }

    if (unfilter(rows, hd.h, stride, bpp) != 0) goto done;

    out->w = (int)hd.w;
    out->h = (int)hd.h;

    for (y = 0; y < hd.h; y++) {
        const uint8_t *line = rows + y * (stride + 1) + 1;
        uint32_t *dst = out->pixels + y * hd.w;

        for (x = 0; x < hd.w; x++) {
            uint32_t r, g, b, a = 255;

            switch (hd.colour) {
            case 0:
                r = g = b = sample(line, x, hd.depth);
                break;
            case 2:
                r = sample(line, x * 3, hd.depth);
                g = sample(line, x * 3 + 1, hd.depth);
                b = sample(line, x * 3 + 2, hd.depth);
                break;
            case 3: {
                uint32_t idx = raw_index(line, x, hd.depth);

                if ((int)idx >= npal) { oops("a palette index past the "
                                             "palette"); goto done; }
                r = palette[idx * 3];
                g = palette[idx * 3 + 1];
                b = palette[idx * 3 + 2];
                a = ((int)idx < ntrns) ? alpha[idx] : 255;
                break;
            }
            case 4:
                r = g = b = sample(line, x * 2, hd.depth);
                a = sample(line, x * 2 + 1, hd.depth);
                break;
            default:
                r = sample(line, x * 4, hd.depth);
                g = sample(line, x * 4 + 1, hd.depth);
                b = sample(line, x * 4 + 2, hd.depth);
                a = sample(line, x * 4 + 3, hd.depth);
                break;
            }

            dst[x] = premul(r, g, b, a);
        }
    }

    rc = 0;

done:
    if (idat) kfree(idat);
    if (rows) kfree(rows);
    return rc;
}
