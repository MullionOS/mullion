/*
 * dib.c - the DIB reader, and the two entry points that use it.
 *
 * Milestone 16.14. A device-independent bitmap is how a 1993 program keeps
 * a picture: a header, a colour table, and rows of indices into it. Every
 * bitmap resource in the distribution is one, every icon and cursor is
 * one with a mask underneath, and until now this kernel could not read a
 * single one of them - which is why 16.4 said icons "still answer with the
 * predefined ones" and why an SS_ICON static in 16.9 draws a hole.
 *
 * **WHAT WAS MEASURED BEFORE ANY OF THIS WAS WRITTEN**, because the
 * obvious implementation is wrong and only a measurement says so. Every
 * bitmap, icon and cursor resource in the 3.11 distribution - 569 files,
 * 1482 resources - was decoded on the host and counted:
 *
 *     header form            BITMAP   CORE  345    BITMAP  INFO  339
 *                            ICON     INFO  679    CURSOR  INFO  119
 *     depth                  1 bpp    694          4 bpp   787
 *                            8 bpp      1          24 bpp    0
 *     compression            BI_RGB  1480          BI_RLE4   2
 *
 * Three things fall out of that table and all three are load-bearing:
 *
 * - **THE TWELVE-BYTE HEADER IS NOT AN ANTIQUE.** BITMAPCOREHEADER is
 *   almost half of the bitmaps, and among the twenty-four applications
 *   it is SOL.EXE and nothing else: fifty-three of its seventy-four
 *   bitmaps, which is the entire deck of cards. A reader that handles
 *   only BITMAPINFOHEADER gives Solitaire a table and no cards, and
 *   there is nothing in the failure to say why.
 * - **ONE AND FOUR BITS ARE THE WHOLE WORLD.** 3.x ran in sixteen
 *   colours, so a picture is a nibble per pixel and a mask is a bit.
 *   Eight and twenty-four are here because they cost four lines each,
 *   and eight is not hypothetical - RASPHONE.EXE has one.
 * - **COMPRESSION WAS NOT, IN 3.11.** Two resources in the whole
 *   distribution are BI_RLE4, both inside SHELL.DLL, and neither is
 *   reachable from anything on the desktop - so it was refused by name.
 *   **Office 4.2 changed that**: Excel 5's splash is a 420x252 RLE4
 *   bitmap in XLINTL.DLL, and seven more of its pictures are RLE4. So
 *   RLE4 and RLE8 are unpacked into an ordinary buffer by `rle_unpack`
 *   before anything reads a row, and `dib_parse` itself still refuses a
 *   compressed DIB for the callers that read rows in place.
 *
 * The rest of the file is arithmetic, and the two places it is easy to
 * get wrong are marked where they happen: the row padding, and the
 * direction the rows run.
 */

#include "dib.h"
#include "gdiobj.h"
#include "serial.h"
#include "kalloc.h"
#include "icon.h"

/*
 * How far a header may be read. A Win16 far pointer reaches at most 64K
 * from its own offset, so that is not a guess at a safe number - it is
 * the largest amount of memory the caller could possibly have been
 * describing. Every bound check in dib_parse is against this.
 */
#define DIB_REACH  0xFFFFu

/*
 * **AND A HUGE BLOCK REACHES FURTHER**, which the sentence above stopped
 * being the whole truth about when GlobalAlloc began giving out blocks
 * past 64K: a far pointer to the start of one reaches the whole block
 * through the run of selectors after it. The Win16 entry points say how
 * far, from the block table, around the one call; see w16_global_reach.
 */
static uint32_t g_reach;

void dib_set_reach(uint32_t bytes)
{
    g_reach = bytes;
}

/* ------------------------------------------------------------------ */

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/*
 * Said once per distinct complaint rather than once per call: a program
 * that hands over a bitmap it cannot draw usually hands over the same
 * one again on the next WM_PAINT, and a log that repeats sixty times a
 * second buries whatever came after it.
 */
static uint32_t g_said;

static int refuse(int bit, const char *why, uint32_t value)
{
    if (!(g_said & (1u << bit))) {
        g_said |= 1u << bit;
        kprintf("dib: %s (%u)\n", why, value);
    }
    return 0;
}

