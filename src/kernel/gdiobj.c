/*
 * gdiobj.c - the GDI object table, stock objects and brushes.
 *
 * One flat table. Win16's real one lived in the GDI local heap and handles
 * were offsets into it; ours are indices with a tag, which is close enough
 * that nothing above notices and far easier to bounds-check.
 */

#include "gdiobj.h"
#include "tfont.h"
#include "wing.h"
#include "font.h"
#include "metafile.h"
#include "icon.h"
#include "kalloc.h"
#include "serial.h"

#define MAX_OBJECTS 256
#define STOCK_COUNT 17

static struct gdi_obj g_objs[MAX_OBJECTS];
static int            g_in_use[MAX_OBJECTS];
static HGDIOBJ        g_stock[STOCK_COUNT];
static HFONT          g_font_bold;
static HBITMAP        g_default_bitmap;

/*
 * Hatch patterns, eight by eight, one byte per row, bit 7 leftmost. Drawn
 * here rather than taken from anywhere: they are six obvious arrangements
 * of lines and there is nothing to copy.
 */
static const uint8_t g_hatch[6][8] = {
    { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00 },  /* HORIZONTAL */
    { 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08 },  /* VERTICAL   */
    /* Forward is the one that slopes UP left to right, backward slopes
       down. Easy to get the wrong way round, and only a side-by-side of
       the two shows it. */
    { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 },  /* FDIAGONAL  */
    { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 },  /* BDIAGONAL  */
    { 0x08, 0x08, 0x08, 0xFF, 0x08, 0x08, 0x08, 0x08 },  /* CROSS      */
    { 0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81 }   /* DIAGCROSS  */
};

HGDIOBJ obj_alloc(int type, struct gdi_obj **out)
{
    int i;

    for (i = 0; i < MAX_OBJECTS; i++) {
        if (g_in_use[i]) continue;

        /*
         * **A REUSED SLOT IS CLEARED RATHER THAN OVERWRITTEN FIELD BY
         * FIELD**, which is window.c's rule from 16.43 arriving in GDI:
         * a bitmap's `mono` flag, added after the creators were written,
         * survived into the next bitmap given the slot, and apitest's
         * colour blits came out in the text colour.
         */
        {
            size_t b;
            char *p = (char *)&g_objs[i];
            for (b = 0; b < sizeof(g_objs[i]); b++) p[b] = 0;
        }

        g_in_use[i] = 1;
        g_objs[i].type  = (uint8_t)type;
        g_objs[i].stock = 0;
        *out = &g_objs[i];
        return (HGDIOBJ)H_MAKE(H_OBJ_TAG, i);
    }

    kprintf("gdi: object table full, %u entries\n", (uint32_t)MAX_OBJECTS);
    *out = NULL;
    return 0;
}

struct gdi_obj *obj_get(HGDIOBJ h, int type)
{
    int i;

    if ((h & (H_OBJ_TAG | H_DC_TAG | 0x8001)) != H_OBJ_TAG) return NULL;
    i = (int)H_INDEX(h, 0x3FFF);
    if (i < 0 || i >= MAX_OBJECTS || !g_in_use[i]) return NULL;
    if (type && g_objs[i].type != type) return NULL;
    return &g_objs[i];
}

HPEN CreatePen(int style, int width, COLORREF color)
{
    struct gdi_obj *o;
    HGDIOBJ h = obj_alloc(OBJ_PEN, &o);

    if (!h) return 0;
    if (width < 1) width = 1;

    /* A patterned pen wider than one pixel draws solid. That is what the
       original did, and it is why dotted borders are always hairlines. */
    if (width > 1 && style != PS_NULL) style = PS_SOLID;

    o->u.pen.style = style;
    o->u.pen.width = width;
    o->u.pen.color = color;
    return (HPEN)h;
}

HBRUSH CreateSolidBrush(COLORREF color)
{
    struct gdi_obj *o;
    HGDIOBJ h = obj_alloc(OBJ_BRUSH, &o);

    if (!h) return 0;
    o->u.brush.style = BS_SOLID;
    o->u.brush.hatch = 0;
    o->u.brush.color = color;
    o->u.brush.pattern = 0;
    return (HBRUSH)h;
}

