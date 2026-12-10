/*
 * obm.c - USER's own bitmaps, the ones a NULL instance asks LoadBitmap
 * for.
 *
 * Milestone 16.50, and what chose it is that after 16.49 **this is the
 * only genuine gap left in a boot log**: everything else the running
 * applications are refused is a non-goal, a recorded decision, or a
 * check asserting a refusal on purpose. Two lines appear in every boot:
 *
 *     usr: LoadBitmap wants predefined bitmap #32750 ... not drawn
 *     usr: LoadBitmap wants predefined bitmap #32753 ... not drawn
 *
 * **EIGHT OF THE THIRTY-FOUR ARE ASKED FOR, BY FOUR APPLICATIONS THAT
 * ALL RUN HERE**, which is measured rather than assumed: the id is an
 * immediate at the call site, so the binaries can be asked, with
 * LOADBITMAP as the cross-check and GETMESSAGE at 23 of 24 as the
 * control. WINTUTOR wants the three caption glyphs, the up arrow and
 * the close box - it draws a mock Program Manager frame - MPLAYER wants
 * the left arrow, and WRITE and PBRUSH want the size box and the old
 * close box.
 *
 * **AND NOT ONE PIXEL HERE IS NEW ARTWORK.** Every one of these is
 * composed from shapes this kernel already draws and "Fidelity:
 * measured" already owns - `wm_raised`, `wm_triangle`, `wm_arrow` and
 * the system menu bar - which is the rule `GetSystemMetrics` has
 * followed since 16.6 applied to pixels rather than numbers. A second
 * copy of a measured shape is the copy that drifts, and decision 9 means
 * the alternative was drawing thirty-four pictures by hand.
 *
 * **WHAT THE DRIVER'S OWN COPIES SAY ABOUT THE CHROME** is worth more
 * than the bitmaps, and is in CLAUDE.md: three VGA-class drivers agree
 * byte for byte, three high-resolution ones carry the same shapes
 * scaled, and between them they confirm the caption triangle, the
 * caption button's width and its separator, the system menu bar and
 * where each glyph sits - settle the restore glyph's spacing, which
 * 16.42 had to choose - and correct the scroll bar's arrow, which is
 * not the caption's triangle at all.
 */

#include "user.h"
#include "gdi.h"
#include "gdiobj.h"
#include "window.h"
#include "serial.h"
#include "control.h"

/*
 * What each one DRAWS. The sizes are 16.47's, read out of VGA.DRV, and
 * every id is listed whether it is drawn or not - because **a refusal
 * that names the size is a drawing job and a refusal that does not is a
 * question**, which is the distinction 16.47 drew for the four cursors
 * it left.
 */
enum { OBM_NONE = 0, OBM_ARROW, OBM_CAPTION, OBM_SYSBAR, OBM_CORNER, OBM_DROP,
       OBM_CHECKS };

/* For OBM_ARROW, `arg` is a WM_TRI_ direction. For OBM_CAPTION it is
   the glyph: one triangle up, one down, or the pair. */
enum { CAP_REDUCE = 0, CAP_ZOOM, CAP_RESTORE };
#define CAP_PRESSED 0x80   /* the down state: wm_pressed, glyph one down and right */

/* For OBM_ARROW, the inactive form EnableScrollBar draws: the driver's
   OBM_*ARROWI, an arrow cut into the button - see wm_arrow_inactive. */
#define ARROW_I 0x10

struct obm {
    WORD        id;
    short       w, h;
    unsigned char kind, arg;
    const char *name;
};

