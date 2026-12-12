/*
 * avi.c - an AVI file's header and the chunks in its `movi` list,
 * milestone 32. See avi.h.
 *
 * What the reader has to honour, from the files that matter:
 *
 *   - the stream a chunk belongs to is the two digits in front of its
 *     kind - "00dc", "01wb" - and which stream is video is the header's
 *     business, not a rule that video comes first;
 *   - `movi` may hold its chunks directly or inside `rec ` lists, and a
 *     reader has to step into a list rather than over it;
 *   - a chunk of nought bytes is a frame that repeats the last one,
 *     which is how a file holds a still without storing it twice;
 *   - and every chunk is padded to an even length, which its size does
 *     not count - riff.c's rule, met again one format along.
 *
 * Office 4.3's SAMPLE.AVI is the measured case: 105 Cinepak frames at
 * 320 by 240 and fifteen a second, with eight-bit sound at 22050 Hz,
 * every frame and its sound in a `rec ` list.
 */

#include "avi.h"

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static int is(const uint8_t *p, const char *t)
{
    return p[0] == (uint8_t)t[0] && p[1] == (uint8_t)t[1] &&
           p[2] == (uint8_t)t[2] && p[3] == (uint8_t)t[3];
}

/* The stream number in a chunk's name, or -1 if it is not two digits. */
static int stream_of(const uint8_t *id)
{
    if (id[0] < '0' || id[0] > '9' || id[1] < '0' || id[1] > '9')
        return -1;
    return (id[0] - '0') * 10 + (id[1] - '0');
}

/* One `strl`: a stream header and its format. */
static void read_strl(const uint8_t *buf, uint32_t pos, uint32_t end,
                      int n, struct avi *a)
{
    uint32_t type = 0, scale = 0, rate = 0;

    while (pos + 8 <= end) {
        const uint8_t *id = buf + pos;
        uint32_t size = le32(buf + pos + 4), body = pos + 8;

        if (size > end - body) return;
        if (is(id, "strh") && size >= 28) {
            type  = le32(buf + body);
            scale = le32(buf + body + 20);
            rate  = le32(buf + body + 24);
        } else if (is(id, "strf")) {
            if (type == AVI_FOURCC('v', 'i', 'd', 's') && a->vstream < 0
                && size >= 40) {
                uint32_t hdr = le32(buf + body);

                int32_t hh     = (int32_t)le32(buf + body + 8);

                /*
                 * **A NEGATIVE HEIGHT IS A PICTURE STORED TOP DOWN**, as
                 * in any DIB: ffmpeg writes uncompressed frames so, and
                 * read as a number it is four thousand million rows.
                 */
                a->vstream     = n;
                a->width       = le32(buf + body + 4);
                a->topdown     = hh < 0;
                a->height      = (uint32_t)(hh < 0 ? -hh : hh);
                a->bits        = le16(buf + body + 14);
                a->compression = le32(buf + body + 16);
                a->colours     = le32(buf + body + 32);
                if (a->bits <= 8 && !a->colours) a->colours = 1u << a->bits;
                if (a->bits <= 8 && hdr <= size
                    && hdr + 4 * a->colours <= size)
                    a->palette = buf + body + hdr;
                else
                    a->colours = 0;
                /* The stream's own rate wins over the main header's
                   figure when it says something: scale over rate is
                   seconds a frame. */
                if (rate && scale)
                    a->usec_frame = (uint32_t)((uint64_t)scale * 1000000u
                                               / rate);
            } else if (type == AVI_FOURCC('a', 'u', 'd', 's')
                       && a->astream < 0 && size >= 14) {
                a->astream    = n;
                a->a_format   = le16(buf + body);
                a->a_channels = le16(buf + body + 2);
                a->a_rate     = le32(buf + body + 4);
                a->a_align    = le16(buf + body + 12);
                a->a_bits     = size >= 16 ? le16(buf + body + 14) : 8;
                a->a_fmt      = buf + body;
                a->a_fmt_len  = size;
            }
        }
        pos = body + size + (size & 1);
    }
}

/* Walk a list's chunks, stepping into `rec ` lists; `cb` sees each
   chunk with its stream. Bounded by depth, which no file needs past 2. */
typedef void (*chunk_fn)(void *ctx, int stream, const uint8_t *id,
                         uint32_t off, uint32_t len);

static int walk(const uint8_t *buf, uint32_t pos, uint32_t end, int depth,
                chunk_fn cb, void *ctx)
{
    while (pos + 8 <= end) {
        const uint8_t *id = buf + pos;
        uint32_t size = le32(buf + pos + 4), body = pos + 8;

        if (size > end - body) return AVI_ERR_TRUNCATED;
        if (is(id, "LIST")) {
            if (depth < 4 && size >= 4) {
                int r = walk(buf, body + 4, body + size, depth + 1, cb, ctx);

                if (r) return r;
            }
        } else {
            int s = stream_of(id);

            if (s >= 0) cb(ctx, s, id, body, size);
        }
        pos = body + size + (size & 1);
    }
    return AVI_OK;
}

