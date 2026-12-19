/*
 * pbrush.c - PAINTBRUSH, written here. Milestone 17.7.
 *
 * ----------------------------------------------------------------------
 * WHY THIS ONE AND NOT WRITE, WHICH THE PLAN LISTED FIRST
 * ----------------------------------------------------------------------
 * Milestone 17 lists "Write (262) and Paintbrush (271), the two
 * largest", ordered by import count - and the import count is the wrong
 * ranking, which is the width-versus-depth distinction this project has
 * recorded three times for entry points and had never met for an
 * application.
 *
 * Measured before either was started:
 *
 *                 menu            dialogs  controls  strings  imports
 *     WRITE   7 popups, 72 items    23       180       134      262
 *     PBRUSH  7 popups, 62 items    12       131        91      270
 *
 * By imports Paintbrush is the larger. By what can be FINISHED they go
 * the other way, and one measurement settles it: **Write's Character
 * menu is eleven items and this system can express two of them.**
 * Regular and Bold; Italic, Underline, Superscript, Subscript, Reduce
 * Font, Enlarge Font and Fonts... every one of those needs GDI to have
 * more than one font, and it has exactly one - `metafile.c` has said so
 * since 16.25, in as many words: "CreateFontIndirect here answers with
 * a stock face - there is one". The 8x13 cell in two weights is the
 * whole of it, so the most distinctive menu in a word processor is
 * seven elevenths dead, and unblocking it is a GDI milestone rather
 * than an application one - it reaches "A font we are allowed to ship",
 * which is settled.
 *
 * Paintbrush is blocked on nothing. Asked which GDI drawing calls the
 * real one imports, the answer is 22 and this kernel answers all 22 -
 * and the three it does NOT import are Arc, Pie and FloodFill, which
 * are exactly the three this kernel lacks. Nothing had to be written
 * underneath this program at all, which is the first time that has been
 * true of an application in milestone 17.
 *
 * ----------------------------------------------------------------------
 * AND THE LAYOUT IS THE CAPTURE'S, WHICH IS 17.5's RULE AND NOT 17.1's
 * ----------------------------------------------------------------------
 * 17.1 settled that a photograph of the real program running HERE is
 * the weakest source, because the Clock lays its digits out from
 * `GetTextMetrics` and a capture of it measures our font rather than
 * 1993's. 17.5 found the one case where that inverts: Solitaire's table
 * is laid out from the size of a CARD, which is a bitmap in a resource,
 * so the capture carries 1993's own numbers.
 *
 * **A toolbox and a palette are that case exactly**, so
 * `docs/screenshots/16-pbrush.png` - already in this repository from
 * 16.33 - is the instrument; the numbers are in the layout block below,
 * read as runs of colour along rows and columns. The first reading of
 * it was by eye, and got every size right and the palette's origin
 * wrong - see the note there.
 *
 * **AND THE NON-INTEGER ROW PITCH IS THE FINDING.** The nine rules sit
 * at 84, 103, 122, 142, 161, 180, 200, 219, 238 and 257 - nineteen,
 * nineteen, twenty - which is 173 pixels over nine rows. The toolbox
 * BITMAP in PBRUSH.EXE's own resources is 58 by 279, which is nine rows
 * of 31 and two columns of 29; 36/58 and 173/279 are both 0.62. So the
 * real one STRETCHES its toolbox, which is also why a probe on `BitBlt`
 * saw the canvas and no tools: it goes through StretchBlt.
 *
 * Ours does not scale and does not need to: the rules are a measured
 * table, so the cells land exactly where the stretch put them for the
 * capture's window, which is the size this one opens at. What a
 * stretched toolbox does in a window of another size is not in the
 * capture, and it stays where it is rather than inventing a rule.
 *
 * ----------------------------------------------------------------------
 * THE TOOL GLYPHS ARE DRAWN WITH THE CALLS THE TOOLS MAKE
 * ----------------------------------------------------------------------
 * `mkclockico.py` argues that a clock face is formulaic where a glyph
 * is not, and `mkminebmp.py` does both - the seven-segment digits
 * computed and the mines typed. Here **nine of the eighteen glyphs are
 * literally the shape the tool draws**: the box tool's picture is a
 * `Rectangle` and the circle tool's is an `Ellipse`. A bitmap strip
 * would be a second copy of the thing, and 16.50's rule about one
 * function answering for two measured values is the same rule about
 * pictures. So the glyphs are drawn in C, where the nine shapes ARE the
 * arithmetic and the other nine are small pictures beside them.
 */
#include <windows.h>
#include <commdlg.h>
#include <stdlib.h>
#include "prt.h"

/*
 * **`CLR_INVALID` IS NOT IN THE VENDOR'S HEADER**, which is the right
 * direction for that to fail in: the SDK documents `GetPixel` as
 * answering it for a point outside the clip, and Open Watcom's
 * `win16.h` does not declare the name. 16.22 recorded the behaviour -
 * "GetPixel HONOURS THE CLIP AND ANSWERS CLR_INVALID" - so the value is
 * what has to be written here rather than the name.
 */
#ifndef CLR_INVALID
#define CLR_INVALID  0xFFFFFFFFL
#endif

/* ---- the real one's own ids, out of its MENU 1001 ---------------- */

#define IDM_NEW            101
#define IDM_OPEN           102
#define IDM_SAVE           103
#define IDM_SAVEAS         104
#define IDM_PRINT          105
#define IDM_VIEWPIC        106
#define IDM_ATTRIBUTES     107
#define IDM_EXIT           110
#define IDM_PAGESETUP      111
#define IDM_PRINTSETUP     112

#define IDM_UNDO           201
#define IDM_PASTE          204
#define IDM_COPYTO         205
#define IDM_PASTEFROM      206
#define IDM_CUT            207
#define IDM_COPY           208

#define IDM_FONTS          300
#define IDM_REGULAR        401
#define IDM_BOLD           402

#define IDM_FLIPH          601
#define IDM_FLIPV          602
#define IDM_INVERSE        603
#define IDM_SHRINKGROW     604
#define IDM_CLEAR          606

#define IDM_ZOOMIN         701
#define IDM_ZOOMOUT        702
#define IDM_BRUSHSHAPES    703
#define IDM_EDITCOLORS     704
#define IDM_CURSORPOS      707

#define IDM_TOOLBOX        801
#define IDM_PALETTE        802

#define IDM_CONTENTS      1001
#define IDM_ABOUT         1002
#define IDM_HOWTOUSE      1003
#define IDM_SEARCH        1004

#define DLG_ATTRIBUTES     100
#define DLG_BRUSHES        101
#define DLG_COLORS         102
#define DLG_ABOUT          103

#define ID_WIDTH           100
#define ID_HEIGHT          101
#define ID_UNIT_IN         102
#define ID_UNIT_CM         103
#define ID_UNIT_PELS       104
#define ID_BW              134
#define ID_COLORS          135
#define ID_DEFAULT         122
#define ID_BRUSH0          113
#define ID_RED             119
#define ID_GREEN           120
#define ID_BLUE            121
#define ID_REDVAL          151
#define ID_GREENVAL        152
#define ID_BLUEVAL         153
#define ID_SWATCH          123

/* ---- the layout, every number measured off 16-pbrush.png --------- */

/*
 * **READ AS RUNS OF COLOUR ALONG A ROW AND A COLUMN, NOT BY EYE**, and
 * the first reading was by eye and wrong in a way worth keeping: every
 * SIZE in it was right and the palette's ORIGIN was not. It put the
 * palette across the whole client at x 0, where the real one is a black
 * box UNDER THE CANVAS ONLY - the toolbox column runs down past it to
 * the bottom of the client - so every swatch was 44 pixels left of
 * where 1993 put it, and the client was grey where it is white. 17.5's
 * rule about which instrument to trust says nothing about how carefully
 * the instrument is read.
 *
 * In client coordinates, for the real one's 400 by 280 window, whose
 * client is 392 by 234:
 *
 *     toolbox     rules at x 2, 20 and 38 - SHARED, one pixel each -
 *                 and at the y offsets in ROW_Y below
 *     linesize    its own box, x 2..38, from y 179 to 4 above the bottom
 *     canvas      x 42 to 6 short of the right, y 2 to 2 above the palette
 *     palette     a black box from x 42 to 7 short of the right, 21 tall
 *                 and ending 4 above the bottom: the current colours in
 *                 a 42 by 19 well at its left, then 2 rows of 14
 *                 swatches 19 by 8 at a pitch of 21 by 9
 */
#define TOOL_W      18                       /* rule to rule */
#define TOOL_COLS    2
#define TOOL_ROWS    9
#define NTOOLS      (TOOL_COLS * TOOL_ROWS)

#define TB_X         2
#define TB_Y         2
#define TB_W        (TOOL_COLS * TOOL_W)     /* 36 */

#define LINE_TOP    179                      /* the linesize box */
#define NWIDTHS      5
#define COL_BOTTOM   3                       /* the column ends here */

#define CANVAS_X    42
#define CANVAS_R     6                       /* short of the client's right */

#define PAL_TOP     25                       /* above the client's bottom */
#define PAL_H       21
#define PAL_R        7
#define PAL_COLS    14
#define PAL_ROWS     2
#define NCOLORS     (PAL_COLS * PAL_ROWS)
#define PAL_SX      44                       /* the first swatch */
#define PAL_SY       2
#define PAL_SW      21                       /* pitch; the swatch is 19 */
#define PAL_SH       9                       /* pitch; the swatch is 8 */

/*
 * **THE ROWS ARE NOT EVEN, BECAUSE THE REAL ONE STRETCHES ITS TOOLBOX**
 * - see the header - and the rules land where the stretch put them:
 * nineteen, nineteen, twenty, nineteen, nineteen, twenty, nineteen,
 * nineteen, nineteen. They are a table because they are a measurement;
 * no rounding rule tried reproduces all ten.
 */
static const int ROW_Y[TOOL_ROWS + 1] = {
    0, 19, 38, 58, 77, 96, 116, 135, 154, 173
};

/*
 * **THE TWENTY-EIGHT COLOURS ARE THE CAPTURE'S OWN**, sampled at the
 * middle of each swatch so that a rule or a bevel could not be mistaken
 * for one, and all twenty-eight come back distinct. They are the
 * canonical set - white, silver and twelve hues over black, grey and
 * twelve darker ones - which is what says the reading is right rather
 * than merely self-consistent.
 */
static DWORD PALETTE[NCOLORS] = {
    RGB(255, 255, 255), RGB(192, 192, 192), RGB(255,   0,   0),
    RGB(255, 255,   0), RGB(  0, 255,   0), RGB(  0, 255, 255),
    RGB(  0,   0, 255), RGB(255,   0, 255), RGB(255, 255, 128),
    RGB(  0, 255, 128), RGB(128, 255, 255), RGB(128, 128, 255),
    RGB(255,   0, 128), RGB(255, 128,  64),

    RGB(  0,   0,   0), RGB(128, 128, 128), RGB(128,   0,   0),
    RGB(128, 128,   0), RGB(  0, 128,   0), RGB(  0, 128, 128),
    RGB(  0,   0, 128), RGB(128,   0, 128), RGB(128, 128,  64),
    RGB(  0,  64,  64), RGB(  0, 128, 255), RGB(  0,  64, 128),
    RGB( 64,   0, 128), RGB(128,  64,   0),
};

/*
 * The eighteen tools, in the order the real one's toolbox puts them -
 * read off the capture row by row, two columns at a time. Nine of the
 * eighteen are a shape and its filled twin, which is why the second
 * half of this list is so regular.
 */
enum {
    T_SCISSORS, T_PICK,
    T_AIRBRUSH, T_TEXT,
    T_COLERASE, T_ERASE,
    T_ROLLER,   T_BRUSH,
    T_CURVE,    T_LINE,
    T_BOX,      T_BOXF,
    T_RBOX,     T_RBOXF,
    T_CIRCLE,   T_CIRCLEF,
    T_POLY,     T_POLYF
};

/* ---- state ------------------------------------------------------- */

static HANDLE  g_inst;
static HWND    g_main, g_canvas;
static HBITMAP g_image, g_undo;
static int     g_iw = 320, g_ih = 200;      /* the image's own size */
static int     g_ox, g_oy;                  /* the canvas's scroll origin */

static int     g_tool  = T_BRUSH;
static int     g_width = 1;                 /* the linesize, 1..NWIDTHS */
static int     g_brush;                     /* the brush shape, 0..5 */
static DWORD   g_fg = RGB(0, 0, 0);
static DWORD   g_bg = RGB(255, 255, 255);
static int     g_fgslot = 14;               /* the swatch g_fg came from */
static int     g_dirty;
static char    g_file[128];
static char    g_title[160];

static int     g_drawing, g_erasing;        /* a stroke is in progress */
static int     g_x0, g_y0, g_px, g_py;      /* its anchor and last point */
static int     g_shown;                     /* a rubber band is on screen */

static int     g_sel, g_selx, g_sely, g_selw, g_selh;

/*
 * **A CUTOUT IS A LAYER, NOT A RECTANGLE OF THE IMAGE.** The real one
 * lets a cutout be dragged, pasted, flipped and stretched, and every
 * one of those is the same thing: a bitmap that floats over the image
 * until something else happens, and is stamped into it then. While it
 * floats the image underneath is intact, which is what makes moving a
 * PASTED cutout leave the picture alone - and lifting one out of the
 * picture is the only thing that paints the background where it was.
 * The floating rectangle and the selection are one rectangle.
 */
static HBITMAP g_flt;                       /* the cutout, when it floats */
static int     g_moving, g_mdx, g_mdy;      /* a cutout is being dragged */
static int     g_canundo;

static HBITMAP g_sgsrc;                     /* Shrink + Grow's original */
static int     g_sgmode, g_pickclear;