static int parse(const void *bi, uint32_t avail, struct dib *d, int rle)
{
    const uint8_t *p = (const uint8_t *)bi;
    uint32_t size, used = 0;
    int32_t w, h;

    if (!p || !d || avail < 12) return refuse(0, "a header shorter than "
                                              "the shortest header", avail);

    size = rd32(p);

    /*
     * **TWO HEADER FORMS, TOLD APART BY THE FIRST FOUR BYTES**, which is
     * exactly what that field is for: every later version of the
     * structure kept the size first so that a reader could dispatch on
     * it. Twelve is OS/2 1.x's BITMAPCOREHEADER, with SIXTEEN-BIT
     * dimensions and a three-byte colour table entry; forty is
     * BITMAPINFOHEADER, with thirty-two-bit dimensions and a four-byte
     * entry. Nothing else is accepted: a size of 108 or 124 is a Win95
     * header this system has no business meeting.
     */
    if (size == 12) {
        if (avail < 12) return refuse(0, "a truncated core header", avail);
        w = (int16_t)rd16(p + 4);
        h = (int16_t)rd16(p + 6);
        d->pal_stride = 3;                  /* RGBTRIPLE */
        d->bits       = rd16(p + 10);
        d->comp       = BI_RGB;             /* a core header cannot say */
        d->size_image = 0;
        if (rd16(p + 8) != 1)
            return refuse(1, "a core header with planes", rd16(p + 8));
    } else if (size == 40) {
        if (avail < 40) return refuse(0, "a truncated info header", avail);
        w = (int32_t)rd32(p + 4);
        h = (int32_t)rd32(p + 8);
        d->pal_stride = 4;                  /* RGBQUAD */
        d->bits       = rd16(p + 14);
        d->comp       = rd32(p + 16);
        d->size_image = rd32(p + 20);       /* biSizeImage */
        used          = rd32(p + 32);       /* biClrUsed */
        if (rd16(p + 12) != 1)
            return refuse(1, "an info header with planes", rd16(p + 12));
    } else {
        return refuse(2, "a header size this system does not know", size);
    }

    /*
     * RLE8 is eight bits and RLE4 four, and the format allows nothing
     * else; and an RLE picture is always stored bottom-up, because the
     * encoding's own end-of-line walks upwards.
     */
    if (d->comp != BI_RGB) {
        if (!rle)
            return refuse(3, "a compressed DIB where its rows are read in "
                          "place: biCompression", d->comp);
        if (!((d->comp == BI_RLE8 && d->bits == 8)
           || (d->comp == BI_RLE4 && d->bits == 4)) || h < 0)
            return refuse(8, "a compression this system does not unpack: "
                          "biCompression", d->comp);
    }

    /* Sixteen is 5-5-5 in BI_RGB, which a hi-colour driver took: Paintbrush
       sizes its print band from the display's own depth, and that is
       sixteen bits here. */
    if (d->bits != 1 && d->bits != 4 && d->bits != 8 && d->bits != 16
        && d->bits != 24)
        return refuse(4, "a depth this system does not decode", d->bits);

    /*
     * **A NEGATIVE HEIGHT MEANS THE ROWS RUN TOP TO BOTTOM.** That is
     * the only way a DIB can say so and it is why the field is signed.
     * No binary in the 3.11 distribution has one - every height measured
     * was positive - so this branch exists because the format has it,
     * not because anything here has exercised it.
     */
    d->topdown = (h < 0);
    d->h = d->topdown ? -h : h;
    d->w = w;

    if (d->w <= 0 || d->h <= 0 || d->w > 8192 || d->h > 8192)
        return refuse(5, "a DIB of an impossible size: width", (uint32_t)w);

    d->hdr_size = size;

    /*
     * **THE COLOUR TABLE IS NOT ALWAYS AS LONG AS THE DEPTH SUGGESTS.**
     * biClrUsed says how many entries are really there and zero means
     * the full table; a core header has no such field, so its table is
     * always full. Above eight bits there is no table at all.
     */
    if (d->bits <= 8) {
        int full = 1 << d->bits;
        d->pal_count = (size == 40 && used && (int)used <= full)
                     ? (int)used : full;
        d->pal = p + size;
    } else {
        d->pal_count = 0;
        d->pal = 0;
    }

    d->head_bytes = size + (uint32_t)d->pal_count * (uint32_t)d->pal_stride;
    if (d->head_bytes > avail)
        return refuse(6, "a colour table past the end of what was given",
                      d->head_bytes);

    /*
     * **EVERY ROW IS PADDED OUT TO A FOUR-BYTE BOUNDARY, ON ITS OWN.**
     * Not the image: each row. A 71-pixel row of nibbles is 35.5 bytes
     * and occupies 36, and a reader that packs the rows against each
     * other shears the picture a little further over on every line -
     * which looks like damaged artwork rather than like arithmetic.
     * SOL.EXE's cards are 71 wide, so this is the first thing that would
     * have gone wrong.
     */
    d->stride = (((uint32_t)d->w * (uint32_t)d->bits + 31u) / 32u) * 4u;
    return 1;
}

int dib_parse(const void *bi, uint32_t avail, struct dib *d)
{
    return parse(bi, avail, d, 0);
}

int dib_parse_any(const void *bi, uint32_t avail, struct dib *d)
{
    return parse(bi, avail, d, 1);
}

