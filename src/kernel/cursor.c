/*
 * cursor.c - the mouse pointer.
 *
 * A white arrow with a black outline, saved and restored under. The first
 * cut inverted the pixels beneath instead, which removes itself just as
 * cleanly but takes its colour from whatever it is over: black on the white
 * client area and a bright pink on the teal desktop. Nothing in 1993 looked
 * like that.
 *
 * The save-under is a memory DC and two BitBlts, which is how it would
 * have been written if GDI had existed first, and is what gives SRCCOPY its
 * first real user in both directions.
 *
 * There is no damage tracking yet, so anything repainting under a visible
 * pointer must hide it first or the saved pixels go stale.
 *
 * The shape is recreated, not extracted.
 *
 * **AND SINCE 16.34 THE SHAPE IS A HANDLE RATHER THAN A CONSTANT.** The
 * arrow below is an ordinary icon object built out of its own two
 * planes, so a cursor a program loaded out of its resources and the one
 * drawn here are the same kind of thing and there is one painter. What
 * that buys is the third pixel state: **six of Paintbrush's seven
 * cursors INVERT and four of them are nothing else**, because a paint
 * program's crosshair has to be visible over whatever the user has
 * already painted. A pointer that could only put pixels down would draw
 * those four as nothing at all.
 */

#include "cursor.h"
#include "gdi.h"
#include "icon.h"
#include "window.h"
#include "user.h"
#include "serial.h"

/*
 * **THE ELEVEN PREDEFINED CURSORS ARE THE DISPLAY DRIVER'S, NOT USER'S**,
 * which 16.47 measured and which is why nothing in this project had a
 * reference for them: USER.EXE carries two cursors, and VGA.DRV, XGA.DRV,
 * 8514.DRV, SUPERVGA.DRV, SVGA256.DRV and V7VGA.DRV carry ELEVEN EACH -
 * the same eleven, which is exactly the number of IDC_ constants the 3.1
 * SDK documents. A cursor was device-dependent, so the shapes shipped
 * with the device.
 *
 * What was measured off them, and what was not:
 *
 *                 cell     ink    hotspot in the cell
 *   IDC_ARROW     32x32   12x20   ( 0, 0)
 *   IDC_IBEAM     32x32    7x17   (15,16)   27 pixels, ALL INVERT
 *   IDC_WAIT      32x32   15x27   (16,16)
 *   IDC_SIZENWSE  32x32   12x12   ( 7, 6)
 *   IDC_SIZENESW  32x32   12x12   (24, 6)   the same ink, mirrored
 *   IDC_SIZEWE    32x32   16x10   (17, 8)
 *   IDC_SIZENS    32x32   12x18   (14,10)
 *
 * **The sizes and the hotspots are measured; the shapes are drawn here**,
 * which is the split decision 9 forces and is the same one the font and
 * the icons are held on. What identified which cursor is which is the
 * ROW PROFILE - the ink width per row - rather than the pixels: an
 * hourglass is wide, narrow, wide, a vertical double arrow is head,
 * shaft, head, and an I-beam is serif, stem, serif. No artwork was read.
 *
 * **AND OURS ARE DRAWN AT INK SIZE RATHER THAN IN A 32x32 CELL**, with
 * the hotspot moved by the ink's origin, because `cursor_box` positions
 * by the hotspot and the cell around the ink is invisible. The arrow's
 * (0,0) is unchanged; the rest are the cell hotspot less the ink's top
 * left, and the two diagonals landing on the same (5,5) from different
 * corners of their cells is the check that the arithmetic is right.
 *
 * **ALL ELEVEN ARE DRAWN**, as of 16.55. The last four - IDC_CROSS,
 * IDC_UPARROW, IDC_SIZE and IDC_ICON - waited from 16.47 because nothing
 * running here asked for one, and drawing them was artwork rather than
 * a question. Their silhouettes are built from the measured profiles
 * and their insides are this project's, a black outline round white.
 */

/* O outline, drawn black.  W fill, drawn white.
   I invert, which flips what is under it.  . transparent.

   **THE PICTURE IS THE DATA.** Before 16.47 the arrow was two arrays of
   hex with the picture in a comment beside them, and the file's own
   comment worried about the two drifting apart - which they had: the
   picture inked eleven columns and `ARROW_W` said twelve. There is one
   copy now and a wrong width is a wrong picture. */

#define CUR_MAXW 24             /* wider than any shape below */

struct curshape {
    WORD                id;     /* the IDC_ constant, or 0 for the arrow */
    int                 w, h;
    int                 hx, hy; /* in the INK, not in a 32x32 cell */
    const char *const  *rows;
};

/*
 * 12 by 20, hotspot (0,0) at the point. Four rows taller than the shape
 * this project drew before the driver was measured, and one column
 * wider: the profile widens for eleven rows and then carries a tail,
 * where ours stopped at sixteen rows.
 */
static const char *const art_arrow[] = {
    "O...........",
    "OO..........",
    "OWO.........",
    "OWWO........",
    "OWWWO.......",
    "OWWWWO......",
    "OWWWWWO.....",
    "OWWWWWWO....",
    "OWWWWWWWO...",
    "OWWWWWWWWO..",
    "OWWWWWWWWWO.",
    "OWWWWWOOOOOO",
    "OWWOWWO.....",
    "OWO.OWWO....",
    "OO..OWWO....",
    "O....OWWO...",
    ".....OWWO...",
    "......OWWO..",
    "......OWWO..",
    ".......OO...",
};