static const struct obm g_obm[] = {
    { 32734, 17, 17, OBM_ARROW, WM_TRI_LEFT  | ARROW_I, "OBM_LFARROWI" },
    { 32735, 17, 17, OBM_ARROW, WM_TRI_RIGHT | ARROW_I, "OBM_RGARROWI" },
    { 32736, 17, 17, OBM_ARROW, WM_TRI_DOWN  | ARROW_I, "OBM_DNARROWI" },
    { 32737, 17, 17, OBM_ARROW, WM_TRI_UP    | ARROW_I, "OBM_UPARROWI" },
    { 32738,  7,  9, OBM_DROP,    0, "OBM_COMBO"      },
    { 32739,  7, 11, OBM_NONE,    0, "OBM_MNARROW"    },
    { 32740, 17, 17, OBM_NONE,    0, "OBM_LFARROWD"   },
    { 32741, 17, 17, OBM_NONE,    0, "OBM_RGARROWD"   },
    { 32742, 17, 17, OBM_NONE,    0, "OBM_DNARROWD"   },
    { 32743, 17, 17, OBM_NONE,    0, "OBM_UPARROWD"   },
    { 32744, 19, 18, OBM_CAPTION, CAP_RESTORE | CAP_PRESSED, "OBM_RESTORED" },
    { 32745, 19, 18, OBM_CAPTION, CAP_ZOOM | CAP_PRESSED,    "OBM_ZOOMD"    },
    { 32746, 19, 18, OBM_CAPTION, CAP_REDUCE | CAP_PRESSED,  "OBM_REDUCED"  },
    { 32747, 19, 18, OBM_CAPTION, CAP_RESTORE, "OBM_RESTORE" },
    { 32748, 19, 18, OBM_CAPTION, CAP_ZOOM,    "OBM_ZOOM"    },
    { 32749, 19, 18, OBM_CAPTION, CAP_REDUCE,  "OBM_REDUCE"  },
    { 32750, 17, 17, OBM_ARROW, WM_TRI_LEFT,  "OBM_LFARROW"  },
    { 32751, 17, 17, OBM_ARROW, WM_TRI_RIGHT, "OBM_RGARROW"  },
    { 32752, 17, 17, OBM_ARROW, WM_TRI_DOWN,  "OBM_DNARROW"  },
    { 32753, 17, 17, OBM_ARROW, WM_TRI_UP,    "OBM_UPARROW"  },
    { 32754, 36, 18, OBM_SYSBAR,  0, "OBM_CLOSE"      },
    { 32755, 25, 19, OBM_NONE,    0, "OBM_OLD_RESTORE" },
    { 32756, 25, 19, OBM_NONE,    0, "OBM_OLD_ZOOM"   },
    { 32757, 25, 19, OBM_NONE,    0, "OBM_OLD_REDUCE" },
    { 32758, 30, 10, OBM_NONE,    0, "OBM_BTNCORNERS" },
    { 32759, 56, 39, OBM_CHECKS,  0, "OBM_CHECKBOXES" },
    { 32760, 14, 14, OBM_NONE,    0, "OBM_CHECK"      },
    { 32761, 15, 15, OBM_NONE,    0, "OBM_BTSIZE"     },
    { 32762, 15, 15, OBM_NONE,    0, "OBM_OLD_LFARROW" },
    { 32763, 15, 15, OBM_NONE,    0, "OBM_OLD_RGARROW" },
    { 32764, 15, 15, OBM_NONE,    0, "OBM_OLD_DNARROW" },
    { 32765, 15, 15, OBM_NONE,    0, "OBM_OLD_UPARROW" },
    { 32766, 13, 14, OBM_CORNER,  0, "OBM_SIZE"       },
    { 32767, 50, 19, OBM_NONE,    0, "OBM_OLD_CLOSE"  },
};

#define OBM_COUNT ((int)(sizeof g_obm / sizeof g_obm[0]))

static const struct obm *obm_find(WORD id)
{
    int i;

    for (i = 0; i < OBM_COUNT; i++)
        if (g_obm[i].id == id) return &g_obm[i];
    return 0;
}

/*
 * **A SCROLL ARROW BITMAP IS A WHOLE BUTTON**, which is the thing the
 * measurement says that nobody would guess from the name: seventeen by
 * seventeen, a one-pixel black rule all the way round, a raised bevel
 * inside that, and the glyph on top. Our own bar is sixteen wide
 * because it draws one of those rules itself - 16.47 - so this is the
 * self-contained form a program blitting it expects rather than what
 * `scroll.c` paints.
 */
static void draw_arrow_button(HDC dc, const struct obm *o)
{
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RECT r;

    r.left = 0; r.top = 0; r.right = o->w; r.bottom = o->h;
    FillRect(dc, &r, black);
    wm_raised(dc, 1, 1, o->w - 2, o->h - 2);

    void (*draw)(HDC, int, int, int) =
        (o->arg & ARROW_I) ? wm_arrow_inactive : wm_arrow;

    switch (o->arg & 3) {
    case WM_TRI_UP:    draw(dc, o->w / 2, 5, WM_TRI_UP);    break;
    /* The triangle is rows 5 to 8 pointing up and 8 to 11 pointing
       down, as the driver's OBM_UPARROW and OBM_DNARROW have it and
       scroll.c draws it; wm_arrow's `cy` is its top row, so 5 and 8.
       The down and right arrows were drawn three pixels too far in
       until the inactive ones were measured. */
    case WM_TRI_DOWN:  draw(dc, o->w / 2, 8, WM_TRI_DOWN); break;
    case WM_TRI_LEFT:  draw(dc, 5, o->h / 2, WM_TRI_LEFT);  break;
    default:           draw(dc, 8, o->h / 2, WM_TRI_RIGHT); break;
    }
}