/*
 * **RLE, UNPACKED INTO THE SHAPE EVERY OTHER CALLER ALREADY READS**: a
 * buffer of `stride * h` bytes in stored order, bottom row first. The
 * encoding is pairs of bytes. A count and a value is a run - for RLE4
 * the value is two pixels, alternating high nibble then low. A zero
 * count is an escape: 0 ends a line, 1 ends the picture, 2 is a jump of
 * (dx, dy), and anything larger is that many literal pixels, padded to
 * a WORD.
 *
 * Pixels the encoding skips with a jump or never reaches are left as
 * index 0. Windows left the destination untouched there instead, which
 * a buffer cannot express; no picture on hand jumps.
 *
 * The input is bounded by biSizeImage when the header gives it and by a
 * far pointer's reach when not, and every read is checked against that
 * bound: the bytes come out of somebody else's file.
 */
static uint8_t *rle_unpack(const struct dib *d, const void *bits)
{
    const uint8_t *in = (const uint8_t *)bits;
    uint32_t limit = g_reach > DIB_REACH ? g_reach : DIB_REACH;
    uint32_t n = d->size_image && d->size_image < limit
               ? d->size_image : limit;
    uint32_t i = 0, total = dib_image_bytes(d);
    uint8_t *out;
    int x = 0, y = 0, four = d->comp == BI_RLE4;

    out = (uint8_t *)kalloc(total ? total : 1);
    if (!out) return 0;
    for (i = 0; i < total; i++) out[i] = 0;
    i = 0;

#define RLE_PUT(px) do {                                                  \
        if (x < d->w && y < d->h) {                                       \
            uint8_t *row_ = out + (uint32_t)y * d->stride;                \
            if (!four) row_[x] = (uint8_t)(px);                           \
            else if (x & 1) row_[x >> 1] = (uint8_t)((row_[x >> 1] & 0xF0)\
                                         | ((px) & 0x0F));                \
            else row_[x >> 1] = (uint8_t)((row_[x >> 1] & 0x0F)           \
                                         | (((px) & 0x0F) << 4));         \
        }                                                                 \
        x++;                                                              \
    } while (0)

    while (i + 1 < n && y < d->h) {
        unsigned count = in[i], value = in[i + 1];
        unsigned k;

        i += 2;
        if (count) {
            for (k = 0; k < count; k++)
                RLE_PUT(four ? ((k & 1) ? value & 0x0F : value >> 4) : value);
            continue;
        }
        if (value == 0) { x = 0; y++; continue; }      /* end of line */
        if (value == 1) break;                          /* end of picture */
        if (value == 2) {                               /* jump */
            if (i + 1 >= n) break;
            x += in[i];
            y += in[i + 1];
            i += 2;
            continue;
        }
        {                                               /* literal run */
            uint32_t bytes = four ? (value + 1) / 2 : value;

            if (i + bytes > n) break;
            for (k = 0; k < value; k++) {
                unsigned b = four ? in[i + k / 2] : in[i + k];
                RLE_PUT(four ? ((k & 1) ? b & 0x0F : b >> 4) : b);
            }
            i += (bytes + 1) & ~1u;
        }
    }
#undef RLE_PUT
    return out;
}

/*
 * The bits a caller should read rows from: `bits` itself for an
 * uncompressed DIB, an unpacked copy for RLE - in which case `*owned` is
 * that copy, to be given back with kfree.
 */
static const void *bits_of(const struct dib *d, const void *bits,
                           void **owned)
{
    *owned = 0;
    if (d->comp == BI_RGB) return bits;
    *owned = rle_unpack(d, bits);
    return *owned;
}

uint32_t dib_image_bytes(const struct dib *d)
{
    return d->stride * (uint32_t)d->h;
}

/*
 * Row `y` counted from the TOP of the picture, whichever way the rows are
 * stored. Every caller wants the top-down answer - a surface is stored
 * that way and so is a screen - and doing the flip here is what stops it
 * being done twice somewhere or not at all somewhere else.
 */
const uint8_t *dib_row(const struct dib *d, const void *bits, int y)
{
    const uint8_t *p = (const uint8_t *)bits;
    int stored = d->topdown ? y : (d->h - 1 - y);

    if (!p || y < 0 || y >= d->h) return 0;
    return p + (uint32_t)stored * d->stride;
}

/*
 * **A COLOUR TABLE ENTRY IS BLUE FIRST.** RGBQUAD is
 * {blue, green, red, reserved} and RGBTRIPLE is the same three without
 * the fourth, which is the other half of the COLORREF trap this project
 * has recorded since milestone 4: the byte order of a colour is never
 * what its name says.
 */
static uint32_t pal_dev(const struct dib *d, unsigned i)
{
    const uint8_t *e;

    if (!d->pal || (int)i >= d->pal_count) return 0;
    e = d->pal + i * (unsigned)d->pal_stride;
    return ((uint32_t)e[2] << 16) | ((uint32_t)e[1] << 8) | (uint32_t)e[0];
}