/*
 * 7 by 17, and EVERY PIXEL INVERTS - 27 of them, which is what the
 * measurement says and what makes this the one shape that is visible
 * over black text and white paper alike. 16.34 found the same thing from
 * the other direction, counting a distribution I-beam at 27 invert
 * pixels and no opaque ones.
 *
 * Serif, fifteen rows of stem, serif: 6 + 15 + 6, and the serifs are
 * staggered by one so that the box is seven wide rather than six.
 */
static const char *const art_ibeam[] = {
    "IIIIII.",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    "...I...",
    ".IIIIII",
};

/*
 * 15 by 27, hotspot dead centre. The profile is 15,15,15 then six rows
 * of 13, a taper to 5, three rows of 5, the taper back and six more
 * rows of 13, then 15,15,15 - which is an hourglass and nothing else.
 */
static const char *const art_wait[] = {
    "OOOOOOOOOOOOOOO",
    "OWWWWWWWWWWWWWO",
    "OOOOOOOOOOOOOOO",
    ".OWWWWWWWWWWWO.",
    ".OWOOOOOOOOOWO.",
    ".OWOWWWWWWWOWO.",
    ".OWOWWWWWWWOWO.",
    ".OWOWWWWWWWOWO.",
    ".OWOWWWWWOWOWO.",
    "..OWOWWWWWOWO..",
    "...OWOWWWOWO...",
    "....OWOWOWO....",
    ".....OWOWO.....",
    ".....OWOWO.....",
    ".....OWOWO.....",
    "....OWWOWWO....",
    "...OWWWOWWWO...",
    "..OWWWWOWWWWO..",
    ".OWWWWWOWWWWWO.",
    ".OWOOOOOOOOOWO.",
    ".OWOWWWWWWWOWO.",
    ".OWOWWWWWWWOWO.",
    ".OWOWWWWWWWOWO.",
    ".OWOOOOOOOOOWO.",
    "OOOOOOOOOOOOOOO",
    "OWWWWWWWWWWWWWO",
    "OOOOOOOOOOOOOOO",
};

/*
 * 16 by 10, hotspot (7,5) - the centre of its own ink. Head, shaft,
 * head, on the horizontal.
 */
static const char *const art_sizewe[] = {
    "...O........O...",
    "..OO........OO..",
    ".OOOOOOOOOOOOOO.",
    "OOWWWWWWWWWWWWOO",
    "OWWWWWWWWWWWWWWO",
    "OWWWWWWWWWWWWWWO",
    "OOWWWWWWWWWWWWOO",
    ".OOOOOOOOOOOOOO.",
    "..OO........OO..",
    "...O........O...",
};

/*
 * 12 by 18, hotspot (5,8). The same arrow on the vertical, and its
 * profile in the driver - 2,4,6,8,10,12,12 then four rows of shaft then
 * 12,12 and back down - is the clearest of the eleven.
 */
static const char *const art_sizens[] = {
    ".....OO.....",
    "....OOOO....",
    "...OOWWOO...",
    "..OOWWWWOO..",
    ".OOWWWWWWOO.",
    "OOWWWWWWWWOO",
    "OOOOWWWWOOOO",
    "...OWWWWO...",
    "...OWWWWO...",
    "...OWWWWO...",
    "...OWWWWO...",
    "OOOOWWWWOOOO",
    "OOWWWWWWWWOO",
    ".OOWWWWWWOO.",
    "..OOWWWWOO..",
    "...OOWWOO...",
    "....OOOO....",
    ".....OO.....",
};

/*
 * 12 by 12 each, hotspot (5,5) in both - which is the check that the
 * conversion from cell to ink coordinates is right, because the two sit
 * at opposite ends of their 32x32 cells, (7,6) and (24,6), and come out
 * at the same place in their own ink.
 */
static const char *const art_sizenwse[] = {
    "OOOOOO......",
    "OWWWWO......",
    "OWWWO.......",
    "OWOWO.......",
    "OOO.OWO.....",
    "OO...OWO....",
    "....OWO...OO",
    ".....OWO.OOO",
    ".......OWOWO",
    ".......OWWWO",
    "......OWWWWO",
    "......OOOOOO",
};

static const char *const art_sizenesw[] = {
    "......OOOOOO",
    "......OWWWWO",
    ".......OWWWO",
    ".......OWOWO",
    ".....OWO.OOO",
    "....OWO...OO",
    "OO...OWO....",
    "OOO.OWO.....",
    "OWOWO.......",
    "OWWWO.......",
    "OWWWWO......",
    "OOOOOO......",
};

/*
 * 19 by 19, hotspot (9,9) - the centre. One row of nineteen and
 * every other row a single pixel, all of it black and none of it
 * outline, which is the profile and the counts both: 37 black, 0 white.
 */
static const char *const art_cross[] = {
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    "OOOOOOOOOOOOOOOOOOO",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
    ".........O.........",
};

/*
 * 14 by 28, hotspot (6,0) at the tip. The head widens two pixels
 * every two rows to a base fourteen wide and four rows deep, then a
 * shaft eight wide for twelve - the driver's profile row for row.
 */
