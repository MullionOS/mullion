/*
 * riff.c - what is actually inside the files MCI plays, milestone 16.29.
 *
 * A RIFF file is a chunk with chunks in it. Four bytes of id, four of
 * length, that many bytes of payload, and then the next one - which is
 * the whole format, and the two things that catch a reader are both
 * about where the NEXT chunk starts rather than about what is in this
 * one.
 *
 * **WHAT THE DISTRIBUTION ACTUALLY SHIPS**, measured before any of this
 * was written, on the terms 16.14 set for the DIB reader:
 *
 *     CHIMES.WAV   15920   PCM 1ch 22050 Hz 8 bit  fmt 16  data even
 *     DING.WAV     11598   PCM 1ch 22050 Hz 8 bit  fmt 16  data even
 *     RINGIN.WAV   10026   PCM 1ch 11025 Hz 8 bit  fmt 16  data ODD
 *     RINGOUT.WAV   5212   PCM 1ch 11025 Hz 8 bit  fmt 16  data ODD
 *
 * Every one is eight-bit mono, which is exactly the path `wave.c`'s
 * conversion was built for in 16.28 - and two of the four have an
 * odd-length `data` chunk, so the padding rule below is in the
 * artefacts rather than only in the specification.
 */

#include "riff.h"
#include "serial.h"

/* Four bytes read as a tag, in the order they appear in the file. A
   RIFF id is characters rather than a number, so this is a comparison
   helper rather than an endianness question. */
