#ifndef WIN311_AVI_H
#define WIN311_AVI_H

#include "types.h"

/*
 * avi.c - what is inside an AVI file, milestone 32.
 *
 * An AVI is a RIFF file of form "AVI ": a header list saying how many
 * streams there are and what each is, then a `movi` list of chunks
 * named by stream number and kind - "00dc" a compressed video frame,
 * "01wb" a block of sound - often grouped in `rec ` lists so that a
 * frame and its sound arrive together off a CD. Like riff.c it has no
 * VFS, no handles and no allocation in it: the caller hands over the
 * whole file and the arrays the index is written into, which is what
 * lets the host build it beside ffmpeg.
 */

#define AVI_OK            0
#define AVI_ERR_NOT_AVI   1     /* not RIFF, or a RIFF of another form */
#define AVI_ERR_NO_VIDEO  2     /* no video stream in the header       */
#define AVI_ERR_NO_MOVI   3     /* no `movi` list                      */
#define AVI_ERR_TRUNCATED 4     /* a chunk runs off the end            */

#define AVI_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | \
     ((uint32_t)(d) << 24))

struct avi_chunk {
    uint32_t off;               /* where its bytes start in the file   */
    uint32_t len;               /* and how many; nought is a repeat    */
};

struct avi {
    uint32_t usec_frame;        /* microseconds a frame, from the strh */
    uint32_t frames;            /* video chunks found in `movi`        */
    uint32_t width, height;
    int      topdown;           /* a negative biHeight: rows top first */

    /* The video stream: its number in the chunk names, the codec it was
       written with (the BITMAPINFOHEADER's biCompression, 0 for none)
       and the depth it decodes to. A palette is the strf's colours. */
    int      vstream;
    uint32_t compression;
    uint16_t bits;
    const uint8_t *palette;     /* RGBQUADs, or NULL                   */
    uint32_t colours;

    /* The sound stream, if there is one, as a WAVEFORMAT says it. */
    int      astream;           /* -1 when there is none               */
    uint16_t a_format, a_channels, a_align, a_bits;
    uint32_t a_rate;
    const uint8_t *a_fmt;       /* the whole strf, for a codec's extra */
    uint32_t a_fmt_len;
    uint32_t a_chunks;          /* sound chunks found                  */
    uint32_t a_bytes;           /* and their bytes together            */

    uint32_t movi_off, movi_len;
};

/* Read the header and count what `movi` holds. */
int avi_parse(const uint8_t *buf, uint32_t len, struct avi *a);

/* Write where each video frame, and each block of sound, is. Either
   array may be NULL; each is filled up to its own count. */
void avi_index(const uint8_t *buf, const struct avi *a,
               struct avi_chunk *video, uint32_t max_video,
               struct avi_chunk *audio, uint32_t max_audio);

const char *avi_error(int err);

#endif