static const char *const art_uparrow[] = {
    "......OO......",
    "......OO......",
    ".....OOOO.....",
    ".....OWWO.....",
    "....OOWWOO....",
    "....OWWWWO....",
    "...OOWWWWOO...",
    "...OWWWWWWO...",
    "..OOWWWWWWOO..",
    "..OWWWWWWWWO..",
    ".OOWWWWWWWWOO.",
    ".OWWWWWWWWWWO.",
    "OOWWWWWWWWWWOO",
    "OWWWWWWWWWWWWO",
    "OWWWWWWWWWWWWO",
    "OOOOWWWWWWOOOO",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OWWWWWWO...",
    "...OOOOOOOO...",
};

/*
 * 24 by 24, hotspot (11,12). Two double arrows crossed, the
 * horizontal the vertical transposed - which reproduces the driver's
 * profile exactly, including the 8, 10 and 12 where the side heads
 * begin beside the shaft.
 */
static const char *const art_size[] = {
    "...........OO...........",
    "..........OOOO..........",
    ".........OOWWOO.........",
    "........OOWWWWOO........",
    ".......OOWWWWWWOO.......",
    ".......OOOOWWOOOO.......",
    "..........OWWO..........",
    "....OO....OWWO....OO....",
    "...OOO....OWWO....OOO...",
    "..OOWO....OWWO....OWOO..",
    ".OOWWOOOOOOWWOOOOOOWWOO.",
    "OOWWWWWWWWWWWWWWWWWWWWOO",
    "OOWWWWWWWWWWWWWWWWWWWWOO",
    ".OOWWOOOOOOWWOOOOOOWWOO.",
    "..OOWO....OWWO....OWOO..",
    "...OOO....OWWO....OOO...",
    "....OO....OWWO....OO....",
    "..........OWWO..........",
    ".......OOOOWWOOOO.......",
    ".......OOWWWWWWOO.......",
    "........OOWWWWOO........",
    ".........OOWWOO.........",
    "..........OOOO..........",
    "...........OO...........",
};

/*
 * 18 by 13, hotspot (8,6). A solid block, which is all the profile
 * says - eighteen in every row. The white ring one in is ours.
 */
static const char *const art_icon[] = {
    "OOOOOOOOOOOOOOOOOO",
    "OWWWWWWWWWWWWWWWWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWOOOOOOOOOOOOOOWO",
    "OWWWWWWWWWWWWWWWWO",
    "OOOOOOOOOOOOOOOOOO",
};

static const struct curshape g_shapes[] = {
    { IDC_ARROW,    12, 20, 0,  0, art_arrow    },
    { IDC_IBEAM,     7, 17, 3,  9, art_ibeam    },
    { IDC_WAIT,     15, 27, 7, 13, art_wait     },
    { IDC_SIZENWSE, 12, 12, 5,  5, art_sizenwse },
    { IDC_SIZENESW, 12, 12, 5,  5, art_sizenesw },
    { IDC_SIZEWE,   16, 10, 7,  5, art_sizewe   },
    { IDC_SIZENS,   12, 18, 5,  8, art_sizens   },
    { IDC_CROSS,    19, 19, 9,  9, art_cross    },
    { IDC_UPARROW,  14, 28, 6,  0, art_uparrow  },
    { IDC_SIZE,     24, 24, 11, 12, art_size    },
    { IDC_ICON,     18, 13, 8,  6, art_icon     },
};

#define CUR_SHAPES ((int)(sizeof g_shapes / sizeof g_shapes[0]))

static HICON g_built[CUR_SHAPES];

/*
 * The largest shape the save-under can hold. Measured rather than
 * chosen: every cursor in the 3.11 distribution is 32 by 32, all 119 of
 * them, so this is the size rather than a limit somebody picked - which
 * is the distinction CLAUDE.md records ten instances of. A shape larger
 * than this is refused by name rather than drawn clipped.
 */
#define CURSOR_MAX 32

static HDC     g_save_dc;
static HBITMAP g_save_bm;
static int     g_x, g_y;
static int     g_visible;
static int     g_suspend;       /* nesting depth of cursor_suspend */
static int     g_was_visible;   /* visibility to restore at depth 0 */

/*
 * **A COUNT, NOT A FLAG.** ShowCursor(FALSE) twice needs ShowCursor
 * (TRUE) twice, and it starts at zero because there is a pointer on the
 * screen when the machine boots. Everything that draws goes through
 * `cursor_suspend`, which is a different question and nests separately:
 * one is "the program does not want a pointer", the other is "something
 * is painting where it stands".
 */
static int     g_count;

static HICON   g_arrow;         /* the drawn one, stock, never freed  */
static HICON   g_shape;         /* what is on the screen now          */

/* Where and how large the shape was drawn, so that hide puts back
   exactly the box show took - the shape may have changed in between. */
static int     g_box_x, g_box_y, g_box_w, g_box_h;

