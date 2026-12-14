#ifndef WIN311_IV3_H
#define WIN311_IV3_H

#include "types.h"

/*
 * iv3.c - Indeo Video 3 (IV31, IV32), decoded as Intel's own IR32.DLL
 * 3.22.01.43 decodes it: read off the driver by disassembly, as recorded
 * in docs/notes/indeo3.md, and checked frame by frame against ffmpeg's
 * decoding by tools/iv3check.sh. No allocation and no kernel in it, so
 * the host builds it: the caller hands over iv3_size() bytes, and the
 * caller reads IR32.DLL if it wants the driver's own tables.
 *
 * The picture is kept as the driver keeps it - seven-bit pixels in
 * vertical strips, 160 luma pixels wide, each strip a segment of its own
 * with rows 176 bytes apart and the chroma buffers side by side - so a
 * motion vector reaching past a strip's edge reads what the driver's
 * did. Out comes YVU9: Y at full size, V and U a quarter each way.
 */

#define IV3_MAXW     640
#define IV3_MAXH     480
#define IV3_STRIPS   4
#define IV3_PITCH    176

/* A plane's cell table, one per strip width (seg14:0000). */
struct iv3_geo {
    uint8_t  hq[256];           /* height / 4, by the down index      */
    uint8_t  wq[256];           /* width / 4, by the across index     */
    uint8_t  strip[256];        /* which strip, by the across index   */
    uint32_t yoff[256];         /* rows * pitch                       */
    uint32_t xoff[256];         /* pixels within the strip            */
};

struct iv3 {
    uint32_t w, h;              /* the picture                        */
    uint32_t cw, ch;            /* the chroma planes                  */
    uint32_t nstrips;
    uint32_t seglen;
    uint32_t base[6];           /* each buffer's origin in a segment  */
    uint8_t *seg[IV3_STRIPS];
    struct iv3_geo geo[2][2];   /* [luma, chroma][full, last strip]   */
    uint32_t slot[16][0x200];   /* mode 1's per-frame codebooks       */
    int      shown;             /* which buffer of each plane is shown */
};

/*
 * The tables, computed from rules by tools/mkiv3tab.py; nothing in them
 * is Intel's. The rules reproduce the driver's own but for codebooks 16
 * to 19 and eight single values, which no rule found: those come from
 * the user's own IR32.DLL through iv3_tables, and without it a frame
 * that needs codebooks 16 to 19 is refused while the eight values are
 * the rules'.
 */
extern const uint8_t iv3_rule_cbdefs[4529];
extern const uint8_t iv3_rule_requant[1024];

/* Take the driver's tables out of an image of IR32.DLL, LEN bytes. They
   are found by matching the rules, and kept only if every codebook but
   16 to 19 is the rules' - codebook 8 alone allowed its clamp at 118 -
   and the re-quantisation tables differ from the rules' in at most
   eight places, each a level of its own table within a step of the
   rule. 0, or -1 with iv3_error saying why. */
int iv3_tables(const uint8_t *dll, uint32_t len);

/* 1 once iv3_tables has taken a driver's tables. */
int iv3_tables_loaded(void);

/* Bytes iv3_init wants for a picture this size; 0 if it is too large. */
uint32_t iv3_size(uint32_t w, uint32_t h);

/* Set the decoder up in MEM, iv3_size(w, h) bytes, zeroed or not. */
int iv3_init(struct iv3 *s, void *mem, uint32_t w, uint32_t h);

/* One frame. 0, or -1 for a frame this decoder refuses or that runs
   off its end - the buffers are left as far as they got. */
int iv3_frame(struct iv3 *s, const uint8_t *p, uint32_t len);

/* The picture shown, as 8-bit YVU9: Y w*h, V and U cw*ch each. */
void iv3_planes(const struct iv3 *s, uint8_t *y, uint8_t *v, uint8_t *u);

/* What the last refusal was, for a log line. */
const char *iv3_error(void);

/* A frame built by hand, decoded and checked against values worked out
   on paper, and iv3_tables given a made-up driver image and a damaged
   one; the score, 511 in full. iv3_selftest prints it. */
int  iv3_selftest_bits(void);
void iv3_selftest(void);

#endif