HBRUSH CreateHatchBrush(int style, COLORREF color)
{
    struct gdi_obj *o;
    HGDIOBJ h;

    if (style < HS_HORIZONTAL || style > HS_DIAGCROSS) {
        kprintf("gdi: bad hatch style %d\n", style);
        return 0;
    }

    h = obj_alloc(OBJ_BRUSH, &o);
    if (!h) return 0;
    o->u.brush.style = BS_HATCHED;
    o->u.brush.hatch = style;
    o->u.brush.color = color;
    o->u.brush.pattern = 0;
    return (HBRUSH)h;
}

HBRUSH CreatePatternBrush(HBITMAP bm)
{
    struct gdi_obj *o, *src, *dst;
    HGDIOBJ h;
    HBITMAP copy;
    int y, x;

    src = obj_get(bm, OBJ_BITMAP);
    if (!src || !src->u.bitmap.surf.bits) {
        kprintf("gdi: pattern brush needs a bitmap\n");
        return 0;
    }

    /*
     * **THE BRUSH TAKES A COPY OF THE BITMAP**, which is what Windows did
     * and what lets a program delete the bitmap the moment the brush
     * exists - the usual idiom. Holding the handle instead, the brush
     * drew whatever later took that slot: PowerPoint 4 builds its
     * hatched selection frame this way, so the frame it XORed away was
     * drawn from a different pattern than the one it XORed on, and every
     * deselected placeholder kept its frame. The copy goes with the brush.
     */
    copy = CreateCompatibleBitmap(0, src->u.bitmap.surf.w,
                                  src->u.bitmap.surf.h);
    dst  = obj_get(copy, OBJ_BITMAP);
    src  = obj_get(bm, OBJ_BITMAP);         /* the table may have moved */
    if (!dst || !src) {
        if (copy) DeleteObject(copy);
        return 0;
    }
    for (y = 0; y < src->u.bitmap.surf.h; y++)
        for (x = 0; x < src->u.bitmap.surf.w; x++)
            dst->u.bitmap.surf.bits[y * dst->u.bitmap.surf.pitch + x] =
                src->u.bitmap.surf.bits[y * src->u.bitmap.surf.pitch + x];
    dst->u.bitmap.mono = src->u.bitmap.mono;

    h = obj_alloc(OBJ_BRUSH, &o);
    if (!h) { DeleteObject(copy); return 0; }
    o->u.brush.style = BS_PATTERN;
    o->u.brush.hatch = 0;
    o->u.brush.color = 0;
    o->u.brush.pattern = copy;
    o->u.brush.owns = 1;
    return (HBRUSH)h;
}

static HFONT create_font(int bold)
{
    struct gdi_obj *o;
    HGDIOBJ h = obj_alloc(OBJ_FONT, &o);
    int i;

    if (!h) return 0;
    for (i = 0; i < (int)sizeof(o->u.font); i++) ((uint8_t *)&o->u.font)[i] = 0;
    o->u.font.bold   = bold;
    o->u.font.family = TF_SYSTEM;
    o->u.font.style  = bold ? TF_BOLD : 0;

    /* The system font described as a LOGFONT, which is what GetObject on
       one has answered since 16.15: its own height, its own weight, and
       no face name - see the note in W16GetObject. */
    o->u.font.lf.lfHeight = (int16_t)font_height();
    o->u.font.lf.lfWeight = (int16_t)(bold ? FW_BOLD : 400);
    o->u.font.lf.lfPitchAndFamily = FF_SWISS;
    return (HFONT)h;
}

/*
 * **THE SYSTEM FONT IS SHARED, NOT COPIED.** A LOGFONT that maps to it
 * answers with the stock object or its bold twin rather than a fresh
 * object, which is what this kernel did for every request until fonts
 * arrived - so the programs that ask for raster faces, which is most of
 * the desktop, hold exactly the handles they held before and nothing
 * about them changes. DeleteObject on a stock object succeeds and does
 * nothing, which is what makes handing one back safe.
 */