uint32_t dib_pixel(const struct dib *d, const uint8_t *row, int x)
{
    if (!row || x < 0 || x >= d->w) return 0;

    switch (d->bits) {
    case 1:
        return pal_dev(d, (row[x >> 3] >> (7 - (x & 7))) & 1);
    case 4:
        /* The HIGH nibble is the LEFT pixel, which is the order every
           packed-pixel format of the era used and the one that comes out
           mirrored in pairs if it is taken the other way round. */
        return pal_dev(d, (x & 1) ? (row[x >> 1] & 0x0F)
                                  : (unsigned)(row[x >> 1] >> 4));
    case 8:
        return pal_dev(d, row[x]);
    case 16: {
        unsigned w = (unsigned)(row[x * 2] | (row[x * 2 + 1] << 8));
        unsigned r = (w >> 10) & 31, g = (w >> 5) & 31, b = w & 31;

        return ((uint32_t)((r << 3) | (r >> 2)) << 16)
             | ((uint32_t)((g << 3) | (g >> 2)) << 8)
             | (uint32_t)((b << 3) | (b >> 2));
    }
    default:                                    /* 24 */
        return ((uint32_t)row[x * 3 + 2] << 16)
             | ((uint32_t)row[x * 3 + 1] << 8)
             | (uint32_t)row[x * 3];
    }
}

/* ------------------------------------------------------------------ */

/*
 * DIB_PAL_COLORS makes the colour table an array of sixteen-bit indices
 * into the DC's logical palette, and there is no palette manager in this
 * kernel - the screen is truecolour and 3.x's sixteen colours are painted
 * into it directly. So the table would be read as colours it is not, and
 * the picture would come out in whatever those bytes happened to mean.
 * Refused, and named, which is the only answer that leads anywhere.
 */
static int usable(UINT usage)
{
    if (usage == DIB_PAL_COLORS)
        return refuse(7, "DIB_PAL_COLORS, which wants a logical palette "
                      "this kernel does not have", usage);
    return 1;
}

HBITMAP CreateDIBitmap(HDC hdc, const void *bmih, DWORD init,
                       const void *bits, const void *bmi, UINT usage)
{
    struct dib shape, src;
    struct gdi_obj *o;
    HBITMAP bm;
    void *owned = 0;
    int y, x;

    if (!bmih) return 0;
    if (!usable(usage)) return 0;

    /*
     * **THE SIZE COMES FROM ONE HEADER AND THE BITS FROM ANOTHER.** They
     * are almost always the same structure, and the API keeps them apart
     * because they need not be: the first says how big a bitmap to make,
     * the second describes the picture being poured into it.
     */
    if (!parse(bmih, DIB_REACH, &shape, 1)) return 0;

    bm = CreateCompatibleBitmap(hdc, shape.w, shape.h);
    if (!bm) return 0;

    /*
     * **WITHOUT CBM_INIT THE BITS ARE NOT READ AT ALL**, and that is a
     * real use rather than a corner: a program makes an empty bitmap of
     * the right shape and then fills it with SetDIBits or by selecting
     * it into a memory DC. Quietly reading lpvBits anyway would be
     * reading whatever the caller happened to have there.
     */
    if (!(init & CBM_INIT) || !bits || !bmi) return bm;

    if (!parse(bmi, DIB_REACH, &src, 1)) return bm;

    o = obj_get(bm, OBJ_BITMAP);
    if (!o) return bm;

    bits = bits_of(&src, bits, &owned);
    if (!bits) return bm;

    for (y = 0; y < shape.h && y < src.h; y++) {
        const uint8_t *row = dib_row(&src, bits, y);
        uint32_t *dst = o->u.bitmap.surf.bits
                      + (uint32_t)y * (uint32_t)o->u.bitmap.surf.pitch;

        for (x = 0; x < shape.w && x < src.w; x++)
            dst[x] = dib_pixel(&src, row, x);
    }

    if (owned) kfree(owned);
    return bm;
}

/*
 * **THE BITS POINTER IS NOT THE END OF THE COLOUR TABLE**, and WINMINE
 * is what proves it. Its digit strip is one 13x276 resource holding
 * eleven 13x23 digits, and it draws one of them by passing lpvBits into
 * the MIDDLE of that resource with cScanLines set to 23 - the header
 * still describes the whole strip. So a reader that computes the bits
 * from the header instead of taking the pointer it was given draws the
 * same digit every time.
 *
 * **AND DIB COORDINATES ARE BOTTOM-UP THROUGHOUT**, ySrc included. The
 * buffer holds scan lines `start` to `start + scans`, counted from the
 * BOTTOM, with the lowest one first; the destination row `v` wants scan
 * line `ySrc + cy - 1 - v`. Reading ySrc as a top-down row instead is
 * the mistake that makes WINMINE's call ask for scan lines 253 to 275 of
 * a buffer that holds 0 to 22, and draw nothing whatever.
 */
