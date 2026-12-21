#ifndef GDIOBJ_H
#define GDIOBJ_H

#include "gdi.h"
#include "fb.h"
#include "region.h"

/*
 * The insides of GDI, shared between gdiobj.c, dc.c, blt.c and shape.c.
 * Nothing outside those four should include this: applications see handles
 * and nothing else, which is the whole point of a handle.
 */

#define OBJ_PEN     1
#define OBJ_BRUSH   2
#define OBJ_FONT    3
#define OBJ_BITMAP  4
#define OBJ_REGION  5
#define OBJ_PALETTE 6

/*
 * Handles are tagged so that a DC handed to SelectObject, or a brush handed
 * to ReleaseDC, is caught rather than indexing the wrong table. Win16 did
 * not do this, and handles are opaque - **except for their SIGN**: Notepad
 * stores the printer DC in an int and tests `or ax,ax / jge`, so a DC with
 * the top bit set is an error to it. 0x8000 was the DC tag until 19.2 found
 * that; both tags sit below the sign bit now, and an index never reaches
 * the other's bit (MAX_DCS 128, MAX_OBJECTS 256).
 */
#define H_OBJ_TAG   0x4000
#define H_DC_TAG    0x2000

/*
 * **AND EVERY HANDLE IS EVEN**, as 3.1's GDI handles were - they were
 * local heap handles. PBRUSH.DLL tells its own virtual bitmaps from a DC
 * by bit 0 (`testb $1`, odd is its own), so an odd DC handle was taken
 * for a bitmap id and looked up in its table. The index sits one bit up.
 */
#define H_MAKE(tag, i)   ((tag) | (((i) + 1) << 1))
#define H_INDEX(h, mask) ((((h) & (mask)) >> 1) - 1)

/* A drawing target: 32bpp, one word per pixel. Both the framebuffer and a
   memory bitmap are described this way so the blitters need only one. */
struct surface {
    uint32_t *bits;
    int       w, h;
    int       pitch;            /* in pixels, not bytes */
};

struct gdi_obj {
    uint8_t type;
    uint8_t stock;              /* stock objects survive DeleteObject */
    union {
        struct {
            int      style;
            int      width;
            COLORREF color;
        } pen;
        struct {
            int      style;     /* BS_ */
            int      hatch;     /* HS_, when style is BS_HATCHED */
            COLORREF color;
            HBITMAP  pattern;   /* when style is BS_PATTERN */
            int      owns;      /* the pattern goes with the brush */
        } brush;
        /*
         * A font remembers what it was ASKED for, because GetObject and
         * a metafile hand that back, and what it was MAPPED to, because
         * that is decided once - the size is not, being in the logical
         * units of whichever DC it is selected into. See tfont.h.
         */
        struct {
            int       bold;     /* the system font's smear */
            int       family;   /* TF_SYSTEM, or a Liberation family */
            int       style;    /* TF_BOLD | TF_ITALIC */
            LOGFONT16 lf;
        } font;
        struct {
            struct surface surf;
            uint32_t      *owned;   /* freed by DeleteObject when set */

            /* What SetBitmapDimension records: the size the picture is
               MEANT to be, in tenths of a millimetre. GDI never drew
               with it; a program sets it and reads it back. */
            int16_t        dim_x, dim_y;

            /* A MONOCHROME bitmap: one made with one plane of one bit,
               or loaded from a two-colour resource. Blitted onto colour
               its black is the destination's text colour and its white
               its background colour - see BitBlt. */
            int            mono;
        } bitmap;

        /* A region owns its rectangles, so DeleteObject frees them the
           way it frees a bitmap's bits. */
        struct region rgn;

        /* A logical palette's entries, allocated rather than held here
           so that a 256-entry palette does not make every pen in the
           table a kilobyte wide. */
        struct {
            uint16_t      n;
            PALETTEENTRY *entries;
        } pal;
    } u;
};