/*
 * **THE ARTWORK IS THREE STATES; A CURSOR IS AND AND XOR.** Those are
 * the same thing spelled two ways and the conversion is one line each:
 * AND is set where the screen survives, which is transparent AND
 * invert, and XOR is set for white AND invert. Keeping the art in the
 * form a reader can check and converting once at init is what stops the
 * picture and the bits drifting apart - which before 16.47 they had, the
 * picture inking eleven columns beside an `ARROW_W` of twelve.
 *
 * The four opaque shapes have no INVERT pixel and the I-beam is nothing
 * else, which is a property of the artwork rather than of the format.
 *
 * **A ROW SHORTER THAN `w` IS A BUG RATHER THAN PADDING**, so it is
 * refused by name: a picture that does not reach its own declared width
 * is exactly the defect this milestone found in the arrow, and the one
 * thing worth making impossible to reintroduce.
 */
static HICON build_shape(const struct curshape *s)
{
    uint8_t andm[CUR_MAXW / 8 + 1][32], xorm[CUR_MAXW / 8 + 1][32];
    int stride = (s->w + 7) / 8;
    int row, x, i;

    if (s->w > CUR_MAXW || s->h > 32) {
        kprintf("cur: shape #%u is %dx%d, larger than the art allows\n",
                (uint32_t)s->id, s->w, s->h);
        return 0;
    }

    for (row = 0; row < s->h; row++) {
        const char *art = s->rows[row];

        for (i = 0; i < stride; i++) {
            andm[i][row] = 0xFF;        /* transparent until inked */
            xorm[i][row] = 0;
        }
        for (x = 0; x < s->w; x++) {
            char c = art[x];
            uint8_t bit = (uint8_t)(0x80 >> (x & 7));

            if (!c) {
                kprintf("cur: shape #%u row %d is shorter than %d\n",
                        (uint32_t)s->id, row, s->w);
                return 0;
            }
            if (c == 'O' || c == 'W')
                andm[x >> 3][row] &= (uint8_t)~bit;
            if (c == 'W' || c == 'I')
                xorm[x >> 3][row] |= bit;
        }
    }

    {
        /* icon_from_planes wants the rows contiguous, so flatten. */
        static uint8_t flat_and[32 * (CUR_MAXW / 8 + 1)];
        static uint8_t flat_xor[32 * (CUR_MAXW / 8 + 1)];

        for (row = 0; row < s->h; row++)
            for (i = 0; i < stride; i++) {
                flat_and[row * stride + i] = andm[i][row];
                flat_xor[row * stride + i] = xorm[i][row];
            }

        return icon_from_planes(s->w, s->h, s->hx, s->hy,
                                flat_and, flat_xor, stride, 1);
    }
}

/*
 * **FILE MANAGER'S DRAG CURSOR: A PAGE AND THE ARROW.** WINFILE.EXE
 * carries four, measured with `icoscan.py --cursors`: one file at 16 by
 * 28 inked with its hotspot at (5,9), several at 20 by 28 with (9,9),
 * and a copying pair of each with a few more black pixels. The profiles
 * say a dog-eared page in the top fifteen rows and an arrow below it.
 *
 * **NOT ONE PIXEL OF IT IS NEW ARTWORK OF A NEW KIND**: the page is a
 * rule, an outline round white with a corner folded, and the arrow is
 * `art_arrow` above with its tip on the hotspot - composed here rather
 * than typed, so the arrow cannot drift from the system's. Several files
 * are two pages, and a copy carries a plus, which is what the extra black
 * pixels are.
 */
#define DRAG_H 28

static void drag_page(char g[DRAG_H][CUR_MAXW + 1], int x, int y,
                      int w, int h)
{
    const int e = 3;
    int r, c;

    for (r = 0; r < h; r++)
        for (c = 0; c < w; c++) {
            char ch;

            if (r == 0)               ch = c <= w - 1 - e ? 'O' : '.';
            else if (r < e) {
                int fold = w - 1 - e, diag = fold + r;

                if (c == 0 || c == fold || c == diag) ch = 'O';
                else if (c > diag)    ch = '.';
                else                  ch = 'W';
            } else if (r == e)        ch = (c == 0 || c >= w - 1 - e) ? 'O' : 'W';
            else if (r == h - 1)      ch = 'O';
            else                      ch = (c == 0 || c == w - 1) ? 'O' : 'W';
            if (ch != '.') g[y + r][x + c] = ch;
        }
}

HCURSOR cursor_drag(int multi, int copy)
{
    static HICON built[4];
    static char g[DRAG_H][CUR_MAXW + 1];
    static const char *rows[DRAG_H];
    struct curshape s;
    int k = (multi ? 2 : 0) + (copy ? 1 : 0), w = multi ? 20 : 16;
    int hx = multi ? 9 : 5, hy = 9, r, c;

    if (built[k]) return built[k];

    for (r = 0; r < DRAG_H; r++) {
        for (c = 0; c < w; c++) g[r][c] = '.';
        g[r][w] = 0;
        rows[r] = g[r];
    }
    if (multi) {
        drag_page(g, 8, 0, 12, 11);
        drag_page(g, 0, 4, 12, 11);
    } else {
        drag_page(g, 0, 0, 12, 15);
    }
    if (copy) {
        int px = multi ? 3 : 2, py = multi ? 7 : 4;

        for (c = 0; c < 5; c++) g[py + 2][px + c] = 'O';
        for (r = 0; r < 5; r++) g[py + r][px + 2] = 'O';
    }
    for (r = 0; r + hy < DRAG_H && r < 20; r++)
        for (c = 0; art_arrow[r][c] && hx + c < w; c++)
            if (art_arrow[r][c] != '.') g[hy + r][hx + c] = art_arrow[r][c];

    s.id = 0; s.w = w; s.h = DRAG_H; s.hx = hx; s.hy = hy; s.rows = rows;
    built[k] = build_shape(&s);
    return built[k];
}

