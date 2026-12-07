/*
 * blt.c - PatBlt, BitBlt and StretchBlt.
 *
 * **THE MIDDLE BYTE OF A ROP CODE IS ITS TRUTH TABLE**, and that one fact
 * replaces everything this file used to say.
 *
 * Milestone 4 handled seven named operations as special cases and refused
 * the rest, with a comment saying the general engine was "the right answer
 * eventually, and the wrong one now, because six cases cover everything
 * the shell and the chrome ever ask for". That was true for twelve
 * milestones and stopped being true the first time a shipped application
 * drew a picture with a hole in it: SOL.EXE puts a card on the table by
 * ANDing its mask down and ORing its face into the hole, which is SRCAND
 * and SRCPAINT and is how EVERY program of the era drew anything
 * transparent. The log said "PatBlt cannot do rop 0x008800c6" four times
 * per card.
 *
 * Adding two more cases would have been the wrong repair, because the
 * general engine is SMALLER than the list it replaces. A ternary ROP is
 * an 8-bit truth table indexed by (pattern, source, destination), so the
 * whole of it is eight minterms:
 *
 *      index = P*4 + S*2 + D,  result = (table >> index) & 1
 *
 * and the named constants fall out of it rather than being encoded.
 * 0xCC is S, 0xF0 is P, 0x55 is ~D, 0x88 is S&D, 0xEE is S|D, 0x66 is
 * S^D, 0x5A is P^D. Each of those was checked against the constant in
 * gdi.h rather than assumed, which is what makes the table trustworthy:
 * a truth table that is wrong in one row draws something plausible.
 *
 * It works a whole word at a time rather than a bit at a time, because a
 * ROP is defined bitwise over the pixel and these are 24-bit pixels: each
 * minterm is an AND of three whole words and the result is their OR.
 *
 * **WHICH OPERANDS A ROP READS IS DERIVED FROM THE TABLE, NOT LISTED.**
 * A ROP uses the source exactly when some pair of table entries differing
 * only in S differ in value, and the same for the pattern and the
 * destination. That is what decides whether BitBlt needs a source DC at
 * all, and it cannot drift out of step with the operation the way a
 * hand-written list of names would.
 */

#include "gdiobj.h"
#include "prdc.h"
#include "metafile.h"
#include "serial.h"

#define WHITE_DEV 0x00FFFFFFu

/*
 * **A BLIT BETWEEN A MONOCHROME BITMAP AND A COLOUR ONE CONVERTS, AND
 * EACH DIRECTION READS A DIFFERENT DC.** Monochrome onto colour: black is
 * the destination's text colour and white its background colour. Colour
 * onto monochrome: a pixel that IS the source DC's background colour
 * becomes white and every other pixel black - which is how every toolbar
 * of the era made its masks, setting the background to the glyph strip's
 * key colour and blitting the strip into a one-bit bitmap.
 *
 * The second direction was missing, so a mask kept the strip's colours
 * and a later read took any pixel that was not black as white: Word's
 * blue Undo and Redo arrows and Cut's scissor handles came out as
 * nothing, and every other coloured pixel kept only its green.
 *
 * A brush into a monochrome bitmap is the third case: realized as the
 * nearer of black and white.
 */
struct blt_conv {
    int      to_color, to_mono, dmono;
    uint32_t fg, bg, key;
};

static void conv_setup(struct blt_conv *cv, struct dc *d, struct dc *s)
{
    struct gdi_obj *sb = s && s->is_memory ? obj_get(s->bitmap, OBJ_BITMAP)
                                           : NULL;
    struct gdi_obj *db = d->is_memory ? obj_get(d->bitmap, OBJ_BITMAP)
                                      : NULL;
    int smono = sb && sb->u.bitmap.mono, dmono = db && db->u.bitmap.mono;

    cv->to_color = smono && !dmono;
    cv->to_mono  = dmono && !smono;
    cv->dmono    = dmono;
    cv->fg  = dev_from_colorref(d->text_color);
    cv->bg  = dev_from_colorref(d->bk_color);
    cv->key = s ? dev_from_colorref(s->bk_color) & WHITE_DEV : 0;
}