int SetDIBitsToDevice(HDC hdc, int x, int y, int cx, int cy,
                      int sx, int sy, UINT start, UINT scans,
                      const void *bits, const void *bmi, UINT usage)
{
    struct dc *d = dc_get(hdc);
    struct dib s;
    void *owned;
    int v, u, drawn = 0;

    if (!d || !bits || !bmi) return 0;
    if (!usable(usage)) return 0;
    if (!parse(bmi, DIB_REACH, &s, 1)) return 0;
    if (cx <= 0 || cy <= 0 || scans == 0) return 0;

    /*
     * A printer takes the picture whole, through StretchDIBits, which
     * turns it into a bitmap and blits it - the path the printer prints
     * a bitmap by. The source rectangle is counted from the bottom in a
     * DIB, as everywhere here.
     */
    if (d->pr) {
        if (start != 0 || (int)scans < s.h) return 0;
        return StretchDIBits(hdc, x, y, cx, cy, sx,
                             s.topdown ? sy : s.h - sy - cy, cx, cy,
                             bits, bmi, usage, SRCCOPY) ? (int)scans : 0;
    }

    /* An RLE picture is the whole picture, whatever the scan range says,
       so once unpacked it holds every scan line from the bottom. */
    bits = bits_of(&s, bits, &owned);
    if (!bits) return 0;
    if (owned) { start = 0; scans = (UINT)s.h; }

    for (v = 0; v < cy; v++) {
        const uint8_t *row;
        int scan = s.topdown ? (sy + v) : (sy + cy - 1 - v);

        if (scan < (int)start || scan >= (int)(start + scans)) continue;
        if (scan < 0 || scan >= s.h) continue;

        /* The buffer holds only the scan lines it was told to, in stored
           order, so the row inside it is measured from `start`. */
        row = (const uint8_t *)bits
            + (uint32_t)(scan - (int)start) * s.stride;

        for (u = 0; u < cx; u++) {
            int col = sx + u;

            if (col < 0 || col >= s.w) continue;
            dc_plot_copy(d, x + u, y + v, dib_pixel(&s, row, col));
        }
        drawn++;
    }

    if (owned) kfree(owned);
    return drawn;
}

/* ------------------------------------------------------------------ */
/* SetDIBits and GetDIBits                                             */
/* ------------------------------------------------------------------ */

/*
 * **THE PAIR THAT MOVES PIXELS BETWEEN A DIB AND A BITMAP**, which is
 * what `CreateDIBitmap`'s note above meant by "a program makes an empty
 * bitmap of the right shape and then fills it with SetDIBits".
 *
 * **uStartScan IS COUNTED FROM THE BOTTOM**, which is the trap 16.14
 * recorded for SetDIBitsToDevice and is the same one here: a DIB's scan
 * line zero is the bottom row of the picture unless the height is
 * negative. So the buffer's first row is scan line `start`, which is
 * picture row `h - 1 - start` counted from the top - and reading it as a
 * top-down row asks for lines past the end of a buffer that has them at
 * the other end.
 *
 * The count is the number of lines actually moved, which is what the
 * caller checks: a program that asked for more than the bitmap has gets
 * the truth rather than a refusal.
 */
static int dib_line_top(const struct dib *d, uint32_t scan)
{
    return d->topdown ? (int)scan : d->h - 1 - (int)scan;
}

int SetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT lines,
              const void *bits, const void *bmi, UINT usage)
{
    struct dib src;
    struct gdi_obj *o;
    const uint8_t *buf;
    void *owned;
    UINT i;
    int moved = 0;

    (void)hdc;
    if (!bits || !bmi || !usable(usage)) return 0;
    if (!parse(bmi, DIB_REACH, &src, 1)) return 0;

    o = obj_get(hbm, OBJ_BITMAP);
    if (!o || !o->u.bitmap.surf.bits) return 0;

    buf = (const uint8_t *)bits_of(&src, bits, &owned);
    if (!buf) return 0;
    if (owned) { start = 0; lines = (UINT)src.h; }

    for (i = 0; i < lines; i++) {
        int top = dib_line_top(&src, start + i);
        const uint8_t *row = buf + (uint32_t)i * src.stride;
        uint32_t *dst;
        int x;

        if (top < 0 || top >= o->u.bitmap.surf.h) continue;

        dst = o->u.bitmap.surf.bits
            + (uint32_t)top * (uint32_t)o->u.bitmap.surf.pitch;
        for (x = 0; x < src.w && x < o->u.bitmap.surf.w; x++)
            dst[x] = dib_pixel(&src, row, x);
        moved++;
    }

    if (owned) kfree(owned);
    return moved;
}

/*
 * **THE WAY BACK IS NOT THE WAY OUT REVERSED**, because a surface holds
 * a device pixel and a DIB may want four bits. At 24 bits the answer is
 * exact; below that the caller's own colour table is searched for the
 * nearest entry, which is what Windows did and is the only thing that
 * can be done - the information is simply not there to be kept.
 */
