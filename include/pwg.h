#ifndef PWG_H
#define PWG_H

#include "types.h"

/*
 * PWG RASTER, the page format an IPP Everywhere printer takes - milestone
 * 19.3. PWG 5102.4: a four-byte sync word, then per page a 1796-byte
 * header of big-endian fields and the rows, each row a line-repeat count
 * and runs of pixels.
 *
 * Only the form the Brother asks for is written - `sgray_8`, eight bits
 * of grey a pixel, white 255 - because a laser that halftones grey
 * itself does better with the grey than with anything dithered here.
 * The pixels come in as the kernel's surfaces are, 0x00RRGGBB.
 *
 * **A PAGE MAY BE DRAWN AT HALF THE RESOLUTION IT IS SENT AT.** `scale`
 * 2 doubles every pixel both ways, for a page drawn at 300 dpi on a
 * machine that has no room for one at 600 and a printer that takes 600
 * only.
 *
 * No kernel in it, so the host compiles it beside a decoder somebody
 * else wrote. See tools/pwgcheck.sh.
 */

struct pwg_page {
    int w, h;             /* pixels as SENT */
    int dpi;              /* as sent */
    int scale;            /* 1, or 2 when the surface is half w and h */
    int rotate;           /* the surface is landscape, h by w: turned a
                             quarter anticlockwise, its top to the left */
    int pts_w, pts_h;     /* the sheet in points, PageSize */
    const char *media;    /* PWG self-describing name: iso_a4_210x297mm */
    int copies;
    int total;            /* pages in the document, 0 if not known */

    /*
     * Two-sided: the header's Duplex and Tumble (short-edge binding), and
     * a back page drawn mirrored across the feed or along it, which is
     * what the printer's pwg-raster-document-sheet-back asks for. The
     * header says which, in CrossFeedTransform and FeedTransform.
     */
    int duplex, tumble;
    int cross_rev, feed_rev;
};

/* How a sheet's back page is sent, for `back` - the printer's
   pwg-raster-document-sheet-back - and the binding. Page numbers count
   from one, so the even ones are backs. */
void pwg_back(struct pwg_page *pg, const char *back, int page);

#define PWG_SYNC_LEN   4
#define PWG_HEADER_LEN 1796

/* The sync word that starts a file, "RaS2". */
uint32_t pwg_sync(uint8_t *out);

/*
 * A page encoded a few rows at a time, so the caller's buffer grows by
 * what the page needs rather than by its worst case.
 *
 * pwg_begin writes the header, PWG_HEADER_LEN bytes. pwg_rows then
 * writes whole rows while at least pwg_row_bound bytes are left, and
 * answers how many it wrote - nought once the page is done. `scratch`
 * is two rows of grey, 2 * w bytes, and lives as long as the encoder.
 */
struct pwg_enc {
    const struct pwg_page *pg;
    const uint32_t *px;
    int pitch;            /* in pixels, of the surface */
    int y;                /* next SOURCE row */
    uint8_t *cur, *next;
};

uint32_t pwg_begin(struct pwg_enc *e, uint8_t *out, const struct pwg_page *pg,
                   const uint32_t *px, int pitch, uint8_t *scratch);
uint32_t pwg_row_bound(int w);
uint32_t pwg_rows(struct pwg_enc *e, uint8_t *out, uint32_t cap);

/* The most a whole page can take, header included. */
uint32_t pwg_bound(int w, int h);

/* The grey a pixel prints as: luma, white staying 255. */
static inline uint8_t pwg_grey(uint32_t v)
{
    uint32_t r = (v >> 16) & 0xFF, g = (v >> 8) & 0xFF, b = v & 0xFF;

    return (uint8_t)((r * 77 + g * 150 + b * 29 + 128) >> 8);
}

#endif