static uint32_t conv_src(const struct blt_conv *cv, uint32_t v)
{
    if (cv->to_color) return (v & WHITE_DEV) ? cv->bg : cv->fg;
    if (cv->to_mono)  return (v & WHITE_DEV) == cv->key ? WHITE_DEV : 0;
    return v;
}

static uint32_t conv_pat(const struct blt_conv *cv, uint32_t v)
{
    uint32_t r = (v >> 16) & 0xFF, g = (v >> 8) & 0xFF, b = v & 0xFF;

    if (!cv->dmono) return v;
    return (r * 30 + g * 59 + b * 11) >= 128 * 100 ? WHITE_DEV : 0;
}

/* The truth table, and what it depends on. The masks pick out the table
   entries with that operand clear; shifting brings the matching entries
   with it set into line, so a difference means the operand matters. */
static uint8_t rop_table(DWORD rop)   { return (uint8_t)((rop >> 16) & 0xFF); }
static int rop_uses_pat(uint8_t t)    { return ((t >> 4) & 0x0F) != (t & 0x0F); }
static int rop_uses_src(uint8_t t)    { return ((t >> 2) & 0x33) != (t & 0x33); }
static int rop_uses_dst(uint8_t t)    { return ((t >> 1) & 0x55) != (t & 0x55); }

static uint32_t rop3(uint8_t t, uint32_t p, uint32_t s, uint32_t d)
{
    uint32_t np = ~p, ns = ~s, nd = ~d, out = 0;

    if (t & 0x01) out |= np & ns & nd;
    if (t & 0x02) out |= np & ns & d;
    if (t & 0x04) out |= np & s  & nd;
    if (t & 0x08) out |= np & s  & d;
    if (t & 0x10) out |= p  & ns & nd;
    if (t & 0x20) out |= p  & ns & d;
    if (t & 0x40) out |= p  & s  & nd;
    if (t & 0x80) out |= p  & s  & d;
    return out;
}

/*
 * Clip a blit to both surfaces and to the destination's clip rectangle,
 * adjusting the source origin by however much the destination lost off its
 * top and left. Getting this wrong shifts the image rather than failing,
 * which is why it is done once here instead of in each caller.
 */
static int clip_blt(struct dc *dst, int *x, int *y, int *w, int *h,
                    struct dc *src, int *sx, int *sy)
{
    int dx, dy;

    /* The clip rectangle is in device coordinates and these are logical,
       so the clip is brought into logical space rather than the other way
       round: the rectangle being clipped is what the caller will index. */
    int cl = dst->clip.left   - dst->org.x - dst->dev.x;
    int ct = dst->clip.top    - dst->org.y - dst->dev.y;
    int cr = dst->clip.right  - dst->org.x - dst->dev.x;
    int cb = dst->clip.bottom - dst->org.y - dst->dev.y;

    if (*w <= 0 || *h <= 0) return 0;

    dx = cl - *x;
    if (dx > 0) { *x += dx; *w -= dx; if (src) *sx += dx; }
    dy = ct - *y;
    if (dy > 0) { *y += dy; *h -= dy; if (src) *sy += dy; }

    if (*x + *w > cr) *w = cr - *x;
    if (*y + *h > cb) *h = cb - *y;

    if (src) {
        int smaxx = src->surf.w - src->org.x - src->dev.x;
        int smaxy = src->surf.h - src->org.y - src->dev.y;

        if (*sx + src->org.x + src->dev.x < 0) { *x -= *sx; *w += *sx; *sx = 0; }
        if (*sy + src->org.y + src->dev.y < 0) { *y -= *sy; *h += *sy; *sy = 0; }
        if (*sx + *w > smaxx) *w = smaxx - *sx;
        if (*sy + *h > smaxy) *h = smaxy - *sy;
    }

    return (*w > 0 && *h > 0);
}

