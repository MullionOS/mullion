#ifndef WIN311_CVID_H
#define WIN311_CVID_H

#include "types.h"

/*
 * cvid.c - Cinepak, the codec of most CD-ROM video in 1993 and 1994,
 * decoded, milestone 32. No allocation and no kernel in it: the caller
 * owns the decoder's state and the picture, which persists from frame to
 * frame because an inter frame changes only some of it.
 *
 * The picture is one 0x00RRGGBB word a pixel, top row first - this
 * kernel's own surface format, so a frame goes to the screen as it is.
 */

#define CVID_STRIPS 16

struct cvid {
    int      w, h;
    /* Per strip, the two codebooks as the four pixels each entry draws:
       a V4 entry is one 2x2 square, a V1 entry four 2x2 squares. */
    uint32_t v4[CVID_STRIPS][256][4];
    uint32_t v1[CVID_STRIPS][256][4];
};

void cvid_init(struct cvid *c, int w, int h);

/* Decode one frame over `out` (w*h words). Returns 0, or -1 for a frame
   that is not Cinepak or runs off its end - in which case as much as was
   decoded stays drawn, as a damaged frame did on a 1993 machine. */
int cvid_decode(struct cvid *c, const uint8_t *in, uint32_t len,
                uint32_t *out);

#endif
