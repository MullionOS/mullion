#ifndef WIN311_RT21_H
#define WIN311_RT21_H

#include "types.h"

/*
 * rt21.c - Indeo Video 2.1 (RT21), decoded as Intel's own IR21_R.DLL
 * decodes it: read off the driver by disassembly, as recorded in
 * docs/notes/indeo2.md. No allocation and no kernel in it, so the host
 * builds it.
 *
 * A frame is a 30h-byte header and a bitstream read least significant
 * bit first: per plane - Y, then V, then U at a quarter each way - a
 * prefix code of 143 symbols, each a pair of pixel deltas from one of
 * four tables or a run of up to 16 pairs.
 *
 * NONE OF INTEL'S TABLES IS IN THE TREE. What the driver computes - the
 * inter-frame tables, the clamp, the code lengths - this computes too;
 * what it does not - the base delta table, the order of the symbols and
 * the code's eight class widths, which look trained - comes from the
 * machine's own IR21_R.DLL through rt21_tables, which finds them by
 * their shape and checks every rule they obey. Without it, RT21 frames
 * are refused.
 */

#define RT21_MAXW   640
#define RT21_MAXH   480

struct rt21 {
    uint32_t w, h;              /* the picture                         */
    uint32_t cw, ch;            /* each chroma plane, a quarter each way */
    uint8_t *y, *v, *u;         /* the planes, in the caller's memory  */
    int      like_ffmpeg;       /* 1: as ffmpeg decodes, for comparing
                                   with it - inter deltas rounded down and
                                   the header's check not made; 0, as the
                                   driver decodes                       */
};

/* Bytes rt21_init wants for a picture this size; 0 if it is too large. */
uint32_t rt21_size(uint32_t w, uint32_t h);

/* Set the decoder up in MEM, rt21_size(w, h) bytes. */
int rt21_init(struct rt21 *s, void *mem, uint32_t w, uint32_t h);

/* One frame. 0, or -1 for a frame this decoder refuses or that runs off
   its end, iv3's convention. A frame of 30h bytes or fewer repeats. */
int rt21_frame(struct rt21 *s, const uint8_t *p, uint32_t len);

/* The picture as 8-bit YVU9: Y w*h, V and U cw*ch each. */
void rt21_planes(const struct rt21 *s, uint8_t *y, uint8_t *v, uint8_t *u);

/* Take the tables out of an image of IR21_R.DLL, LEN bytes, found by
   their shape and kept only if they obey every rule the driver's do.
   0, or -1 with rt21_error saying why. */
int rt21_tables(const uint8_t *dll, uint32_t len);
int rt21_tables_loaded(void);

const char *rt21_error(void);

/* A made-up driver image and a frame built by hand, decoded and checked
   against values worked out on paper; the score, 255 in full. */
int  rt21_selftest_bits(void);
void rt21_selftest(void);

#endif
