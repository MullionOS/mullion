/*
 * inflate.c - DEFLATE, RFC 1951, and the zlib wrapper from RFC 1950.
 *
 * The format in one paragraph, because the specification takes thirty
 * pages to say it. A stream is a series of blocks. Each block is either
 * stored uncompressed, or compressed with one of two Huffman code sets:
 * a fixed one both ends already know, or one the block describes for
 * itself. In a compressed block, a symbol under 256 is a literal byte
 * and a symbol over 256 is "go back this far and copy that many bytes"
 * - which is the whole of the compression, and the reason the output
 * buffer is also the dictionary.
 *
 * THE BACK-REFERENCE MAY OVERLAP ITS OWN OUTPUT. A match of length 100
 * at distance 1 is a legal and common way to write a hundred identical
 * bytes, so the copy has to be byte at a time forwards rather than a
 * block move. Getting that wrong produces output that is right until
 * the first run of anything.
 *
 * Huffman decoding here is the counts-and-symbols method: walk the code
 * bit by bit, and at each length ask whether the code so far falls in
 * the range of codes of that length. It is slower than a lookup table
 * and it is about fifteen lines, which at this stage is the better
 * trade - a table can come when something is waiting on it.
 */

#include "image.h"

static const char *g_error = "no error";

const char *inflate_error(void) { return g_error; }

static int oops(const char *why)
{
    g_error = why;
    return -1;
}

struct bits {
    const uint8_t *in;
    uint32_t len;
    uint32_t at;
    uint32_t hold;
    int      count;
    int      overrun;
};

static int getbit(struct bits *b)
{
    int v;

    if (!b->count) {
        if (b->at >= b->len) { b->overrun = 1; return 0; }
        b->hold = b->in[b->at++];
        b->count = 8;
    }

    v = (int)(b->hold & 1);
    b->hold >>= 1;
    b->count--;
    return v;
}

static int getbits(struct bits *b, int n)
{
    int v = 0, i;

    for (i = 0; i < n; i++) v |= getbit(b) << i;
    return v;
}

/* ------------------------------------------------------------------ */

#define MAX_SYMBOLS 288

struct huff {
    uint16_t count[16];                 /* how many codes of each length */
    uint16_t symbol[MAX_SYMBOLS];       /* symbols, ordered by code */
};

/*
 * A canonical Huffman code is entirely determined by the LENGTH of each
 * symbol's code - the codes themselves are assigned in order, shortest
 * first and within a length by symbol number. So a table is a count per
 * length and the symbols sorted the same way.
 */
static int huff_build(struct huff *h, const uint8_t *lengths, int n)
{
    uint16_t offs[16];
    int i, left;

    for (i = 0; i < 16; i++) h->count[i] = 0;
    for (i = 0; i < n; i++) h->count[lengths[i]]++;

    if (h->count[0] == n) return 0;             /* no codes at all */

    /* An over-subscribed set of lengths describes a code that cannot
       exist, and an incomplete one leaves bit patterns undefined.
       Neither is legal except for the single-symbol distance tree. */
    left = 1;
    for (i = 1; i < 16; i++) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0) return oops("a Huffman code with too many symbols");
    }

    offs[1] = 0;
    for (i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);

    for (i = 0; i < n; i++)
        if (lengths[i]) h->symbol[offs[lengths[i]]++] = (uint16_t)i;

    return 0;
}