/*
 * **A PREDEFINED CURSOR IS A NUMBER AND NOTHING ELSE**, so this is the
 * one place that knows which numbers are drawn - LoadCursor asks rather
 * than keeping its own list, which is what stops the log saying a shape
 * is missing after somebody has drawn it.
 */
HCURSOR cursor_predefined(WORD id)
{
    int i;

    for (i = 0; i < CUR_SHAPES; i++)
        if (g_shapes[i].id == id) return g_built[i];
    return 0;
}

/*
 * **THE HOTSPOT IS WHERE THE POINTER IS, NOT WHERE THE PICTURE
 * STARTS**, and it is real data rather than a constant: measured across
 * the distribution it is (15,16), (0,0), (20,11), (15,12) and thirty
 * more, always inside the image but never predictable. Drawing at the
 * pointer's own position instead puts a crosshair's centre a dozen
 * pixels from where the user is aiming.
 *
 * It is a function rather than three lines inside `cursor_show` because
 * the check has to be able to ask the same question the painter asks.
 * The first version of `cursor_selftest` only asserted that the hotspot
 * was STORED, and ignoring it in the painter passed both halves of the
 * check - which is the gap this closes, and the reason to close it that
 * way rather than by asserting the arithmetic twice.
 */
BOOL cursor_box(HCURSOR shape, int x, int y, RECT *r)
{
    int hx = 0, hy = 0, w, h;

    if (!r || !shape) return FALSE;

    w = icon_width(shape);
    h = icon_height(shape);
    if (w <= 0 || h <= 0) return FALSE;

    icon_hotspot(shape, &hx, &hy);

    r->left   = (int16_t)(x - hx);
    r->top    = (int16_t)(y - hy);
    r->right  = (int16_t)(x - hx + w);
    r->bottom = (int16_t)(y - hy + h);
    return TRUE;
}

void cursor_show(void)
{
    HDC screen;
    RECT box;

    if (g_visible || !g_save_dc || g_count < 0) return;
    if (!cursor_box(g_shape, g_x, g_y, &box)) return;

    screen = GetDC(0);
    if (!screen) return;

    g_box_x = box.left;
    g_box_y = box.top;
    g_box_w = box.right - box.left;
    g_box_h = box.bottom - box.top;

    BitBlt(g_save_dc, 0, 0, g_box_w, g_box_h, screen,
           g_box_x, g_box_y, SRCCOPY);
    DrawIcon(screen, g_box_x, g_box_y, g_shape);

    ReleaseDC(0, screen);
    g_visible = 1;
}

void cursor_hide(void)
{
    HDC screen;

    if (!g_visible || !g_save_dc) return;

    screen = GetDC(0);
    if (!screen) return;

    /* The whole box goes back, not just the pixels the shape covered. It is
       a kilobyte at most and the bookkeeping to do better costs more than it
       saves; BitBlt clips, so a pointer hanging off the edge restores
       harmlessly. The box is the one SHOW took, because the shape may have
       been changed since - putting back the current shape's box would leave
       a band of the old one on the screen. */
    BitBlt(screen, g_box_x, g_box_y, g_box_w, g_box_h, g_save_dc, 0, 0,
           SRCCOPY);

    ReleaseDC(0, screen);
    g_visible = 0;
}

void cursor_suspend(void)
{
    if (g_suspend++ == 0) {
        g_was_visible = g_visible;
        cursor_hide();
    }
}

void cursor_resume(void)
{
    if (g_suspend == 0) return;
    if (--g_suspend == 0 && g_was_visible) cursor_show();
}

/*
 * **A PROGRAM DRAWING THROUGH GetDC TAKES THE POINTER OFF THE SCREEN
 * WHERE IT DRAWS**, which is what a 3.x display driver did for every
 * output call - "cursor exclusion". BeginPaint suspends the pointer for
 * the whole paint; a DC taken with GetDC outside a paint did nothing, so
 * Excel 5 drawing its cell selection under the pointer drew into what
 * the pointer's save-under had copied, and moving away put the old
 * pixels back - a gap in the frame exactly the pointer's shape.
 *
 * Excluded rather than suspended, because a DC need not be released
 * soon - or at all, for CS_OWNDC - and a count left behind would hide
 * the pointer for good. It comes back at the next present, which is
 * after the message that drew or when the queue runs empty.
 */
static int g_excluded;

void cursor_exclude(const RECT *r)
{
    if (!g_visible || g_suspend || !r) return;
    if (r->right <= g_box_x || r->left >= g_box_x + g_box_w
        || r->bottom <= g_box_y || r->top >= g_box_y + g_box_h)
        return;
    cursor_hide();
    g_excluded = 1;
}

void cursor_unexclude(void)
{
    if (!g_excluded || g_suspend) return;
    g_excluded = 0;
    cursor_show();
}