/*
 * **AND A CAPTION BITMAP IS NINETEEN WIDE FOR AN EIGHTEEN-WIDE BUTTON**,
 * the extra column being the black separator "Fidelity: measured"
 * records between a box and whatever is beside it. The driver putting
 * it INSIDE the bitmap is what settles that it belongs to the box
 * rather than to the caption - and the glyph rows it carries, 1 3 5 7
 * and nothing else, are the measured triangle exactly.
 *
 * The positions are the driver's and they agree with ours: maximise six
 * rows down the button, minimise seven, and the restore pair at four
 * and ten - **two rows apart, which 16.42 had to CHOOSE** because no
 * capture on hand showed a maximised 3.11 window.
 */
static void draw_caption_bitmap(HDC dc, const struct obm *o)
{
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    int down = (o->arg & CAP_PRESSED) ? 1 : 0;
    int bx = 1, cx = bx + (o->w - 1) / 2 - 1 + down;
    RECT r;

    r.left = 0; r.top = 0; r.right = 1; r.bottom = o->h;
    FillRect(dc, &r, black);                    /* the separator column */
    if (down) wm_pressed(dc, bx, 0, o->w - 1, o->h);
    else      wm_raised(dc, bx, 0, o->w - 1, o->h);

    switch (o->arg & ~CAP_PRESSED) {
    case CAP_ZOOM:
        wm_triangle(dc, cx, 6 + down, WM_TRI_UP);
        break;
    case CAP_REDUCE:
        wm_triangle(dc, cx, 7 + down, WM_TRI_DOWN);
        break;
    default:
        wm_triangle(dc, cx, 4 + down, WM_TRI_UP);
        wm_triangle(dc, cx, 10 + down, WM_TRI_DOWN);
        break;
    }
}

/*
 * **OBM_CLOSE IS TWO CELLS SIDE BY SIDE**, which is the other thing the
 * profile says and the name does not: thirty-six wide for an eighteen
 * -wide box, with the bar drawn twice. That is the up state and the
 * down state, which is how a program that draws its own caption gets
 * both without a second resource - and a reader that took the width
 * literally would blit a box twice as wide as the one it meant.
 *
 * The bar itself is the measured 13 by 3, inset two columns and seven
 * rows into its box, which the driver confirms to the pixel.
 */
static void draw_close_bitmap(HDC dc, const struct obm *o)
{
    int cell = o->w / 2, i;

    for (i = 0; i < 2; i++) {
        wm_raised(dc, i * cell, 0, cell, o->h);
        wm_sysmenu_bar(dc, i * cell, 0);
    }
}

/*
 * **OBM_SIZE IS TWO RECTANGLES, AND ITS PROFILES ADMIT NO OTHER SHAPE**:
 * an eight by eight ink box at (0,6) of a thirteen by fourteen bitmap,
 * rows 8 8 3 3 3 3 3 3 and columns 2 2 2 2 2 8 8 8 - the top two rows
 * and the right three columns of the square, black on white. That is
 * geometry in the sense the caption's 7 by 4 triangle is, read off
 * VGA.DRV in 16.55 because WRITE and PBRUSH have call sites that ask for it.
 */
/*
 * **OBM_COMBO IS THE SCROLL BAR'S ARROW, POINTING DOWN**, which its
 * profile in VGA.DRV says once it is read as black on white: rows 3 3 3
 * 7 5 3 1 0 0 and columns 1 2 6 7 6 2 1 - a 3 by 3 stem in the top three
 * rows and the 7 by 4 triangle under it, in a 7 by 9 bitmap. Read in
 * Office 4.2's polish, because Word 6 draws its Undo and Redo split
 * buttons' drop-down arrows with it and drew nothing at all without it.
 */
static void draw_drop_bitmap(HDC dc, const struct obm *o)
{
    RECT r;

    r.left = 0; r.top = 0; r.right = o->w; r.bottom = o->h;
    FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    wm_arrow(dc, 3, 3, WM_TRI_DOWN);
}