static int     g_texting, g_tx, g_ty, g_tlen, g_bold;
static char    g_text[256];

static int     g_zoom;                      /* -1 out, 0 normal, 1 in */
#define ZOOM_IN      8

static HWND    g_posw;                      /* Cursor Position, if shown */
static int     g_curx = -1, g_cury = -1;

static POINT   g_poly[64];
static int     g_npoly;

static DWORD   g_seed = 12345;

/* ---- small helpers ----------------------------------------------- */

static int rnd(int n)
{
    g_seed = g_seed * 1103515245L + 12345L;
    return (int)((g_seed >> 16) & 0x7fff) % n;
}

static void set_title(void)
{
    const char *n = g_file[0] ? g_file : "(Untitled)";
    int i = 0, j;

    for (j = 0; "Paintbrush - "[j]; j++) g_title[i++] = "Paintbrush - "[j];
    for (j = 0; n[j] && i < (int)sizeof(g_title) - 1; j++) g_title[i++] = n[j];
    g_title[i] = 0;
    SetWindowText(g_main, (LPSTR)g_title);
}

/*
 * The image lives in a GDI bitmap rather than in this program's own
 * memory, which is what keeps a 320 by 200 picture out of a 64K
 * segment. `g_undo` is its twin: before every stroke the image is
 * copied into it, so Undo is one blit back - one level, which is what
 * the real one had and what 17.2 settled for the edit control.
 */
static HDC img_dc(HBITMAP bm, HBITMAP *old)
{
    HDC screen = GetDC(0);
    HDC dc = CreateCompatibleDC(screen);

    ReleaseDC(0, screen);
    if (!dc) return 0;
    *old = SelectObject(dc, bm);
    return dc;
}

static void img_done(HDC dc, HBITMAP old)
{
    SelectObject(dc, old);
    DeleteDC(dc);
}

static void img_clear(HBITMAP bm)
{
    HBITMAP old;
    HDC dc = img_dc(bm, &old);
    HBRUSH br;
    RECT r;

    if (!dc) return;
    r.left = 0; r.top = 0; r.right = g_iw; r.bottom = g_ih;
    br = CreateSolidBrush(g_bg);
    FillRect(dc, &r, br);
    DeleteObject(br);
    img_done(dc, old);
}

static int img_new(int w, int h)
{
    HDC screen = GetDC(0);
    HBITMAP a = CreateCompatibleBitmap(screen, w, h);
    HBITMAP b = CreateCompatibleBitmap(screen, w, h);

    ReleaseDC(0, screen);
    if (!a || !b) {
        if (a) DeleteObject(a);
        if (b) DeleteObject(b);
        MessageBox(g_main, (LPSTR)"Not enough memory for an image "
                   "that size.", (LPSTR)"Paintbrush", MB_OK);
        return 0;
    }
    if (g_image) DeleteObject(g_image);
    if (g_undo)  DeleteObject(g_undo);
    if (g_flt)   DeleteObject(g_flt);
    if (g_sgsrc) DeleteObject(g_sgsrc);
    g_image = a; g_undo = b;
    g_flt = g_sgsrc = 0;
    g_iw = w; g_ih = h;
    g_ox = g_oy = 0;
    g_sel = g_sgmode = g_texting = g_canundo = 0;
    img_clear(g_image);
    img_clear(g_undo);
    return 1;
}

/* Keep the image as it is now, so that Undo can put it back. */
static void img_checkpoint(void)
{
    HBITMAP so, do_;
    HDC s = img_dc(g_image, &so);
    HDC d = img_dc(g_undo, &do_);

    if (s && d) BitBlt(d, 0, 0, g_iw, g_ih, s, 0, 0, SRCCOPY);
    if (s) img_done(s, so);
    if (d) img_done(d, do_);
    g_canundo = 1;
}

/* The undo copy back over the image, without swapping: what the text
   tool re-renders from on every keystroke. */
static void img_restore(void)
{
    HBITMAP so, do_;
    HDC s = img_dc(g_undo, &so);
    HDC d = img_dc(g_image, &do_);

    if (s && d) BitBlt(d, 0, 0, g_iw, g_ih, s, 0, 0, SRCCOPY);
    if (s) img_done(s, so);
    if (d) img_done(d, do_);
}

static HBITMAP new_bitmap(int w, int h)
{
    HDC screen = GetDC(0);
    HBITMAP b = CreateCompatibleBitmap(screen, w, h);

    ReleaseDC(0, screen);
    return b;
}

/* Copy w by h from one bitmap to another, at the given corners. */
static void bm_copy(HBITMAP dst, int dx, int dy, HBITMAP src, int sx, int sy,
                    int w, int h)
{
    HBITMAP so, do_;
    HDC s = img_dc(src, &so);
    HDC d = img_dc(dst, &do_);

    if (s && d) BitBlt(d, dx, dy, w, h, s, sx, sy, SRCCOPY);
    if (s) img_done(s, so);
    if (d) img_done(d, do_);
}

static void img_swap(void)
{
    HBITMAP t = g_image;

    g_image = g_undo;
    g_undo = t;
    g_dirty = 1;
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

/* ---- the tool glyphs --------------------------------------------- */

/*
 * One cell, 18 by 19, with the picture inset two pixels. Nine of these
 * are the tool's own primitive called at glyph size, which is the whole
 * argument for drawing rather than keeping a bitmap: the box tool's
 * icon cannot drift from what the box tool draws.
 */
static void glyph(HDC dc, int tool, int x, int y, int h, int sel)
{
    /* **SELECTED IS BLACK WITH THE OUTLINE IN WHITE AND THE TEAL KEPT**,
       read off the capture's selected cell - not an inversion, which
       would have turned the teal pink. */
    DWORD  ink = sel ? RGB(255, 255, 255) : RGB(0, 0, 0);
    HPEN  pen = CreatePen(PS_SOLID, 1, ink);
    HPEN  oldp = SelectObject(dc, pen);
    HBRUSH hol = GetStockObject(NULL_BRUSH);
    HBRUSH sol = CreateSolidBrush(RGB(0, 128, 128));
    HBRUSH oldb = SelectObject(dc, hol);
    /* The box tool's glyph spans x 4..15 and the last eleven rows but
       three of its cell, measured; the rest are placed against it. */
    int l = x + 4, t = y + h - 14, r = x + 16, b = y + h - 3;
    int i;

    switch (tool) {
    case T_BOX:   Rectangle(dc, l, t, r, b); break;
    case T_BOXF:  SelectObject(dc, sol); Rectangle(dc, l, t, r, b); break;
    case T_RBOX:  RoundRect(dc, l, t, r, b, 5, 5); break;
    case T_RBOXF: SelectObject(dc, sol); RoundRect(dc, l, t, r, b, 5, 5);
                  break;
    case T_CIRCLE:  Ellipse(dc, l, t, r, b); break;
    case T_CIRCLEF: SelectObject(dc, sol); Ellipse(dc, l, t, r, b); break;

    case T_POLY:
    case T_POLYF: {
        POINT p[4];

        p[0].x = l;     p[0].y = b - 1;
        p[1].x = l;     p[1].y = t;
        p[2].x = r - 1; p[2].y = b - 1;
        p[3].x = l;     p[3].y = b - 1;
        if (tool == T_POLYF) SelectObject(dc, sol);
        Polygon(dc, p, 4);
        break;
    }

    case T_LINE:
        MoveTo(dc, l, b - 1);
        LineTo(dc, r - 1, t);
        break;

    /* A curve is two arcs of the same bow, which is what the tool
       draws: an S through four points. */
    case T_CURVE:
        MoveTo(dc, l, b - 2);
        for (i = 0; i <= 10; i++) {
            int px = l + (r - l) * i / 10;
            int py = (i < 5) ? b - 2 - i : t + 2 + (10 - i);

            LineTo(dc, px, py);
        }
        break;

    /* The eight that are pictures rather than shapes. */
    case T_BRUSH:
        SelectObject(dc, sol);
        Rectangle(dc, x + 5, t, x + 9, t + 7);        /* the ferrule */
        SelectObject(dc, hol);
        MoveTo(dc, x + 5, t + 7); LineTo(dc, x + 9, t + 7);
        MoveTo(dc, x + 6, t + 8); LineTo(dc, x + 8, t + 11);
        MoveTo(dc, x + 7, t + 8); LineTo(dc, x + 9, t + 11);
        break;

    case T_ROLLER:
        SelectObject(dc, sol);
        Rectangle(dc, l, t + 2, r - 4, t + 7);        /* the roller */
        SelectObject(dc, hol);
        MoveTo(dc, r - 4, t + 4); LineTo(dc, r - 1, t + 4);
        MoveTo(dc, r - 1, t + 4); LineTo(dc, r - 1, b - 2);
        break;

    case T_ERASE:
        Rectangle(dc, l, t + 3, r - 2, b - 3);
        MoveTo(dc, l, t + 3); LineTo(dc, l + 3, t);
        MoveTo(dc, r - 2, t + 3); LineTo(dc, r + 1, t);
        break;

    case T_COLERASE:
        SelectObject(dc, sol);
        Rectangle(dc, l, t + 3, r - 2, b - 3);
        SelectObject(dc, hol);
        MoveTo(dc, l, t + 3); LineTo(dc, l + 3, t);
        break;

    case T_AIRBRUSH: {
        static const int sx[9] = { 0, 3, 6, 1, 4, 7, 2, 5, 8 };

        MoveTo(dc, l + 2, b - 1);
        LineTo(dc, l + 2, b - 6);
        for (i = 0; i < 9; i++)
            SetPixel(dc, l + 5 + sx[i], t + 1 + (i % 5), ink);
        break;
    }

    case T_TEXT: {
        HFONT f = GetStockObject(SYSTEM_FONT);
        HFONT of = SelectObject(dc, f);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        TextOut(dc, x + 2, y + (h - 13) / 2, (LPSTR)"abc", 3);
        SelectObject(dc, of);
        break;
    }

    case T_PICK:
    case T_SCISSORS: {
        /* A dashed box - the marquee - with the free-form one's drawn
           as a loop instead of a rectangle. */
        HPEN dash = CreatePen(PS_DOT, 1, ink);
        HPEN od = SelectObject(dc, dash);

        if (tool == T_PICK) {
            Rectangle(dc, l, t + 1, r - 1, b - 2);
        } else {
            MoveTo(dc, l + 1, b - 3);
            LineTo(dc, l, t + 3);
            LineTo(dc, x + 9, t);
            LineTo(dc, r - 1, t + 4);
            LineTo(dc, r - 2, b - 3);
            LineTo(dc, l + 1, b - 3);
        }
        SelectObject(dc, od);
        DeleteObject(dash);
        break;
    }
    }

    SelectObject(dc, oldb);
    SelectObject(dc, oldp);
    DeleteObject(pen);
    DeleteObject(sol);
}

/* ---- the three panels -------------------------------------------- */

static void paint_toolbox(HDC dc)
{
    int i;
    RECT r;

    for (i = 0; i < NTOOLS; i++) {
        int row = i / TOOL_COLS;
        int cx = TB_X + (i % TOOL_COLS) * TOOL_W;
        int cy = TB_Y + ROW_Y[row];
        int ch = ROW_Y[row + 1] - ROW_Y[row];

        /* One past the next cell's first column and row, so that the
           rules are SHARED: the capture has one-pixel rules at 2, 20 and
           38, and a cell framed on its own draws two side by side. */
        r.left = cx; r.top = cy;
        r.right = cx + TOOL_W + 1; r.bottom = cy + ch + 1;
        FillRect(dc, &r, GetStockObject(i == g_tool ? BLACK_BRUSH
                                                    : WHITE_BRUSH));
        FrameRect(dc, &r, GetStockObject(BLACK_BRUSH));
        glyph(dc, i, cx, cy, ch, i == g_tool);
    }
}

static int col_bottom(int ch)
{
    return ch - COL_BOTTOM;                  /* one past the last rule */
}

/*
 * The linesize box: five bars of one to five pixels, the chosen one on
 * a dark ground. **THE CAPTURE'S BOX IS EMPTY**, which is the real one
 * at this window size having no room for what it draws there; so the
 * box's place is measured and its contents are chosen, and a linesize
 * box nobody can see the sizes in would be a control that cannot be
 * used.
 */
static int line_h(int ch)
{
    return (col_bottom(ch) - 1 - (LINE_TOP + 1)) / NWIDTHS;
}

static void paint_linesize(HDC dc, int ch)
{
    RECT r;
    int h = line_h(ch);
    int i;

    r.left = TB_X; r.top = LINE_TOP;
    r.right = TB_X + TB_W + 1; r.bottom = col_bottom(ch);
    FillRect(dc, &r, GetStockObject(WHITE_BRUSH));
    FrameRect(dc, &r, GetStockObject(BLACK_BRUSH));
    if (h < 2) return;

    for (i = 0; i < NWIDTHS; i++) {
        int y = LINE_TOP + 1 + i * h;
        int on = (i + 1 == g_width);

        if (on) {
            r.left = TB_X + 1; r.right = TB_X + TB_W;
            r.top = y; r.bottom = y + h;
            FillRect(dc, &r, GetStockObject(BLACK_BRUSH));
        }
        r.left = TB_X + 5; r.right = TB_X + TB_W - 4;
        r.top = y + h / 2 - (i + 1) / 2;
        r.bottom = r.top + i + 1;
        FillRect(dc, &r, GetStockObject(on ? WHITE_BRUSH : BLACK_BRUSH));
    }
}

/*
 * **THE PALETTE IS A BLACK BOX THE SWATCHES ARE PAINTED ON**, which is
 * why its dividers are two pixels between columns and one between the
 * rows: they are what is left of the box, not rules anybody drew. The
 * current colours are a well at its left - the background filling it,
 * the foreground as a bar across its middle.
 */
static void paint_palette(HDC dc, int cw, int ch)
{
    RECT r;
    HBRUSH b;
    int px = CANVAS_X, py = ch - PAL_TOP;
    int i;

    r.left = px; r.top = py; r.right = cw - PAL_R; r.bottom = py + PAL_H;
    FillRect(dc, &r, GetStockObject(BLACK_BRUSH));

    r.left = px + 1; r.top = py + 1; r.right = px + 43; r.bottom = py + 20;
    b = CreateSolidBrush(g_bg);
    FillRect(dc, &r, b);
    DeleteObject(b);
    r.left = px + 12; r.top = py + 7; r.right = px + 31; r.bottom = py + 15;
    b = CreateSolidBrush(g_fg);
    FillRect(dc, &r, b);
    DeleteObject(b);

    for (i = 0; i < NCOLORS; i++) {
        r.left = px + PAL_SX + (i % PAL_COLS) * PAL_SW;
        r.top = py + PAL_SY + (i / PAL_COLS) * PAL_SH;
        r.right = r.left + PAL_SW - 2;
        r.bottom = r.top + PAL_SH - 1;
        b = CreateSolidBrush(PALETTE[i]);
        FillRect(dc, &r, b);
        DeleteObject(b);
    }
}

/* ---- the tools --------------------------------------------------- */

/*
 * **THE SCISSORS CUT A RECTANGLE HERE**, which is a stated difference:
 * the real one's cut the free-form outline that was drawn, and a
 * free-form cutout is a MASK - a picture together with which of its
 * pixels are in it - that this file keeps no second bitmap for. So the
 * two pick tools cut the same thing and keep their own glyphs.
 */
static int is_pick(int t)
{
    return t == T_PICK || t == T_SCISSORS;
}

static int is_filled(int t)
{
    return t == T_BOXF || t == T_RBOXF || t == T_CIRCLEF || t == T_POLYF;
}

/* A tool whose drag is a rubber band rather than paint. */
static int tool_is_shape(int t)
{
    return t == T_LINE || t == T_BOX || t == T_BOXF || t == T_RBOX ||
           t == T_RBOXF || t == T_CIRCLE || t == T_CIRCLEF || is_pick(t);
}

/*
 * The rubber band is drawn on the CANVAS with R2_NOT, so drawing it a
 * second time takes it off again - which is what makes a preview
 * possible without keeping a copy of what was underneath. 12.x's
 * save-under is for a drop-down; a band that moves on every
 * WM_MOUSEMOVE wants the cheap thing.
 */
static void band(HDC dc, int x0, int y0, int x1, int y1)
{
    int old = SetROP2(dc, R2_NOT);
    HBRUSH ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    HPEN op = SelectObject(dc, pen);

    switch (g_sgmode ? T_PICK : g_tool) {
    case T_LINE:
        MoveTo(dc, x0, y0);
        LineTo(dc, x1, y1);
        break;
    case T_CIRCLE:
    case T_CIRCLEF:
        Ellipse(dc, x0, y0, x1, y1);
        break;
    case T_RBOX:
    case T_RBOXF:
        RoundRect(dc, x0, y0, x1, y1, 16, 16);
        break;
    default:
        Rectangle(dc, x0, y0, x1, y1);
        break;
    }

    SelectObject(dc, op);
    DeleteObject(pen);
    SelectObject(dc, ob);
    SetROP2(dc, old);
}

/*
 * Stamp the brush at one image point, with the pen and brush already
 * selected by the caller. **They are hoisted out on purpose**: a drag
 * interpolates up to four hundred points, and creating and destroying
 * two GDI objects at each of them is eight hundred allocations per
 * mouse move - which on a cooperatively scheduled system is felt
 * rather than measured.
 */
static void stamp(HDC dc, int x, int y)
{
    int w = g_width + g_brush;

    if (w < 1) w = 1;
    if (g_brush & 1)
        Ellipse(dc, x - w, y - w, x + w + 1, y + w + 1);
    else
        Rectangle(dc, x - w, y - w, x + w + 1, y + w + 1);
}

/* The erasers' square, which grows with the linesize. Chosen. */
static int eraser_r(void)
{
    return 2 * g_width + 2;
}

/*
 * **THE COLOUR ERASER REPLACES ONE COLOUR**: where it passes, the
 * foreground becomes the background and nothing else changes, which is
 * what tells it from the eraser beside it. It was painting the
 * foreground until 17.7's second pass, because every tool that was not
 * the airbrush fell through to the brush. Pixel by pixel through two
 * thunks, so the stamps are spaced a radius apart rather than one pixel.
 */
static void colour_erase(HDC dc, int cx, int cy)
{
    int r = eraser_r(), x, y;

    for (y = cy - r; y <= cy + r; y++)
        for (x = cx - r; x <= cx + r; x++)
            if (GetPixel(dc, x, y) == g_fg)
                SetPixel(dc, x, y, g_bg);
}

static void draw_freehand(int x0, int y0, int x1, int y1, DWORD col)
{
    HBITMAP old;
    HDC dc = img_dc(g_image, &old);
    int dx = x1 - x0, dy = y1 - y0;
    int n, i;

    if (!dc) return;

    n = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);

    if (g_tool == T_AIRBRUSH) {
        for (i = 0; i < 12; i++) {
            int r = 3 + g_width;

            SetPixel(dc, x1 + rnd(2 * r) - r, y1 + rnd(2 * r) - r, col);
        }
    } else if (g_tool == T_COLERASE && !g_erasing) {
        int step = eraser_r();

        n = n / step + 1;
        for (i = 0; i <= n; i++)
            colour_erase(dc, x0 + dx * i / n, y0 + dy * i / n);
    } else {
        HBRUSH b = CreateSolidBrush(col);
        HBRUSH ob = SelectObject(dc, b);
        HPEN pen = CreatePen(PS_SOLID, 1, col);
        HPEN op = SelectObject(dc, pen);
        int er = (g_tool == T_ERASE || g_tool == T_COLERASE) ? eraser_r() : 0;

        /* Step along the segment so a fast drag does not leave gaps,
           which is the whole reason a freehand tool interpolates. */
        if (n < 1) n = 1;
        if (n > 400) n = 400;
        for (i = 0; i <= n; i++) {
            int px = x0 + dx * i / n, py = y0 + dy * i / n;

            if (er) Rectangle(dc, px - er, py - er, px + er + 1, py + er + 1);
            else    stamp(dc, px, py);
        }

        SelectObject(dc, op);
        DeleteObject(pen);
        SelectObject(dc, ob);
        DeleteObject(b);
    }

    img_done(dc, old);
    g_dirty = 1;
}