void cursor_move(int x, int y)
{
    int was_visible = g_visible;

    if (x == g_x && y == g_y) return;

    /* Moving while painting only updates the position: the pointer is off
       the screen and will be drawn at the new place when it comes back. */
    if (g_suspend) { g_x = x; g_y = y; return; }

    /* Restore first, then move: the old position's saved pixels have to go
       back before the new position's are read, or an overlapping move saves
       the arrow on top of itself. */
    if (was_visible) cursor_hide();
    g_x = x;
    g_y = y;
    if (was_visible) cursor_show();
}

/*
 * **SetCursor RETURNS WHAT IT REPLACED**, which is the whole of how a
 * program puts back what it found - it is called on every WM_SETCURSOR,
 * so a version that answered nothing would make every program that
 * changes the pointer over one control lose the one it had.
 *
 * The redraw is the same restore-then-draw `cursor_move` does, because
 * changing the shape in place is exactly a move of zero distance to a
 * different picture.
 */
HCURSOR cursor_set(HCURSOR shape)
{
    HCURSOR prev = g_shape;
    int was_visible = g_visible;

    if (!shape) shape = g_arrow;
    if (shape == g_shape) return prev;

    if (icon_width(shape) > CURSOR_MAX || icon_height(shape) > CURSOR_MAX) {
        kprintf("cur: a %dx%d cursor is larger than the save-under\n",
                icon_width(shape), icon_height(shape));
        return prev;
    }

    if (was_visible && !g_suspend) cursor_hide();
    g_shape = shape;
    if (was_visible && !g_suspend) cursor_show();
    return prev;
}

HCURSOR cursor_get(void)
{
    return g_shape;
}

HCURSOR cursor_arrow(void)
{
    return g_arrow;
}

/*
 * ShowCursor's count. Zero and above is visible, which is what makes
 * the boot state - a pointer on the screen and nobody having asked -
 * the natural one.
 */
int cursor_display(BOOL show)
{
    int before = g_count;

    g_count += show ? 1 : -1;

    if (before < 0 && g_count >= 0 && !g_suspend) cursor_show();
    else if (before >= 0 && g_count < 0) cursor_hide();

    return g_count;
}

/*
 * **THE SHAPE EXISTS LONG BEFORE THE POINTER DOES**, which is why this
 * is two functions rather than one. A program loads its cursors while
 * it is REGISTERING ITS CLASSES - PBRUSH does it twice, both times
 * between two RegisterClass calls - and that happens as the module
 * starts, where the pointer is placed last on purpose so that it sits
 * on a finished screen.
 *
 * Found by apitest.exe answering 1534 rather than 4095: with the arrow
 * built in `cursor_init`, `LoadCursor(0, IDC_ARROW)` was ZERO for every
 * Win16 module that ran at boot, so every class registered with the
 * system cursor registered with none - and nothing said so, because
 * zero is also what a class with no cursor carries.
 *
 * It goes beside `icon_init` and NOT before it: the two drawn icons
 * have fixed handles because Program Manager's group table is a static
 * initialiser, and they are only the first two objects if nothing
 * allocates ahead of them.
 */
void cursor_shapes_init(void)
{
    int i, built = 0;

    for (i = 0; i < CUR_SHAPES; i++) {
        g_built[i] = build_shape(&g_shapes[i]);
        if (g_built[i]) built++;
    }

    g_arrow = cursor_predefined(IDC_ARROW);
    g_shape = g_arrow;

    if (!g_arrow)
        kprintf("cur: the drawn arrow would not build\n");
    kprintf("cur: %d of %d predefined shapes drawn, of the eleven the "
            "display driver carries\n", built, CUR_SHAPES);
}

void cursor_init(int x, int y)
{
    HDC screen;

    g_x = x;
    g_y = y;
    g_visible = 0;
    g_count = 0;

    screen = GetDC(0);
    if (!screen) {
        kprintf("cur: no DC, pointer disabled\n");
        return;
    }

    g_save_dc = CreateCompatibleDC(screen);
    g_save_bm = CreateCompatibleBitmap(screen, CURSOR_MAX, CURSOR_MAX);
    ReleaseDC(0, screen);

    if (!g_save_dc || !g_save_bm) {
        kprintf("cur: no save-under surface, pointer disabled\n");
        g_save_dc = 0;
        return;
    }
    SelectObject(g_save_dc, g_save_bm);

    if (!g_arrow) {
        kprintf("cur: no arrow, pointer disabled\n");
        g_save_dc = 0;
        return;
    }

    /* The size comes from the OBJECT rather than from a constant beside
       it, which is the drift 16.47 found: `ARROW_W` said twelve and the
       picture inked eleven, and a log reading the constant would have
       gone on agreeing with the wrong one. */
    kprintf("cur: %dx%d arrow, save-under %ux%u, at %d,%d\n",
            icon_width(g_arrow), icon_height(g_arrow),
            (uint32_t)CURSOR_MAX, (uint32_t)CURSOR_MAX, x, y);
}

