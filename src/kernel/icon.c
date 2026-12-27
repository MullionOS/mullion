/*
 * icon.c - drawing icons and the program items built from them.
 *
 * A pixel at a time through SetPixel, which clips for us. That is slow and
 * it does not matter: an icon is 1024 pixels and a screen holds a few dozen
 * of them. When there is a real bitmap blitter with a transparency mask it
 * will replace this, and until then a loop that is obviously correct is
 * worth more than one that is quick.
 */

#include "seg.h"
#include "ldt.h"
#include "task.h"
#include "icon.h"
#include "gdi.h"

#include "dib.h"
#include "font.h"
#include "kalloc.h"
#include "neres.h"
#include "serial.h"

/* Two bytes out of a resource, little-endian and unaligned. `neres.c`
   has its own, bounded to a module; this one reads a block a caller has
   already bounded. */
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/*
 * The generated palette is written as 0xRRGGBB, because that is how a
 * colour reads to a human. A COLORREF is 0x00bbggrr. They are not the same
 * number, which is the trap recorded in the milestone 4 gotchas, so the
 * swap happens here rather than being assumed away.
 */
static COLORREF icon_colour(uint32_t rrggbb)
{
    return RGB((rrggbb >> 16) & 0xFF, (rrggbb >> 8) & 0xFF, rrggbb & 0xFF);
}

/*
 * Measured from a 640x480 3.11 capture: the caption cell starts 2 px below
 * the icon, each caption line is one font cell tall, and the selection
 * highlight is one pixel taller than the text cell at top and bottom - 15
 * rows around a 13-row cell - and a couple of pixels wider than the text.
 */
#define LABEL_GAP   2
#define LABEL_PAD   2
#define LABEL_VPAD  1


/* ------------------------------------------------------------------ */
/* The object table, milestone 16.27.                                 */
/*                                                                    */
/* 9.4 made an HICON the number of one of two drawn pictures, which   */
/* was honest while there were two. A program's own icon is a picture */
/* nobody here drew, at a depth the program chose, so it has to be a  */
/* thing with storage - and the two drawn ones become the first two   */
/* entries of the same table, exactly as a stock brush is an ordinary */
/* GDI object that is never freed.                                    */
/* ------------------------------------------------------------------ */

struct icon_obj {
    int       used;
    int       stock;        /* never freed, whoever asks               */
    int       cursor;
    uint16_t  w, h;
    int16_t   hot_x, hot_y;
    int       owner;        /* made while a 16-bit task was running    */
    uint32_t *px;           /* w*h words: a COLORREF and a state       */
    uint16_t  sel16;        /* its CURSORICONINFO, once a program locked it */
};

static struct icon_obj g_icons[ICON_MAX];

/*
 * Whether a 16-bit task is running, bracketed by `ne_run` exactly as
 * the metafile, menu and atom tables are. One flag rather than a
 * selector, because only one task runs at a time and the question the
 * sweep asks is "did a program make this" rather than "which one".
 */

static struct icon_obj *icon_get(HICON h)
{
    unsigned i;

    if ((h & 0xF000u) != H_ICON_TAG) return 0;
    i = (unsigned)(h & 0x0FFFu);
    if (i >= ICON_MAX || !g_icons[i].used) return 0;
    return &g_icons[i];
}

static HICON icon_alloc(int w, int h, int cursor, int hx, int hy)
{
    int i;

    if (w <= 0 || h <= 0 || w > 256 || h > 256) return 0;

    for (i = 0; i < ICON_MAX; i++) {
        struct icon_obj *o = &g_icons[i];

        if (o->used) continue;
        o->px = (uint32_t *)kalloc((size_t)w * (size_t)h * sizeof(uint32_t));
        if (!o->px) return 0;

        o->used   = 1;
        o->stock  = 0;
        o->cursor = cursor;
        o->w      = (uint16_t)w;
        o->h      = (uint16_t)h;
        o->hot_x  = (int16_t)hx;
        o->hot_y  = (int16_t)hy;
        o->owner  = task_cur();
        o->sel16  = 0;
        return (HICON)(H_ICON_TAG | (unsigned)i);
    }

    kprintf("ico: no room for another icon, %d in use\n", ICON_MAX);
    return 0;
}