static void draw_corner_bitmap(HDC dc, const struct obm *o)
{
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RECT r;

    r.left = 0; r.top = 0; r.right = o->w; r.bottom = o->h;
    FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    r.left = 0; r.top = 6; r.right = 8; r.bottom = 8;
    FillRect(dc, &r, black);
    r.left = 5; r.top = 6; r.right = 8; r.bottom = 14;
    FillRect(dc, &r, black);
}

/*
 * **OBM_CHECKBOXES, THE SHEET 3.1's BUTTON DREW FROM**: four 13 by 13
 * cells across, fourteen apart - normal, checked, pushed, pushed and
 * checked - in three bands thirteen deep: check boxes, radio buttons and
 * three-state boxes. The geometry and the check-box band are the
 * driver's, read off its profile; the cells are btn_mark's, which BUTTON
 * draws with too. Office 4.3's Setup blits from it into its owner-drawn
 * options list, which showed a dot per row until this was drawn.
 */
static void draw_checks_bitmap(HDC dc, const struct obm *o)
{
    RECT r;
    int band, col;

    r.left = 0; r.top = 0; r.right = o->w; r.bottom = o->h;
    FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    for (band = 0; band < 3; band++)
        for (col = 0; col < 4; col++) {
            int on = col & 1, pushed = col >> 1;
            int state = on ? (band == 2 ? 2 : 1) : 0;

            btn_mark(dc, col * 14, band * 13, band == 1, state, pushed, 1);
        }
}

/*
 * One of USER's own bitmaps, or zero with a line saying which and how
 * big it would be. The caller owns what comes back and deletes it,
 * which is what LoadBitmap promises - so this builds a fresh one every
 * time rather than handing out a cached handle somebody could destroy.
 */
WORD obm_load(WORD id)
{
    const struct obm *o = obm_find(id);
    HDC screen, mem;
    HBITMAP bm, old;

    if (!o) {
        kprintf("usr: LoadBitmap asked for #%u, which is not one of "
                "USER's own\n", (uint32_t)id);
        return 0;
    }
    if (o->kind == OBM_NONE) {
        kprintf("usr: LoadBitmap wants %s, %dx%d - measured out of the "
                "display driver and not drawn here\n",
                o->name, o->w, o->h);
        return 0;
    }

    screen = GetDC(0);
    bm = CreateCompatibleBitmap(screen, o->w, o->h);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (!bm || !mem) {
        if (bm) DeleteObject((HGDIOBJ)bm);
        if (mem) DeleteDC(mem);
        return 0;
    }

    old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);
    switch (o->kind) {
    case OBM_ARROW:   draw_arrow_button(mem, o);   break;
    case OBM_CAPTION: draw_caption_bitmap(mem, o); break;
    case OBM_CORNER:  draw_corner_bitmap(mem, o);  break;
    case OBM_DROP:    draw_drop_bitmap(mem, o);    break;
    case OBM_CHECKS:  draw_checks_bitmap(mem, o);  break;
    default:          draw_close_bitmap(mem, o);   break;
    }
    SelectObject(mem, (HGDIOBJ)old);
    DeleteDC(mem);

    /*
     * **OBM_COMBO IS MONOCHROME IN THE DRIVER**, one bit a pixel, so a
     * program blits it in its own colours - white becoming the button
     * face, black the text colour. Drawn black on white above, it is
     * marked so; a colour bitmap put a white box round every arrow.
     */
    if (o->kind == OBM_DROP || o->kind == OBM_CHECKS) {
        struct gdi_obj *bo = obj_get((HGDIOBJ)bm, OBJ_BITMAP);

        if (bo) bo->u.bitmap.mono = 1;
    }

    kprintf("usr: %s, %dx%d, drawn from the measured shapes\n",
            o->name, o->w, o->h);
    return (WORD)bm;
}

/*
 * **WHAT THIS CHECKS IS THE GEOMETRY, NOT THE PICTURE.** Where a glyph
 * sits is checked by looking at it and a screenshot is where that
 * belongs; what no eye can check is that the bitmap is the size the
 * driver says and that the shapes landed inside it rather than off the
 * edge - which for a 7 by 7 arrow in a 15-pixel interior is four pixels
 * of margin and is exactly the kind of thing that is right until a
 * number changes.
 */
