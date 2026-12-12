#ifndef WIN311_DIB_H
#define WIN311_DIB_H

#include "types.h"
#include "gdi.h"

/*
 * A device-independent bitmap, which is how every picture a 1993 program
 * owns actually reaches the screen. See dib.c.
 *
 * **THERE ARE TWO HEADER FORMS AND BOTH OF THEM ARE REAL**, which is the
 * one thing to know before reading any of this. The 40-byte
 * BITMAPINFOHEADER is the one everybody remembers; the 12-byte
 * BITMAPCOREHEADER came from OS/2 1.x and is the one SOL.EXE's card
 * faces are in. Measured across the 3.11 distribution: 345 core headers
 * against 339 info headers among its bitmap resources, so a reader that
 * handles only the modern one refuses half of them - and refuses the
 * deck of cards in particular.
 */

/* biCompression, with the numbers the format defines. */
#define BI_RGB        0
#define BI_RLE8       1
#define BI_RLE4       2

/* The wUsage argument of every DIB call. */
#define DIB_RGB_COLORS  0
#define DIB_PAL_COLORS  1

/* CreateDIBitmap's dwInit: without it the bits are not read at all. */
#define CBM_INIT      0x04ul

/*
 * What a parsed header says. Everything here is derived rather than
 * copied, so a caller never has to ask which form it was given: `h` is
 * the real height whichever way the rows run, `stride` already includes
 * the padding, and `pal_stride` is the only place the two forms still
 * differ.
 */
struct dib {
    int             w, h;           /* h is always positive */
    int             topdown;        /* rows run top to bottom */
    int             bits;           /* 1, 4, 8 or 24 */
    uint32_t        comp;           /* BI_RGB, or RLE where dib.c allows */
    uint32_t        size_image;     /* biSizeImage; 0 when not given */
    uint32_t        hdr_size;       /* 12 or 40 */
    int             pal_count;      /* entries actually present */
    int             pal_stride;     /* 3 for a core header, 4 for an info */
    const uint8_t  *pal;            /* the first entry, or NULL */
    uint32_t        stride;         /* bytes per row, padded to four */
    uint32_t        head_bytes;     /* header plus colour table */
};

/*
 * Parse the header at `bi`, of which `avail` bytes are readable. Returns
 * 0 and says why on anything it will not decode, because a DIB comes out
 * of a file somebody else wrote.
 *
 * A compressed DIB is refused here: its rows cannot be read in place, so
 * only the entry points in dib.c that unpack it first accept one.
 */
int dib_parse(const void *bi, uint32_t avail, struct dib *d);

/* The same, accepting RLE4 and RLE8, for a caller that only hands the
   DIB on to an entry point in dib.c - which unpacks it there. */
int dib_parse_any(const void *bi, uint32_t avail, struct dib *d);

/* The row `y` counts from the TOP of the picture whichever way the rows
   are stored, so a caller never repeats the bottom-up arithmetic. */
const uint8_t *dib_row(const struct dib *d, const void *bits, int y);

/* One pixel of a row, as a device pixel ready for a surface. */
uint32_t dib_pixel(const struct dib *d, const uint8_t *row, int x);

/* How many bytes the colour image occupies. */
uint32_t dib_image_bytes(const struct dib *d);

/* How many bytes of compressed bits the caller's memory holds, when it
   is more than one selector's 64K; nought puts the bound back. */
void dib_set_reach(uint32_t bytes);

/*
 * The two entry points milestone 16.14 exists for. Both take the bits and
 * the BITMAPINFO separately, as the API does, because a program may hand
 * over one blob with the bits following the table or two unrelated
 * pointers.
 */
HBITMAP CreateDIBitmap(HDC hdc, const void *bmih, DWORD init,
                       const void *bits, const void *bmi, UINT usage);

/*
 * Moving pixels between a DIB and a bitmap. `uStartScan` is counted from
 * the BOTTOM of the picture, which is the trap 16.14 recorded for
 * SetDIBitsToDevice; the answer is the number of scan lines actually
 * moved. GetDIBits with a null buffer DESCRIBES the bitmap instead of
 * reading it, which is the first of the two calls every caller makes.
 */
int SetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT lines,
              const void *bits, const void *bmi, UINT usage);
int GetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT lines,
              void *bits, void *bmi, UINT usage);

int SetDIBitsToDevice(HDC hdc, int x, int y, int cx, int cy,
                      int sx, int sy, UINT start, UINT scans,
                      const void *bits, const void *bmi, UINT usage);

/*
 * A DIB straight onto the device with a stretch. Wanted by a METAFILE
 * rather than by a program: META_STRETCHDIB is how a recorded picture
 * carries a photograph. A null `bits` means they follow the colour
 * table, which is the form a metafile stores.
 */
int StretchDIBits(HDC hdc, int xd, int yd, int wd, int hd,
                  int xs, int ys, int ws, int hs,
                  const void *bits, const void *bmi, UINT usage, DWORD rop);


/* RLE unpacking against streams encoded by hand. */
void dib_selftest(void);

#endif