int icon_width(HICON h)
{
    struct icon_obj *o = icon_get(h);
    return o ? (int)o->w : 0;
}

int icon_height(HICON h)
{
    struct icon_obj *o = icon_get(h);
    return o ? (int)o->h : 0;
}

void icon_hotspot(HICON h, int *x, int *y)
{
    struct icon_obj *o = icon_get(h);

    if (x) *x = o ? o->hot_x : 0;
    if (y) *y = o ? o->hot_y : 0;
}

/*
 * **DestroyIcon REFUSES A STOCK ONE AND SUCCEEDS**, which is what
 * DeleteObject does for a stock brush and for the same reason: a
 * program that frees what LoadIcon handed it must not be able to take
 * the shell's own artwork away, and telling it so would be reporting a
 * failure for something it did correctly.
 */
/*
 * **AN HCURSOR IS A BLOCK A PROGRAM CAN LOCK**, in 3.1: a CURSORICONINFO
 * - the hotspot, the width, the height, the bytes per row, planes and
 * bits per pixel - followed by the AND mask and then the XOR mask, one
 * bit a pixel each with rows padded to a word. Office Manager locks the
 * cursor GetCursor names to learn its height and put its tooltip just
 * below the pointer; refused, it read through a null pointer and put the
 * tip anywhere. Built on the first lock, from the icon's own pixels, and
 * given back with the icon.
 */
static void release16(struct icon_obj *o)
{
    if (!o->sel16) return;
    kfree(seg_pointer(ldt_base(o->sel16)));
    ldt_free(o->sel16);
    o->sel16 = 0;
}

DWORD icon_lock16(HICON h)
{
    struct icon_obj *o = icon_get(h);
    int wb, size, x, y;
    uint8_t *m, *and_, *xor_;

    if (!o) return 0;
    if (o->sel16) return (DWORD)o->sel16 << 16;

    wb = ((o->w + 15) / 16) * 2;
    size = 12 + 2 * wb * o->h;
    m = (uint8_t *)kalloc_low((size_t)size);
    if (!m) return 0;
    for (x = 0; x < size; x++) m[x] = 0;
    m[0] = (uint8_t)o->hot_x;  m[1] = (uint8_t)(o->hot_x >> 8);
    m[2] = (uint8_t)o->hot_y;  m[3] = (uint8_t)(o->hot_y >> 8);
    m[4] = (uint8_t)o->w;      m[5] = (uint8_t)(o->w >> 8);
    m[6] = (uint8_t)o->h;      m[7] = (uint8_t)(o->h >> 8);
    m[8] = (uint8_t)wb;        m[9] = (uint8_t)(wb >> 8);
    m[10] = 1;
    m[11] = 1;
    and_ = m + 12;
    xor_ = and_ + wb * o->h;
    for (y = 0; y < o->h; y++)
        for (x = 0; x < o->w; x++) {
            uint32_t p = o->px[y * o->w + x];
            uint32_t st = p & 0x03000000ul;
            uint32_t rgb = p & 0x00FFFFFFul;
            int bit = 0x80 >> (x & 7), at = y * wb + x / 8;

            if (st == ICON_CLEAR || st == ICON_INVERT) and_[at] |= (uint8_t)bit;
            if (st == ICON_INVERT || (st == ICON_OPAQUE
                && ((rgb & 0xFF) + ((rgb >> 8) & 0xFF) + (rgb >> 16)) > 384))
                xor_[at] |= (uint8_t)bit;
        }
    o->sel16 = ldt_alloc(seg_linear(m), (uint32_t)size, 0);
    if (!o->sel16) { kfree(m); return 0; }
    return (DWORD)o->sel16 << 16;
}