/*
 * **A FILLED SHAPE IS FILLED WITH ONE COLOUR AND BORDERED WITH THE
 * OTHER** - the foreground inside and the background round it, swapped
 * by the right button - which is the 3.1 documentation's description
 * of the filled tools rather than anything a capture shows, since the
 * capture's border and its canvas are both white.
 */
static void draw_shape(int x0, int y0, int x1, int y1, DWORD prim, DWORD sec)
{
    HBITMAP old;
    HDC dc = img_dc(g_image, &old);
    HPEN pen, op;
    HBRUSH br, ob;
    int filled = is_filled(g_tool);

    if (!dc) return;
    pen = CreatePen(PS_SOLID, g_width, filled ? sec : prim);
    op = SelectObject(dc, pen);
    br = filled ? CreateSolidBrush(prim) : GetStockObject(NULL_BRUSH);
    ob = SelectObject(dc, br);

    switch (g_tool) {
    case T_LINE:    MoveTo(dc, x0, y0); LineTo(dc, x1, y1); break;
    case T_BOX:
    case T_BOXF:    Rectangle(dc, x0, y0, x1, y1); break;
    case T_RBOX:
    case T_RBOXF:   RoundRect(dc, x0, y0, x1, y1, 16, 16); break;
    case T_CIRCLE:
    case T_CIRCLEF: Ellipse(dc, x0, y0, x1, y1); break;
    }

    SelectObject(dc, ob);
    if (filled) DeleteObject(br);
    SelectObject(dc, op);
    DeleteObject(pen);
    img_done(dc, old);
    g_dirty = 1;
}

/*
 * The polygon is redrawn WHOLE from the checkpoint at every vertex.
 * Drawing each new state over the last was what this did first, and a
 * filled polygon then keeps every intermediate triangle it ever was.
 */
static void draw_poly(DWORD prim, DWORD sec)
{
    HBITMAP old;
    HDC dc;
    HPEN pen, op;
    HBRUSH br, ob;
    int filled = (g_tool == T_POLYF);

    if (g_npoly < 2) return;
    img_restore();
    dc = img_dc(g_image, &old);
    if (!dc) return;
    pen = CreatePen(PS_SOLID, g_width, filled ? sec : prim);
    op = SelectObject(dc, pen);
    br = filled ? CreateSolidBrush(prim) : GetStockObject(NULL_BRUSH);
    ob = SelectObject(dc, br);

    if (filled) Polygon(dc, g_poly, g_npoly);
    else        Polyline(dc, g_poly, g_npoly);

    SelectObject(dc, ob);
    if (filled) DeleteObject(br);
    SelectObject(dc, op);
    DeleteObject(pen);
    img_done(dc, old);
    g_dirty = 1;
}

/*
 * **THE CURVE IS A LINE BENT TWICE**: a drag gives its two ends, and
 * each of the next two presses pulls it towards a control point - a
 * cubic, flattened into thirty-two segments because 3.1's GDI has no
 * Bezier call. It was painting with the brush until 17.7's second pass,
 * for the same fall-through as the colour eraser.
 */
static POINT g_cp[4];
static int   g_cstage;

static void draw_curve(DWORD col)
{
    POINT pts[33];
    HBITMAP old;
    HDC dc;
    HPEN pen, op;
    long i, m;

    for (i = 0; i <= 32; i++) {
        m = 32 - i;
        pts[i].x = (int)((m * m * m * g_cp[0].x + 3 * m * m * i * g_cp[1].x +
                          3 * m * i * i * g_cp[2].x + i * i * i * g_cp[3].x)
                         / 32768L);
        pts[i].y = (int)((m * m * m * g_cp[0].y + 3 * m * m * i * g_cp[1].y +
                          3 * m * i * i * g_cp[2].y + i * i * i * g_cp[3].y)
                         / 32768L);
    }
    img_restore();
    dc = img_dc(g_image, &old);
    if (!dc) return;
    pen = CreatePen(PS_SOLID, g_width, col);
    op = SelectObject(dc, pen);
    Polyline(dc, pts, 33);
    SelectObject(dc, op);
    DeleteObject(pen);
    img_done(dc, old);
    g_dirty = 1;
}

static void fill_at(int x, int y, DWORD col)
{
    HBITMAP old;
    HDC dc = img_dc(g_image, &old);
    DWORD at;

    if (!dc) return;
    at = GetPixel(dc, x, y);
    if (at != col && at != CLR_INVALID) {
        HBRUSH b = CreateSolidBrush(col);
        HBRUSH ob = SelectObject(dc, b);

        /* SURFACE rather than BORDER: fill while the pixel IS the
           colour that was there, which is 16.33's own distinction and
           the one a paint roller wants. */
        ExtFloodFill(dc, x, y, at, FLOODFILLSURFACE);
        SelectObject(dc, ob);
        DeleteObject(b);
        g_dirty = 1;
    }
    img_done(dc, old);
}

/* ---- the cutout --------------------------------------------------- */

/*
 * The Pick popup ships GREYED AS A WHOLE in the real one's resource,
 * which is the startup state - there is no cutout yet - and nothing
 * here ungreyed it, so a cutout could be made and the menu that acts on
 * one never opened. It follows the selection now, and the bar is
 * redrawn when it changes, because a popup title is painted on the bar
 * rather than when it is opened.
 */
#define PICK_POS     4                      /* File Edit View Text Pick */

static void pick_menu(void)
{
    HMENU m = g_main ? GetMenu(g_main) : 0;

    if (!m) return;
    EnableMenuItem(m, PICK_POS,
                   MF_BYPOSITION | (g_sel ? MF_ENABLED : MF_GRAYED));
    DrawMenuBar(g_main);
}

static void sel_set(int on)
{
    if ((g_sel != 0) == (on != 0)) return;
    g_sel = on;
    pick_menu();
}

static void sg_off(void)
{
    if (g_sgsrc) DeleteObject(g_sgsrc);
    g_sgsrc = 0;
    g_sgmode = 0;
}

/* Lift the selected rectangle out of the image into a floating cutout,
   painting the background where it was. Undo's checkpoint is taken
   first, so Undo puts the picture back as it was before the lift. */
static int lift(void)
{
    HBITMAP old;
    HDC dc;
    HBRUSH b;
    RECT r;

    if (!g_sel) return 0;
    if (g_flt) return 1;
    img_checkpoint();
    g_flt = new_bitmap(g_selw, g_selh);
    if (!g_flt) return 0;
    bm_copy(g_flt, 0, 0, g_image, g_selx, g_sely, g_selw, g_selh);

    dc = img_dc(g_image, &old);
    if (dc) {
        r.left = g_selx; r.top = g_sely;
        r.right = g_selx + g_selw; r.bottom = g_sely + g_selh;
        b = CreateSolidBrush(g_bg);
        FillRect(dc, &r, b);
        DeleteObject(b);
        img_done(dc, old);
    }
    g_dirty = 1;
    return 1;
}

/* Stamp a floating cutout into the image where it now is. */
static void commit(void)
{
    if (!g_flt) return;
    bm_copy(g_image, g_selx, g_sely, g_flt, 0, 0, g_selw, g_selh);
    DeleteObject(g_flt);
    g_flt = 0;
    g_dirty = 1;
}