static int tag_is(const uint8_t *p, const char *s)
{
    return p[0] == (uint8_t)s[0] && p[1] == (uint8_t)s[1]
        && p[2] == (uint8_t)s[2] && p[3] == (uint8_t)s[3];
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int riff_wave_parse(const uint8_t *buf, uint32_t len, struct riff_wave *w)
{
    uint32_t riff_len, end, pos;
    int have_fmt = 0, have_data = 0;

    if (!buf || !w || len < 12) return RIFF_ERR_NOT_RIFF;
    if (!tag_is(buf, "RIFF"))   return RIFF_ERR_NOT_RIFF;
    if (!tag_is(buf + 8, "WAVE")) return RIFF_ERR_NOT_WAVE;

    /*
     * **THE RIFF LENGTH IS A CLAIM, NOT A MEASUREMENT**, so the walk is
     * bounded by whichever of the two is smaller. A file truncated in
     * transit has a header that still says how long it meant to be, and
     * following that is reading past the end of the buffer.
     */
    riff_len = le32(buf + 4);
    end = (riff_len <= len - 8) ? riff_len + 8 : len;

    pos = 12;
    while (pos + 8 <= end) {
        const uint8_t *id = buf + pos;
        uint32_t size = le32(buf + pos + 4);
        uint32_t body = pos + 8;

        /* A size that runs off the end is a corrupt file rather than a
           short last chunk: refuse it rather than clamping, because a
           clamp turns damaged audio into audio. */
        if (size > end - body) return RIFF_ERR_TRUNCATED;

        if (tag_is(id, "fmt ")) {
            /*
             * **SIXTEEN IS THE MINIMUM AND NOT THE SIZE.** PCM writes
             * sixteen, WAVEFORMATEX writes eighteen and the extensible
             * form writes forty - all of them start with the same
             * sixteen bytes, so a reader that insists on the length it
             * measured refuses files it could play. All four of the
             * distribution's are sixteen; that is what the files HAVE,
             * not what the format allows.
             */
            if (size < 16) return RIFF_ERR_FORMAT;

            w->format    = le16(buf + body);
            w->channels  = le16(buf + body + 2);
            w->rate      = le32(buf + body + 4);
            w->avg_bytes = le32(buf + body + 8);
            w->align     = le16(buf + body + 12);
            w->bits      = le16(buf + body + 14);
            w->spb = 0;
            w->ncoef = 0;
            /*
             * Microsoft ADPCM carries more after the sixteen: cbSize,
             * the samples a block decodes to, and the predictor
             * coefficients - seven pairs in every file ever written, and
             * read from the file rather than assumed.
             */
            if (w->format == RIFF_MS_ADPCM && size >= 22) {
                uint16_t n = le16(buf + body + 20), k;

                w->spb = le16(buf + body + 18);
                if (n > RIFF_ADPCM_COEFS || 22u + 4u * n > size)
                    return RIFF_ERR_FORMAT;
                w->ncoef = n;
                for (k = 0; k < n; k++) {
                    w->coef[k][0] = (int16_t)le16(buf + body + 22 + 4 * k);
                    w->coef[k][1] = (int16_t)le16(buf + body + 24 + 4 * k);
                }
            }
            have_fmt = 1;
        } else if (tag_is(id, "data")) {
            w->data_off = body;
            w->data_len = size;
            have_data = 1;
        }

        /*
         * **AND THE NEXT CHUNK STARTS ON AN EVEN BYTE.** An odd-length
         * chunk is followed by a pad byte that its own size does not
         * count - two of the four WAVs the distribution ships are like
         * this. A reader that skips `size` alone finds the next chunk
         * one byte out, which for a file with anything after `data` is
         * a chunk header made of the last sample and the first byte of
         * a name: a plausible id, an enormous length, and a refusal
         * that names the wrong thing.
         */
        pos = body + size + (size & 1);
    }

    if (!have_fmt)  return RIFF_ERR_NO_FMT;
    if (!have_data) return RIFF_ERR_NO_DATA;

    /*
     * What the DEVICE can play, rather than what the format can hold.
     * `wave.c` takes eight-bit unsigned and sixteen-bit signed PCM at
     * one or two channels; everything else in the world of WAVE is a
     * codec, and a codec nobody could check is 16.14's refusal.
     */
    if (w->format == RIFF_MS_ADPCM) {
        /*
         * A block is a header of seven bytes a channel and then four
         * bits a sample, so nBlockAlign and the samples a block holds
         * say the same thing twice - and when they disagree the file is
         * not one this decodes.
         */
        if ((w->channels != 1 && w->channels != 2) || w->bits != 4 ||
            w->ncoef < 7 || w->align < 7u * w->channels ||
            w->spb != (uint16_t)((w->align - 7u * w->channels) * 2u
                                 / w->channels + 2u) ||
            w->rate < 1000 || w->rate > 96000)
            return RIFF_ERR_FORMAT;
        return RIFF_OK;
    }
    if (w->format != RIFF_PCM) return RIFF_ERR_FORMAT;
    if (w->channels != 1 && w->channels != 2) return RIFF_ERR_FORMAT;
    if (w->bits != 8 && w->bits != 16) return RIFF_ERR_FORMAT;
    if (w->rate < 1000 || w->rate > 96000) return RIFF_ERR_FORMAT;

    /*
     * **nBlockAlign IS WRITTEN IN THE FILE AND IS DERIVABLE**, and when
     * they disagree the derivation wins: the alignment is what the
     * sample layout actually is, and a file whose header says otherwise
     * would have every frame after the first read from the wrong place.
     * Said out loud rather than silently corrected.
     */
    {
        uint16_t want = (uint16_t)(w->channels * (w->bits / 8));

        if (w->align != want) {
            kprintf("riff: nBlockAlign is %u and the samples are %u, "
                    "using %u\n", (unsigned)w->align, (unsigned)want,
                    (unsigned)want);
            w->align = want;
        }
    }

    return RIFF_OK;
}

/* ------------------------------------------------------------------ */
/* Microsoft ADPCM                                                    */
/*                                                                    */
/* Every block stands alone: per channel a predictor index, a step    */
/* (iDelta) and the last two samples, which ARE the first two out -   */
/* the older first - and then a nibble a sample, high nibble first,   */
/* channels interleaved. Each nibble is a signed correction to a      */
/* prediction from the two samples before it, scaled by the step,     */
/* and the step adapts by a table after each one. The Multimedia      */
/* Catalog on the Office 4.3 disc greets with one, and Windows for    */
/* Workgroups 3.11 played it through MSADPCM.ACM; this kernel plays   */
/* it by decoding the file to PCM when it is opened.                  */
/* ------------------------------------------------------------------ */

static const int16_t g_adapt[16] = {
    230, 230, 230, 230, 307, 409, 512, 614,
    768, 614, 512, 409, 307, 230, 230, 230
};

uint32_t riff_adpcm_samples(const struct riff_wave *w)
{
    uint32_t blocks, rest, n;

    if (w->format != RIFF_MS_ADPCM || !w->align) return 0;
    blocks = w->data_len / w->align;
    rest = w->data_len % w->align;
    n = blocks * w->spb;
    if (rest > 7u * w->channels)                  /* a short last block */
        n += (rest - 7u * w->channels) * 2u / w->channels + 2u;
    return n * w->channels;
}

static int16_t clamp16(int32_t v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

uint32_t riff_adpcm_decode(const uint8_t *file, const struct riff_wave *w,
                           int16_t *out, uint32_t max)
{
    const uint8_t *p = file + w->data_off, *end = p + w->data_len;
    int ch = w->channels;
    uint32_t got = 0;

    if (w->format != RIFF_MS_ADPCM) return 0;
    while (p + 7 * ch <= end) {
        const uint8_t *b = p, *bend = p + w->align;
        int32_t c1[2], c2[2], delta[2], s1[2], s2[2];
        int c, k, nibbles;

        if (bend > end) bend = end;
        for (c = 0; c < ch; c++) {
            unsigned pi = b[c];

            if (pi >= w->ncoef) pi = 0;
            c1[c] = w->coef[pi][0];
            c2[c] = w->coef[pi][1];
            delta[c] = (int16_t)le16(b + ch + 2 * c);
            s1[c] = (int16_t)le16(b + 3 * ch + 2 * c);
            s2[c] = (int16_t)le16(b + 5 * ch + 2 * c);
        }
        for (c = 0; c < ch && got < max; c++) out[got++] = (int16_t)s2[c];
        for (c = 0; c < ch && got < max; c++) out[got++] = (int16_t)s1[c];

        b += 7 * ch;
        nibbles = (int)(bend - b) * 2;
        for (k = 0; k < nibbles && got < max; k++) {
            unsigned n = (k & 1) ? (b[k >> 1] & 0x0F) : (b[k >> 1] >> 4);
            int32_t sn = n >= 8 ? (int32_t)n - 16 : (int32_t)n;
            int32_t pred;

            c = ch == 2 ? (k & 1) : 0;
            pred = (s1[c] * c1[c] + s2[c] * c2[c]) / 256 + sn * delta[c];
            s2[c] = s1[c];
            s1[c] = clamp16(pred);
            out[got++] = (int16_t)s1[c];
            delta[c] = (g_adapt[n] * delta[c]) / 256;
            if (delta[c] < 16) delta[c] = 16;
        }
        p += w->align;
    }
    return got;
}

const char *riff_error(int err)
{
    switch (err) {
    case RIFF_OK:            return "ok";
    case RIFF_ERR_NOT_RIFF:  return "not a RIFF file";
    case RIFF_ERR_NOT_WAVE:  return "a RIFF file but not a WAVE";
    case RIFF_ERR_NO_FMT:    return "no fmt chunk";
    case RIFF_ERR_NO_DATA:   return "no data chunk";
    case RIFF_ERR_FORMAT:    return "a format this device cannot play";
    case RIFF_ERR_TRUNCATED: return "a chunk runs off the end";
    }
    return "unknown";
}

/* ------------------------------------------------------------------ */
/* The check                                                          */
/*                                                                    */
/* Built here rather than read off a disk, and deliberately: what is   */
/* being checked is the WALK, and a file this project happens to have  */
/* is one shape of it. Every image below is assembled byte by byte so  */
/* that the answer is arithmetic - which is the same reason 16.14's    */
/* DIB check emits its own bytes rather than asking a resource         */
/* compiler for them.                                                  */
/* ------------------------------------------------------------------ */

#define RB_MAX 256

struct builder {
    uint8_t  b[RB_MAX];
    uint32_t n;
};

static void put(struct builder *r, const void *p, uint32_t n)
{
    const uint8_t *s = (const uint8_t *)p;
    uint32_t i;

    for (i = 0; i < n && r->n < RB_MAX; i++) r->b[r->n++] = s[i];
}

static void put32(struct builder *r, uint32_t v)
{
    uint8_t t[4];

    t[0] = (uint8_t)v;         t[1] = (uint8_t)(v >> 8);
    t[2] = (uint8_t)(v >> 16); t[3] = (uint8_t)(v >> 24);
    put(r, t, 4);
}

static void put16(struct builder *r, uint16_t v)
{
    uint8_t t[2];

    t[0] = (uint8_t)v; t[1] = (uint8_t)(v >> 8);
    put(r, t, 2);
}

/* The `fmt ` chunk the distribution's files carry: PCM, one channel,
   11025 Hz, eight bits - which is one byte a frame. */
static void put_fmt(struct builder *r, uint32_t extra)
{
    uint32_t i;

    put(r, "fmt ", 4);
    put32(r, 16 + extra);
    put16(r, 1);                /* WAVE_FORMAT_PCM  */
    put16(r, 1);                /* mono             */
    put32(r, 11025);
    put32(r, 11025);            /* one byte a frame */
    put16(r, 1);                /* nBlockAlign      */
    put16(r, 8);
    for (i = 0; i < extra; i++) put(r, "\0", 1);
}

static void finish(struct builder *r)
{
    uint32_t v = r->n - 8;

    r->b[4] = (uint8_t)v;         r->b[5] = (uint8_t)(v >> 8);
    r->b[6] = (uint8_t)(v >> 16); r->b[7] = (uint8_t)(v >> 24);
}

static void begin(struct builder *r)
{
    r->n = 0;
    put(r, "RIFF", 4);
    put32(r, 0);
    put(r, "WAVE", 4);
}

void riff_wave_header(uint8_t h[44], uint32_t rate, uint16_t channels,
                      uint32_t data_bytes)
{
    static const char tag[] = "RIFF....WAVEfmt ";
    uint32_t i, align = 2u * channels;

    for (i = 0; i < 16; i++) h[i] = (uint8_t)tag[i];
#define LE32(o, v) (h[o] = (uint8_t)(v), h[o+1] = (uint8_t)((v) >> 8), \
                    h[o+2] = (uint8_t)((v) >> 16), h[o+3] = (uint8_t)((v) >> 24))
    LE32(4, 36 + data_bytes);
    LE32(16, 16);
    h[20] = 1; h[21] = 0;                           /* PCM */
    h[22] = (uint8_t)channels; h[23] = 0;
    LE32(24, rate);
    LE32(28, rate * align);
    h[32] = (uint8_t)align; h[33] = 0; h[34] = 16; h[35] = 0;
    h[36] = 'd'; h[37] = 'a'; h[38] = 't'; h[39] = 'a';
    LE32(40, data_bytes);
#undef LE32
}

void riff_selftest(void)
{
    struct builder r;
    struct riff_wave w;
    int score = 0;

    /* 1. The ordinary file: RIFF, WAVE, fmt, data. */
    begin(&r);
    put_fmt(&r, 0);
    put(&r, "data", 4);
    put32(&r, 4);
    put(&r, "\x01\x02\x03\x04", 4);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_OK
        && w.channels == 1 && w.rate == 11025 && w.bits == 8
        && w.align == 1 && w.data_len == 4 && w.data_off == 44)
        score += 1;

    /*
     * 2. **THE PAD BYTE**, which is the one that matters and is in two
     *    of the four files the distribution ships. An odd-length chunk
     *    BEFORE `data` has a pad byte its own size does not count, so a
     *    reader that skips the size alone finds `data` one byte out.
     *    Here the chunk in the way is a `fact` - an ordinary RIFF
     *    comment chunk - of five bytes.
     */
    begin(&r);
    put(&r, "fact", 4);
    put32(&r, 5);
    put(&r, "hello", 5);
    put(&r, "\0", 1);           /* the pad */
    put_fmt(&r, 0);
    put(&r, "data", 4);
    put32(&r, 3);
    put(&r, "\xAA\xBB\xCC", 3);
    put(&r, "\0", 1);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_OK
        && w.data_len == 3 && r.b[w.data_off] == 0xAA
        && r.b[w.data_off + 2] == 0xCC)
        score += 2;

    /*
     * 3. **A `fmt ` CHUNK LONGER THAN SIXTEEN IS STILL A `fmt `
     *    CHUNK.** WAVEFORMATEX writes eighteen; a reader that insists
     *    on the length it measured in one distribution refuses files it
     *    could play.
     */
    begin(&r);
    put_fmt(&r, 2);
    put(&r, "data", 4);
    put32(&r, 2);
    put(&r, "\x10\x20", 2);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_OK && w.data_len == 2)
        score += 4;

    /* 4. And `data` BEFORE `fmt `, which the format allows and nothing
          in the distribution does - so it is exactly the case a reader
          written against those four files would get wrong. */
    begin(&r);
    put(&r, "data", 4);
    put32(&r, 6);
    put(&r, "\x01\x02\x03\x04\x05\x06", 6);
    put_fmt(&r, 0);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_OK
        && w.data_len == 6 && w.rate == 11025)
        score += 8;

    /* 5. Not a RIFF file at all, and a RIFF file of another form. */
    begin(&r);
    r.b[0] = 'R'; r.b[1] = 'I'; r.b[2] = 'F'; r.b[3] = 'X';
    put_fmt(&r, 0);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_ERR_NOT_RIFF) {
        r.b[3] = 'F';
        r.b[8] = 'A'; r.b[9] = 'V'; r.b[10] = 'I'; r.b[11] = ' ';
        if (riff_wave_parse(r.b, r.n, &w) == RIFF_ERR_NOT_WAVE)
            score += 16;
    }

    /* 6. A WAVE with one of the two chunks missing is refused by name,
          because "no samples" and "no format" send somebody to look in
          different places. */
    begin(&r);
    put_fmt(&r, 0);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_ERR_NO_DATA) {
        begin(&r);
        put(&r, "data", 4);
        put32(&r, 2);
        put(&r, "\x00\x00", 2);
        finish(&r);
        if (riff_wave_parse(r.b, r.n, &w) == RIFF_ERR_NO_FMT)
            score += 32;
    }

    /*
     * 7. **A CHUNK LENGTH THAT RUNS OFF THE END IS REFUSED RATHER THAN
     *    CLAMPED**, which is the 12.14 rule for a decoder reading a
     *    file somebody else chose: clamping turns a damaged file into
     *    audio, and following it reads past the buffer.
     */
    begin(&r);
    put_fmt(&r, 0);
    put(&r, "data", 4);
    put32(&r, 0x10000);         /* 64K of samples in a 44-byte file */
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_ERR_TRUNCATED) score += 64;

    /*
     * 8. And a format the device cannot play is refused where it is
     *    understood, rather than handed on: twenty-four bits is a legal
     *    WAVE and is not a thing `wave.c` converts.
     */
    begin(&r);
    put_fmt(&r, 0);
    r.b[12 + 8 + 14] = 24;      /* wBitsPerSample */
    put(&r, "data", 4);
    put32(&r, 3);
    put(&r, "\x00\x00\x00", 3);
    put(&r, "\0", 1);
    finish(&r);
    if (riff_wave_parse(r.b, r.n, &w) == RIFF_ERR_FORMAT) score += 128;

    /* 9. The header a capture is written with reads back as what it
          says, through the same parser MCI plays files with. */
    riff_wave_header(r.b, 48000, 1, 4);
    r.b[44] = 1; r.b[45] = 2; r.b[46] = 3; r.b[47] = 4;
    if (riff_wave_parse(r.b, 48, &w) == RIFF_OK && w.rate == 48000
        && w.bits == 16 && w.channels == 1 && w.align == 2
        && w.avg_bytes == 96000 && w.data_off == 44 && w.data_len == 4)
        score += 256;

    /*
     * 10. Microsoft ADPCM decodes to numbers worked out on paper. One
     *     block, mono, predictor 1 - which is 2*s1 - s2, so both
     *     coefficients are used and every division is exact - step 16,
     *     seeds 100 and 50, and the nibbles 1 2 7 F 8 8 0 0: small and
     *     large corrections both ways, and a step that grows by the
     *     adaptation table and is never let below sixteen. Taken in the
     *     wrong order the first two alone give 132 and 264.
     */
    {
        static const int16_t coef[7][2] = {
            { 256, 0 }, { 512, -256 }, { 0, 0 }, { 192, 64 },
            { 240, 0 }, { 460, -208 }, { 392, -232 }
        };
        static const int16_t want[10] = {
            50, 100, 166, 264, 474, 646, 546, -370, -1286, -2202
        };
        int16_t got[12];
        uint32_t k, n;
        int same = 1;

        begin(&r);
        put(&r, "fmt ", 4);
        put32(&r, 50);
        put16(&r, 2);               /* WAVE_FORMAT_ADPCM    */
        put16(&r, 1);
        put32(&r, 22050);
        put32(&r, 22050 * 11 / 10);
        put16(&r, 11);              /* nBlockAlign          */
        put16(&r, 4);
        put16(&r, 32);              /* cbSize               */
        put16(&r, 10);              /* wSamplesPerBlock     */
        put16(&r, 7);
        for (k = 0; k < 7; k++) {
            put16(&r, (uint16_t)coef[k][0]);
            put16(&r, (uint16_t)coef[k][1]);
        }
        put(&r, "data", 4);
        put32(&r, 11);
        put(&r, "\x01\x10\x00\x64\x00\x32\x00\x12\x7F\x88\x00", 11);
        put(&r, "\0", 1);
        finish(&r);
        if (riff_wave_parse(r.b, r.n, &w) == RIFF_OK &&
            w.format == RIFF_MS_ADPCM && riff_adpcm_samples(&w) == 10) {
            n = riff_adpcm_decode(r.b, &w, got, 12);
            for (k = 0; k < 10; k++)
                if (got[k] != want[k]) same = 0;
            if (n == 10 && same) score += 512;
        }
    }

    kprintf("riff: %s, %d of 1023\n",
            score == 1023 ? "OK" : "WRONG", score);
}