BOOL DestroyIcon(HICON h)
{
    struct icon_obj *o = icon_get(h);

    if (!o) return FALSE;
    if (o->stock) return TRUE;

    release16(o);
    kfree(o->px);
    o->px   = 0;
    o->used = 0;
    return TRUE;
}

HICON CopyIcon(HICON h)
{
    struct icon_obj *o = icon_get(h);
    HICON out;
    struct icon_obj *n;
    int i, count;

    if (!o) return 0;

    out = icon_alloc(o->w, o->h, o->cursor, o->hot_x, o->hot_y);
    if (!out) return 0;

    n = icon_get(out);
    count = (int)o->w * (int)o->h;
    for (i = 0; i < count; i++) n->px[i] = o->px[i];
    return out;
}


void icon_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < ICON_MAX; i++) {
        struct icon_obj *o = &g_icons[i];

        if (!o->used || o->stock || !task || o->owner != task) continue;
        release16(o);
        kfree(o->px);
        o->px   = 0;
        o->used = 0;
        n++;
    }
    if (n) kprintf("ico: %d icons released with the task\n", n);
}

/* ------------------------------------------------------------------ */
/* Reading one out of a module.                                        */
/* ------------------------------------------------------------------ */

/*
 * A directory entry, in the two shapes the same fourteen bytes take.
 * **A CURSOR'S WIDTH AND HEIGHT ARE WORDS WHERE AN ICON'S ARE BYTES**,
 * so one layout read for both gives a cursor a height of its own width
 * times 256 - a plausible number and a picture nobody can draw.
 */
struct grp_entry {
    int      w, h, bits;
    uint16_t id;
};

static int grp_read(const uint8_t *e, int cursor, struct grp_entry *out)
{
    if (cursor) {
        out->w    = rd16(e + 0);
        /* A cursor directory stores DOUBLE the height, the way the DIB
           inside it does, because the mask is stacked under the image. */
        out->h    = rd16(e + 2) / 2;
        out->bits = rd16(e + 6);
        out->id   = rd16(e + 12);
    } else {
        out->w    = e[0] ? e[0] : 256;
        out->h    = e[1] ? e[1] : 256;
        out->bits = rd16(e + 6);
        out->id   = rd16(e + 12);
    }
    return out->w > 0 && out->h > 0;
}

/*
 * **THE DEEPEST ENTRY THIS DEVICE CAN USE, AND THAT IS NOT THE LAST
 * ONE.** The order in a directory is not fixed - the distribution has
 * both 1-then-4 and 4-then-1 - and 126 of its 470 directories are
 * monochrome only, so neither "the first" nor "the colour one" is a
 * rule. What decides it is the same number `GetDeviceCaps(NUMCOLORS)`
 * answers - DISPLAY_BITS, 16 since November 2026, where it was four bits
 * from 16.14: an entry deeper than the screen is no better than one
 * that fits, and among the rest more bits is more picture.
 */
static int grp_best(const uint8_t *dir, uint32_t len, int cursor,
                    struct grp_entry *out)
{
    uint16_t count;
    int i, best = -1;
    struct grp_entry e, b;

    if (len < 6) return 0;
    count = rd16(dir + 4);
    if (!count || (uint32_t)6 + (uint32_t)count * 14 > len) return 0;

    b.bits = 0; b.w = 0; b.h = 0; b.id = 0;
    for (i = 0; i < (int)count; i++) {
        if (!grp_read(dir + 6 + i * 14, cursor, &e)) continue;
        if (e.bits > DISPLAY_BITS) continue;   /* deeper than the screen */
        if (best < 0 || e.bits > b.bits) { b = e; best = i; }
    }

    /* Nothing fitted, which means every entry is deeper than the
       screen. Take the shallowest rather than refusing: a picture in
       approximate colours is better than a hole. */
    if (best < 0) {
        for (i = 0; i < (int)count; i++) {
            if (!grp_read(dir + 6 + i * 14, cursor, &e)) continue;
            if (best < 0 || e.bits < b.bits) { b = e; best = i; }
        }
    }
    if (best < 0) return 0;

    *out = b;
    return 1;
}