static void deselect(void)
{
    int had = g_sel;

    commit();
    sg_off();
    sel_set(0);
    if (had && g_canvas) InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

static int in_sel(int x, int y)
{
    return g_sel && x >= g_selx && x < g_selx + g_selw &&
           y >= g_sely && y < g_sely + g_selh;
}

/* ---- the text tool ------------------------------------------------ */

/*
 * **TEXT IS TYPED INTO THE PICTURE AND STAYS EDITABLE UNTIL THE CLICK
 * THAT ENDS IT.** The string is kept and the picture re-rendered from
 * the checkpoint on every keystroke, which is what makes Backspace and
 * a change of style apply to what has been typed rather than only to
 * what comes next - the real one's behaviour, and why Bold here is not
 * a one-way door. The tool's click was a bare `return` until 17.7's
 * second pass, so the toolbox offered a tool that did nothing.
 */
static HFONT text_font(void)
{
    LOGFONT lf;
    int i;

    for (i = 0; i < (int)sizeof(lf); i++) ((char *)&lf)[i] = 0;
    lf.lfWeight = g_bold ? FW_BOLD : FW_NORMAL;
    return CreateFontIndirect(&lf);
}

static int text_lh(HDC dc)
{
    TEXTMETRIC tm;

    GetTextMetrics(dc, &tm);
    return tm.tmHeight + tm.tmExternalLeading;
}

static void text_render(void)
{
    HBITMAP old;
    HDC dc;
    HFONT f, of;
    int i, start = 0, line = 0, lh, cx = 0;

    img_restore();
    dc = img_dc(g_image, &old);
    if (!dc) return;
    f = text_font();
    of = SelectObject(dc, f);
    lh = text_lh(dc);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, g_fg);

    for (i = 0; i <= g_tlen; i++) {
        if (i < g_tlen && g_text[i] != '\n') continue;
        if (i > start) {
            TextOut(dc, g_tx, g_ty + line * lh, (LPSTR)(g_text + start),
                    i - start);
            cx = LOWORD(GetTextExtent(dc, (LPSTR)(g_text + start),
                                      i - start));
        } else {
            cx = 0;
        }
        if (i < g_tlen) { line++; start = i + 1; }
    }

    SelectObject(dc, of);
    DeleteObject(f);
    img_done(dc, old);
    g_dirty = 1;
    SetCaretPos(g_tx + cx - g_ox, g_ty + line * lh - g_oy);
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

static void text_end(void)
{
    if (!g_texting) return;
    g_texting = 0;
    HideCaret(g_canvas);
    DestroyCaret();
}

static void text_begin(HWND w, int x, int y)
{
    HDC dc = GetDC(w);
    HFONT f = text_font(), of = SelectObject(dc, f);
    int lh = text_lh(dc);

    SelectObject(dc, of);
    DeleteObject(f);
    ReleaseDC(w, dc);

    img_checkpoint();
    g_texting = 1;
    g_tx = x; g_ty = y; g_tlen = 0;
    SetFocus(w);
    CreateCaret(w, 0, 1, lh);
    SetCaretPos(x - g_ox, y - g_oy);
    ShowCaret(w);
}

static void text_char(int c)
{
    if (!g_texting) return;
    if (c == '\b') {
        if (g_tlen > 0) g_tlen--;
    } else if (c == '\r') {
        if (g_tlen < (int)sizeof(g_text) - 1) g_text[g_tlen++] = '\n';
    } else if (c >= ' ' && c < 127) {
        if (g_tlen < (int)sizeof(g_text) - 1) g_text[g_tlen++] = (char)c;
    } else {
        return;
    }
    text_render();
}

/* Everything that ends whatever is in progress before something else
   happens to the picture: the text, the cutout and a half-made curve
   or polygon. */
static void finish(void)
{
    text_end();
    deselect();
    g_npoly = 0;
    g_cstage = 0;
}

/* ---- the canvas --------------------------------------------------- */

static void canvas_size(HWND w, int *cw, int *ch)
{
    RECT r;

    GetClientRect(w, &r);
    *cw = r.right - r.left;
    *ch = r.bottom - r.top;
}

static int zscale(void)
{
    return g_zoom > 0 ? ZOOM_IN : 1;
}

static void canvas_bars(HWND w)
{
    int cw, ch, z = zscale(), mx, my;

    canvas_size(w, &cw, &ch);
    mx = g_iw - cw / z; if (mx < 0 || g_zoom < 0) mx = 0;
    my = g_ih - ch / z; if (my < 0 || g_zoom < 0) my = 0;
    if (g_ox > mx) g_ox = mx;
    if (g_oy > my) g_oy = my;
    SetScrollRange(w, SB_HORZ, 0, mx, TRUE);
    SetScrollRange(w, SB_VERT, 0, my, TRUE);
    SetScrollPos(w, SB_HORZ, g_ox, TRUE);
    SetScrollPos(w, SB_VERT, g_oy, TRUE);
}

static void canvas_scroll(HWND w, int bar, int code, int pos)
{
    int cw, ch, *o, max, step, z = zscale();

    if (g_zoom < 0) return;
    text_end();
    canvas_size(w, &cw, &ch);
    o = (bar == SB_HORZ) ? &g_ox : &g_oy;
    max = (bar == SB_HORZ) ? g_iw - cw / z : g_ih - ch / z;
    step = ((bar == SB_HORZ) ? cw : ch) / z;
    if (max < 0) max = 0;

    switch (code) {
    case SB_LINEUP:   *o -= 8 / z + 1; break;
    case SB_LINEDOWN: *o += 8 / z + 1; break;
    case SB_PAGEUP:   *o -= step; break;
    case SB_PAGEDOWN: *o += step; break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK: *o = pos; break;
    default: return;
    }
    if (*o < 0) *o = 0;
    if (*o > max) *o = max;
    SetScrollPos(w, bar, *o, TRUE);
    InvalidateRect(w, (LPRECT)0, FALSE);
}

static void grey_beyond(HDC dc, int iw, int ih, int cw, int ch)
{
    RECT r;

    if (iw < cw) {
        r.left = iw; r.top = 0; r.right = cw; r.bottom = ch;
        FillRect(dc, &r, GetStockObject(LTGRAY_BRUSH));
    }
    if (ih < ch) {
        r.left = 0; r.top = ih; r.right = cw; r.bottom = ch;
        FillRect(dc, &r, GetStockObject(LTGRAY_BRUSH));
    }
}

/*
 * **ZOOM IN IS EIGHT TO ONE, WITH THE ACTUAL SIZE IN A WELL AT THE TOP
 * LEFT**, and both numbers are chosen: no capture of the real one's
 * zoomed view is on hand. Zoom Out from the normal view shows the whole
 * picture reduced to fit, and draws nothing there.
 */
static void canvas_paint(HWND w)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    HBITMAP old;
    HDC src = img_dc(g_image, &old);
    int cw, ch;

    canvas_size(w, &cw, &ch);
    if (!src) { EndPaint(w, &ps); return; }

    if (g_zoom > 0) {
        int vw = cw / ZOOM_IN + 1, vh = ch / ZOOM_IN + 1;
        RECT r;

        if (vw > g_iw - g_ox) vw = g_iw - g_ox;
        if (vh > g_ih - g_oy) vh = g_ih - g_oy;
        StretchBlt(dc, 0, 0, vw * ZOOM_IN, vh * ZOOM_IN,
                   src, g_ox, g_oy, vw, vh, SRCCOPY);
        grey_beyond(dc, vw * ZOOM_IN, vh * ZOOM_IN, cw, ch);

        r.left = 0; r.top = 0;
        r.right = cw / ZOOM_IN + 2; r.bottom = ch / ZOOM_IN + 2;
        FillRect(dc, &r, GetStockObject(WHITE_BRUSH));
        BitBlt(dc, 1, 1, vw, vh, src, g_ox, g_oy, SRCCOPY);
        FrameRect(dc, &r, GetStockObject(BLACK_BRUSH));
    } else if (g_zoom < 0) {
        int dw = g_iw, dh = g_ih;

        if (dw > cw || dh > ch) {
            if ((long)g_iw * ch <= (long)g_ih * cw) {
                dh = ch; dw = (int)((long)g_iw * ch / g_ih);
            } else {
                dw = cw; dh = (int)((long)g_ih * cw / g_iw);
            }
        }
        StretchBlt(dc, 0, 0, dw, dh, src, 0, 0, g_iw, g_ih, SRCCOPY);
        grey_beyond(dc, dw, dh, cw, ch);
    } else {
        BitBlt(dc, 0, 0, cw, ch, src, g_ox, g_oy, SRCCOPY);
        grey_beyond(dc, g_iw - g_ox, g_ih - g_oy, cw, ch);

        if (g_flt) {
            HBITMAP fo;
            HDC f = img_dc(g_flt, &fo);

            if (f) {
                BitBlt(dc, g_selx - g_ox, g_sely - g_oy, g_selw, g_selh,
                       f, 0, 0, SRCCOPY);
                img_done(f, fo);
            }
        }
        if (g_sel) {
            int save = g_tool, sg = g_sgmode;

            g_tool = T_PICK; g_sgmode = 0;
            band(dc, g_selx - g_ox, g_sely - g_oy,
                 g_selx + g_selw - g_ox, g_sely + g_selh - g_oy);
            g_tool = save; g_sgmode = sg;
        }
    }
    img_done(src, old);
    EndPaint(w, &ps);
}

static void pos_update(int ix, int iy)
{
    g_curx = ix; g_cury = iy;
    if (g_posw) InvalidateRect(g_posw, (LPRECT)0, TRUE);
}

static void sg_apply(int x0, int y0, int x1, int y1);

static void canvas_down(HWND w, int x, int y, int right)
{
    int z = zscale();
    int ix = g_ox + x / z, iy = g_oy + y / z;
    DWORD prim = right ? g_bg : g_fg;
    HDC dc;

    if (g_zoom < 0) return;

    /* In the magnified view every tool is a pencil. */
    if (g_zoom > 0) {
        HBITMAP old;
        HDC d;

        img_checkpoint();
        d = img_dc(g_image, &old);
        if (d) { SetPixel(d, ix, iy, prim); img_done(d, old); }
        g_dirty = 1;
        g_erasing = right;
        g_drawing = 1;
        SetCapture(w);
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }

    g_x0 = g_px = ix;
    g_y0 = g_py = iy;
    g_erasing = right;

    if (g_sgmode) {
        /* Shrink + Grow: the drag is the new rectangle. */
        g_drawing = 1;
        SetCapture(w);
        dc = GetDC(w);
        band(dc, x, y, x, y);
        ReleaseDC(w, dc);
        g_shown = 1;
        return;
    }

    if (is_pick(g_tool) && in_sel(ix, iy)) {
        text_end();
        if (!lift()) return;
        g_moving = 1;
        g_mdx = ix - g_selx; g_mdy = iy - g_sely;
        g_drawing = 1;
        SetCapture(w);
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }

    if (g_tool == T_POLY || g_tool == T_POLYF) {
        text_end();
        deselect();
        if (g_npoly == 0) img_checkpoint();
        if (g_npoly < 63) {
            g_poly[g_npoly].x = ix;
            g_poly[g_npoly].y = iy;
            g_npoly++;
        }
        draw_poly(prim, right ? g_fg : g_bg);
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }

    if (g_tool == T_CURVE) {
        text_end();
        deselect();
        if (g_cstage == 0) {
            img_checkpoint();
            g_cp[0].x = g_cp[1].x = g_cp[2].x = g_cp[3].x = ix;
            g_cp[0].y = g_cp[1].y = g_cp[2].y = g_cp[3].y = iy;
        }
        g_drawing = 1;
        SetCapture(w);
        return;
    }

    finish();

    switch (g_tool) {
    case T_ROLLER:
        img_checkpoint();
        fill_at(ix, iy, prim);
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;

    case T_TEXT:
        text_begin(w, ix, iy);
        return;
    }

    if (!is_pick(g_tool)) img_checkpoint();
    g_drawing = 1;
    SetCapture(w);

    if (tool_is_shape(g_tool)) {
        dc = GetDC(w);
        band(dc, x, y, x, y);
        ReleaseDC(w, dc);
        g_shown = 1;
    } else {
        if (g_tool == T_AIRBRUSH) SetTimer(w, 1, 60, NULL);
        draw_freehand(ix, iy, ix, iy,
                      (right || g_tool == T_ERASE) ? g_bg : g_fg);
        InvalidateRect(w, (LPRECT)0, FALSE);
    }
}

static void canvas_move(HWND w, int x, int y)
{
    int z = zscale();
    int ix = g_ox + x / z, iy = g_oy + y / z;
    HDC dc;

    if (g_zoom >= 0) pos_update(ix, iy);
    if (!g_drawing) return;

    if (g_zoom > 0) {
        HBITMAP old;
        HDC d = img_dc(g_image, &old);

        if (d) {
            SetPixel(d, ix, iy, g_erasing ? g_bg : g_fg);
            img_done(d, old);
        }
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }

    if (g_moving) {
        g_selx = ix - g_mdx; g_sely = iy - g_mdy;
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }

    if (g_tool == T_CURVE && !g_sgmode) {
        if (g_cstage == 0) { g_cp[3].x = g_cp[2].x = ix;
                             g_cp[3].y = g_cp[2].y = iy; }
        else if (g_cstage == 1) { g_cp[1].x = g_cp[2].x = ix;
                                  g_cp[1].y = g_cp[2].y = iy; }
        else { g_cp[2].x = ix; g_cp[2].y = iy; }
        draw_curve(g_erasing ? g_bg : g_fg);
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }

    if (g_sgmode || tool_is_shape(g_tool)) {
        dc = GetDC(w);
        if (g_shown)
            band(dc, g_x0 - g_ox, g_y0 - g_oy, g_px - g_ox, g_py - g_oy);
        band(dc, g_x0 - g_ox, g_y0 - g_oy, ix - g_ox, iy - g_oy);
        ReleaseDC(w, dc);
        g_shown = 1;
    } else {
        draw_freehand(g_px, g_py, ix, iy,
                      (g_erasing || g_tool == T_ERASE) ? g_bg : g_fg);
        InvalidateRect(w, (LPRECT)0, FALSE);
    }
    g_px = ix; g_py = iy;
}