static int nearest_index(const struct dib *d, uint32_t dev)
{
    int best = 0, i;
    long bestd = -1;
    int r = (int)((dev >> 16) & 0xFF);
    int g = (int)((dev >> 8) & 0xFF);
    int b = (int)(dev & 0xFF);

    for (i = 0; i < d->pal_count; i++) {
        const uint8_t *e = d->pal + (uint32_t)i * (uint32_t)d->pal_stride;
        long dr = r - (int)e[2], dg = g - (int)e[1], db = b - (int)e[0];
        long dist = dr * dr + dg * dg + db * db;

        if (bestd < 0 || dist < bestd) { bestd = dist; best = i; }
    }
    return best;
}

static void put_index(const struct dib *d, uint8_t *row, int x, int idx)
{
    switch (d->bits) {
    case 1:
        if (idx) row[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
        else     row[x >> 3] &= (uint8_t)~(0x80 >> (x & 7));
        break;
    case 4:
        /* The HIGH nibble is the LEFT pixel, which is the rule 16.14 had
           to get right in the other direction. */
        if (x & 1) row[x >> 1] = (uint8_t)((row[x >> 1] & 0xF0) | (idx & 0x0F));
        else       row[x >> 1] = (uint8_t)((row[x >> 1] & 0x0F)
                                           | ((idx & 0x0F) << 4));
        break;
    default:
        row[x] = (uint8_t)idx;
        break;
    }
}

/*
 * **THE COLOUR TABLE IS WHAT GetDIBits WRITES, NOT WHAT IT READS.** A
 * device bitmap here has no palette of its own, so a request for one,
 * four or eight bits a pixel is answered in a fixed table: black and
 * white, the sixteen VGA colours, or those sixteen and a colour cube
 * and a grey ramp. The pixels are then matched to it - the caller's own
 * table had whatever its buffer held.
 */
static void fill_table(uint8_t *h, unsigned bits)
{
    uint8_t *e = h + 40;
    unsigned n = 1u << bits, i;

    for (i = 0; i < n; i++, e += 4) {
        uint32_t c;

        if (bits == 1)       c = i ? 0xFFFFFFu : 0;
        else if (i < 16)     c = g_icon_palette[i];
        else if (i < 232) {
            unsigned k = i - 16, r = k % 6, g = (k / 6) % 6, b = k / 36;
            c = (r * 51u) | ((g * 51u) << 8) | ((b * 51u) << 16);
        } else {
            unsigned v = (i - 232) * 255u / 23u;
            c = v | (v << 8) | (v << 16);
        }
        e[0] = (uint8_t)(c >> 16);      /* blue */
        e[1] = (uint8_t)(c >> 8);
        e[2] = (uint8_t)c;              /* red */
        e[3] = 0;
    }
    h[32] = h[33] = h[34] = h[35] = 0;  /* biClrUsed: all of them */
}

int GetDIBits(HDC hdc, HBITMAP hbm, UINT start, UINT lines,
              void *bits, void *bmi, UINT usage)
{
    struct dib dst;
    struct gdi_obj *o;
    uint8_t *buf = (uint8_t *)bits;
    UINT i;
    int moved = 0;

    (void)hdc;
    if (!bmi || !usable(usage)) return 0;

    o = obj_get(hbm, OBJ_BITMAP);
    if (!o || !o->u.bitmap.surf.bits) return 0;

    /*
     * **A NULL BUFFER MEANS "DESCRIBE IT", NOT "DO NOTHING".** That is
     * how a program finds out what shape a bitmap is before it allocates
     * room for the pixels, and it is the first of the two calls every
     * caller makes. Only the fields it asked about are written: the
     * caller supplied the header and may have filled in the rest.
     */
    /*
     * **A DEPTH THE CALLER ASKED FOR IS KEPT.** Zero asks what the
     * bitmap is, which is 24 here; anything else is the format the
     * caller is about to allocate for, and biSizeImage is filled in for
     * THAT. PowerPoint 4 asks for 4 bits, sized its buffer from the
     * answer - and this wrote 24 back over its request, so the second
     * call poured 33K of 24-bit pixels into 5.8K and over the kernel's
     * own heap.
     */
    if (!buf) {
        uint8_t *h = (uint8_t *)bmi;
        uint32_t size = (uint32_t)h[0] | ((uint32_t)h[1] << 8)
                      | ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 24);
        unsigned want = (unsigned)(h[14] | (h[15] << 8));
        uint32_t stride, img;

        if (size < 40) return 0;        /* a core header has no room */
        if (want != 1 && want != 4 && want != 8 && want != 16 && want != 24)
            want = 24;
        h[4] = (uint8_t)(o->u.bitmap.surf.w & 0xFF);
        h[5] = (uint8_t)((o->u.bitmap.surf.w >> 8) & 0xFF);
        h[6] = h[7] = 0;
        h[8] = (uint8_t)(o->u.bitmap.surf.h & 0xFF);
        h[9] = (uint8_t)((o->u.bitmap.surf.h >> 8) & 0xFF);
        h[10] = h[11] = 0;
        h[12] = 1; h[13] = 0;           /* one plane, always */
        h[14] = (uint8_t)want; h[15] = 0;
        h[16] = h[17] = h[18] = h[19] = 0;      /* BI_RGB */
        stride = (((uint32_t)o->u.bitmap.surf.w * want + 31u) / 32u) * 4u;
        img = stride * (uint32_t)o->u.bitmap.surf.h;
        h[20] = (uint8_t)img;         h[21] = (uint8_t)(img >> 8);
        h[22] = (uint8_t)(img >> 16); h[23] = (uint8_t)(img >> 24);
        if (want <= 8 && usage == DIB_RGB_COLORS) fill_table(h, want);
        return o->u.bitmap.surf.h;
    }

    {
        uint8_t *h = (uint8_t *)bmi;
        unsigned want = (unsigned)(h[14] | (h[15] << 8));

        if (h[0] == 40 && !h[1] && (want == 1 || want == 4 || want == 8)
            && usage == DIB_RGB_COLORS)
            fill_table(h, want);
    }

    if (!dib_parse(bmi, DIB_REACH, &dst)) return 0;

    for (i = 0; i < lines; i++) {
        int top = dib_line_top(&dst, start + i);
        uint8_t *row = buf + (uint32_t)i * dst.stride;
        const uint32_t *src;
        int x;

        if (top < 0 || top >= o->u.bitmap.surf.h) continue;

        src = o->u.bitmap.surf.bits
            + (uint32_t)top * (uint32_t)o->u.bitmap.surf.pitch;

        for (x = 0; x < dst.w && x < o->u.bitmap.surf.w; x++) {
            uint32_t dev = src[x];

            if (dst.bits == 16) {
                unsigned w = (unsigned)(((dev >> 19) & 31) << 10
                           | ((dev >> 11) & 31) << 5 | ((dev >> 3) & 31));

                row[x * 2] = (uint8_t)w;
                row[x * 2 + 1] = (uint8_t)(w >> 8);
            } else if (dst.bits == 24) {
                row[x * 3 + 0] = (uint8_t)(dev & 0xFF);         /* blue */
                row[x * 3 + 1] = (uint8_t)((dev >> 8) & 0xFF);
                row[x * 3 + 2] = (uint8_t)((dev >> 16) & 0xFF);
            } else if (dst.pal_count) {
                put_index(&dst, row, x, nearest_index(&dst, dev));
            } else {
                put_index(&dst, row, x, dev ? 1 : 0);
            }
        }
        moved++;
    }

    return moved;
}