/*
 * The DIB inside an RT_ICON is DOUBLE height: the colour image, and
 * under it a one-bit mask of the same width whatever the colour depth
 * is. 16.14 recorded that and the reader has to honour it in two places -
 * the mask's stride is its own, and the colour image's height is half
 * what the header says.
 */
static int icon_decode(const uint8_t *res, uint32_t len, int cursor,
                       struct grp_entry *e, HICON *out)
{
    const uint8_t *bi = res;
    struct dib d;
    HICON h;
    struct icon_obj *o;
    uint32_t mask_off, mstride;
    int hx = 0, hy = 0, row, col;

    if (cursor) {
        /* Two words of hotspot in front of the header, which an icon
           does not have. Read as a header they are a size of 0 or 1 and
           the parse refuses - which is the right failure and the wrong
           reason, so the four bytes are stepped over here. */
        if (len < 4) return 0;
        hx = (int)rd16(res + 0);
        hy = (int)rd16(res + 2);
        bi = res + 4;
        len -= 4;
    }

    if (!dib_parse(bi, len, &d)) return 0;
    if (d.h < 2 || (d.h & 1)) {
        kprintf("ico: a %dx%d icon image is not double height\n", d.w, d.h);
        return 0;
    }

    mstride = (((uint32_t)d.w + 31) / 32) * 4;
    mask_off = d.head_bytes + d.stride * (uint32_t)(d.h / 2);
    if (mask_off + mstride * (uint32_t)(d.h / 2) > len) {
        kprintf("ico: the mask runs past the end of the resource\n");
        return 0;
    }

    h = icon_alloc(d.w, d.h / 2, cursor, hx, hy);
    if (!h) return 0;
    o = icon_get(h);

    for (row = 0; row < d.h / 2; row++) {
        /*
         * Both halves run bottom-up, so the mask row for picture row
         * `row` is counted from the bottom of the MASK rather than of
         * the whole resource. Taking it from the top puts the mask on
         * upside down, which leaves an icon looking like itself with
         * its transparency inverted.
         */
        const uint8_t *crow = bi + d.head_bytes
                            + d.stride * (uint32_t)(d.h / 2 - 1 - row);
        const uint8_t *mrow = bi + mask_off
                            + mstride * (uint32_t)(d.h / 2 - 1 - row);

        if (d.topdown) {
            crow = bi + d.head_bytes + d.stride * (uint32_t)row;
            mrow = bi + mask_off + mstride * (uint32_t)row;
        }

        for (col = 0; col < d.w; col++) {
            int      m = (mrow[col >> 3] >> (7 - (col & 7))) & 1;
            uint32_t v = dib_pixel(&d, crow, col);

            if (!m) {
                /*
                 * **A COLORREF IS NOT A DEVICE PIXEL**, for the third
                 * time in this file. `dib_pixel` answers 0x00rrggbb,
                 * which is what a surface wants; `SetPixel` takes
                 * 0x00bbggrr. Stored unswapped, every icon would come
                 * out with its red and blue exchanged - and the whole
                 * chrome palette is symmetric under that swap, so
                 * nothing this project draws could have shown it. The
                 * conversion belongs in the one place that knows it,
                 * which is `icon_colour`, exactly as 16.12's fix was a
                 * call to `plot_pen` rather than four conversions.
                 */
                o->px[row * d.w + col] =
                    ICON_OPAQUE | (icon_colour(v) & 0x00FFFFFFul);
            } else if (v & 0x00FFFFFFul) {
                o->px[row * d.w + col] = ICON_INVERT;
            } else {
                o->px[row * d.w + col] = ICON_CLEAR;
            }
        }
    }

    *out = h;
    return 1;
}

/*
 * **AN ICON OUT OF A FILE NOBODY LOADED**, which is what ExtractIcon is
 * for: the module has no selector, has never run and never will. So the
 * group directory and the image it names are looked up through
 * `ne_image_res` rather than through an instance, and everything after
 * that - the chooser, the three pixel states, the bottom-up mask - is
 * the same code the loaded path uses.
 *
 * `index` is a POSITION among the module's RT_GROUP_ICON resources
 * rather than an id, because that is what ExtractIcon's nIconIndex is;
 * see ne_image_res_enum for why the two are different questions.
 */
