/*
 * avicheck.c - src/kernel/avi.c and the video codecs on the host,
 * against ffmpeg's decoding of the same file.
 *
 *   sh tools/avicheck.sh FILE.AVI ...
 *
 * ffmpeg is the instrument here and nothing else, the way fontTools is
 * for t1.c and CUPS for pwg.c: avicheck.sh has it write every frame as
 * 24-bit RGB, and this compares ours with that pixel by pixel, frame by
 * frame. Cinepak's arithmetic is integers throughout, so two right
 * decoders agree exactly and any difference is a fault.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include "avi.h"
#include "cvid.h"
#include "vdec.h"

int kprintf(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

static uint8_t *slurp(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b;

    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((size_t)*len + 1);
    if (!b || fread(b, 1, (size_t)*len, f) != (size_t)*len) return NULL;
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    long len, rlen;
    uint8_t *img, *ref;
    struct avi a;
    struct avi_chunk *v;
    static struct cvid c;
    uint32_t *pic, f, bad_frames = 0, worst = 0;
    struct vdec *dec;
    int err;

    if (argc != 3) {
        fprintf(stderr, "usage: avicheck FILE.AVI REFERENCE.RGB\n");
        return 2;
    }
    img = slurp(argv[1], &len);
    ref = slurp(argv[2], &rlen);
    if (!img || !ref) { printf("cannot read the files\n"); return 1; }

    err = avi_parse(img, (uint32_t)len, &a);
    if (err) { printf("%s: %s\n", argv[1], avi_error(err)); return 1; }
    printf("%s: %ux%u, %u frames of %u us, codec %.4s, %u bit; "
           "sound stream %d: format %u, %u ch, %u Hz, %u bit, %u bytes\n",
           argv[1], a.width, a.height, a.frames, a.usec_frame,
           (char *)&a.compression, a.bits, a.astream, a.a_format,
           a.a_channels, a.a_rate, a.a_bits, a.a_bytes);
    if (!vdec_supported(a.compression, a.bits)) {
        printf("  a codec not decoded here; nothing compared\n");
        return 0;
    }

    v = calloc(a.frames, sizeof *v);
    avi_index(img, &a, v, a.frames, NULL, 0);
    pic = calloc(a.width * a.height, 4);
    {
        static struct vdec d;

        d.w = a.width; d.h = a.height; d.compression = a.compression;
        d.bits = a.bits; d.palette = a.palette; d.colours = a.colours;
        d.topdown = a.topdown;
        d.cv = &c; d.pic = pic;
        vdec_reset(&d);
        dec = &d;
    }

    if ((uint32_t)rlen != a.frames * a.width * a.height * 3)
        printf("  the reference holds %ld bytes, not %u frames\n", rlen,
               a.frames);

    for (f = 0; f < a.frames; f++) {
        const uint8_t *r = ref + (size_t)f * a.width * a.height * 3;
        uint32_t i, diff = 0;

        if (vdec_frame(dec, img + v[f].off, v[f].len))
            printf("  frame %u: the decoder refused it\n", f);
        if ((size_t)(f + 1) * a.width * a.height * 3 > (size_t)rlen) break;
        for (i = 0; i < a.width * a.height; i++) {
            uint32_t p = pic[i];

            if ((uint8_t)(p >> 16) != r[3 * i] ||
                (uint8_t)(p >> 8) != r[3 * i + 1] ||
                (uint8_t)p != r[3 * i + 2])
                diff++;
        }
        if (diff) {
            if (bad_frames < 5)
                printf("  frame %u: %u pixels differ (first at %u: ours "
                       "%06x, ffmpeg %02x%02x%02x)\n", f, diff, 0u, pic[0],
                       r[0], r[1], r[2]);
            bad_frames++;
            if (diff > worst) worst = diff;
        }
    }
    printf("  %u of %u frames differ, worst by %u pixels: %s\n", bad_frames,
           a.frames, worst, bad_frames ? "WRONG" : "OK");
    return bad_frames ? 1 : 0;
}