/*
 * **StretchDIBits IS CreateDIBitmap AND A STRETCHED BLIT**, which is why
 * it is six lines rather than a second decoder: everything it has to do
 * about the DIB is what CreateDIBitmap already does, and everything it
 * has to do about the stretch is what blt.c already does.
 *
 * It is here because METAFILES need it. META_STRETCHDIB is how a
 * recorded picture carries a photograph, and PRINTMAN.EXE's own page
 * carries one - 1607 words of it. 16.14 left this entry point out because
 * nothing on the desktop imported it; what wanted it turned out not to
 * be a program at all but a record inside a file.
 *
 * **A NULL `lpBits` MEANS THE BITS FOLLOW THE COLOUR TABLE**, which is
 * the form a metafile stores: one blob, header, palette and pixels, and
 * `head_bytes` is where the third begins.
 */
int StretchDIBits(HDC hdc, int xd, int yd, int wd, int hd,
                  int xs, int ys, int ws, int hs,
                  const void *bits, const void *bmi, UINT usage, DWORD rop)
{
    struct dib d;
    HBITMAP bm;
    HDC mem;
    int ok;

    if (!bmi) return 0;
    if (!parse(bmi, DIB_REACH, &d, 1)) return 0;
    if (!bits) bits = (const uint8_t *)bmi + d.head_bytes;

    bm = CreateDIBitmap(hdc, bmi, CBM_INIT, bits, bmi, usage);
    if (!bm) return 0;

    mem = CreateCompatibleDC(hdc);
    if (!mem) { DeleteObject((HGDIOBJ)bm); return 0; }
    SelectObject(mem, (HGDIOBJ)bm);

    ok = StretchBlt(hdc, xd, yd, wd, hd, mem, xs, ys, ws, hs, rop);

    DeleteDC(mem);
    DeleteObject((HGDIOBJ)bm);
    return ok ? (hs < 0 ? -hs : hs) : 0;
}

/* ------------------------------------------------------------------ */