HICON icon_from_image(const struct ne_image *im, int index)
{
    const uint8_t *dir, *res;
    uint32_t dlen = 0, rlen = 0;
    struct grp_entry e;
    HICON h = 0;

    /* By position, because a named group has no id to look up by. */
    dir = ne_image_res_at(im, RT_GROUP_ICON, index, &dlen);
    if (!dir) return 0;
    if (!grp_best(dir, dlen, 0, &e)) return 0;

    res = ne_image_res(im, RT_ICON, NULL, e.id, NULL, &rlen);
    if (!res) {
        kprintf("ico: the directory names icon %u and it is not in the "
                "file\n", (uint32_t)e.id);
        return 0;
    }

    if (!icon_decode(res, rlen, 0, &e, &h)) return 0;
    return h;
}

HICON icon_from_res(WORD inst, WORD id, const char *name, int cursor)
{
    const uint8_t *dir, *res;
    uint32_t dlen = 0, rlen = 0;
    struct grp_entry e;
    HICON h = 0;

    dir = ne_res_find(inst, cursor ? RT_GROUP_CURSOR : RT_GROUP_ICON,
                      id, name, &dlen);
    if (!dir) {
        /*
         * **A PROGRAM MAY NAME THE RT_ICON DIRECTLY**, which a resource
         * compiler produces when an icon was declared without a group.
         * Trying the directory first and the image second is what makes
         * both spellings work, and the order matters: an RT_ICON with
         * the same id as a group is the group's own member.
         */
        res = ne_res_find(inst, cursor ? RT_CURSOR : RT_ICON,
                          id, name, &rlen);
        if (!res) return 0;
        e.w = e.h = e.bits = 0;
        if (icon_decode(res, rlen, cursor, &e, &h)) return h;
        return 0;
    }

    if (!grp_best(dir, dlen, cursor, &e)) return 0;

    res = ne_res_find(inst, cursor ? RT_CURSOR : RT_ICON, e.id, 0, &rlen);
    if (!res) {
        kprintf("ico: the directory names %s %u and it is not there\n",
                cursor ? "cursor" : "icon", (uint32_t)e.id);
        return 0;
    }

    if (!icon_decode(res, rlen, cursor, &e, &h)) return 0;
    return h;
}

BOOL DrawIcon(HDC hdc, int x, int y, HICON icon)
{
    struct icon_obj *o = icon_get(icon);
    int row, col;

    if (!o) return FALSE;

    for (row = 0; row < (int)o->h; row++) {
        for (col = 0; col < (int)o->w; col++) {
            uint32_t v = o->px[row * (int)o->w + col];

            if ((v & ICON_STATE) == ICON_CLEAR) {
                /* Transparent leaves whatever is underneath, which is
                   what makes an icon sit on the desktop rather than in
                   a box. */
                continue;
            }

            if ((v & ICON_STATE) == ICON_INVERT) {
                /*
                 * The third state, and the only one that has to READ
                 * the screen: the mask says leave it and the colour
                 * says flip it, which together are how a hollow cursor
                 * stays visible over anything. GetPixel answers
                 * CLR_INVALID for a pixel outside the clip - the
                 * refusal 16.22 recorded - so a clipped invert is skipped
                 * rather than drawn from a colour nobody read.
                 */
                COLORREF under = GetPixel(hdc, x + col, y + row);

                if (under != (COLORREF)0x80000000ul)
                    SetPixel(hdc, x + col, y + row,
                             (COLORREF)(~under & 0x00FFFFFFul));
                continue;
            }

            SetPixel(hdc, x + col, y + row, (COLORREF)(v & 0x00FFFFFFul));
        }
    }
    return TRUE;
}