HFONT gdi_create_font(const LOGFONT16 *lf)
{
    struct tfont_map m;
    struct gdi_obj *o;
    HGDIOBJ h;

    if (!lf) return 0;
    tfont_map(lf, &m);

    /*
     * **EXCEPT WHEN IT ASKS FOR AN UNDERLINE OR A STRIKE-OUT**, which the
     * shared object cannot carry: handing it back dropped both flags.
     * WINHELP.EXE asks for "Helv" underlined for every jump and got the
     * plain system font, which is 17.10's finding. Such a request is a
     * system font object of its own, with its LOGFONT, so the text path
     * can read the flags off it.
     */
    if (m.family == TF_SYSTEM && !lf->lfUnderline && !lf->lfStrikeOut)
        return (m.style & TF_BOLD) ? g_font_bold
                                   : (HFONT)g_stock[SYSTEM_FONT];

    h = obj_alloc(OBJ_FONT, &o);
    if (!h) return 0;
    o->u.font.bold   = (m.family == TF_SYSTEM && (m.style & TF_BOLD));
    o->u.font.family = m.family;
    o->u.font.style  = m.style;
    o->u.font.lf     = *lf;
    o->u.font.lf.lfFaceName[LF_FACESIZE - 1] = 0;
    return (HFONT)h;
}

HFONT CreateFontIndirect(const LOGFONT16 *lf)
{
    return gdi_create_font(lf);
}

int gdi_font_logfont(HFONT h, LOGFONT16 *out)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)h, OBJ_FONT);

    if (!o) return 0;
    *out = o->u.font.lf;
    return 1;
}

HBITMAP CreateCompatibleBitmap(HDC hdc, int w, int h)
{
    struct gdi_obj *o;
    HGDIOBJ handle;
    uint32_t *bits;

    (void)hdc;      /* every surface is 32bpp, so nothing to be compatible with */

    if (w <= 0 || h <= 0) return 0;

    bits = (uint32_t *)kalloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!bits) {
        kprintf("gdi: no room for a %dx%d bitmap\n", w, h);
        return 0;
    }

    handle = obj_alloc(OBJ_BITMAP, &o);
    if (!handle) {
        kfree(bits);
        return 0;
    }

    o->u.bitmap.surf.bits  = bits;
    o->u.bitmap.surf.w     = w;
    o->u.bitmap.surf.h     = h;
    o->u.bitmap.surf.pitch = w;
    o->u.bitmap.owned      = bits;
    return (HBITMAP)handle;
}

int DeleteObject(HGDIOBJ obj)
{
    struct gdi_obj *o = obj_get(obj, 0);
    int i;

    if (!o) return 0;

    /* Deleting a stock object is a no-op that returns success, which is
       what the original did and what callers of DeleteObject on the result
       of GetStockObject quietly rely on. */
    if (o->stock) return 1;

    if (o->type == OBJ_BITMAP) wing_bitmap_gone((HBITMAP)obj);

    /*
     * **A METAFILE STILL RECORDING HAS TO BE TOLD**, or the handle stays
     * in its object table and the heap hands the same value out again
     * for somebody else's pen. See meta_deleted.
     */
    meta_deleted(obj);

    if (o->type == OBJ_BITMAP && o->u.bitmap.owned) {
        kfree(o->u.bitmap.owned);
        o->u.bitmap.owned = NULL;
    }

    /* A DIB pattern brush made its own bitmap, so the bitmap goes with
       it; a pattern brush a program made from ITS bitmap does not. */
    if (o->type == OBJ_BRUSH && o->u.brush.owns && o->u.brush.pattern) {
        HBITMAP bm = o->u.brush.pattern;
        o->u.brush.pattern = 0;
        DeleteObject(bm);
    }

    /* A region's rectangles are the same kind of thing as a bitmap's
       bits: allocated when the object was made, and the object's to give
       back. */
    if (o->type == OBJ_REGION) rgn_free(&o->u.rgn);

    /* And a palette's entries, for the same reason. */
    if (o->type == OBJ_PALETTE && o->u.pal.entries) {
        kfree(o->u.pal.entries);
        o->u.pal.entries = NULL;
        o->u.pal.n = 0;
    }

    i = (int)H_INDEX(obj, 0x3FFF);
    g_in_use[i] = 0;
    return 1;
}