/*
 * **RLE, CHECKED AGAINST STREAMS ENCODED BY HAND**, each escape at least
 * once: a run, a literal with its WORD pad, an end of line, a jump and
 * an end of picture, in both depths - and a stream cut short by its own
 * biSizeImage, which must stop rather than read on. Bit 5 goes through
 * CreateDIBitmap, so the unpacking is checked where a program meets it,
 * bottom row first.
 */
void dib_selftest(void)
{
    static const uint8_t rle8[] = {
        0x03, 0x05, 0x00, 0x00,                         /* 5 5 5, EOL   */
        0x00, 0x03, 0x07, 0x08, 0x09, 0x00,             /* 7 8 9 + pad  */
        0x01, 0x0A, 0x00, 0x00,                         /* 10, EOL      */
        0x00, 0x02, 0x01, 0x00, 0x01, 0x0B,             /* jump 1, 11   */
        0x00, 0x01,
    };
    static const uint8_t want8[12] = { 5,5,5,0, 7,8,9,10, 0,11,0,0 };
    static const uint8_t rle4[] = {
        0x04, 0x12, 0x00, 0x00,                         /* 1 2 1 2, EOL */
        0x00, 0x03, 0x34, 0x50,                         /* 3 4 5        */
        0x02, 0x66, 0x00, 0x01,                         /* 6 6, end     */
    };
    static const uint8_t want4[8] = { 0x12,0x12,0x00,0x00, 0x34,0x56,0x60,0 };
    static uint8_t bmi[40 + 16 * 4 + sizeof rle8];
    struct dib d, p;
    struct gdi_obj *o;
    uint8_t *out;
    HBITMAP bm;
    unsigned i, bits = 0, ok;

    /* 0 RLE8 */
    d.w = 4; d.h = 3; d.bits = 8; d.comp = BI_RLE8; d.topdown = 0;
    d.stride = 4; d.size_image = sizeof rle8;
    out = rle_unpack(&d, rle8);
    for (ok = out != 0, i = 0; ok && i < 12; i++) ok = out[i] == want8[i];
    if (ok) bits |= 1 << 0;
    if (out) kfree(out);

    /* 1 RLE4, where a run alternates its two nibbles */
    d.w = 5; d.h = 2; d.bits = 4; d.comp = BI_RLE4;
    d.stride = 4; d.size_image = sizeof rle4;
    out = rle_unpack(&d, rle4);
    for (ok = out != 0, i = 0; ok && i < 8; i++) ok = out[i] == want4[i];
    if (ok) bits |= 1 << 1;
    if (out) kfree(out);

    /* 2 A stream shorter than it claims stops at what it was given */
    d.w = 4; d.h = 3; d.bits = 8; d.comp = BI_RLE8;
    d.stride = 4; d.size_image = 4;
    out = rle_unpack(&d, rle8);
    for (ok = out != 0, i = 0; ok && i < 12; i++)
        ok = out[i] == (i < 3 ? 5 : 0);
    if (ok) bits |= 1 << 2;
    if (out) kfree(out);

    /* A header for the last three: 4x3, eight bits, RLE8, sixteen
       colours each of which is its own index in blue. */
    bmi[0] = 40; bmi[4] = 4; bmi[8] = 3; bmi[12] = 1; bmi[14] = 8;
    bmi[16] = BI_RLE8; bmi[20] = sizeof rle8; bmi[32] = 16;
    for (i = 0; i < 16; i++) bmi[40 + i * 4] = (uint8_t)i;
    for (i = 0; i < sizeof rle8; i++) bmi[40 + 64 + i] = rle8[i];

    /* 3 The parser that reads rows in place refuses it */
    if (!dib_parse(bmi, sizeof bmi, &p)) bits |= 1 << 3;

    /* 4 and the one that hands it on accepts it */
    if (dib_parse_any(bmi, sizeof bmi, &p) && p.comp == BI_RLE8
        && p.head_bytes == 40 + 64) bits |= 1 << 4;

    /* 5 CreateDIBitmap: the top row of the picture is the LAST stored
         line, 0 11 0 0, and the bottom is 5 5 5 0. */
    bm = CreateDIBitmap(0, bmi, CBM_INIT, bmi + 40 + 64, bmi,
                        DIB_RGB_COLORS);
    o = bm ? obj_get(bm, OBJ_BITMAP) : 0;
    if (o && o->u.bitmap.surf.bits) {
        const uint32_t *s = o->u.bitmap.surf.bits;
        uint32_t pitch = (uint32_t)o->u.bitmap.surf.pitch;
        if (s[1] == 11 && s[0] == 0 && s[2 * pitch] == 5
            && s[2 * pitch + 3] == 0 && s[pitch + 3] == 10)
            bits |= 1 << 5;
    }
    if (bm) DeleteObject((HGDIOBJ)bm);

    kprintf(bits == 63 ? "dib: selftest OK, %u of %u\n"
                       : "dib: selftest WRONG, %u of %u\n", bits, 63u);
}
