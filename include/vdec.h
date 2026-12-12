#ifndef WIN311_VDEC_H
#define WIN311_VDEC_H

#include "types.h"
#include "cvid.h"

/*
 * vdec.c - a video frame, whichever of Video for Windows 1.1's codecs
 * wrote it, decoded into one picture, milestone 32. No allocation and no
 * kernel in it, so the host builds it beside ffmpeg: the caller owns the
 * picture (w*h words of 0x00RRGGBB, top row first) and, for Cinepak, the
 * decoder's state.
 *
 *   Cinepak         cvid          cvid.c
 *   Video 1         CRAM, MSVC    16-bit; a 4x4 block of one, two or
 *                                 eight colours, or skipped
 *   RLE             mrle, RLE8/4  the DIB run lengths, a delta frame
 *                                 drawing only what changed
 *   uncompressed    BI_RGB        8, 16, 24 and 32 bits
 *
 * Indeo is not here: its decoders are far larger, and there was no film
 * in it to check one against.
 */

struct vdec {
    uint32_t w, h;
    uint32_t compression;       /* biCompression, or the stream's fourcc */
    uint16_t bits;
    int      topdown;           /* uncompressed rows top first */
    const uint8_t *palette;     /* RGBQUADs */
    uint32_t colours;
    struct cvid *cv;            /* the caller's, for Cinepak */
    uint32_t *pic;
};

/* Whether frames in this compression and depth are decoded here. */
int vdec_supported(uint32_t compression, uint16_t bits);

/* Back to an empty picture, before a film's first frame. */
void vdec_reset(struct vdec *v);

/* One frame over the picture. Answers 0, or -1 for a codec not decoded
   here or a frame that runs off its end. */
int vdec_frame(struct vdec *v, const uint8_t *p, uint32_t len);

#endif