int icon_item_height(void)
{
    return ICON_H + LABEL_GAP + FONT_HEIGHT * ICON_LABEL_LINES;
}

/*
 * Break a caption that does not fit into two lines at a space, the way
 * "Microsoft QBASIC" is broken in the reference capture. Returns the
 * number of characters that belong on the first line; the rest go on the
 * second and are clipped by the cell if they still do not fit.
 *
 * A caption with no space in it is not broken at all. 3.x let a long
 * single word overhang its cell rather than splitting it mid-word, and a
 * cell that is only ever as wide as the grid keeps the grid regular.
 */
static int break_label(HDC hdc, const char *s, int maxw)
{
    int len = 0, last_space = -1, i;

    while (s[len]) len++;
    if ((int)LOWORD(GetTextExtent(hdc, s, len)) <= maxw) return len;

    for (i = 0; i < len; i++) {
        if (s[i] != ' ') continue;
        if ((int)LOWORD(GetTextExtent(hdc, s, i)) > maxw) break;
        last_space = i;
    }
    return last_space < 0 ? len : last_space;
}

/* One centred line of caption, highlighted if the item is selected. */
static void draw_label_line(HDC hdc, int cx, int ty,
                            const char *s, int len, BOOL selected)
{
    int tw = (int)LOWORD(GetTextExtent(hdc, s, len));
    RECT r;

    if (len <= 0) return;

    /*
     * The caption carries the selection, not the icon. Highlighting the
     * picture as well would look like 95's behaviour rather than 3.x's,
     * and the reference capture is explicit: the selected item's label is
     * navy with white text and its icon is untouched.
     */
    r.left   = (int16_t)(cx - tw / 2 - LABEL_PAD);
    r.top    = (int16_t)(ty - LABEL_VPAD);
    r.right  = (int16_t)(cx - tw / 2 + tw + LABEL_PAD);
    r.bottom = (int16_t)(ty + FONT_HEIGHT + LABEL_VPAD);

    if (selected) {
        HBRUSH hi = CreateSolidBrush(RGB(0, 0, 0x80));
        FillRect(hdc, &r, hi);
        DeleteObject(hi);
        SetTextColor(hdc, RGB(255, 255, 255));
    } else {
        SetTextColor(hdc, RGB(0, 0, 0));
    }

    SetBkMode(hdc, TRANSPARENT);
    TextOut(hdc, cx - tw / 2, ty, s, len);
}

void icon_draw_item(HDC hdc, int cx, int y, HICON icon,
                    const char *label, BOOL selected, int maxw)
{
    DrawIcon(hdc, cx - ICON_W / 2, y, icon);
    icon_draw_label(hdc, cx, y, label, selected, maxw);
}

/*
 * The title alone, where an icon's picture is somebody else's: a
 * program's iconic window draws its own picture in its own WM_PAINT and
 * the system draws the name under it, which 3.1 did with a title window
 * of its own. `y` is the top of the picture, as for icon_draw_item.
 */
void icon_draw_label(HDC hdc, int cx, int y, const char *label,
                     BOOL selected, int maxw)
{
    int ty = y + ICON_H + LABEL_GAP;
    int first, len = 0;

    if (!label) return;
    while (label[len]) len++;

    first = break_label(hdc, label, maxw);
    draw_label_line(hdc, cx, ty, label, first, selected);

    /* The break is at a space, which belongs to neither line. */
    if (first < len) {
        int rest = first;
        if (label[rest] == ' ') rest++;
        draw_label_line(hdc, cx, ty + FONT_HEIGHT,
                        label + rest, len - rest, selected);
    }
}

/*
 * **THE DRAWN ONES BECOME ORDINARY OBJECTS**, which is what makes the
 * table the only kind of icon there is. They are marked stock so that a
 * program calling DestroyIcon on what it was handed cannot take the
 * shell's own artwork away - the rule `DeleteObject` has followed for a
 * stock brush since milestone 4.
 */