HGDIOBJ GetStockObject(int index)
{
    if (index < 0 || index >= STOCK_COUNT) return 0;
    return g_stock[index];
}

HFONT gdi_system_font_bold(void)
{
    return g_font_bold;
}

HBITMAP gdi_default_bitmap(void)
{
    return g_default_bitmap;
}

int32_t brush_pixel(const struct dc *d, const struct gdi_obj *brush,
                    int x, int y)
{
    if (!brush || brush->u.brush.style == BS_NULL) return -1;

    /*
     * **A PATTERN IS ANCHORED TO THE SCREEN, AND SetBrushOrg IS IN SCREEN
     * COORDINATES** - Win16's rule, which Win32 changed to the window. So
     * x and y, which arrive as LOGICAL coordinates, become surface
     * coordinates - which here are the screen's - and the brush origin is
     * taken off. PowerPoint 4 computes its origin exactly that way,
     * LPtoDP plus GetDCOrg, before drawing a hatched selection frame it
     * later XORs away; indexed by the logical coordinate the pattern
     * moved with every SetViewportOrg, so the two passes never cancelled
     * and every deselected placeholder kept its frame. SetBrushOrg had
     * been stored and read back and never used. A memory DC's surface
     * is its bitmap, so its tile starts at the bitmap's corner.
     */
    if (brush->u.brush.style == BS_PATTERN
        || brush->u.brush.style == BS_HATCHED) {
        x = dc_devx(d, x) - d->brush_org.x;
        y = dc_devy(d, y) - d->brush_org.y;
    }

    if (brush->u.brush.style == BS_PATTERN) {
        struct gdi_obj *bm = obj_get(brush->u.brush.pattern, OBJ_BITMAP);
        int px, py;

        if (!bm || !bm->u.bitmap.surf.bits) return -1;

        /* Tiled from the device origin, so adjacent fills line up. */
        px = x % bm->u.bitmap.surf.w;
        py = y % bm->u.bitmap.surf.h;
        if (px < 0) px += bm->u.bitmap.surf.w;
        if (py < 0) py += bm->u.bitmap.surf.h;

        /* A MONOCHROME pattern is drawn in the DC's colours - a 0 bit in
           the text colour, a 1 bit in the background colour - which is
           CreatePatternBrush's documented rule and BitBlt's for a mono
           source; both colours are read when the brush is used. */
        if (bm->u.bitmap.mono)
            return (int32_t)dev_from_colorref(
                (bm->u.bitmap.surf.bits[py * bm->u.bitmap.surf.pitch + px]
                 & 0xFFFFFF) ? d->bk_color : d->text_color);
        return (int32_t)bm->u.bitmap.surf.bits[py * bm->u.bitmap.surf.pitch + px];
    }

    if (brush->u.brush.style == BS_HATCHED) {
        const uint8_t *pat = g_hatch[brush->u.brush.hatch];
        /* Brush origin is the device origin: the pattern is anchored to the
           surface, not to the shape, so adjacent fills line up. */
        if (pat[y & 7] & (uint8_t)(0x80 >> (x & 7)))
            return (int32_t)dev_from_colorref(brush->u.brush.color);
        if (d->bk_mode == OPAQUE)
            return (int32_t)dev_from_colorref(d->bk_color);
        return -1;
    }

    return (int32_t)dev_from_colorref(brush->u.brush.color);
}