/*
 * **THE FOUR STATES, CHECKED BY COUNTING PIXELS.** What a cursor is
 * comes down to two planes meaning four things, and three of the four
 * put something on the screen - so what is asserted here is which
 * pixels changed and to what, on a shape whose answer can be worked
 * out on paper.
 *
 * The background is 0x123456, which has different bits in every
 * channel on purpose: the complement of a symmetric colour is another
 * symmetric colour, and 16.15 recorded that a check written against the
 * chrome palette passes on half the operations by accident. Black and
 * white would have hidden the invert entirely.
 *
 * Thirteen bits, 8191 when every one holds. The last two arrived with
 * 16.47 and are about the TABLE rather than about the painting: that
 * every shape is the size and hotspot measured out of the display
 * driver, and that the EDIT class got an I-beam - which is a question
 * about the order of init and is invisible to everything else here.
 */
#define CT_W 8
#define CT_H 8

void cursor_selftest(void)
{
    /*
     *   B . . .      B opaque black      the four states, one of each,
     *   . W . .      W opaque white      in four different places so
     *   . . # .      # INVERT            that a row or a column out
     *   . . . .      . transparent       loses one and keeps the rest
     */
    static const uint8_t andm[CT_H] = {
        /* AND is clear only where the screen does NOT survive, which is
           the two OPAQUE pixels. The invert pixel at 2,2 keeps its AND
           bit set and gets its XOR bit - clearing it there would make it
           opaque white, which is the easy mistake and looks like a
           cursor that merely draws rather than one that inverts. */
        0x7F, 0xBF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };
    static const uint8_t xorm[CT_H] = {
        0x00, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    const COLORREF BG   = RGB(0x12, 0x34, 0x56);
    const COLORREF INV  = RGB(0xED, 0xCB, 0xA9);
    HDC  hdc = CreateCompatibleDC(0);
    HBITMAP bm = CreateCompatibleBitmap(0, CT_W, CT_H);
    HBRUSH  bg = CreateSolidBrush(BG);
    HCURSOR c, prev;
    RECT all;
    int score = 0, x, y, same = 0;
    int hx = -1, hy = -1;

    if (!hdc || !bm || !bg) {
        kprintf("cur: SELFTEST could not start\n");
        return;
    }
    SelectObject(hdc, bm);
    all.left = 0; all.top = 0; all.right = CT_W; all.bottom = CT_H;
    FillRect(hdc, &all, bg);

    /* 1. The planes become an object, with the hotspot it was given. */
    c = icon_from_planes(CT_W, CT_H, 3, 5, andm, xorm, 1, 0);
    if (c) score |= 1 << 0;

    /* 2. And it reports its own size, which is what the save-under is
          bounded against. */
    if (icon_width(c) == CT_W && icon_height(c) == CT_H) score |= 1 << 1;

    /* 3. **THE HOTSPOT IS KEPT**, and it is the only thing a caller can
          ask a cursor that is not a pixel. */
    icon_hotspot(c, &hx, &hy);
    if (hx == 3 && hy == 5) score |= 1 << 2;

    /*
     * 4. **AND THE PAINTER SUBTRACTS IT**, which is a different claim
     *    and is the one that matters: a shape that merely REMEMBERS its
     *    hotspot and draws at the pointer's own position passes check 3
     *    perfectly. Run in the wrong direction the first time round,
     *    ignoring the hotspot cost neither half of this milestone's
     *    checks a single bit - so the painter and the check ask
     *    `cursor_box` rather than each doing the arithmetic.
     */
    {
        RECT box;

        if (cursor_box(c, 100, 200, &box)
            && box.left == 97 && box.top == 195
            && box.right == 97 + CT_W && box.bottom == 195 + CT_H)
            score |= 1 << 3;
    }

    DrawIcon(hdc, 0, 0, c);

    /* 5. Opaque black, at 0,0. */
    if (GetPixel(hdc, 0, 0) == RGB(0, 0, 0)) score |= 1 << 4;

    /* 6. Opaque white, at 1,1 - which is what says the XOR bit is read
          as a colour and not merely as "something is here". */
    if (GetPixel(hdc, 1, 1) == RGB(255, 255, 255)) score |= 1 << 5;

    /* 7. **INVERT, at 2,2: the background COMPLEMENTED.** The state
          that made this a milestone - six of Paintbrush's seven cursors
          use it and four are nothing else. */
    if (GetPixel(hdc, 2, 2) == INV) score |= 1 << 6;

    /* 8. And everything else is untouched, which is what says
          transparent leaves the screen alone rather than painting it
          some colour that happens to match. 64 - 3 = 61. */
    for (y = 0; y < CT_H; y++)
        for (x = 0; x < CT_W; x++)
            if (GetPixel(hdc, x, y) == BG) same++;
    if (same == CT_W * CT_H - 3) score |= 1 << 7;

    /* 9. Drawing it again over its own invert puts that pixel BACK,
          which is the whole of why a hollow cursor removes itself: two
          complements are the original. The other two are opaque and do
          not change. */
    DrawIcon(hdc, 0, 0, c);
    if (GetPixel(hdc, 2, 2) == BG) score |= 1 << 8;

    /* 10. **SetCursor ANSWERS WITH WHAT IT REPLACED**, which is how a
          WM_SETCURSOR handler puts back what it found. Checked in both
          directions so that a version returning the NEW shape - which
          is the easy mistake and is self-consistent - fails. */
    prev = cursor_set(c);
    if (prev == g_arrow && cursor_get() == c
        && cursor_set(prev) == c && cursor_get() == g_arrow)
        score |= 1 << 9;

    /*
     * 11. **ShowCursor IS A COUNT AND NOT A FLAG.** Hiding twice needs
     *     showing twice, and the count is what a program reads to find
     *     out where it stands. Left at zero, which is where it was.
     */
    if (cursor_display(FALSE) == -1 && cursor_display(FALSE) == -2
        && cursor_display(TRUE) == -1 && cursor_display(TRUE) == 0)
        score |= 1 << 10;

    /*
     * 12. **EVERY SHAPE IS THE SIZE AND HOTSPOT THAT WAS MEASURED.**
     *     The table is the only place those numbers live, so a typo in
     *     it is a cursor drawn at a size nobody chose - and that is
     *     invisible to everything above, because a cursor of the wrong
     *     size still draws. The numbers here are written out again
     *     deliberately: this is the one check where a SECOND copy is
     *     the point, because a check reading the table it is checking
     *     agrees with any value at all.
     */
    {
        static const struct { WORD id; int w, h, hx, hy; } want[] = {
            { IDC_ARROW,    12, 20, 0,  0 },
            { IDC_IBEAM,     7, 17, 3,  9 },
            { IDC_WAIT,     15, 27, 7, 13 },
            { IDC_SIZENWSE, 12, 12, 5,  5 },
            { IDC_SIZENESW, 12, 12, 5,  5 },
            { IDC_SIZEWE,   16, 10, 7,  5 },
            { IDC_SIZENS,   12, 18, 5,  8 },
            { IDC_CROSS,    19, 19, 9,  9 },
            { IDC_UPARROW,  14, 28, 6,  0 },
            { IDC_SIZE,     24, 24, 11, 12 },
            { IDC_ICON,     18, 13, 8,  6 },
        };
        int i, j, ok = 1;

        for (i = 0; i < (int)(sizeof want / sizeof want[0]); i++) {
            HCURSOR s = cursor_predefined(want[i].id);
            int hx = -1, hy = -1;

            if (!s) { ok = 0; break; }
            icon_hotspot(s, &hx, &hy);
            if (icon_width(s) != want[i].w || icon_height(s) != want[i].h
                || hx != want[i].hx || hy != want[i].hy) { ok = 0; break; }

            /* And no two ids may name one shape, which is what a table
               whose art column was copied down a row looks like. */
            for (j = 0; j < i; j++)
                if (cursor_predefined(want[j].id) == s) ok = 0;
        }
        /* And a number that is none of the eleven is still nothing,
           which is the half that says the table is not answering
           everything. */
        if (ok && !cursor_predefined(1)) score |= 1 << 11;
    }

    /*
     * 13. **AN EDIT CONTROL SHOWS AN I-BEAM**, which is a question about
     *     the ORDER of init rather than about the artwork: a class
     *     stores the HCURSOR it is handed, so registering EDIT before
     *     the shapes are built gives it nothing and NOTHING SAYS SO.
     *     That is 16.34's ordering trap one level along, and the only
     *     thing that catches it is asking the class.
     */
    if (win_class_word_by_name("EDIT", GCW_HCURSOR)
        == (WORD)cursor_predefined(IDC_IBEAM))
        score |= 1 << 12;

    DestroyIcon(c);
    DeleteObject(bg);
    DeleteDC(hdc);
    DeleteObject(bm);

    if (score == 8191)
        kprintf("cur: selftest OK, %d of 8191\n", score);
    else
        kprintf("cur: SELFTEST WRONG, %d of 8191\n", score);
}

/*
 * **GetCursorPos ANSWERS IN SCREEN COORDINATES**, which is the one
 * thing about it worth stating: `g_x` and `g_y` are already screen
 * coordinates because there is one surface, so this is the rare call
 * where nothing has to be converted. Five of the twenty-four want it,
 * mostly to decide which window a menu or a drag belongs over.
 */
void GetCursorPos(POINT *pt)
{
    if (!pt) return;
    pt->x = (int16_t)g_x;
    pt->y = (int16_t)g_y;
}

/*
 * **THE TABLE IS WRITTEN OUT RATHER THAN COMPUTED**, because the HT codes
 * are not in the obvious order: HTTOPLEFT and HTTOPRIGHT sit BETWEEN
 * HTTOP and HTBOTTOM, which 16.42 recorded, so arithmetic over
 * `ht - HTLEFT` that assumed four edges then four corners would put the
 * diagonal arrow on the bottom edge. Moved here from defwnd.c in 16.55,
 * when the keyboard size became its second reader.
 */
HCURSOR cursor_for_hit(int ht)
{
    static const WORD sizecur[] = {
        IDC_SIZEWE,         /* HTLEFT        10 */
        IDC_SIZEWE,         /* HTRIGHT       11 */
        IDC_SIZENS,         /* HTTOP         12 */
        IDC_SIZENWSE,       /* HTTOPLEFT     13 */
        IDC_SIZENESW,       /* HTTOPRIGHT    14 */
        IDC_SIZENS,         /* HTBOTTOM      15 */
        IDC_SIZENESW,       /* HTBOTTOMLEFT  16 */
        IDC_SIZENWSE,       /* HTBOTTOMRIGHT 17 */
    };

    if (ht < HTLEFT || ht > HTBOTTOMRIGHT) return 0;
    return cursor_predefined(sizecur[ht - HTLEFT]);
}