static int huff_decode(struct bits *b, const struct huff *h)
{
    int code = 0, first = 0, index = 0, len;

    for (len = 1; len < 16; len++) {
        code |= getbit(b);
        {
            int count = h->count[len];

            if (code - first < count) return h->symbol[index + code - first];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
    }

    return -1;
}

/* ------------------------------------------------------------------ */

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43,
    51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3,
    3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
    513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
    8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

struct out {
    uint8_t *buf;
    uint32_t cap;
    uint32_t at;
};

static int emit(struct out *o, uint8_t v)
{
    if (o->at >= o->cap) return oops("more output than there is room for");
    o->buf[o->at++] = v;
    return 0;
}

static int block_codes(struct bits *b, struct out *o,
                       const struct huff *lit, const struct huff *dist)
{
    for (;;) {
        int sym = huff_decode(b, lit);

        if (b->overrun) return oops("the stream ended mid-symbol");
        if (sym < 0) return oops("an invalid Huffman code");

        if (sym < 256) {
            if (emit(o, (uint8_t)sym) != 0) return -1;
            continue;
        }

        if (sym == 256) return 0;                   /* end of block */

        sym -= 257;
        if (sym >= 29) return oops("an invalid length symbol");

        {
            int length = len_base[sym] + getbits(b, len_extra[sym]);
            int dsym = huff_decode(b, dist);
            int distance;
            int i;

            if (dsym < 0 || dsym >= 30) return oops("an invalid distance");
            distance = dist_base[dsym] + getbits(b, dist_extra[dsym]);

            if ((uint32_t)distance > o->at)
                return oops("a back-reference before the start of the data");

            /*
             * Byte at a time, forwards, ON PURPOSE. Distance 1 with a
             * length of 100 is how a run of a hundred identical bytes
             * is written, and it depends on each byte being copied
             * after the one before it was written.
             */
            for (i = 0; i < length; i++)
                if (emit(o, o->buf[o->at - distance]) != 0) return -1;
        }
    }
}

static int fixed_trees(struct huff *lit, struct huff *dist)
{
    uint8_t lengths[MAX_SYMBOLS];
    int i;

    /* The code everybody already knows, from RFC 1951 section 3.2.6. */
    for (i = 0; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
    if (huff_build(lit, lengths, 288) != 0) return -1;

    for (i = 0; i < 30; i++) lengths[i] = 5;
    return huff_build(dist, lengths, 30);
}

/*
 * A dynamic block describes its own two code tables - and describes
 * them with a third Huffman code, whose lengths are given literally in
 * a fixed but permuted order. The permutation puts the lengths most
 * likely to be zero last, so that HCLEN can stop early.
 */
static const uint8_t clen_order[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static int dynamic_trees(struct bits *b, struct huff *lit, struct huff *dist)
{
    uint8_t lengths[MAX_SYMBOLS + 32];
    struct huff clen;
    int hlit, hdist, hclen, i, n;

    hlit  = getbits(b, 5) + 257;
    hdist = getbits(b, 5) + 1;
    hclen = getbits(b, 4) + 4;

    if (hlit > 286 || hdist > 30) return oops("too many codes declared");

    for (i = 0; i < 19; i++) lengths[i] = 0;
    for (i = 0; i < hclen; i++)
        lengths[clen_order[i]] = (uint8_t)getbits(b, 3);

    if (huff_build(&clen, lengths, 19) != 0) return -1;

    n = 0;
    while (n < hlit + hdist) {
        int sym = huff_decode(b, &clen);
        int repeat, value;

        if (b->overrun) return oops("the stream ended inside a code table");
        if (sym < 0) return oops("an invalid code-length symbol");

        if (sym < 16) { lengths[n++] = (uint8_t)sym; continue; }

        if (sym == 16) {
            if (!n) return oops("a repeat with nothing to repeat");
            value = lengths[n - 1];
            repeat = 3 + getbits(b, 2);
        } else if (sym == 17) {
            value = 0;
            repeat = 3 + getbits(b, 3);
        } else {
            value = 0;
            repeat = 11 + getbits(b, 7);
        }

        if (n + repeat > hlit + hdist)
            return oops("a code table longer than it declared");

        while (repeat--) lengths[n++] = (uint8_t)value;
    }

    if (huff_build(lit, lengths, hlit) != 0) return -1;
    return huff_build(dist, lengths + hlit, hdist);
}

int inflate_raw(const uint8_t *in, uint32_t inlen,
                uint8_t *out, uint32_t outcap, uint32_t *outlen)
{
    static struct huff lit, dist;
    struct bits b;
    struct out o;
    int final;

    g_error = "no error";

    b.in = in; b.len = inlen; b.at = 0;
    b.hold = 0; b.count = 0; b.overrun = 0;

    o.buf = out; o.cap = outcap; o.at = 0;

    do {
        int type;

        final = getbit(&b);
        type = getbits(&b, 2);

        if (b.overrun) return oops("the stream ended at a block header");

        if (type == 0) {
            uint32_t len, nlen;

            b.count = 0;                        /* stored data is aligned */
            if (b.at + 4 > b.len) return oops("a truncated stored block");
            len  = (uint32_t)in[b.at] | ((uint32_t)in[b.at + 1] << 8);
            nlen = (uint32_t)in[b.at + 2] | ((uint32_t)in[b.at + 3] << 8);
            b.at += 4;

            /* The length is stored twice, the second time inverted.
               A mismatch means the stream is not what it claims. */
            if ((len ^ 0xFFFF) != nlen) return oops("a stored block whose "
                                                    "length does not agree "
                                                    "with its complement");
            if (b.at + len > b.len) return oops("a stored block past the end");
            if (o.at + len > o.cap) return oops("more output than there is "
                                                "room for");

            while (len--) o.buf[o.at++] = in[b.at++];
            continue;
        }

        if (type == 3) return oops("a reserved block type");

        if (type == 1) {
            if (fixed_trees(&lit, &dist) != 0) return -1;
        } else {
            if (dynamic_trees(&b, &lit, &dist) != 0) return -1;
        }

        if (block_codes(&b, &o, &lit, &dist) != 0) return -1;
    } while (!final);

    *outlen = o.at;
    return 0;
}

/*
 * Adler-32: two running sums, one of the bytes and one of that sum.
 * Weaker than a CRC and much cheaper, and what zlib puts at the end of
 * every stream - the one check that says the output is what went in
 * rather than merely something the decoder was willing to produce.
 */
static uint32_t adler32(const uint8_t *p, uint32_t n)
{
    uint32_t a = 1, b = 0;
    uint32_t i;

    for (i = 0; i < n; i++) {
        a += p[i];
        if (a >= 65521) a -= 65521;
        b += a;
        if (b >= 65521) b -= 65521;
    }

    return (b << 16) | a;
}

int inflate_zlib(const uint8_t *in, uint32_t inlen,
                 uint8_t *out, uint32_t outcap, uint32_t *outlen)
{
    uint32_t want;

    g_error = "no error";

    if (inlen < 6) return oops("a zlib stream too short to be one");

    /* CMF and FLG: deflate with a window up to 32K, no preset
       dictionary, and the pair read as a big-endian number is a
       multiple of 31. */
    if ((in[0] & 0x0F) != 8) return oops("a compression method that is not "
                                         "deflate");
    if ((in[0] >> 4) > 7) return oops("a window larger than zlib allows");
    if (in[1] & 0x20) return oops("a preset dictionary, which is not "
                                  "supported");
    if ((((uint32_t)in[0] << 8) | in[1]) % 31)
        return oops("a zlib header that fails its own check");

    if (inflate_raw(in + 2, inlen - 2 - 4, out, outcap, outlen) != 0)
        return -1;

    want = ((uint32_t)in[inlen - 4] << 24) | ((uint32_t)in[inlen - 3] << 16)
         | ((uint32_t)in[inlen - 2] << 8) | in[inlen - 1];

    if (adler32(out, *outlen) != want)
        return oops("the data does not match its checksum");

    return 0;
}