static void make_stock(void)
{
    g_stock[WHITE_BRUSH]  = CreateSolidBrush(RGB(255, 255, 255));
    g_stock[LTGRAY_BRUSH] = CreateSolidBrush(RGB(192, 192, 192));
    g_stock[GRAY_BRUSH]   = CreateSolidBrush(RGB(128, 128, 128));
    g_stock[DKGRAY_BRUSH] = CreateSolidBrush(RGB(64, 64, 64));
    g_stock[BLACK_BRUSH]  = CreateSolidBrush(RGB(0, 0, 0));

    {
        struct gdi_obj *o;
        HGDIOBJ h = obj_alloc(OBJ_BRUSH, &o);
        if (h) {
            o->u.brush.style = BS_NULL;
            o->u.brush.hatch = 0;
            o->u.brush.color = 0;
            o->u.brush.pattern = 0;
        }
        g_stock[NULL_BRUSH] = h;
    }

    g_stock[WHITE_PEN]   = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    g_stock[BLACK_PEN]   = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    g_stock[NULL_PEN]    = CreatePen(PS_NULL, 1, RGB(0, 0, 0));
    g_stock[SYSTEM_FONT] = create_font(0);

    /*
     * **THE OTHER STOCK FONTS ARE THE SYSTEM FONT**, because this kernel
     * has one raster face and these were 3.1's raster faces: Terminal,
     * Courier and Helv. tfont.c sends a request for those names to the
     * system font too, so the two doors agree.
     */
    g_stock[OEM_FIXED_FONT]      = g_stock[SYSTEM_FONT];
    g_stock[ANSI_FIXED_FONT]     = g_stock[SYSTEM_FONT];
    g_stock[ANSI_VAR_FONT]       = g_stock[SYSTEM_FONT];
    g_stock[DEVICE_DEFAULT_FONT] = g_stock[SYSTEM_FONT];
    g_stock[SYSTEM_FIXED_FONT]   = g_stock[SYSTEM_FONT];

    /*
     * **DEFAULT_PALETTE IS THE TWENTY STATIC COLOURS**, in the documented
     * order: the first ten and the last ten of a 256-entry system
     * palette, with the four that are not VGA's - money green, sky blue,
     * cream and medium grey - in the middle. PowerPoint 4 asks for it
     * at startup and gives up with "cannot get started" on a zero.
     */
    {
        static const uint32_t rgb[20] = {
            0x000000, 0x800000, 0x008000, 0x808000, 0x000080,
            0x800080, 0x008080, 0xC0C0C0, 0xC0DCC0, 0xA6CAF0,
            0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000, 0x00FF00,
            0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF,
        };
        static struct { WORD ver, n; PALETTEENTRY e[20]; } lp;
        int i;

        lp.ver = 0x300;
        lp.n = 20;
        for (i = 0; i < 20; i++) {
            lp.e[i].peRed   = (BYTE)(rgb[i] >> 16);
            lp.e[i].peGreen = (BYTE)(rgb[i] >> 8);
            lp.e[i].peBlue  = (BYTE)rgb[i];
            lp.e[i].peFlags = 0;
        }
        g_stock[DEFAULT_PALETTE] = CreatePalette((const LOGPALETTE16 *)&lp);
    }

    g_font_bold = create_font(1);

    /*
     * The bitmap a memory DC starts out with. It is not one of the stock
     * objects GetStockObject names - there is no index for a bitmap - but
     * it is marked stock by gdi_init along with the rest, so a program
     * that deletes what SelectObject handed back cannot take it away.
     */
    g_default_bitmap = CreateCompatibleBitmap(0, 1, 1);
}

void gdi_init(void)
{
    int i, n = 0;

    for (i = 0; i < MAX_OBJECTS; i++) g_in_use[i] = 0;
    for (i = 0; i < STOCK_COUNT; i++) g_stock[i] = 0;

    make_stock();

    /* Mark everything built so far as stock, including the bold face, so
       that a stray DeleteObject cannot take the desktop's brushes away. */
    for (i = 0; i < MAX_OBJECTS; i++)
        if (g_in_use[i]) { g_objs[i].stock = 1; n++; }

    kprintf("gdi: %d stock objects, table of %u\n", n, (uint32_t)MAX_OBJECTS);
}

/* ---- what an object is, milestone 16.15 ---------------------------- */

/*
 * The type tags are the same four OBJ_ values the table already keeps;
 * these exist so that the caller does not have to reach into struct
 * gdi_obj to ask, which is the whole point of a handle being opaque.
 */