static void canvas_up(HWND w, int x, int y)
{
    int z = zscale();
    int ix = g_ox + x / z, iy = g_oy + y / z;
    HDC dc;

    if (!g_drawing) return;
    g_drawing = 0;
    ReleaseCapture();
    if (g_tool == T_AIRBRUSH) KillTimer(w, 1);

    if (g_zoom != 0) return;

    if (g_moving) {
        g_moving = 0;
        return;
    }

    if (g_tool == T_CURVE && !g_sgmode) {
        if (++g_cstage > 2) g_cstage = 0;
        return;
    }

    if (g_sgmode || tool_is_shape(g_tool)) {
        if (g_shown) {
            dc = GetDC(w);
            band(dc, g_x0 - g_ox, g_y0 - g_oy, g_px - g_ox, g_py - g_oy);
            ReleaseDC(w, dc);
            g_shown = 0;
        }
        if (g_sgmode) {
            sg_apply(g_x0, g_y0, ix, iy);
        } else if (is_pick(g_tool)) {
            g_selx = g_x0 < ix ? g_x0 : ix;
            g_sely = g_y0 < iy ? g_y0 : iy;
            g_selw = (ix > g_x0 ? ix - g_x0 : g_x0 - ix);
            g_selh = (iy > g_y0 ? iy - g_y0 : g_y0 - iy);
            /* A cutout is clipped to the picture: one that hangs over
               its edge would lift pixels that are not there. */
            if (g_selx < 0) { g_selw += g_selx; g_selx = 0; }
            if (g_sely < 0) { g_selh += g_sely; g_sely = 0; }
            if (g_selx + g_selw > g_iw) g_selw = g_iw - g_selx;
            if (g_sely + g_selh > g_ih) g_selh = g_ih - g_sely;
            sel_set(g_selw > 1 && g_selh > 1);
        } else {
            draw_shape(g_x0, g_y0, ix, iy,
                       g_erasing ? g_bg : g_fg, g_erasing ? g_fg : g_bg);
        }
        InvalidateRect(w, (LPRECT)0, FALSE);
    }
}

/*
 * A double click CLOSES a polygon, which is how the real one ends one;
 * for every other tool it is the press it replaced. The class asks for
 * CS_DBLCLKS for this alone.
 */
static void canvas_dblclk(HWND w, int x, int y, int right)
{
    if ((g_tool == T_POLY || g_tool == T_POLYF) && g_npoly >= 2 &&
        g_zoom == 0) {
        if (g_tool == T_POLY && g_npoly < 64) {
            g_poly[g_npoly] = g_poly[0];
            g_npoly++;
        }
        draw_poly(right ? g_bg : g_fg, right ? g_fg : g_bg);
        g_npoly = 0;
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;
    }
    canvas_down(w, x, y, right);
}

#define MX(lp)  ((int)(short)LOWORD(lp))
#define MY(lp)  ((int)(short)HIWORD(lp))

long FAR PASCAL _export CanvasProc(HWND w, UINT m, UINT wp, LONG lp)
{
    switch (m) {
    case WM_PAINT:        canvas_paint(w); return 0;
    case WM_SIZE:         canvas_bars(w); return 0;
    case WM_HSCROLL:      canvas_scroll(w, SB_HORZ, wp, LOWORD(lp)); return 0;
    case WM_VSCROLL:      canvas_scroll(w, SB_VERT, wp, LOWORD(lp)); return 0;
    case WM_LBUTTONDOWN:  canvas_down(w, MX(lp), MY(lp), 0); return 0;
    case WM_RBUTTONDOWN:  canvas_down(w, MX(lp), MY(lp), 1); return 0;
    case WM_LBUTTONDBLCLK: canvas_dblclk(w, MX(lp), MY(lp), 0); return 0;
    case WM_RBUTTONDBLCLK: canvas_dblclk(w, MX(lp), MY(lp), 1); return 0;
    case WM_MOUSEMOVE:    canvas_move(w, MX(lp), MY(lp)); return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:    canvas_up(w, MX(lp), MY(lp)); return 0;
    case WM_CHAR:         text_char(wp); return 0;
    case WM_KILLFOCUS:    text_end(); return 0;
    case WM_TIMER:
        /* The airbrush keeps spraying while it is held still, which is
           what an airbrush is for. */
        if (g_drawing && g_tool == T_AIRBRUSH) {
            draw_freehand(g_px, g_py, g_px, g_py,
                          g_erasing ? g_bg : g_fg);
            InvalidateRect(w, (LPRECT)0, FALSE);
        }
        return 0;
    }
    return DefWindowProc(w, m, wp, lp);
}

/* ---- the dialogs -------------------------------------------------- */

static int g_dlgw, g_dlgh, g_dlgunit;

static void set_int(HWND d, int id, int v)
{
    char b[12];

    wsprintf((LPSTR)b, (LPSTR)"%d", v);
    SetDlgItemText(d, id, (LPSTR)b);
}

static int get_int(HWND d, int id)
{
    char b[12];

    b[0] = 0;
    GetDlgItemText(d, id, (LPSTR)b, sizeof(b));
    return atoi(b);
}