/*
 * **WHAT SaveDC SAVES IS THE ATTRIBUTES AND NOT THE SURFACE.** A DC is
 * two things - somewhere to draw and a description of how - and only the
 * second is what a program is putting aside when it changes the pen for
 * three lines and wants its own back. The surface, the clip region's
 * ownership and which bitmap is selected into a memory DC are the DC's
 * identity rather than its state.
 *
 * Eight deep, which is what 3.x documented as the guaranteed minimum and
 * is more than any of the twenty-four nests.
 */
#define DC_SAVED   8

struct dc_state {
    HPEN     pen;
    HBRUSH   brush;
    HFONT    font;
    RECT     clip;
    POINT    pos;
    POINT    org;
    POINT    brush_org;

    /*
     * **THE MAPPING IS DC STATE AND SaveDC HAS TO CARRY IT.** A program
     * that saves, changes the mode to draw one thing, and restores would
     * otherwise come back drawing at the wrong scale - and it would come
     * back at the wrong scale SILENTLY, which is the whole failure shape
     * this project keeps meeting. Five fields, added with the mapping
     * rather than after it.
     */
    int      map_mode;
    POINT    wnd_org;
    POINT    wnd_ext;
    POINT    vp_ext;
    COLORREF text_color;
    COLORREF bk_color;
    int      bk_mode;
    int      rop2;
    UINT     text_align;
    int      poly_fill;
    int      break_extra;
    int      break_count;

    /*
     * **SaveDC CARRIES THE CLIP REGION, AND IT HAS TO.** A program that
     * saves, narrows the clip to draw one thing and restores would
     * otherwise stay narrowed for the rest of its life - and would stay
     * narrowed SILENTLY, which is the failure shape this project keeps
     * meeting. The copy is only made when there is one to make.
     */
    struct region cliprgn;
    int      has_cliprgn;

    /* The stretch mode and the selected palette, which SaveDC carries
       for the reason it carries the mapping: a program that saves,
       changes one to draw a picture and restores would otherwise stay
       changed silently. */
    int      stretch;
    HANDLE16 palette;
};

#define DC_ABOVE 8   /* windows in front a DC keeps its drawing out of */

struct dc {
    int      in_use;
    int      is_memory;
    HWND     own_wnd;           /* CS_OWNDC, or a GetDC held: its window */
    int16_t  own_x, own_y;      /* a held GetDC's client corner when aimed */
    unsigned own_gen;           /* g_win_gen when its clip was last made */
    int      common;            /* came from GetDC, counts against the five */

    /*
     * Which window a cached DC was handed out FOR, kept so that
     * running out of the five can name the holders rather than only
     * the shortage. A leak here is somebody else's missing
     * ReleaseDC, and the one question worth answering is whose.
     */
    HWND     owner;

    /*
     * And whether 16-bit code was running when it was taken, so
     * that a task which ends without releasing one gives it back -
     * the ninth thing on the list `win_task_ended` sweeps, and the
     * same question `icon_owner16` and its four neighbours ask.
     */
    int      by_task;

    /* Handed out FOR a window - see g_dc_excl. */
    int      win_dc;

    /*
     * **AND THE WINDOWS IN FRONT OF IT**, which its drawing keeps out of:
     * the rectangles of up to eight that overlap its client area, taken
     * when it is handed out. 3.1 had a visible region for this; here one
     * clip rectangle could not keep a window's drawing out of a dialog in
     * front of it, and Photoshop 3 drew its picture through a plug-in's.
     */
    RECT     above[DC_ABOVE];
    int      nabove;

    struct surface surf;

    /*
     * **TWO CLIPS, AND THEY ARE DIFFERENT THINGS.** `clip` is the DC's
     * own bound - the surface, or the visible part of a window's client
     * area - and belongs to whoever handed the DC out. `cliprgn` is the
     * APPLICATION's, set by SelectClipRgn, and is a region because that
     * is what the call takes.
     *
     * Keeping the rectangle rather than folding it into the region is
     * what keeps the common case free: `has_cliprgn` is zero for every
     * DC in this kernel except one an application has narrowed, so
     * `dc_clipped` pays one comparison rather than a region walk.
     */
    RECT     clip;
    struct region cliprgn;
    int      has_cliprgn;