int PatBlt(HDC hdc, int x, int y, int w, int h, DWORD rop)
{
    struct dc *d = dc_get(hdc);
    struct gdi_obj *brush;
    uint8_t t = rop_table(rop);
    int row, col, want_pat, want_dst;

    if (!d) return 0;

    if (d->meta) {
        uint16_t p[6];

        p[0] = (uint16_t)rop;         p[1] = (uint16_t)(rop >> 16);
        p[2] = (uint16_t)h;           p[3] = (uint16_t)w;
        p[4] = (uint16_t)y;           p[5] = (uint16_t)x;
        meta_record(d->meta, META_PATBLT, p, 6);
        return 1;
    }
    if (d->pr_vec) return prdc_patblt(d, x, y, w, h, rop);

    /*
     * A ROP that reads the source has no source here, which is the one
     * thing PatBlt genuinely cannot do rather than a gap in a list.
     */
    if (rop_uses_src(t)) {
        kprintf("gdi: PatBlt has no source for rop 0x%08x\n", (uint32_t)rop);
        return 0;
    }
    if (!clip_blt(d, &x, &y, &w, &h, NULL, NULL, NULL)) return 1;

    brush = obj_get(d->brush, OBJ_BRUSH);
    want_pat = rop_uses_pat(t);
    want_dst = rop_uses_dst(t);

    for (row = 0; row < h; row++) {
        for (col = 0; col < w; col++) {
            int px = x + col, py = y + row;
            uint32_t pat = 0, dstv = 0;

            if (want_pat) {
                int32_t b = brush_pixel(d, brush, px, py);

                if (b < 0) continue;            /* hollow brush, or a gap */
                pat = (uint32_t)b;
            }
            if (want_dst) dstv = dc_peek(d, px, py);

            dc_plot_copy(d, px, py, rop3(t, pat, 0, dstv) & WHITE_DEV);
        }
    }
    return 1;
}

/*
 * A source rectangle as RGB bytes, top row first, the way it would have
 * been copied onto `d`: a monochrome bitmap's black and white become the
 * destination's text and background colours. For the printer, which
 * prints a blit as a picture rather than copying pixels. Coordinates are
 * the source DC's logical ones; what lies off its surface is white.
 */
int blt_src_rgb(struct dc *d, struct dc *s, int sx, int sy, int sw, int sh,
                uint8_t *rgb)
{
    struct blt_conv cv;
    int r, c;

    conv_setup(&cv, d, s);
    for (r = 0; r < sh; r++)
        for (c = 0; c < sw; c++) {
            int x = sx + c + s->org.x + s->dev.x;
            int y = sy + r + s->org.y + s->dev.y;
            uint32_t v = WHITE_DEV;
            uint8_t *o = rgb + (r * sw + c) * 3;

            if (x >= 0 && y >= 0 && x < s->surf.w && y < s->surf.h)
                v = conv_src(&cv, s->surf.bits[y * s->surf.pitch + x]);
            o[0] = (uint8_t)(v >> 16);
            o[1] = (uint8_t)(v >> 8);
            o[2] = (uint8_t)v;
        }
    return 1;
}

int BitBlt(HDC hdcDst, int x, int y, int w, int h,
           HDC hdcSrc, int sx, int sy, DWORD rop)
{
    struct dc *d = dc_get(hdcDst);
    struct dc *s;
    struct gdi_obj *brush;
    uint8_t t = rop_table(rop);
    int row, col, overlap, rev_rows, rev_cols, want_pat, want_dst;
    struct blt_conv cv;

    if (!d) return 0;

    if (!rop_uses_src(t))
        return PatBlt(hdcDst, x, y, w, h, rop);

    s = dc_get(hdcSrc);
    if (d->pr_vec) return prdc_blt(d, x, y, w, h, s, sx, sy, w, h, rop);
    if (!s || !s->surf.bits || !d->surf.bits) return 0;
    if (!clip_blt(d, &x, &y, &w, &h, s, &sx, &sy)) return 1;

    brush = obj_get(d->brush, OBJ_BRUSH);
    want_pat = rop_uses_pat(t);
    want_dst = rop_uses_dst(t);

    conv_setup(&cv, d, s);

    /*
     * Copying within one surface where the rectangles overlap has to run in
     * the direction that reads each pixel before it is overwritten, and the
     * two axes are decided separately: scrolling sideways needs the columns
     * reversed even though the rows are not. Getting it wrong smears the
     * overlapping band instead of moving it.
     */
    overlap = (s->surf.bits == d->surf.bits)
              && !(x + w <= sx || sx + w <= x || y + h <= sy || sy + h <= y);
    rev_rows = overlap && y > sy;
    rev_cols = overlap && x > sx;

    for (row = 0; row < h; row++) {
        int r = rev_rows ? h - 1 - row : row;

        for (col = 0; col < w; col++) {
            int c = rev_cols ? w - 1 - col : col;
            uint32_t srcv, out;

            /* The source is read, not drawn on, so only its surface bounds
               apply. A clip rectangle set on the source DC restricts what
               can be drawn there, not what can be copied out of it. */
            int ssx = sx + c + s->org.x + s->dev.x;
            int ssy = sy + r + s->org.y + s->dev.y;
            uint32_t pat = 0, dstv = 0;

            if (ssx < 0 || ssy < 0 || ssx >= s->surf.w || ssy >= s->surf.h)
                continue;
            srcv = s->surf.bits[ssy * s->surf.pitch + ssx];
            srcv = conv_src(&cv, srcv);

            if (want_pat) {
                int32_t b = brush_pixel(d, brush, x + c, y + r);

                if (b < 0) continue;
                pat = conv_pat(&cv, (uint32_t)b);
            }
            if (want_dst) dstv = dc_peek(d, x + c, y + r);

            out = rop3(t, pat, srcv, dstv);
            dc_plot_copy(d, x + c, y + r, out & WHITE_DEV);
        }
    }
    return 1;
}