int gdi_object_kind(HGDIOBJ h)
{
    struct gdi_obj *o = obj_get(h, 0);

    if (!o) return GDIK_NONE;
    switch (o->type) {
    case OBJ_PEN:    return GDIK_PEN;
    case OBJ_BRUSH:  return GDIK_BRUSH;
    case OBJ_FONT:   return GDIK_FONT;
    case OBJ_PALETTE: return GDIK_PALETTE;
    case OBJ_BITMAP: return GDIK_BITMAP;
    default:         return GDIK_NONE;
    }
}

void gdi_bitmap_size(HBITMAP h, int *w, int *hgt)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)h, OBJ_BITMAP);

    if (w)   *w   = o ? o->u.bitmap.surf.w : 0;
    if (hgt) *hgt = o ? o->u.bitmap.surf.h : 0;
}

void gdi_pen_of(HPEN h, int *style, int *width, COLORREF *colour)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)h, OBJ_PEN);

    if (style)  *style  = o ? o->u.pen.style : 0;
    if (width)  *width  = o ? o->u.pen.width : 0;
    if (colour) *colour = o ? o->u.pen.color : 0;
}

void gdi_brush_of(HBRUSH h, int *style, int *hatch, COLORREF *colour)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)h, OBJ_BRUSH);

    if (style)  *style  = o ? o->u.brush.style : 0;
    if (hatch)  *hatch  = o ? o->u.brush.hatch : 0;
    if (colour) *colour = o ? o->u.brush.color : 0;
}

int gdi_font_is_bold(HFONT h)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)h, OBJ_FONT);

    return o ? o->u.font.bold : 0;
}

/* ------------------------------------------------------------------ */
/* Palettes, milestone 16.25                                           */
/* ------------------------------------------------------------------ */

/*
 * **THERE IS NOTHING TO REALIZE, AND THAT IS THE TRUE ANSWER RATHER
 * THAN A CONVENIENT ONE.**
 *
 * A logical palette existed because the hardware had a table of at most
 * 256 colours and a program wanted some of them to be its own; realizing
 * one asked the driver to put as many as it could into that table and
 * told the program which index each had landed at. This kernel paints
 * 3.x's sixteen measured VGA colours into a truecolour buffer, exactly
 * as a period SVGA driver at 256 colours or more did - and such a driver
 * realized nothing either, because every colour asked for was already
 * available.
 *
 * So a palette REMEMBERS its entries, SelectPalette and RealizePalette
 * succeed and change no pixel, and the two calls that ask a real
 * question - the nearest index in a palette, and what the system's own
 * holds - are answered out of the entries and out of `g_icon_palette`.
 *
 * That last one is the sixteen colours this kernel DRAWS with, which is
 * what makes it the right table to answer from: a second copy is how
 * the one nobody draws with drifts, which `GetSystemMetrics` has
 * followed since 16.6 and `GetDeviceCaps(NUMCOLORS)` since 16.14.
 */

HPALETTE CreatePalette(const LOGPALETTE16 *pal)
{
    struct gdi_obj *o;
    HGDIOBJ h;
    int n, i;

    if (!pal) return 0;
    n = (int)pal->palNumEntries;
    if (n <= 0 || n > 256) {
        kprintf("gdi: CreatePalette with %d entries\n", n);
        return 0;
    }

    h = obj_alloc(OBJ_PALETTE, &o);
    if (!h) return 0;

    o->u.pal.entries = (PALETTEENTRY *)kalloc((size_t)n * sizeof(PALETTEENTRY));
    if (!o->u.pal.entries) { DeleteObject(h); return 0; }
    o->u.pal.n = (uint16_t)n;
    for (i = 0; i < n; i++) o->u.pal.entries[i] = pal->palPalEntry[i];
    return (HPALETTE)h;
}