    /* ALTERNATE or WINDING. DC state rather than an argument, because
       SetPolyFillMode says so: a program sets it once and draws many. */
    int      poly_fill;

    HPEN     pen;
    HBRUSH   brush;
    HFONT    font;
    HBITMAP  bitmap;            /* selected into a memory DC */

    POINT    pos;               /* current position for MoveTo / LineTo */

    /*
     * **THE MAPPING, WHICH IS FIVE NUMBERS AND NOT ONE.** Until 16.18
     * there was only `org` and the whole transform was `device =
     * logical + org`, which is MM_TEXT with a viewport origin and is
     * what every part of this kernel still uses. The general form is
     *
     *   device = (logical - wnd_org) * vp_ext / wnd_ext + org
     *
     * per axis, and the fixed modes are that with the extents filled in
     * from the display's own DPI - see SetMapMode.
     *
     * `org` keeps its name and its meaning: it is the VIEWPORT origin,
     * which is what BeginPaint has always set to the client corner.
     */
    int      map_mode;
    POINT    wnd_org;
    POINT    wnd_ext;
    POINT    vp_ext;
    POINT    org;               /* viewport origin, the PROGRAM's */

    /*
     * **WHERE THE DC's DEVICE SPACE SITS ON THE SURFACE**, which is a
     * window's client corner on the screen and nought for a memory DC.
     * It was folded into `org` until Office 4.2, so a window DC's device
     * coordinates were SCREEN coordinates: DPtoLP and LPtoDP were off by
     * the window's position, GetViewportOrg answered it, and a program's
     * own SetViewportOrg threw it away. PowerPoint 4 converts a click
     * with ScreenToClient and DPtoLP, and put the caret in the wrong
     * placeholder. Not DC state a program can save or change.
     */
    POINT    dev;
    COLORREF text_color;
    COLORREF bk_color;
    int      bk_mode;
    int      rop2;              /* the binary raster operation */
    UINT     text_align;

    /*
     * **JUSTIFICATION, WHICH IS TWO NUMBERS THAT THE MEASUREMENT AND
     * THE DRAWING MUST BOTH READ.** SetTextJustification says how much
     * extra space to distribute and over how many break characters, and
     * a word processor sets it for every line it lays out - so a
     * TextOut that honoured it and a GetTextExtent that did not would
     * hand a program a layout its own arithmetic disagrees with. Both
     * read just_width in shape.c, which is the one place the rule lives.
     */
    int      break_extra;
    int      break_count;

    /*
     * Where a pattern brush's tile starts. 3.x let a program move it so
     * that a hatch stayed aligned across a scroll; see SetBrushOrg.
     */
    POINT    brush_org;

    /*
     * How a stretched blit is meant to lose the rows it cannot keep.
     * Remembered because a program sets it and reads it back; see
     * SetStretchBltMode for why only one of the three can be honoured.
     */
    int      stretch;

    /* The logical palette selected into this DC, which changes no pixel
       here and is remembered because a program asks for it back. */
    HANDLE16 palette;

    /*
     * **THE METAFILE THIS DC RECORDS INTO, WHICH IS WHAT MAKES IT A
     * THIRD KIND OF DC.** There was the screen and there was memory;
     * this is one that draws nowhere and writes down what it was asked
     * for instead. Every output entry point that can be recorded asks
     * this field first - there is no single chokepoint, because
     * Rectangle, TextOut and LineTo reach the surface separately, which
     * is exactly the shape Windows had.
     *
     * Its surface is zero by zero, so anything that is NOT intercepted
     * is stopped by the ordinary clip test rather than by a null
     * pointer. See metafile.c.
     */
    HANDLE16 meta;