void obm_selftest(void)
{
    int score = 0, i, drawn = 0, bw = 0, bh = 0;
    WORD bm;
    HDC screen, mem;

    for (i = 0; i < OBM_COUNT; i++)
        if (g_obm[i].kind != OBM_NONE) drawn++;

    /* 0. Every id the vendor's header names is in the table, numbered
          contiguously, which is what 16.47 measured the driver to hold. */
    if (OBM_COUNT == 34 && g_obm[0].id == 32734 &&
        g_obm[OBM_COUNT - 1].id == 32767) score |= 1 << 0;
    if (drawn == 18) score |= 1 << 1;      /* 9, the three pressed caption boxes, OBM_COMBO Word 6 asks for, OBM_CHECKBOXES Office 4.3's Setup does, and the four inactive arrows EnableScrollBar draws */

    /* 2-3. A drawn one comes back, at the driver's own size. */
    bm = obm_load(32753);                       /* OBM_UPARROW */
    if (bm) score |= 1 << 2;
    gdi_bitmap_size((HBITMAP)bm, &bw, &bh);
    if (bm && bw == 17 && bh == 17) score |= 1 << 3;

    /*
     * 4-6. And the right pixels are at the corners and the apex. The
     *      outer rule is black all the way round, the bevel's top left
     *      is white, and the arrow's apex is black - which is what says
     *      the glyph went in rather than off the edge.
     */
    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (bm && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);

        if (GetPixel(mem, 0, 0) == RGB(0, 0, 0) &&
            GetPixel(mem, 16, 16) == RGB(0, 0, 0)) score |= 1 << 4;
        if (GetPixel(mem, 1, 1) == RGB(255, 255, 255)) score |= 1 << 5;
        if (GetPixel(mem, 8, 5) == RGB(0, 0, 0) &&
            GetPixel(mem, 8, 11) == RGB(0, 0, 0)) score |= 1 << 6;
        SelectObject(mem, (HGDIOBJ)old);
        DeleteDC(mem);
    }
    if (bm) DeleteObject((HGDIOBJ)bm);

    /* 7. One that is measured and not drawn answers zero rather than a
          blank bitmap, which is 16.47's rule for the four cursors. */
    if (!obm_load(32767)) score |= 1 << 7;     /* OBM_OLD_CLOSE */
    /* 8. And an id that is not USER's at all is a different refusal. */
    if (!obm_load(1234)) score |= 1 << 8;

    /*
     * 9-11. **AND THE CAPTION BITMAP IS WHERE THE CONFIRMATIONS ARE**,
     *       so it is checked separately from the arrow: nineteen wide
     *       for an eighteen-wide button, a black separator column down
     *       the left of it, and the glyph where the driver puts it.
     *
     *       Bit 11 is the one 16.42 could not have: the restore pair at
     *       rows 4 and 10, **two apart**, which that milestone had to
     *       choose because no capture on hand showed a maximised 3.11
     *       window - and which three display drivers now settle.
     */
    bm = obm_load(32748);                       /* OBM_ZOOM */
    gdi_bitmap_size((HBITMAP)bm, &bw, &bh);
    if (bm && bw == 19 && bh == 18) score |= 1 << 9;

    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (bm && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);

        if (GetPixel(mem, 0, 0) == RGB(0, 0, 0) &&
            GetPixel(mem, 0, 17) == RGB(0, 0, 0) &&
            GetPixel(mem, 1, 0) == RGB(255, 255, 255)) score |= 1 << 10;
        SelectObject(mem, (HGDIOBJ)old);
        DeleteDC(mem);
    }
    if (bm) DeleteObject((HGDIOBJ)bm);

    bm = obm_load(32747);                       /* OBM_RESTORE */
    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (bm && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);
        int cx = 1 + (19 - 1) / 2 - 1;

        /* The two apexes, and the two clear rows between the triangles
           that are the whole of what "two apart" means. */
        if (GetPixel(mem, cx, 4) == RGB(0, 0, 0) &&
            GetPixel(mem, cx, 10) == RGB(0, 0, 0) &&
            GetPixel(mem, cx, 8) != RGB(0, 0, 0) &&
            GetPixel(mem, cx, 9) != RGB(0, 0, 0)) score |= 1 << 11;
        SelectObject(mem, (HGDIOBJ)old);
        DeleteDC(mem);
    }
    if (bm) DeleteObject((HGDIOBJ)bm);

    /*
     * 12. **OBM_SIZE IS THE SQUARE'S TOP TWO ROWS AND RIGHT THREE
     *     COLUMNS**, so the pixel just inside that corner is white and
     *     the corners of the two bars are black - and every count the
     *     profile measured is checked, rows and columns both, because a
     *     bar one pixel off still draws something plausible.
     */
    bm = obm_load(32766);
    gdi_bitmap_size((HBITMAP)bm, &bw, &bh);
    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (bm && mem && bw == 13 && bh == 14) {
        static const int rows[14] = { 0, 0, 0, 0, 0, 0, 8, 8, 3, 3, 3, 3, 3, 3 };
        static const int cols[13] = { 2, 2, 2, 2, 2, 8, 8, 8, 0, 0, 0, 0, 0 };
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);
        int x, y, n, ok = 1;

        for (y = 0; y < 14; y++) {
            for (n = 0, x = 0; x < 13; x++) n += GetPixel(mem, x, y) == RGB(0, 0, 0);
            if (n != rows[y]) ok = 0;
        }
        for (x = 0; x < 13; x++) {
            for (n = 0, y = 0; y < 14; y++) n += GetPixel(mem, x, y) == RGB(0, 0, 0);
            if (n != cols[x]) ok = 0;
        }
        if (ok && GetPixel(mem, 4, 8) == RGB(255, 255, 255)) score |= 1 << 12;
        SelectObject(mem, (HGDIOBJ)old);
    }
    if (mem) DeleteDC(mem);
    if (bm) DeleteObject((HGDIOBJ)bm);

    /*
     * 13. **THE CHECK-BOX BAND IS THE DRIVER'S, ROW FOR ROW**: the ink in
     *     each of its thirteen rows across all four cells, as the profile
     *     of VGA.DRV's own OBM_CHECKBOXES counts it. A tick, a twelve-pixel
     *     box or a one-pixel pushed frame each changes a row.
     */
    bm = obm_load(32759);
    gdi_bitmap_size((HBITMAP)bm, &bw, &bh);
    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (bm && mem && bw == 56 && bh == 39) {
        static const int rows[13] = { 52, 32, 16, 16, 16, 16, 14,
                                      16, 16, 16, 16, 32, 52 };
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);
        int x, y, n, ok = 1;

        for (y = 0; y < 13; y++) {
            for (n = 0, x = 0; x < 56; x++)
                n += GetPixel(mem, x, y) == RGB(0, 0, 0);
            if (n != rows[y]) ok = 0;
        }
        if (ok) score |= 1 << 13;
        SelectObject(mem, (HGDIOBJ)old);
    }
    if (mem) DeleteDC(mem);
    if (bm) DeleteObject((HGDIOBJ)bm);

    /*
     * 14-15. **THE INACTIVE ARROWS ARE THE DRIVER'S, PIXEL FOR PIXEL** at
     *     the places that tell the rule apart: OBM_UPARROWI's apex and
     *     stem grey, white one right and one down of the stem, and the
     *     one pixel the driver moved - white at (5,9) and face at (10,9),
     *     where the plain rule would have them the other way round; and
     *     OBM_DNARROWI's white under its point, which the rule gives.
     */
    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    bm = obm_load(32737);                       /* OBM_UPARROWI */
    if (bm && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);

        if (GetPixel(mem, 8, 5) == RGB(128, 128, 128) &&
            GetPixel(mem, 8, 11) == RGB(128, 128, 128) &&
            GetPixel(mem, 10, 12) == RGB(255, 255, 255) &&
            GetPixel(mem, 5, 9) == RGB(255, 255, 255) &&
            GetPixel(mem, 10, 9) == RGB(192, 192, 192)) score |= 1 << 14;
        SelectObject(mem, (HGDIOBJ)old);
    }
    if (bm) DeleteObject((HGDIOBJ)bm);
    bm = obm_load(32736);                       /* OBM_DNARROWI */
    if (bm && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);

        if (GetPixel(mem, 8, 11) == RGB(128, 128, 128) &&
            GetPixel(mem, 9, 12) == RGB(255, 255, 255) &&
            GetPixel(mem, 12, 9) == RGB(255, 255, 255) &&
            GetPixel(mem, 13, 9) == RGB(192, 192, 192)) score |= 1 << 15;
        SelectObject(mem, (HGDIOBJ)old);
    }
    if (bm) DeleteObject((HGDIOBJ)bm);
    if (mem) DeleteDC(mem);

    if (score == 65535)
        kprintf("obm: selftest OK, %d of 65535\n", score);
    else
        kprintf("obm: SELFTEST WRONG, %d of 65535\n", score);
}