HPALETTE SelectPalette(HDC hdc, HPALETTE pal, BOOL background)
{
    struct dc *d = dc_get(hdc);
    HPALETTE prev;

    (void)background;       /* nothing competes for a hardware table */
    if (!d) return 0;
    if (pal && !obj_get((HGDIOBJ)pal, OBJ_PALETTE)) return 0;

    /*
     * **A DC STARTS WITH DEFAULT_PALETTE SELECTED**, so the first
     * SelectPalette on one hands that back rather than nought - which a
     * program reads as failure. PowerPoint 4 selects its own palette into
     * a DC and, told nought, warned that resources were insufficient to
     * draw. A DC that never had one selected is answered with the stock
     * palette rather than given one at creation, which keeps the DC
     * structure as it is.
     */
    prev = d->palette ? (HPALETTE)d->palette
                      : (HPALETTE)g_stock[DEFAULT_PALETTE];
    d->palette = pal;
    if (d->meta && pal) {
        meta_select_palette(d->meta, (HGDIOBJ)pal);
    }
    return prev;
}

/*
 * The count of entries that CHANGED in the system palette, which is
 * zero because there is no system palette to change. A program uses it
 * to decide whether to repaint, and zero means it need not.
 */
UINT RealizePalette(HDC hdc)
{
    struct dc *d = dc_get(hdc);

    if (!d) return 0;
    if (d->meta) rec0(d, META_REALIZEPALETTE);
    return 0;
}

UINT GetPaletteEntries(HPALETTE pal, UINT start, UINT n, PALETTEENTRY *out)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)pal, OBJ_PALETTE);
    UINT i;

    if (!o) return 0;
    if (!out) return o->u.pal.n;            /* how many are there */
    if (start >= o->u.pal.n) return 0;
    if (start + n > o->u.pal.n) n = o->u.pal.n - start;
    for (i = 0; i < n; i++) out[i] = o->u.pal.entries[start + i];
    return n;
}

UINT SetPaletteEntries(HPALETTE pal, UINT start, UINT n,
                       const PALETTEENTRY *in)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)pal, OBJ_PALETTE);
    UINT i;

    if (!o || !in) return 0;
    if (start >= o->u.pal.n) return 0;
    if (start + n > o->u.pal.n) n = o->u.pal.n - start;
    for (i = 0; i < n; i++) o->u.pal.entries[start + i] = in[i];
    return n;
}

UINT GetSystemPaletteEntries(HDC hdc, UINT start, UINT n, PALETTEENTRY *out)
{
    UINT i;

    (void)hdc;
    if (!out) return 16;
    if (start >= 16) return 0;
    if (start + n > 16) n = 16 - start;
    for (i = 0; i < n; i++) {
        uint32_t c = g_icon_palette[start + i];

        out[i].peRed   = (uint8_t)(c >> 16);
        out[i].peGreen = (uint8_t)(c >> 8);
        out[i].peBlue  = (uint8_t)c;
        out[i].peFlags = 0;
    }
    return n;
}

/*
 * The nearest entry, by the sum of the squared channel differences.
 * That is the ordinary measure and it is what makes "nearest" mean
 * something rather than "the first one that is close in red".
 */
static UINT nearest_of(const PALETTEENTRY *pal, int n, COLORREF c)
{
    int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
    long best = 0x7FFFFFFF;
    UINT at = 0;
    int i;

    for (i = 0; i < n; i++) {
        long dr = (long)pal[i].peRed   - r;
        long dg = (long)pal[i].peGreen - g;
        long db = (long)pal[i].peBlue  - b;
        long d  = dr * dr + dg * dg + db * db;

        if (d < best) { best = d; at = (UINT)i; }
    }
    return at;
}

UINT GetNearestPaletteIndex(HPALETTE pal, COLORREF c)
{
    struct gdi_obj *o = obj_get((HGDIOBJ)pal, OBJ_PALETTE);

    if (!o || !o->u.pal.n) return 0;
    return nearest_of(o->u.pal.entries, o->u.pal.n, c);
}

/*
 * **GetNearestColor ANSWERS WITH THE COLOUR ASKED FOR**, because on a
 * truecolour surface every colour is available. That is the same fact
 * `RealizePalette` answers zero for, said the other way round, and it
 * is what a period SVGA driver answered too.
 */
COLORREF GetNearestColor(HDC hdc, COLORREF c)
{
    (void)hdc;
    return c;
}