    /*
     * **AND THE PRINTER IT DRAWS ON, WHICH IS A FOURTH KIND.** A printer
     * DC's every output call becomes PDF drawing commands - see prdc.c -
     * and its surface is zero by zero for the reason a metafile's is.
     * The job behind it, opaque here; NULL for every other DC.
     *
     * **`pr_vec` IS WHETHER THE DRAWING GOES TO prdc.c.** A raster
     * printer - IPP, 19.3 - has a real page as its surface and GDI draws
     * on it with the code that draws the screen, which is what 3.1's
     * raster drivers did with GDI's own brute functions; only the
     * document calls and the questions are the printer's. So the output
     * entry points test `pr_vec`, and everything else tests `pr`.
     */
    void    *pr;
    int      pr_vec;

    struct dc_state saved[DC_SAVED];
    int             nsaved;
};

/*
 * **ASKING AN OBJECT WHAT IT IS.** GetObject is the only caller and it
 * lives on the Win16 side, where the structures it fills have Win16
 * widths - so what crosses this line is fields rather than a structure,
 * and the layout is somebody else's business. See W16GetObject.
 */
#define GDIK_NONE    0
#define GDIK_PEN     1
#define GDIK_BRUSH   2
#define GDIK_FONT    3
#define GDIK_BITMAP  4
#define GDIK_PALETTE 5

int  gdi_object_kind(HGDIOBJ h);
void gdi_bitmap_size(HBITMAP h, int *w, int *hgt);
void gdi_pen_of(HPEN h, int *style, int *width, COLORREF *colour);
void gdi_brush_of(HBRUSH h, int *style, int *hatch, COLORREF *colour);
int  gdi_font_is_bold(HFONT h);

/* A font object out of a LOGFONT, mapped once - see tfont.h - and the
   LOGFONT back out of one, which is what was asked rather than what was
   got, the way GetObject answered in 3.1. */
HFONT gdi_create_font(const LOGFONT16 *lf);
int   gdi_font_logfont(HFONT h, LOGFONT16 *out);

/* A DC's selected font, realized at the DC's mapping: what every text
   path in shape.c measures and draws with. Needs tfont.h. */
struct tfont;
void  dc_font(const struct dc *d, struct tfont *out);

/* The 1x1 bitmap a memory DC starts out with, so that the first
   SelectObject of a real one has something non-NULL to give back. */
HBITMAP gdi_default_bitmap(void);

struct dc      *dc_get(HDC h);
HGDIOBJ obj_alloc(int type, struct gdi_obj **out);

/*
 * Appending a record, for the output entry points that can be recorded.
 * They live in dc.c beside the DC they take and are declared here
 * because shape.c, blt.c and gdirgn.c draw as well. The coordinate
 * pairs go in Y FIRST - see metafile.h, where the rule is stated once.
 */
void rec0(struct dc *d, uint16_t fn);
void rec1(struct dc *d, uint16_t fn, int a);
void rec2(struct dc *d, uint16_t fn, int first, int second);
void rec4(struct dc *d, uint16_t fn, int a, int b, int c, int e);
void recd(struct dc *d, uint16_t fn, DWORD v);

/* A DC that records rather than draws, and the two questions the
   metafile asks about one. See metafile.c. */
HDC      dc_create_meta(HANDLE16 hmf);
HANDLE16 dc_meta(HDC hdc);
void     dc_end_meta(HDC hdc);

struct gdi_obj *obj_get(HGDIOBJ h, int type);
struct region  *gdi_region_of(HRGN h);

/* The device edge: COLORREF is 0x00bbggrr, the framebuffer is 0x00rrggbb. */
static inline uint32_t dev_from_colorref(COLORREF c)
{
    return ((uint32_t)GetRValue(c) << 16)
         | ((uint32_t)GetGValue(c) << 8)
         | (uint32_t)GetBValue(c);
}

static inline COLORREF colorref_from_dev(uint32_t d)
{
    return RGB((d >> 16) & 0xFF, (d >> 8) & 0xFF, d & 0xFF);
}