BOOL FAR PASCAL _export AttrProc(HWND d, WORD m, WORD wp, LONG lp)
{
    (void)lp;
    switch (m) {
    case WM_INITDIALOG:
        g_dlgw = g_iw; g_dlgh = g_ih; g_dlgunit = ID_UNIT_PELS;
        set_int(d, ID_WIDTH, g_iw);
        set_int(d, ID_HEIGHT, g_ih);
        CheckRadioButton(d, ID_UNIT_IN, ID_UNIT_PELS, ID_UNIT_PELS);
        CheckRadioButton(d, ID_BW, ID_COLORS, ID_COLORS);
        return TRUE;

    case WM_COMMAND:
        switch (wp) {
        case ID_DEFAULT:
            set_int(d, ID_WIDTH, GetSystemMetrics(SM_CXSCREEN));
            set_int(d, ID_HEIGHT, GetSystemMetrics(SM_CYSCREEN));
            return TRUE;
        case IDOK:
            g_dlgw = get_int(d, ID_WIDTH);
            g_dlgh = get_int(d, ID_HEIGHT);
            EndDialog(d, 1);
            return TRUE;
        case IDCANCEL:
            EndDialog(d, 0);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/*
 * **THE SIX BRUSH BUTTONS ARE OWNER-DRAWN, WHICH IS WHAT THE REAL ONE'S
 * TEMPLATE ASKS FOR** - style 0x...0b is BS_OWNERDRAW on all six. So
 * the dialog is sent WM_DRAWITEM per button and draws every pixel of
 * it, which is 16.53's rule: ODA_SELECT asks for the selected state to
 * be DRAWN rather than promising the control has filled it in.
 */
BOOL FAR PASCAL _export BrushProc(HWND d, WORD m, WORD wp, LONG lp)
{
    switch (m) {
    case WM_INITDIALOG:
        return TRUE;

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT FAR *di = (DRAWITEMSTRUCT FAR *)lp;
        int i = (int)di->CtlID - ID_BRUSH0;
        int cx = (di->rcItem.left + di->rcItem.right) / 2;
        int cy = (di->rcItem.top + di->rcItem.bottom) / 2;
        HBRUSH b;

        if (i < 0 || i > 5) return TRUE;
        FillRect(di->hDC, &di->rcItem, GetStockObject(WHITE_BRUSH));
        FrameRect(di->hDC, &di->rcItem,
                  GetStockObject(i == g_brush ? BLACK_BRUSH : GRAY_BRUSH));
        b = SelectObject(di->hDC, GetStockObject(BLACK_BRUSH));
        if (i & 1) Ellipse(di->hDC, cx - 2 - i, cy - 2 - i,
                           cx + 3 + i, cy + 3 + i);
        else       Rectangle(di->hDC, cx - 2 - i, cy - 2 - i,
                             cx + 3 + i, cy + 3 + i);
        SelectObject(di->hDC, b);
        return TRUE;
    }

    case WM_COMMAND:
        if (wp >= ID_BRUSH0 && wp <= ID_BRUSH0 + 5) {
            g_brush = wp - ID_BRUSH0;
            InvalidateRect(d, (LPRECT)0, TRUE);
            return TRUE;
        }
        if (wp == IDOK || wp == IDCANCEL) {
            EndDialog(d, wp == IDOK);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static int g_r, g_g, g_b, g_slot;

BOOL FAR PASCAL _export ColorProc(HWND d, WORD m, WORD wp, LONG lp)
{
    switch (m) {
    case WM_INITDIALOG:
        g_r = (int)(g_fg & 0xff);
        g_g = (int)((g_fg >> 8) & 0xff);
        g_b = (int)((g_fg >> 16) & 0xff);
        SetScrollRange(GetDlgItem(d, ID_RED), SB_CTL, 0, 255, FALSE);
        SetScrollRange(GetDlgItem(d, ID_GREEN), SB_CTL, 0, 255, FALSE);
        SetScrollRange(GetDlgItem(d, ID_BLUE), SB_CTL, 0, 255, FALSE);
        SetScrollPos(GetDlgItem(d, ID_RED), SB_CTL, g_r, TRUE);
        SetScrollPos(GetDlgItem(d, ID_GREEN), SB_CTL, g_g, TRUE);
        SetScrollPos(GetDlgItem(d, ID_BLUE), SB_CTL, g_b, TRUE);
        set_int(d, ID_REDVAL, g_r);
        set_int(d, ID_GREENVAL, g_g);
        set_int(d, ID_BLUEVAL, g_b);
        return TRUE;

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT FAR *di = (DRAWITEMSTRUCT FAR *)lp;
        HBRUSH b = CreateSolidBrush(RGB(g_r, g_g, g_b));

        FillRect(di->hDC, &di->rcItem, b);
        DeleteObject(b);
        FrameRect(di->hDC, &di->rcItem, GetStockObject(BLACK_BRUSH));
        return TRUE;
    }

    /*
     * **wParam IS THE CODE AND THE POSITION IS IN THE LOW WORD OF
     * lParam**, which is Win16's shape rather than Win32's - 16.32
     * measured that off SOUNDREC's own handler, and this is the second
     * caller it has ever had.
     */
    case WM_HSCROLL: {
        HWND bar = (HWND)HIWORD(lp);
        int id = GetWindowWord(bar, GWW_ID);
        int *v = (id == ID_RED) ? &g_r : (id == ID_GREEN) ? &g_g : &g_b;
        int val = (int)LOWORD(lp);

        switch (wp) {
        case SB_LINEUP:   (*v)--; break;
        case SB_LINEDOWN: (*v)++; break;
        case SB_PAGEUP:   *v -= 16; break;
        case SB_PAGEDOWN: *v += 16; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK: *v = val; break;
        default: return TRUE;
        }
        if (*v < 0) *v = 0;
        if (*v > 255) *v = 255;
        SetScrollPos(bar, SB_CTL, *v, TRUE);
        set_int(d, (id == ID_RED) ? ID_REDVAL :
                   (id == ID_GREEN) ? ID_GREENVAL : ID_BLUEVAL, *v);
        InvalidateRect(GetDlgItem(d, ID_SWATCH), (LPRECT)0, TRUE);
        return TRUE;
    }

    case WM_COMMAND:
        switch (wp) {
        case ID_DEFAULT:
            g_r = g_g = g_b = 0;
            SetScrollPos(GetDlgItem(d, ID_RED), SB_CTL, 0, TRUE);
            SetScrollPos(GetDlgItem(d, ID_GREEN), SB_CTL, 0, TRUE);
            SetScrollPos(GetDlgItem(d, ID_BLUE), SB_CTL, 0, TRUE);
            set_int(d, ID_REDVAL, 0);
            set_int(d, ID_GREENVAL, 0);
            set_int(d, ID_BLUEVAL, 0);
            InvalidateRect(d, (LPRECT)0, TRUE);
            return TRUE;
        case IDOK:
            /* **EDIT COLORS EDITS THE SWATCH**, not only the brush: the
               foreground's slot in the palette takes the new colour,
               which is what makes the palette worth editing. */
            g_fg = RGB(g_r, g_g, g_b);
            if (g_fgslot >= 0) PALETTE[g_fgslot] = g_fg;
            EndDialog(d, 1);
            return TRUE;
        case IDCANCEL:
            EndDialog(d, 0);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

BOOL FAR PASCAL _export AboutProc(HWND d, WORD m, WORD wp, LONG lp)
{
    (void)lp;
    if (m == WM_INITDIALOG) return TRUE;
    if (m == WM_COMMAND && (wp == IDOK || wp == IDCANCEL)) {
        EndDialog(d, 1);
        return TRUE;
    }
    return FALSE;
}

static int run_dialog(int id, FARPROC proc)
{
    FARPROC p = MakeProcInstance(proc, g_inst);
    int r = DialogBox(g_inst, MAKEINTRESOURCE(id), g_main, p);

    FreeProcInstance(p);
    return r;
}

/* ---- Print, milestone 19.2 ----------------------------------------- */

#define DLG_PRINT          104
#define DLG_PAGESETUP      105
#define DLG_PRINTING       106

/*
 * Chosen rather than measured, and recorded: Page Setup's defaults. The
 * real string table carries none, so they are Notepad's and Cardfile's
 * margins with no header and no footer.
 */
static struct prt_page g_page = { "", "", { ".75", ".75", "1", "1" } };
static int g_copies = 1, g_scale = 100, g_prnres, g_draft;

/* The real template's ids, which are not in Notepad's order. */
static const int PAGE_IDS[4] = { 127, 139, 126, 138 };  /* l r t b */

BOOL FAR PASCAL _export PageProc(HWND d, WORD m, WORD wp, LONG lp)
{
    int i;
    char t[12];

    (void)lp;
    if (m == WM_INITDIALOG) {
        SetDlgItemText(d, 203, (LPSTR)g_page.head);
        SetDlgItemText(d, 204, (LPSTR)g_page.foot);
        for (i = 0; i < 4; i++)
            SetDlgItemText(d, PAGE_IDS[i], (LPSTR)g_page.margin[i]);
        return TRUE;
    }
    if (m != WM_COMMAND) return FALSE;
    if (wp == IDOK) {
        for (i = 0; i < 4; i++) {
            GetDlgItemText(d, PAGE_IDS[i], (LPSTR)t, sizeof t);
            lstrcpy((LPSTR)g_page.margin[i], (LPSTR)t);
        }
        GetDlgItemText(d, 203, (LPSTR)g_page.head, sizeof g_page.head);
        GetDlgItemText(d, 204, (LPSTR)g_page.foot, sizeof g_page.foot);
        EndDialog(d, 1);
        return TRUE;
    }
    if (wp == IDCANCEL) { EndDialog(d, 0); return TRUE; }
    return FALSE;
}

/*
 * Print's own dialog. **Partial is greyed**: the real one has the user
 * drag out the part of the picture to print, and nothing here does that
 * yet - a gap rather than a refusal. Draft and Proof print alike, a PDF
 * having no draft mode.
 */
BOOL FAR PASCAL _export PrintProc(HWND d, WORD m, WORD wp, LONG lp)
{
    BOOL ok;
    int c, s;

    (void)lp;
    if (m == WM_INITDIALOG) {
        SetDlgItemInt(d, 128, g_copies, FALSE);
        SetDlgItemInt(d, 209, g_scale, FALSE);
        CheckDlgButton(d, 205, g_prnres);
        CheckRadioButton(d, 129, 130, g_draft ? 129 : 130);
        CheckRadioButton(d, 131, 132, 131);
        EnableWindow(GetDlgItem(d, 132), FALSE);
        return TRUE;
    }
    if (m != WM_COMMAND) return FALSE;
    switch (wp) {
    case 129: case 130: CheckRadioButton(d, 129, 130, wp); return TRUE;
    case IDOK:
        c = (int)GetDlgItemInt(d, 128, &ok, FALSE);
        if (!ok || c < 1 || c > 99) {
            MessageBox(d, (LPSTR)"Copies must be a whole number "
                       "from 1 to 99.", (LPSTR)"Paintbrush", MB_OK);
            return TRUE;
        }
        s = (int)GetDlgItemInt(d, 209, &ok, FALSE);
        if (!ok || s < 10 || s > 400) {
            MessageBox(d, (LPSTR)"The Scale can only be a number between "
                       "10 and 400 percent.", (LPSTR)"Paintbrush", MB_OK);
            return TRUE;
        }
        g_copies = c;
        g_scale = s;
        g_prnres = IsDlgButtonChecked(d, 205);
        g_draft = IsDlgButtonChecked(d, 129);
        EndDialog(d, 1);
        return TRUE;
    case IDCANCEL: EndDialog(d, 0); return TRUE;
    }
    return FALSE;
}

/*
 * The picture at its own size: a picture pixel is a screen pixel, so it
 * is the printer's resolution over ninety-six printer pixels across,
 * times the scaling - or one printer pixel each with Use Printer
 * Resolution. A picture larger than the space inside the margins goes
 * across as many pages as it needs, as the real one's did.
 */
static void print_picture(void)
{
    char name[64], line[96], dev[48], port[16];
    const char *n = g_file[0] ? g_file : "(Untitled)";
    HDC dc, src;
    HBITMAP old;
    long dw, dh;
    int left, right, top, bottom, ph, aw, ah, cols, rows, pages;
    int cp, r, c, page = 0, ok = 1, i, lh;
    TEXTMETRIC tm;

    {
        const char *base = n;

        for (i = 0; n[i]; i++)
            if (n[i] == '\\' || n[i] == ':') base = n + i + 1;
        lstrcpyn((LPSTR)name, (LPSTR)base, sizeof name);
    }
    finish();

    dc = prt_default_dc(g_main);
    if (!dc) goto cannot;
    wsprintf((LPSTR)line, (LPSTR)"Printing '%s' on the", (LPSTR)name);
    if (!prt_begin(dc, g_main, g_inst, MAKEINTRESOURCE(DLG_PRINTING), 106,
                   (LPSTR)name, (LPSTR)line))
        goto cannot;
    prt_device((LPSTR)dev, sizeof dev, (LPSTR)port, sizeof port);
    wsprintf((LPSTR)line, (LPSTR)"%s on %s", (LPSTR)dev, (LPSTR)port);
    if (prt_box()) SetDlgItemText(prt_box(), 206, (LPSTR)line);

    GetTextMetrics(dc, &tm);
    lh = tm.tmHeight + tm.tmExternalLeading;
    ph = GetDeviceCaps(dc, VERTRES);
    left = prt_margin(dc, &g_page, 0);
    right = GetDeviceCaps(dc, HORZRES) - prt_margin(dc, &g_page, 1);
    top = prt_margin(dc, &g_page, 2);
    bottom = ph - prt_margin(dc, &g_page, 3);
    aw = right - left;
    ah = bottom - top;
    if (aw < 16 || ah < 16) {
        prt_end(dc, g_main, 0);
        MessageBox(g_main, (LPSTR)"The margins leave no room for "
                   "the picture.\n\nMake the margins smaller and "
                   "try again.", (LPSTR)"Paintbrush", MB_OK);
        return;
    }
    if (g_prnres) {
        dw = g_iw;
        dh = g_ih;
    } else {
        dw = (long)g_iw * GetDeviceCaps(dc, LOGPIXELSX) * g_scale / 9600;
        dh = (long)g_ih * GetDeviceCaps(dc, LOGPIXELSY) * g_scale / 9600;
    }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    cols = (int)((dw + aw - 1) / aw);
    rows = (int)((dh + ah - 1) / ah);
    pages = cols * rows * g_copies;

    src = img_dc(g_image, &old);
    for (cp = 0; cp < g_copies && ok; cp++)
        for (r = 0; r < rows && ok; r++)
            for (c = 0; c < cols && ok; c++) {
                page++;
                wsprintf((LPSTR)line, (LPSTR)"Page %d of %d; %d%% done",
                         page, pages, (page - 1) * 100 / pages);
                if (prt_box()) SetDlgItemText(prt_box(), 207, (LPSTR)line);
                if (StartPage(dc) <= 0) { ok = 0; break; }
                SaveDC(dc);
                IntersectClipRect(dc, left, top, right, bottom);
                StretchBlt(dc, left - c * aw, top - r * ah, (int)dw, (int)dh,
                           src, 0, 0, g_iw, g_ih, SRCCOPY);
                RestoreDC(dc, -1);
                if (g_page.head[0])
                    prt_line(dc, (LPSTR)g_page.head, (LPSTR)name, page,
                             left, right, (top - lh) / 2);
                if (g_page.foot[0])
                    prt_line(dc, (LPSTR)g_page.foot, (LPSTR)name, page,
                             left, right, bottom + (ph - bottom - lh) / 2);
                if (EndPage(dc) <= 0 || prt_cancelled()) ok = 0;
            }
    img_done(src, old);
    if (prt_end(dc, g_main, ok) > 0 || !ok) return;

cannot:
    MessageBox(g_main, (LPSTR)"Cannot print.\n\nPaintbrush has run out "
               "of memory, or the printer is not set up correctly.",
               (LPSTR)"Paintbrush", MB_OK);
}

/* ---- the file, which is a .BMP ------------------------------------ */

/*
 * **A PAINT PROGRAM THAT CANNOT SAVE IS A DEMONSTRATION**, which is the
 * argument "A desktop with nothing on it" makes about the whole
 * distribution, one application in. Everything a BMP needs is here:
 * `GetDIBits` and `SetDIBits` since 16.15, `_lcreat` and `_lwrite`
 * since 11.6, and the common dialogs since 16.17 - so the picture goes
 * to a real file on a real FAT volume through `ata.c`.
 *
 * One scanline at a time, because a global block is a SEGMENT and a
 * selector describes at most 64K - 16.5's rule, and a 640 by 480
 * picture at 24 bits is nine hundred kilobytes.
 *
 * **ANY BITMAP, NOT ONLY THE PICTURE**, because Copy To writes a cutout
 * and Paste From reads one, and those are the same two functions with
 * a different bitmap in them.
 */
#pragma pack(1)
struct bmphdr {
    WORD  type;
    DWORD size;
    WORD  r1, r2;
    DWORD offbits;
    DWORD hdrsize;
    DWORD width, height;
    WORD  planes, bits;
    DWORD compress, imgsize;
    DWORD xppm, yppm, used, important;
};
#pragma pack()

static int row_bytes(int w) { return ((w * 3 + 3) / 4) * 4; }

static void dib_header(BITMAPINFO *bi, int w, int h)
{
    bi->bmiHeader.biSize = 40;
    bi->bmiHeader.biWidth = w;
    bi->bmiHeader.biHeight = h;
    bi->bmiHeader.biPlanes = 1;
    bi->bmiHeader.biBitCount = 24;
    bi->bmiHeader.biCompression = 0;
    bi->bmiHeader.biSizeImage = 0;
    bi->bmiHeader.biXPelsPerMeter = 0;
    bi->bmiHeader.biYPelsPerMeter = 0;
    bi->bmiHeader.biClrUsed = 0;
    bi->bmiHeader.biClrImportant = 0;
}

static int save_bitmap(const char *path, HBITMAP bm, int w, int h)
{
    struct bmphdr hd;
    BITMAPINFO bi;
    HANDLE hmem;
    char FAR *row;
    HDC dc;
    int fh, rb = row_bytes(w), y, ok = 1;

    hmem = GlobalAlloc(GMEM_MOVEABLE, (DWORD)rb);
    if (!hmem) return 0;
    row = (char FAR *)GlobalLock(hmem);
    /* **A REFERENCE DEVICE, NOT A DC THE BITMAP IS SELECTED INTO.**
       GetDIBits takes the hdc only to say what kind of device the
       answer should suit, and a bitmap that is currently selected
       somewhere is not one it may be asked about. */
    dc = GetDC(0);
    if (!row || !dc) {
        if (dc) ReleaseDC(0, dc);
        GlobalFree(hmem);
        return 0;
    }

    hd.type = 0x4d42;                       /* 'BM' */
    hd.r1 = hd.r2 = 0;
    hd.offbits = 14 + 40;
    hd.size = hd.offbits + (DWORD)rb * h;
    hd.hdrsize = 40;
    hd.width = w; hd.height = h;
    hd.planes = 1; hd.bits = 24;
    hd.compress = 0; hd.imgsize = (DWORD)rb * h;
    hd.xppm = hd.yppm = 0; hd.used = hd.important = 0;
    dib_header(&bi, w, h);

    fh = _lcreat((LPSTR)path, 0);
    if (fh < 0) ok = 0;
    if (ok && _lwrite(fh, (LPSTR)&hd, 54) != 54) ok = 0;

    /* A BMP's rows run bottom to top, which is 16.18's pair: a DIB's do
       and a device-dependent bitmap's do not. */
    for (y = 0; ok && y < h; y++) {
        if (GetDIBits(dc, bm, y, 1, row, &bi, DIB_RGB_COLORS) != 1)
            ok = 0;
        else if (_lwrite(fh, row, rb) != rb)
            ok = 0;
    }
    if (fh >= 0) _lclose(fh);

    ReleaseDC(0, dc);
    GlobalUnlock(hmem);
    GlobalFree(hmem);
    return ok;
}

static HBITMAP load_bitmap(const char *path, int *pw, int *ph)
{
    struct bmphdr hd;
    BITMAPINFO bi;
    HANDLE hmem;
    char FAR *row;
    HBITMAP bm;
    HDC dc;
    int fh, rb, y, w, h, ok = 1;

    fh = _lopen((LPSTR)path, 0);
    if (fh < 0) return 0;
    if (_lread(fh, (LPSTR)&hd, 54) != 54 || hd.type != 0x4d42 ||
        hd.bits != 24 || hd.compress != 0 ||
        hd.width < 1 || hd.width > 2048 ||
        hd.height < 1 || hd.height > 2048) {
        _lclose(fh);
        return 0;
    }
    w = (int)hd.width; h = (int)hd.height;
    bm = new_bitmap(w, h);
    if (!bm) { _lclose(fh); return 0; }

    rb = row_bytes(w);
    hmem = GlobalAlloc(GMEM_MOVEABLE, (DWORD)rb);
    row = hmem ? (char FAR *)GlobalLock(hmem) : (char FAR *)0;
    dc = GetDC(0);
    if (!row || !dc) {
        if (dc) ReleaseDC(0, dc);
        if (hmem) GlobalFree(hmem);
        DeleteObject(bm);
        _lclose(fh);
        return 0;
    }
    dib_header(&bi, w, h);

    _llseek(fh, (long)hd.offbits, 0);
    for (y = 0; ok && y < h; y++) {
        if (_lread(fh, row, rb) != rb) ok = 0;
        else SetDIBits(dc, bm, y, 1, row, &bi, DIB_RGB_COLORS);
    }

    _lclose(fh);
    ReleaseDC(0, dc);
    GlobalUnlock(hmem);
    GlobalFree(hmem);
    if (!ok) { DeleteObject(bm); return 0; }
    *pw = w; *ph = h;
    return bm;
}

static char g_path[144];

static int ask_file(int saving)
{
    OPENFILENAME ofn;
    static char filt[] = "Bitmap Files (*.BMP)\0*.BMP\0All Files (*.*)\0*.*\0";
    int i;

    /* Zero it and set only what is wanted, which is what notepad.c
       does: naming every field means naming the hook pointer, whose
       type the vendor's header spells differently from the SDK's. */
    for (i = 0; i < (int)sizeof(OPENFILENAME); i++) ((char *)&ofn)[i] = 0;

    g_path[0] = 0;
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = (LPSTR)filt;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = (LPSTR)g_path;
    ofn.nMaxFile = sizeof(g_path);
    ofn.lpstrDefExt = (LPSTR)"BMP";

    /* Open asks for a file that is there */
    if (!saving) ofn.Flags |= OFN_FILEMUSTEXIST;
    return saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
}

static void do_save(int as)
{
    finish();
    if (as || !g_file[0]) {
        if (!ask_file(1)) return;
        lstrcpy((LPSTR)g_file, (LPSTR)g_path);
    }
    if (save_bitmap(g_file, g_image, g_iw, g_ih)) {
        g_dirty = 0;
        set_title();
    } else {
        MessageBox(g_main, (LPSTR)"Cannot save that file.",
                   (LPSTR)"Paintbrush", MB_OK);
    }
}

static int offer_save(void)
{
    int r;

    if (!g_dirty) return 1;
    r = MessageBox(g_main,
                   (LPSTR)"The current picture has changed.\r\n\r\n"
                          "Do you want to save the changes?",
                   (LPSTR)"Paintbrush", MB_YESNOCANCEL);
    if (r == IDCANCEL) return 0;
    if (r == IDYES) do_save(0);
    return 1;
}

/* ---- the frame ---------------------------------------------------- */

static void toolbox_dblclk(int t);

static void hit_panels(HWND w, int x, int y, int right, int dbl)
{
    RECT c;
    int cw, ch, i;

    GetClientRect(w, &c);
    cw = c.right; ch = c.bottom;

    /* the toolbox */
    if (x >= TB_X && x < TB_X + TB_W &&
        y >= TB_Y && y < TB_Y + ROW_Y[TOOL_ROWS]) {
        int col = (x - TB_X) / TOOL_W, row = 0, t;

        while (row < TOOL_ROWS - 1 && y >= TB_Y + ROW_Y[row + 1]) row++;
        t = row * TOOL_COLS + col;
        if (t >= 0 && t < NTOOLS) {
            finish();
            g_tool = t;
            InvalidateRect(w, (LPRECT)0, FALSE);
            if (g_canvas) InvalidateRect(g_canvas, (LPRECT)0, FALSE);
            if (dbl) toolbox_dblclk(t);
        }
        return;
    }

    /* the linesize box */
    if (x >= TB_X && x < TB_X + TB_W &&
        y > LINE_TOP && y < col_bottom(ch) - 1) {
        int h = line_h(ch);

        if (h > 0) {
            i = (y - LINE_TOP - 1) / h;
            if (i >= 0 && i < NWIDTHS) {
                g_width = i + 1;
                InvalidateRect(w, (LPRECT)0, FALSE);
            }
        }
        return;
    }

    /* the palette: left sets the foreground, right the background,
       which is the same pair of buttons the canvas draws with. */
    {
        int px = CANVAS_X, py = ch - PAL_TOP;

        if (y >= py && y < py + PAL_H && x >= px + PAL_SX &&
            x < cw - PAL_R) {
            int col = (x - px - PAL_SX) / PAL_SW;
            int row = (y - py - PAL_SY) / PAL_SH;

            if (row < 0) row = 0;
            if (row >= PAL_ROWS) row = PAL_ROWS - 1;
            i = row * PAL_COLS + col;
            if (col < PAL_COLS && i < NCOLORS) {
                if (right) { g_bg = PALETTE[i]; }
                else       { g_fg = PALETTE[i]; g_fgslot = i; }
                InvalidateRect(w, (LPRECT)0, FALSE);
                /* **DOUBLE-CLICKING A SWATCH EDITS IT**, which is the
                   documented way into Edit Colors besides the menu. */
                if (dbl && !right) PostMessage(w, WM_COMMAND, IDM_EDITCOLORS, 0L);
            }
        }
    }
}

static void layout(HWND w)
{
    RECT c;

    GetClientRect(w, &c);
    if (g_canvas)
        MoveWindow(g_canvas, CANVAS_X, 2,
                   c.right - CANVAS_R - CANVAS_X,
                   c.bottom - PAL_TOP - 4, TRUE);
}

static void frame_paint(HWND w)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    RECT c;

    GetClientRect(w, &c);
    paint_toolbox(dc);
    paint_linesize(dc, c.bottom);
    paint_palette(dc, c.right, c.bottom);
    EndPaint(w, &ps);
}

/* ---- the Pick menu ------------------------------------------------ */

/*
 * **A FLIP NEEDS A SECOND SURFACE.** Reversing rows within one bitmap
 * destroys the row it will need later - row 0 is written from row n-1
 * and row n-1 is then written from a row 0 that has already gone - and
 * the picture comes out mirrored only in its top half. So the cutout is
 * copied first and the copy is what is read from.
 *
 * And it is the CUTOUT that flips: the whole Pick menu is greyed until
 * there is one, which is what the resource ships and why the first pass
 * here, which flipped the whole picture, was answering a menu that
 * could never be opened.
 */
static void flip(int vertical)
{
    HBITMAP tmp, fo, to;
    HDC f, t;
    int i;

    text_end();
    if (!lift()) return;
    tmp = new_bitmap(g_selw, g_selh);
    if (!tmp) return;
    bm_copy(tmp, 0, 0, g_flt, 0, 0, g_selw, g_selh);
    f = img_dc(g_flt, &fo);
    t = img_dc(tmp, &to);
    if (f && t) {
        if (vertical)
            for (i = 0; i < g_selh; i++)
                BitBlt(f, 0, i, g_selw, 1, t, 0, g_selh - 1 - i, SRCCOPY);
        else
            for (i = 0; i < g_selw; i++)
                BitBlt(f, i, 0, 1, g_selh, t, g_selw - 1 - i, 0, SRCCOPY);
    }
    if (t) img_done(t, to);
    if (f) img_done(f, fo);
    DeleteObject(tmp);
    g_dirty = 1;
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

static void invert(void)
{
    HBITMAP fo;
    HDC f;

    text_end();
    if (!lift()) return;
    f = img_dc(g_flt, &fo);
    if (!f) return;
    PatBlt(f, 0, 0, g_selw, g_selh, DSTINVERT);
    img_done(f, fo);
    g_dirty = 1;
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

/*
 * **SHRINK + GROW IS A MODE**: chosen, every drag on the canvas is a
 * new rectangle the cutout is stretched into, until another tool is
 * picked - each one from the ORIGINAL cutout, so that a copy of a copy
 * does not lose a little more every time. **AND CLEAR IS ITS OPTION**,
 * a tick that ships unticked: with it, the cutout moves into the new
 * rectangle and leaves the background behind; without it, the original
 * stays where it was and the stretched copy is a second one. Tilt, the
 * other half of that group, is greyed in the resource with the reason
 * named there.
 */
static int g_sgw, g_sgh;

static void sg_begin(void)
{
    text_end();
    if (!lift()) return;
    if (g_sgsrc) DeleteObject(g_sgsrc);
    g_sgsrc = new_bitmap(g_selw, g_selh);
    if (!g_sgsrc) return;
    bm_copy(g_sgsrc, 0, 0, g_flt, 0, 0, g_selw, g_selh);
    g_sgw = g_selw; g_sgh = g_selh;
    g_sgmode = 1;
}

static void sg_apply(int x0, int y0, int x1, int y1)
{
    int l = x0 < x1 ? x0 : x1, t = y0 < y1 ? y0 : y1;
    int w = x0 < x1 ? x1 - x0 : x0 - x1, h = y0 < y1 ? y1 - y0 : y0 - y1;
    HBITMAP so, fo, nf;
    HDC s, f;

    if (w < 2 || h < 2 || !g_sgsrc) return;
    nf = new_bitmap(w, h);
    if (!nf) return;
    s = img_dc(g_sgsrc, &so);
    f = img_dc(nf, &fo);
    if (s && f) StretchBlt(f, 0, 0, w, h, s, 0, 0, g_sgw, g_sgh, SRCCOPY);
    if (f) img_done(f, fo);
    if (s) img_done(s, so);

    if (g_pickclear) {
        if (g_flt) DeleteObject(g_flt);
        g_flt = 0;
    } else {
        commit();
    }
    g_flt = nf;
    g_selx = l; g_sely = t; g_selw = w; g_selh = h;
    sel_set(1);
    g_dirty = 1;
}

/* ---- the Edit menu ------------------------------------------------ */

/*
 * **THE CLIPBOARD CARRIES A CF_BITMAP**, which is what the real one put
 * there - and which this kernel's clipboard freed as though it were
 * global memory until 17.7, because nothing had ever given it a GDI
 * object. A CF_DIB would have been the easy route and is refused here
 * on a measurement of this kernel rather than of 1993: a DIB is one
 * global block, a block is at most 64K, and a 150 by 150 cutout at 24
 * bits is already more than that.
 */
static HBITMAP sel_copy(void)
{
    HBITMAP b;

    if (!g_sel) return 0;
    b = new_bitmap(g_selw, g_selh);
    if (!b) return 0;
    if (g_flt) bm_copy(b, 0, 0, g_flt, 0, 0, g_selw, g_selh);
    else       bm_copy(b, 0, 0, g_image, g_selx, g_sely, g_selw, g_selh);
    return b;
}

static int clip_put(HBITMAP b)
{
    if (!b) return 0;
    if (!OpenClipboard(g_main)) { DeleteObject(b); return 0; }
    EmptyClipboard();
    if (!SetClipboardData(CF_BITMAP, b)) DeleteObject(b);
    CloseClipboard();
    return 1;
}

/* A bitmap of somebody else's, made into this picture's cutout at the
   top left of what the canvas shows - which is where the real one
   drops a paste, ready to be dragged. */
static void float_place(HBITMAP b, int w, int h)
{
    finish();
    img_checkpoint();
    g_flt = b;
    g_selx = g_ox; g_sely = g_oy; g_selw = w; g_selh = h;
    sel_set(1);
    g_tool = T_PICK;
    g_dirty = 1;
    InvalidateRect(g_main, (LPRECT)0, FALSE);
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

static void edit_cut(void)
{
    text_end();
    if (!clip_put(sel_copy())) return;
    if (!lift()) return;
    DeleteObject(g_flt);
    g_flt = 0;
    sg_off();
    sel_set(0);
    g_dirty = 1;
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

static void edit_paste(void)
{
    HBITMAP src, b = 0;
    BITMAP bm;

    if (!OpenClipboard(g_main)) return;
    src = GetClipboardData(CF_BITMAP);
    if (src && GetObject(src, sizeof(BITMAP), (LPSTR)&bm)) {
        b = new_bitmap(bm.bmWidth, bm.bmHeight);
        if (b) bm_copy(b, 0, 0, src, 0, 0, bm.bmWidth, bm.bmHeight);
    }
    CloseClipboard();
    if (b) float_place(b, bm.bmWidth, bm.bmHeight);
}

static void copy_to(void)
{
    HBITMAP b;

    text_end();
    b = sel_copy();
    if (!b) return;
    if (ask_file(1) && !save_bitmap(g_path, b, g_selw, g_selh))
        MessageBox(g_main, (LPSTR)"Cannot save that file.",
                   (LPSTR)"Paintbrush", MB_OK);
    DeleteObject(b);
}

static void paste_from(void)
{
    HBITMAP b;
    int w, h;

    if (!ask_file(0)) return;
    b = load_bitmap(g_path, &w, &h);
    if (b) float_place(b, w, h);
    else MessageBox(g_main, (LPSTR)"Cannot open that file. Paintbrush "
                    "reads 24-bit uncompressed bitmaps.",
                    (LPSTR)"Paintbrush", MB_OK);
}

/* ---- View Picture and Cursor Position ----------------------------- */

/*
 * **VIEW PICTURE IS THE PICTURE ALONE, ON THE WHOLE SCREEN**, gone at
 * the next click or key. What surrounds a picture smaller than the
 * screen is chosen - the background colour - because no capture of
 * it is on hand.
 */
long FAR PASCAL _export ViewProc(HWND w, UINT m, UINT wp, LONG lp)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        HBITMAP old;
        HDC s = img_dc(g_image, &old);
        HBRUSH b = CreateSolidBrush(g_bg);
        RECT r;

        GetClientRect(w, &r);
        FillRect(dc, &r, b);
        DeleteObject(b);
        if (s) {
            BitBlt(dc, 0, 0, g_iw, g_ih, s, 0, 0, SRCCOPY);
            img_done(s, old);
        }
        EndPaint(w, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_KEYDOWN:
        DestroyWindow(w);
        return 0;
    }
    return DefWindowProc(w, m, wp, lp);
}

static void view_picture(void)
{
    HWND v;

    finish();
    v = CreateWindow((LPSTR)"PbView", (LPSTR)"", WS_POPUP | WS_VISIBLE,
                     0, 0, GetSystemMetrics(SM_CXSCREEN),
                     GetSystemMetrics(SM_CYSCREEN),
                     g_main, 0, g_inst, (LPSTR)0);
    if (v) SetFocus(v);
}

/*
 * **CURSOR POSITION IS A SMALL WINDOW OF ITS OWN**, at the top right
 * of the canvas, saying where the pointer is in picture coordinates.
 * Its size and place are chosen; that it is a separate window and a
 * tick on the View menu is the real one's.
 */
long FAR PASCAL _export PosProc(HWND w, UINT m, UINT wp, LONG lp)
{
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        char b[24];
        RECT r;
        int n;

        GetClientRect(w, &r);
        if (g_curx >= 0)
            n = wsprintf((LPSTR)b, (LPSTR)"%d, %d", g_curx, g_cury);
        else
            n = 0;
        if (n)
            DrawText(dc, (LPSTR)b, n, &r,
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_DESTROY:
        g_posw = 0;
        return 0;
    }
    return DefWindowProc(w, m, wp, lp);
}

static void cursor_pos(void)
{
    RECT r;

    if (g_posw) {
        DestroyWindow(g_posw);
        g_posw = 0;
        return;
    }
    GetWindowRect(g_canvas, &r);
    g_posw = CreateWindow((LPSTR)"PbPos", (LPSTR)"",
                          WS_POPUP | WS_BORDER | WS_CAPTION | WS_VISIBLE,
                          r.right - 22 - 88, r.top + 4, 88, 38,
                          g_main, 0, g_inst, (LPSTR)0);
}

/* ---- the commands ------------------------------------------------- */

/*
 * **DOUBLE-CLICKING THREE OF THE TOOLS DOES SOMETHING**, which the 3.1
 * documentation describes and no menu says: the eraser clears the
 * picture, the colour eraser turns every pixel of the foreground colour
 * in view into the background, and the brush opens Brush Shapes.
 */
static void toolbox_dblclk(int t)
{
    HBITMAP old;
    HDC dc;
    int cw, ch, x, y;

    switch (t) {
    case T_ERASE:
        img_checkpoint();
        img_clear(g_image);
        g_dirty = 1;
        InvalidateRect(g_canvas, (LPRECT)0, FALSE);
        break;

    case T_COLERASE:
        canvas_size(g_canvas, &cw, &ch);
        img_checkpoint();
        dc = img_dc(g_image, &old);
        if (!dc) break;
        for (y = g_oy; y < g_oy + ch && y < g_ih; y++)
            for (x = g_ox; x < g_ox + cw && x < g_iw; x++)
                if (GetPixel(dc, x, y) == g_fg) SetPixel(dc, x, y, g_bg);
        img_done(dc, old);
        g_dirty = 1;
        InvalidateRect(g_canvas, (LPRECT)0, FALSE);
        break;

    case T_BRUSH:
        PostMessage(g_main, WM_COMMAND, IDM_BRUSHSHAPES, 0L);
        break;
    }
}

static void set_zoom(int z)
{
    finish();
    g_zoom = z;
    canvas_bars(g_canvas);
    InvalidateRect(g_canvas, (LPRECT)0, FALSE);
}

static int screen_w(void) { return GetSystemMetrics(SM_CXSCREEN); }
static int screen_h(void) { return GetSystemMetrics(SM_CYSCREEN); }

static void command(HWND w, int id)
{
    switch (id) {
    case IDM_NEW:
        if (!offer_save()) return;
        finish();
        g_file[0] = 0;
        img_new(g_iw, g_ih);
        g_dirty = 0;
        set_title();
        canvas_bars(g_canvas);
        InvalidateRect(g_canvas, (LPRECT)0, FALSE);
        return;

    case IDM_OPEN: {
        HBITMAP b;
        int bw, bh;

        if (!offer_save()) return;
        if (!ask_file(0)) return;
        finish();
        b = load_bitmap(g_path, &bw, &bh);
        if (b && img_new(bw, bh)) {
            bm_copy(g_image, 0, 0, b, 0, 0, bw, bh);
            lstrcpy((LPSTR)g_file, (LPSTR)g_path);
            g_dirty = 0;
            set_title();
            canvas_bars(g_canvas);
            InvalidateRect(g_canvas, (LPRECT)0, FALSE);
        } else {
            MessageBox(w, (LPSTR)"Cannot open that file. Paintbrush "
                       "reads 24-bit uncompressed bitmaps.",
                       (LPSTR)"Paintbrush", MB_OK);
        }
        if (b) DeleteObject(b);
        return;
    }

    case IDM_SAVE:   do_save(0); return;
    case IDM_SAVEAS: do_save(1); return;

    case IDM_PRINT:
        if (run_dialog(DLG_PRINT, (FARPROC)PrintProc)) print_picture();
        return;
    case IDM_PAGESETUP:  run_dialog(DLG_PAGESETUP, (FARPROC)PageProc); return;
    case IDM_PRINTSETUP: prt_setup(g_main); return;

    case IDM_EXIT:
        if (offer_save()) DestroyWindow(w);
        return;

    /* Undo puts back the checkpoint, and a cutout still floating is
       part of what is being undone rather than something to stamp. */
    case IDM_UNDO:
        text_end();
        if (g_flt) { DeleteObject(g_flt); g_flt = 0; }
        sg_off();
        sel_set(0);
        g_npoly = 0;
        g_cstage = 0;
        img_swap();
        return;

    case IDM_CUT:       edit_cut(); return;
    case IDM_COPY:      text_end(); clip_put(sel_copy()); return;
    case IDM_PASTE:     edit_paste(); return;
    case IDM_COPYTO:    copy_to(); return;
    case IDM_PASTEFROM: paste_from(); return;

    case IDM_ZOOMIN:  set_zoom(g_zoom < 0 ? 0 : 1); return;
    case IDM_ZOOMOUT: set_zoom(g_zoom > 0 ? 0 : -1); return;
    case IDM_VIEWPIC: view_picture(); return;
    case IDM_CURSORPOS: cursor_pos(); return;

    case IDM_REGULAR:
    case IDM_BOLD:
        g_bold = (id == IDM_BOLD) ? !g_bold : 0;
        if (g_texting) text_render();
        return;

    case IDM_FLIPH:      flip(0); return;
    case IDM_FLIPV:      flip(1); return;
    case IDM_INVERSE:    invert(); return;
    case IDM_SHRINKGROW: sg_begin(); return;
    case IDM_CLEAR:      g_pickclear = !g_pickclear; return;

    case IDM_ATTRIBUTES:
        if (run_dialog(DLG_ATTRIBUTES, (FARPROC)AttrProc)) {
            if (g_dlgw > 0 && g_dlgh > 0 &&
                g_dlgw <= 2048 && g_dlgh <= 2048 &&
                (g_dlgw != g_iw || g_dlgh != g_ih)) {
                finish();
                img_new(g_dlgw, g_dlgh);
                g_dirty = 1;
                canvas_bars(g_canvas);
                InvalidateRect(g_canvas, (LPRECT)0, FALSE);
            }
        }
        return;

    case IDM_BRUSHSHAPES:
        run_dialog(DLG_BRUSHES, (FARPROC)BrushProc);
        InvalidateRect(w, (LPRECT)0, FALSE);
        return;

    case IDM_EDITCOLORS:
        if (run_dialog(DLG_COLORS, (FARPROC)ColorProc))
            InvalidateRect(w, (LPRECT)0, FALSE);
        return;

    case IDM_ABOUT:
        run_dialog(DLG_ABOUT, (FARPROC)AboutProc);
        return;

    case IDM_TOOLBOX:
    case IDM_PALETTE:
        /* Both ship CHECKED, so both are shown; there is one layout
           here and hiding half of it is a second one. Ticked and
           greyed is the exact statement, which is 16.45's third claim
           and what Minesweeper's Color item says too. */
        return;

    case IDM_CONTENTS:
    case IDM_SEARCH:
    case IDM_HOWTOUSE:
        WinHelp(w, (LPSTR)"PBRUSH.HLP", HELP_INDEX, 0L);
        return;
    }
}

/*
 * WM_INITMENU is "not just now", where the resource is "not at all" -
 * 16.45's split, and the real PBRUSH uses both: its five Edit items and
 * its whole Pick popup ship greyed because at startup there is no
 * cutout and nothing on the clipboard, and it takes it from there.
 * **THE FIRST PASS HERE NEVER TOOK IT FROM THERE**, so Cut, Copy, Paste,
 * Copy To and the whole Pick menu could not be chosen at all - a
 * startup state baked in for ever, which the resource does not say.
 */
static void enable(HMENU m, int id, int on)
{
    EnableMenuItem(m, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
}

static void check(HMENU m, int id, int on)
{
    CheckMenuItem(m, id, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
}

static void init_menu(HWND w, HMENU m)
{
    (void)w;
    enable(m, IDM_UNDO, g_canundo);
    enable(m, IDM_CUT, g_sel);
    enable(m, IDM_COPY, g_sel);
    enable(m, IDM_COPYTO, g_sel);
    enable(m, IDM_PASTE, IsClipboardFormatAvailable(CF_BITMAP));
    enable(m, IDM_ZOOMIN, g_zoom <= 0);
    enable(m, IDM_ZOOMOUT, g_zoom >= 0);
    EnableMenuItem(m, PICK_POS,
                   MF_BYPOSITION | (g_sel ? MF_ENABLED : MF_GRAYED));
    check(m, IDM_REGULAR, !g_bold);
    check(m, IDM_BOLD, g_bold);
    check(m, IDM_CURSORPOS, g_posw != 0);
    check(m, IDM_CLEAR, g_pickclear);
    check(m, IDM_TOOLBOX, 1);
    check(m, IDM_PALETTE, 1);
}

long FAR PASCAL _export PbProc(HWND w, UINT m, UINT wp, LONG lp)
{
    switch (m) {
    case WM_CREATE:
        g_canvas = CreateWindow((LPSTR)"PbCanvas", (LPSTR)"",
                                WS_CHILD | WS_VISIBLE | WS_BORDER |
                                WS_HSCROLL | WS_VSCROLL,
                                CANVAS_X, 2, 100, 100,
                                w, (HMENU)1, g_inst, (LPSTR)0);
        return 0;

    case WM_SIZE:
        layout(w);
        canvas_bars(g_canvas);
        return 0;

    case WM_PAINT:
        frame_paint(w);
        return 0;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        hit_panels(w, LOWORD(lp), HIWORD(lp), 0, m == WM_LBUTTONDBLCLK);
        return 0;

    case WM_RBUTTONDOWN:
        hit_panels(w, LOWORD(lp), HIWORD(lp), 1, 0);
        return 0;

    case WM_INITMENU:
        init_menu(w, (HMENU)wp);
        return 0;

    case WM_COMMAND:
        command(w, wp);
        return 0;

    case WM_CLOSE:
        if (offer_save()) DestroyWindow(w);
        return 0;

    case WM_DESTROY:
        text_end();
        if (g_posw) DestroyWindow(g_posw);
        if (g_flt)   DeleteObject(g_flt);
        if (g_sgsrc) DeleteObject(g_sgsrc);
        if (g_image) DeleteObject(g_image);
        if (g_undo)  DeleteObject(g_undo);
        g_image = g_undo = g_flt = g_sgsrc = 0;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(w, m, wp, lp);
}

static int register_classes(HANDLE inst)
{
    WNDCLASS wc;

    /* **THE CLIENT IS WHITE**, measured: the capture's client shows
       white wherever the toolbox, the canvas and the palette are not.
       It was grey here, which is the substitution "Looking like 1993,
       not 1995" has recorded four times - grey for white. */
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = PbProc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = inst;
    wc.hIcon         = LoadIcon(inst, (LPSTR)"PBICON");
    wc.hCursor       = LoadCursor(0, IDC_ARROW);
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = (LPSTR)"MAIN";
    wc.lpszClassName = (LPSTR)"pbParent";
    if (!RegisterClass(&wc)) return 0;

    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = CanvasProc;
    wc.hIcon         = 0;
    wc.hCursor       = LoadCursor(0, IDC_CROSS);
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = (LPSTR)0;
    wc.lpszClassName = (LPSTR)"PbCanvas";
    if (!RegisterClass(&wc)) return 0;

    wc.style         = 0;
    wc.lpfnWndProc   = ViewProc;
    wc.hCursor       = LoadCursor(0, IDC_ARROW);
    wc.lpszClassName = (LPSTR)"PbView";
    if (!RegisterClass(&wc)) return 0;

    wc.lpfnWndProc   = PosProc;
    wc.lpszClassName = (LPSTR)"PbPos";
    return RegisterClass(&wc);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmd, int show)
{
    MSG msg;
    HANDLE accel;

    (void)cmd;
    g_inst = inst;
    if (!prev && !register_classes(inst)) return 0;

    /*
     * **400 BY 280, WHICH IS THE CAPTURE'S WINDOW**, and the client the
     * parts are laid out in is then the capture's 392 by 234 - so every
     * measured offset above lands where it was measured rather than
     * twenty pixels short of the bottom, which is what 300 gave.
     */
    g_main = CreateWindow((LPSTR)"pbParent", (LPSTR)"Paintbrush",
                          WS_OVERLAPPEDWINDOW,
                          40, 40, 400, 280, 0, 0, inst, (LPSTR)0);
    if (!g_main) return 0;

    /*
     * **THE PICTURE IS THE SCREEN'S SIZE**, which is what the capture's
     * scroll bars say - both have room to move, so the real one's
     * picture is larger than its canvas - and what Image Attributes'
     * Default button gives. It was 320 by 200 here, a number nothing
     * measured.
     */
    if (!img_new(screen_w(), screen_h()) && !img_new(320, 200)) return 0;
    set_title();

    ShowWindow(g_main, show);
    UpdateWindow(g_main);
    canvas_bars(g_canvas);
    pick_menu();

    accel = LoadAccelerators(inst, (LPSTR)"MAIN");
    while (GetMessage(&msg, 0, 0, 0)) {
        if (!accel || !TranslateAccelerator(g_main, accel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    return msg.wParam;
}