/*
 * **StretchBlt IS BitBlt WITH TWO SIZES**, and the only real decision in
 * it is what happens when the source is larger than the destination.
 *
 * NEAREST NEIGHBOUR, deliberately. GDI of the era had three modes -
 * BLACKONWHITE, WHITEONBLACK and COLORONCOLOR - which decided how rows
 * and columns being THROWN AWAY were combined with the ones kept, and
 * all three were chosen so that a monochrome image shrinking did not
 * lose its thin black lines. This system has no palette and one clip
 * rectangle; picking the pixel the arithmetic lands on is what
 * COLORONCOLOR means, is what a colour image wants, and is the only one
 * of the three that needs no decision about which colour wins.
 *
 * The mapping is computed per destination pixel rather than by stepping
 * an accumulator, so a run of rounding does not drift across a wide
 * blit - and a NEGATIVE width or height mirrors, which is not a
 * curiosity: it is how a program of the era flipped a bitmap, there
 * being no other call that would.
 */
int StretchBlt(HDC hdcDst, int x, int y, int w, int h,
               HDC hdcSrc, int sx, int sy, int sw, int sh, DWORD rop)
{
    struct dc *d = dc_get(hdcDst);
    struct dc *s;
    struct gdi_obj *brush;
    uint8_t t = rop_table(rop);
    int row, col, want_pat, want_dst;
    int flip_x = 0, flip_y = 0;
    struct blt_conv cv;

    if (!d) return 0;

    if (!rop_uses_src(t))
        return PatBlt(hdcDst, x, y, w, h, rop);

    s = dc_get(hdcSrc);
    if (d->pr_vec) return prdc_blt(d, x, y, w, h, s, sx, sy, sw, sh, rop);
    if (!s || !s->surf.bits || !d->surf.bits) return 0;

    brush = obj_get(d->brush, OBJ_BRUSH);
    want_pat = rop_uses_pat(t);
    want_dst = rop_uses_dst(t);
    conv_setup(&cv, d, s);

    /* A negative extent means mirrored, on either side and either axis.
       Normalise the rectangles and remember which way round they were. */
    if (w < 0)  { x += w;  w = -w;   flip_x = !flip_x; }
    if (h < 0)  { y += h;  h = -h;   flip_y = !flip_y; }
    if (sw < 0) { sx += sw; sw = -sw; flip_x = !flip_x; }
    if (sh < 0) { sy += sh; sh = -sh; flip_y = !flip_y; }

    if (w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return 1;

    /*
     * Same size and no mirroring is exactly BitBlt, which knows about
     * overlapping rectangles and is what a program scrolling its own
     * window with StretchBlt depends on.
     */
    if (w == sw && h == sh && !flip_x && !flip_y)
        return BitBlt(hdcDst, x, y, w, h, hdcSrc, sx, sy, rop);

    for (row = 0; row < h; row++) {
        int dr = flip_y ? h - 1 - row : row;
        int ssy = sy + (int)(((long)dr * sh) / h) + s->org.y + s->dev.y;

        if (ssy < 0 || ssy >= s->surf.h) continue;

        for (col = 0; col < w; col++) {
            int dc_col = flip_x ? w - 1 - col : col;
            int ssx = sx + (int)(((long)dc_col * sw) / w) + s->org.x + s->dev.x;
            uint32_t srcv, out, pat = 0, dstv = 0;

            if (ssx < 0 || ssx >= s->surf.w) continue;
            srcv = conv_src(&cv, s->surf.bits[ssy * s->surf.pitch + ssx]);

            if (want_pat) {
                int32_t b = brush_pixel(d, brush, x + col, y + row);

                if (b < 0) continue;
                pat = conv_pat(&cv, (uint32_t)b);
            }
            if (want_dst) dstv = dc_peek(d, x + col, y + row);

            out = rop3(t, pat, srcv, dstv);
            dc_plot_copy(d, x + col, y + row, out & WHITE_DEV);
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* ScrollDC, milestone 16.36                                            */
/* ------------------------------------------------------------------ */

/*
 * **ScrollDC IS A BLIT OF A SURFACE ONTO ITSELF PLUS THE RECTANGLE IT
 * COULD NOT FILL**, and the second half is the half a caller cannot do
 * without: a program that scrolls has to know what to repaint, and
 * getting that rectangle wrong leaves a strip of the old picture behind
 * that nothing will ever draw over.
 *
 * `lprcScroll` bounds what moves and `lprcClip` bounds where it may
 * land, which is the difference between this and ScrollWindow - and is
 * why ScrollWindow now calls this rather than refusing its own two
 * rectangles, as it had since 16.15.
 *
 * **THE UPDATE RECTANGLE IS A BOUNDING BOX AND IS ALLOWED TO BE.** What
 * a scroll of both axes at once uncovers is an L, and the API returns a
 * RECT - so the answer is the box around it, which over-reports. That is
 * the safe direction: more is repainted than strictly needed, and a
 * caller that trusted a too-small rectangle would leave pixels behind.
 * For a pure horizontal or pure vertical scroll, which is every use of
 * it in the distribution, the box is exact.
 */
BOOL ScrollDC(HDC hdc, int dx, int dy, const RECT *scroll, const RECT *clip,
              HRGN update_rgn, RECT *update)
{
    struct dc *d = dc_get(hdc);
    RECT r, dst, bad;
    int copied;

    if (!d) return FALSE;

    /*
     * A NULL scroll rectangle is the whole of what the DC can reach.
     * The rectangles a caller passes are in LOGICAL coordinates and
     * `d->clip` is in device ones, so the default cannot be taken from
     * there - the surface's own size is what "all of it" means, and the
     * blit is clipped by the DC afterwards, which is what makes a loose
     * default safe rather than merely convenient.
     */
    if (scroll) {
        r = *scroll;
    } else {
        r.left = r.top = 0;
        r.right  = (int16_t)d->surf.w;
        r.bottom = (int16_t)d->surf.h;
    }
    if (clip) {
        if (clip->left   > r.left)   r.left   = clip->left;
        if (clip->top    > r.top)    r.top    = clip->top;
        if (clip->right  < r.right)  r.right  = clip->right;
        if (clip->bottom < r.bottom) r.bottom = clip->bottom;
    }

    if (r.right <= r.left || r.bottom <= r.top) {
        if (update) {
            update->left = update->top = 0;
            update->right = update->bottom = 0;
        }
        if (update_rgn) SetRectRgn(update_rgn, 0, 0, 0, 0);
        return FALSE;
    }

    /*
     * Where the contents land, bounded by where they came from - so a
     * scroll of more than the rectangle's own size moves everything off
     * the end and copies nothing, which the intersection produces by
     * itself rather than needing a case of its own.
     */
    dst.left   = (int16_t)(r.left   + dx);
    dst.top    = (int16_t)(r.top    + dy);
    dst.right  = (int16_t)(r.right  + dx);
    dst.bottom = (int16_t)(r.bottom + dy);
    if (dst.left   < r.left)   dst.left   = r.left;
    if (dst.top    < r.top)    dst.top    = r.top;
    if (dst.right  > r.right)  dst.right  = r.right;
    if (dst.bottom > r.bottom) dst.bottom = r.bottom;

    copied = (dst.right > dst.left && dst.bottom > dst.top);
    if (copied)
        BitBlt(hdc, dst.left, dst.top,
               dst.right - dst.left, dst.bottom - dst.top,
               hdc, dst.left - dx, dst.top - dy, SRCCOPY);

    /*
     * **THE UPDATE RECTANGLE IS THE BOX AROUND R MINUS THE PART THAT WAS
     * FILLED**, computed as the union of the four strips the destination
     * leaves behind. Doing it that way rather than by cases is what makes
     * it right for a scroll of both axes at once: R minus dst is an L, so
     * the strips ARE the set and the box around them is the tightest
     * rectangle that covers it.
     *
     * A rectangle is all the API can return, so a diagonal scroll
     * over-reports - which is the safe direction, because a caller that
     * trusted a too-small one would leave a strip of the old picture
     * behind that nothing ever paints over.
     */
    bad.left = bad.top = bad.right = bad.bottom = 0;
    if (!copied) {
        bad = r;
    } else {
        static const int NONE = 0x7FFF;
        int l = NONE, t = NONE, rr = -NONE, b = -NONE;
        RECT strip[4];
        int i;

        /* Above and below the destination, full width; and either side
           of it, over the rows the destination occupies. */
        strip[0].left = r.left;    strip[0].right  = r.right;
        strip[0].top  = r.top;     strip[0].bottom = dst.top;
        strip[1].left = r.left;    strip[1].right  = r.right;
        strip[1].top  = dst.bottom; strip[1].bottom = r.bottom;
        strip[2].left = r.left;    strip[2].right  = dst.left;
        strip[2].top  = dst.top;   strip[2].bottom = dst.bottom;
        strip[3].left = dst.right; strip[3].right  = r.right;
        strip[3].top  = dst.top;   strip[3].bottom = dst.bottom;

        for (i = 0; i < 4; i++) {
            if (strip[i].right <= strip[i].left) continue;
            if (strip[i].bottom <= strip[i].top) continue;
            if (strip[i].left   < l)  l  = strip[i].left;
            if (strip[i].top    < t)  t  = strip[i].top;
            if (strip[i].right  > rr) rr = strip[i].right;
            if (strip[i].bottom > b)  b  = strip[i].bottom;
        }
        if (l != NONE) {
            bad.left   = (int16_t)l;
            bad.top    = (int16_t)t;
            bad.right  = (int16_t)rr;
            bad.bottom = (int16_t)b;
        }
    }

    if (update) *update = bad;
    if (update_rgn)
        SetRectRgn(update_rgn, bad.left, bad.top, bad.right, bad.bottom);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* ScrollDC, checked against arithmetic                               */
/* ------------------------------------------------------------------ */

/*
 * **WHERE THE UPDATE RECTANGLE ENDS UP IS WHAT NOBODY CAN SEE.** The
 * pixels moving is visible; a strip reported one row short is a line of
 * the old picture that nothing ever paints over, and it looks like a
 * drawing bug in whatever was scrolled rather than like arithmetic here.
 *
 * So every rectangle below is worked out on paper and asserted: a 16 by
 * 16 surface, a marker pixel, and eight cases whose answers are
 * integers. The marker is what says the PIXELS went where the rectangle
 * says they did - a check on the rectangle alone would pass over a blit
 * that copied nothing.
 */
#define SD_N 16

static int sd_rect(const RECT *r, int l, int t, int rr, int b)
{
    return r->left == l && r->top == t && r->right == rr && r->bottom == b;
}

void scrolldc_selftest(void)
{
    HDC hdc = CreateCompatibleDC(0);
    HBITMAP bm = CreateCompatibleBitmap(0, SD_N, SD_N);
    HBRUSH white = GetStockObject(WHITE_BRUSH);
    const COLORREF MARK = RGB(255, 0, 0);
    RECT all, part, clip, bad;
    int score = 0;

    if (!hdc || !bm) {
        kprintf("gdi: SCROLLDC SELFTEST could not start\n");
        return;
    }
    SelectObject(hdc, bm);
    all.left = 0; all.top = 0; all.right = SD_N; all.bottom = SD_N;

    /*
     * 1 and 2. **A PURE VERTICAL SCROLL UNCOVERS A FULL-WIDTH STRIP**,
     *    and the box around it is exact: four rows off the top, so rows
     *    0 to 3 are what has to be repainted. And the marker moves down
     *    by four, which is what says the blit happened at all.
     */
    FillRect(hdc, &all, white);
    SetPixel(hdc, 5, 2, MARK);
    if (ScrollDC(hdc, 0, 4, NULL, NULL, 0, &bad)
        && sd_rect(&bad, 0, 0, SD_N, 4))            score |= 1 << 0;
    if (GetPixel(hdc, 5, 6) == MARK)                score |= 1 << 1;

    /* 3. And upwards, which uncovers the BOTTOM strip. */
    FillRect(hdc, &all, white);
    if (ScrollDC(hdc, 0, -4, NULL, NULL, 0, &bad)
        && sd_rect(&bad, 0, 12, SD_N, SD_N))        score |= 1 << 2;

    /* 4. A pure horizontal scroll uncovers a full-height strip. */
    if (ScrollDC(hdc, 3, 0, NULL, NULL, 0, &bad)
        && sd_rect(&bad, 0, 0, 3, SD_N))            score |= 1 << 3;

    /*
     * 5. **THE SCROLL RECTANGLE BOUNDS BOTH HALVES.** Inside an 8 by 8
     *    box at 4,4 a downward scroll of two uncovers rows 4 and 5 of
     *    that box and nothing outside it - so a caller that scrolls one
     *    pane of a window repaints one pane.
     */
    part.left = 4; part.top = 4; part.right = 12; part.bottom = 12;
    if (ScrollDC(hdc, 0, 2, &part, NULL, 0, &bad)
        && sd_rect(&bad, 4, 4, 12, 6))              score |= 1 << 4;

    /*
     * 6. **AND THE CLIP RECTANGLE NARROWS IT FURTHER**, which is the
     *    difference between this and ScrollWindow before 16.36: the two
     *    are intersected, so the answer is inside both.
     */
    clip.left = 6; clip.top = 0; clip.right = 10; clip.bottom = 16;
    if (ScrollDC(hdc, 0, 2, &part, &clip, 0, &bad)
        && sd_rect(&bad, 6, 4, 10, 6))              score |= 1 << 5;

    /*
     * 7. **A SCROLL OF MORE THAN THE RECTANGLE COPIES NOTHING AND
     *    UNCOVERS ALL OF IT.** No case is written for that; it falls out
     *    of the destination being bounded by the source.
     */
    if (ScrollDC(hdc, 0, SD_N + 4, NULL, NULL, 0, &bad)
        && sd_rect(&bad, 0, 0, SD_N, SD_N))         score |= 1 << 6;

    /* 8. Scrolling by nothing uncovers nothing, rather than everything. */
    if (ScrollDC(hdc, 0, 0, NULL, NULL, 0, &bad)
        && bad.right == bad.left && bad.bottom == bad.top)
        score |= 1 << 7;

    /*
     * 9. **A DIAGONAL SCROLL OVER-REPORTS, AND THAT IS THE ANSWER.**
     *    What four down and three right uncovers is an L - the top four
     *    rows and the left three columns - and a RECT is all the API can
     *    return, so the box around the L is rows 0..15 by columns 0..15.
     *    Reporting less would leave a strip of the old picture behind.
     */
    if (ScrollDC(hdc, 3, 4, NULL, NULL, 0, &bad)
        && sd_rect(&bad, 0, 0, SD_N, SD_N))         score |= 1 << 8;

    /* 10. An empty rectangle is refused rather than blitted. */
    part.left = 4; part.top = 4; part.right = 4; part.bottom = 12;
    if (!ScrollDC(hdc, 0, 2, &part, NULL, 0, &bad)) score |= 1 << 9;

    DeleteDC(hdc);
    DeleteObject(bm);

    kprintf("sdc: selftest %s, %d of 1023\n",
            score == 1023 ? "OK" : "WRONG", score);
}