/*
 * Everything below takes LOGICAL coordinates and converts once, here. The
 * clip rectangle and the surface are in device coordinates; the caller
 * draws in whatever space the viewport origin sets up, which for a window's
 * BeginPaint DC is its client area.
 */
/*
 * **AN OPEN DROP-DOWN IS NOT A WINDOW HERE, SO NO WINDOW'S DC CAN BE
 * TOLD TO STAY OUT OF IT.** In 3.1 it was one, and the visible region of
 * every window under it excluded it. Word 6 draws its own insertion
 * point - a 2 by 15 XOR BitBlt through its document's DC, every blink -
 * and blinked it straight through its own File menu. So while a
 * drop-down is open, a DC handed out FOR a window skips its rectangle;
 * the screen DC, which the menu, the pointer and the system caret draw
 * through, does not. See menu.c's popup_save.
 */
extern RECT g_dc_excl;
extern int  g_dc_excl_on;

static inline int dc_clipped(const struct dc *d, int dx, int dy)
{
    if (dx < d->clip.left || dx >= d->clip.right
        || dy < d->clip.top  || dy >= d->clip.bottom
        || dx < 0 || dy < 0 || dx >= d->surf.w || dy >= d->surf.h)
        return 1;

    if (g_dc_excl_on && d->win_dc
        && dx >= g_dc_excl.left && dx < g_dc_excl.right
        && dy >= g_dc_excl.top && dy < g_dc_excl.bottom)
        return 1;

    if (d->nabove) {
        int k;

        for (k = 0; k < d->nabove; k++)
            if (dx >= d->above[k].left && dx < d->above[k].right
                && dy >= d->above[k].top && dy < d->above[k].bottom)
                return 1;
    }

    /*
     * The application's own clip, and the test is written this way
     * round on purpose: a DC that has none - which is every DC the
     * shell and the chrome ever use - costs one comparison, the same
     * as the raster operation check below.
     */
    return d->has_cliprgn && !rgn_pt_in(&d->cliprgn, dx, dy);
}

/*
 * THE BINARY RASTER OPERATION, which is cheap here only because every
 * pixel in this kernel goes through one function.
 *
 * A ROP2 combines what is being drawn with what is already there, and
 * the reason it matters is that R2_NOT and R2_XORPEN are how a program
 * draws something it intends to RUB OUT AGAIN - a clock's hands, a
 * rubber-band rectangle, a caret. Drawing the same thing twice with one
 * of those leaves the screen as it was, which is the entire technique.
 *
 * Without it a clock draws hands that never erase, and the failure looks
 * like a redraw bug rather than a missing mode.
 */
static inline uint32_t dc_rop2(int mode, uint32_t src, uint32_t dst)
{
    switch (mode) {
    case R2_BLACK:         return 0x000000u;
    case R2_NOTMERGEPEN:   return ~(src | dst) & 0xFFFFFFu;
    case R2_MASKNOTPEN:    return (~src & dst) & 0xFFFFFFu;
    case R2_NOTCOPYPEN:    return ~src & 0xFFFFFFu;
    case R2_MASKPENNOT:    return (src & ~dst) & 0xFFFFFFu;
    case R2_NOT:           return ~dst & 0xFFFFFFu;
    case R2_XORPEN:        return (src ^ dst) & 0xFFFFFFu;
    case R2_NOTMASKPEN:    return ~(src & dst) & 0xFFFFFFu;
    case R2_MASKPEN:       return (src & dst) & 0xFFFFFFu;
    case R2_NOTXORPEN:     return ~(src ^ dst) & 0xFFFFFFu;
    case R2_NOP:           return dst;
    case R2_MERGENOTPEN:   return (~src | dst) & 0xFFFFFFu;
    case R2_MERGEPENNOT:   return (src | ~dst) & 0xFFFFFFu;
    case R2_MERGEPEN:      return (src | dst) & 0xFFFFFFu;
    case R2_WHITE:         return 0xFFFFFFu;
    default:               return src;          /* R2_COPYPEN */
    }
}