static void count_fn(void *ctx, int s, const uint8_t *id, uint32_t off,
                     uint32_t len)
{
    struct avi *a = (struct avi *)ctx;

    (void)off;
    if (s == a->vstream && (id[2] == 'd'))      /* "dc" or "db" */
        a->frames++;
    else if (s == a->astream && id[2] == 'w') { /* "wb" */
        a->a_chunks++;
        a->a_bytes += len;
    }
}

int avi_parse(const uint8_t *buf, uint32_t len, struct avi *a)
{
    uint32_t end, pos;
    int n = 0, r;

    if (!buf || !a || len < 12) return AVI_ERR_NOT_AVI;
    if (!is(buf, "RIFF") || !is(buf + 8, "AVI ")) return AVI_ERR_NOT_AVI;

    {
        uint32_t i;
        uint8_t *p = (uint8_t *)a;

        for (i = 0; i < sizeof *a; i++) p[i] = 0;
    }
    a->vstream = -1;
    a->astream = -1;

    /* The RIFF length is a claim, as riff.c says; the smaller wins. */
    end = le32(buf + 4) <= len - 8 ? le32(buf + 4) + 8 : len;

    pos = 12;
    while (pos + 8 <= end) {
        const uint8_t *id = buf + pos;
        uint32_t size = le32(buf + pos + 4), body = pos + 8;

        if (size > end - body) return AVI_ERR_TRUNCATED;
        if (is(id, "LIST") && size >= 4 && is(buf + body, "hdrl")) {
            uint32_t p = body + 4, e = body + size;

            while (p + 8 <= e) {
                uint32_t s = le32(buf + p + 4);

                if (s > e - p - 8) break;
                if (is(buf + p, "avih") && s >= 40) {
                    a->usec_frame = le32(buf + p + 8);
                } else if (is(buf + p, "LIST") && s >= 4
                           && is(buf + p + 8, "strl")) {
                    read_strl(buf, p + 12, p + 8 + s, n, a);
                    n++;
                }
                p += 8 + s + (s & 1);
            }
        } else if (is(id, "LIST") && size >= 4 && is(buf + body, "movi")) {
            a->movi_off = body + 4;
            a->movi_len = size - 4;
        }
        pos = body + size + (size & 1);
    }

    if (a->vstream < 0) return AVI_ERR_NO_VIDEO;
    if (!a->movi_off) return AVI_ERR_NO_MOVI;
    r = walk(buf, a->movi_off, a->movi_off + a->movi_len, 0, count_fn, a);
    if (r) return r;
    if (!a->usec_frame) a->usec_frame = 66666;  /* fifteen a second */
    return AVI_OK;
}

struct index_ctx {
    const struct avi *a;
    struct avi_chunk *video, *audio;
    uint32_t max_v, max_a, nv, na;
};

static void index_fn(void *ctx, int s, const uint8_t *id, uint32_t off,
                     uint32_t len)
{
    struct index_ctx *x = (struct index_ctx *)ctx;

    if (s == x->a->vstream && id[2] == 'd') {
        if (x->video && x->nv < x->max_v) {
            x->video[x->nv].off = off;
            x->video[x->nv].len = len;
        }
        x->nv++;
    } else if (s == x->a->astream && id[2] == 'w') {
        if (x->audio && x->na < x->max_a) {
            x->audio[x->na].off = off;
            x->audio[x->na].len = len;
        }
        x->na++;
    }
}

void avi_index(const uint8_t *buf, const struct avi *a,
               struct avi_chunk *video, uint32_t max_video,
               struct avi_chunk *audio, uint32_t max_audio)
{
    struct index_ctx x;

    x.a = a; x.video = video; x.audio = audio;
    x.max_v = max_video; x.max_a = max_audio; x.nv = 0; x.na = 0;
    walk(buf, a->movi_off, a->movi_off + a->movi_len, 0, index_fn, &x);
}

const char *avi_error(int err)
{
    switch (err) {
    case AVI_OK:            return "ok";
    case AVI_ERR_NOT_AVI:   return "not an AVI file";
    case AVI_ERR_NO_VIDEO:  return "an AVI with no video stream";
    case AVI_ERR_NO_MOVI:   return "an AVI with no movi list";
    case AVI_ERR_TRUNCATED: return "an AVI whose chunk runs off the end";
    }
    return "unknown";
}