static HICON icon_from_art(const uint8_t *bits)
{
    HICON h = icon_alloc(ICON_W, ICON_H, 0, 0, 0);
    struct icon_obj *o = icon_get(h);
    int row, col;

    if (!o) return 0;
    o->stock = 1;
    o->owner = 0;

    for (row = 0; row < ICON_H; row++)
        for (col = 0; col < ICON_W; col++) {
            uint8_t v = bits[row * ICON_W + col];

            o->px[row * ICON_W + col] = (v == ICON_TRANSPARENT)
                ? ICON_CLEAR
                : (ICON_OPAQUE | (icon_colour(g_icon_palette[v])
                                  & 0x00FFFFFFul));
        }
    return h;
}

/*
 * **A CURSOR IS A PAIR OF ONE-BIT PLANES AND THAT IS THE WHOLE
 * FORMAT.** Measured before this was written: of the 119 cursors the
 * 3.11 distribution ships, every one is 32x32 with one plane and one
 * bit, and every directory offers exactly ONE entry - so where an icon
 * needed a chooser and a colour table, a cursor needs neither and the
 * two planes are all there is.
 *
 * The AND mask says whether the screen survives and the XOR image says
 * what is put there, which gives the same four cases `icon_decode`
 * reads out of a resource:
 *
 *      AND  XOR
 *       0    0    opaque black
 *       0    1    opaque white
 *       1    0    transparent
 *       1    1    INVERT - the screen, complemented
 *
 * This exists so that the pointer's own arrow is an ORDINARY OBJECT
 * rather than a second kind of thing with a second painter: a cursor
 * out of a module and the one drawn here are the same to everything
 * above them, which is what 16.27 did for the two drawn icons.
 *
 * Rows run TOP DOWN, unlike a DIB's, because artwork is written the way
 * it looks and there is nobody to disagree with - `mkicon.py` and
 * `mkfont.py` both hold their art that way for the same reason.
 */
HICON icon_from_planes(int w, int h, int hx, int hy,
                       const uint8_t *andm, const uint8_t *xorm,
                       int stride, int stock)
{
    HICON h2 = icon_alloc(w, h, 1, hx, hy);
    struct icon_obj *o = icon_get(h2);
    int row, col;

    if (!o) return 0;
    if (stock) { o->stock = 1; o->owner = 0; }

    for (row = 0; row < h; row++)
        for (col = 0; col < w; col++) {
            int a = (andm[row * stride + (col >> 3)] >> (7 - (col & 7))) & 1;
            int v = (xorm[row * stride + (col >> 3)] >> (7 - (col & 7))) & 1;

            o->px[row * w + col] =
                a ? (v ? ICON_INVERT : ICON_CLEAR)
                  : (ICON_OPAQUE | (icon_colour(v ? 0x00FFFFFFul : 0)
                                    & 0x00FFFFFFul));
        }
    return h2;
}

void icon_init(void)
{
    HICON grp = icon_from_art(g_icon_bits[0]);
    HICON app = icon_from_art(g_icon_bits[1]);
    HICON hlp = icon_from_art(g_icon_bits[2]);
    HICON dos = icon_from_art(g_icon_bits[3]);
    HICON prn = icon_from_art(g_icon_bits[4]);
    HICON tsk = icon_from_art(g_icon_bits[5]);

    /*
     * `icon.h` gives these two FIXED handles so that Program Manager's
     * static table can name them, and that is only true if they are the
     * first two objects made. Said out loud rather than relied on: a
     * later `icon_init` that allocated anything first would move them
     * and every program item would draw the wrong picture.
     */
    if (grp != IDI_GROUP || app != IDI_APP || hlp != IDI_HELP || dos != IDI_DOS
        || prn != IDI_PRINTER || tsk != IDI_TASKLIST)
        kprintf("ico: the drawn icons are not the first two objects\n");

    kprintf("ico: %u drawn icons, %ux%u, %u colours plus transparent; "
            "room for %u in all\n",
            (uint32_t)ICON_COUNT, (uint32_t)ICON_W, (uint32_t)ICON_H,
            (uint32_t)16, (uint32_t)ICON_MAX);
}