/*
 * **LOGICAL TO DEVICE, AND MM_TEXT COSTS ONE COMPARISON.** Every pixel
 * this kernel draws comes through here, and everything this kernel
 * draws itself is MM_TEXT - the chrome, the shell, every control - so
 * the fast path has to be exactly what it was before 16.18 and is.
 *
 * That is the same reasoning the rop2 check below already used, and it
 * is why the mapping went in as a branch rather than as arithmetic
 * nobody can avoid.
 *
 * **THE WINDOW ORIGIN IS IN THE FAST PATH AND HAS TO BE.** MM_TEXT
 * fixes the EXTENTS at one apiece; it does not fix the origins, and a
 * program is entitled to SetWindowOrg in MM_TEXT to scroll its own
 * coordinate space. The first version of this read `x + d->org.x` and
 * was right only because nothing in this kernel sets a window origin -
 * which is the shape of every comment 16.14 had to correct: an assumption
 * about what a caller will do, true until a caller does otherwise.
 */
int dc_dev_x(const struct dc *d, int x);
int dc_dev_y(const struct dc *d, int y);
int dc_log_bounds(const struct dc *d, int *l, int *t, int *r, int *b);

static inline int dc_devx(const struct dc *d, int x)
{
    return d->map_mode == MM_TEXT ? x - d->wnd_org.x + d->org.x + d->dev.x
                                  : dc_dev_x(d, x);
}

static inline int dc_devy(const struct dc *d, int y)
{
    return d->map_mode == MM_TEXT ? y - d->wnd_org.y + d->org.y + d->dev.y
                                  : dc_dev_y(d, y);
}

static inline void dc_plot(struct dc *d, int x, int y, uint32_t dev)
{
    int dx = dc_devx(d, x), dy = dc_devy(d, y);

    if (dc_clipped(d, dx, dy)) return;

    /*
     * The common case is checked first and costs one comparison. Every
     * pixel this kernel draws comes through here, so a switch on the
     * default path would be paid for by the desktop as well as by the
     * one program that asked for a raster operation.
     */
    if (d->rop2 && d->rop2 != R2_COPYPEN)
        dev = dc_rop2(d->rop2, dev,
                      d->surf.bits[dy * d->surf.pitch + dx]);

    d->surf.bits[dy * d->surf.pitch + dx] = dev;

    /* A memory DC is not the screen and must not dirty it. Everything
       that reaches the display goes through here, which is what makes
       one mark enough. */
    if (!d->is_memory) fb_mark(dx, dy);
}

/*
 * **A PIXEL THE BINARY RASTER OPERATION DOES NOT TOUCH.** SetROP2 is a
 * PEN's mode, and the interiors of the shapes a pen outlines - it never
 * reached PatBlt, BitBlt, text, FillRect or SetPixel, which carry their
 * own raster operation or none. dc_plot applied it to everything, so a
 * program that left R2_NOTXORPEN set after its dotted lines had every
 * later blit combined twice: PowerPoint 4's hatched selection frame,
 * drawn with a self-inverting PatBlt, came out as the bare pattern on
 * both passes and could never be erased.
 */
static inline void dc_plot_copy(struct dc *d, int x, int y, uint32_t dev)
{
    int dx = dc_devx(d, x), dy = dc_devy(d, y);

    if (dc_clipped(d, dx, dy)) return;
    d->surf.bits[dy * d->surf.pitch + dx] = dev;
    if (!d->is_memory) fb_mark(dx, dy);
}

static inline uint32_t dc_peek(const struct dc *d, int x, int y)
{
    int dx = dc_devx(d, x), dy = dc_devy(d, y);

    if (dc_clipped(d, dx, dy)) return 0;
    return d->surf.bits[dy * d->surf.pitch + dx];
}

/* The colour a brush puts at a device point, or -1 to leave it alone,
   which is what a hollow brush and the gaps in a hatch do. */
int32_t brush_pixel(const struct dc *d, const struct gdi_obj *brush,
                    int x, int y);

#endif
