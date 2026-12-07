/*
 * termemu.c - Terminal's screen, its buffer and its three emulations.
 * Milestone 17.9.
 *
 * ---------------------------------------------------------------------
 * WHAT WAS MEASURED OUT OF THE REAL ONE
 * ---------------------------------------------------------------------
 * - THE CELL is the font's tmHeight by its tmMaxCharWidth, and every row
 *   is drawn with ExtTextOut and an advance table of 256 copies of that
 *   width (seg 17, 0x2dc to 0x30c): which is how a proportional system
 *   font gives a grid. The scroll ranges in its trace confirm it - 53 of
 *   80 columns in 376 pixels and 13 of 25 rows in 180.
 * - THE SCREEN is 25 rows, and the vertical range is what the buffer
 *   holds beyond what the window shows: 0 to 12 for 13 rows visible.
 * - THE BUFFER is capped by the width: 250 lines asked for at 132
 *   columns came back 244 in its own file, which is 32767 / (cols + 2).
 *   One data point, and the rule is the one that fits it.
 * - THE CLASS is "DC_Term", double clicks, the I-beam.
 *
 * What the emulations DO is DEC's published behaviour for the VT100 and
 * the VT52 - this file implements a terminal, not Microsoft's code - and
 * the replies it sends are the real one's own strings: "[?1;2c" to
 * Device Attributes and "[%d;%dR" to a cursor position request.
 *
 * ---------------------------------------------------------------------
 * WHAT IS CHOSEN
 * ---------------------------------------------------------------------
 * Bold is the bold face and reverse the two colours exchanged. F1 to F4
 * are PF1 to PF4 when the function keys belong to the remote.
 *
 * ---------------------------------------------------------------------
 * AND WHAT A VT100 TEST SCREEN SHOWED, BOTH TERMINALS VIEWING ONE FILE
 * ---------------------------------------------------------------------
 * Photographed side by side (17.9): the DEC line-drawing set is DRAWN,
 * one-pixel lines through the middle of the cell rather than ASCII; an
 * underline is a line along the cell's bottom row, the real one making
 * one font and drawing it itself; blink shows plain; and both scroll
 * bars stay, thumbs and all, on a window larger than the screen. What
 * the photograph cannot settle is the real one's bold, which is drawn
 * through THIS kernel's system font and so says nothing about 1993.
 */
#include <windows.h>
#include <string.h>
#include <stdio.h>
#include "term.h"

#define MAXCOLS         132
#define MAXPARAM        16

#define A_BOLD          0x01
#define A_UNDER         0x02
#define A_BLINK         0x04
#define A_REVERSE       0x08
#define A_LINE          0x10        /* a DEC line-drawing cell, drawn as lines */

#define EM_TTY          11
#define EM_VT52         13
#define EM_VT100        14

HWND    g_term;
int     g_cols = 80;
int     g_cellw = 8, g_cellh = 13;

static HGLOBAL  g_hchr, g_hatt;
static char FAR *g_chr;             /* nlines x g_cols */
static BYTE FAR *g_att;
static int      g_nlines;           /* the ring's size */
static int      g_head;             /* physical index of logical line 0 */
static int      g_used;             /* logical lines in use, >= ROWS */
static int      g_top;              /* first logical line shown */
static int      g_left;             /* first column shown */

static HFONT    g_font, g_fbold;
static int      g_dx[MAXCOLS];

/* the emulator's state */
static int      g_row, g_col;       /* on the screen, 0-based */
static BOOL     g_pending;          /* at the right edge, wrap due */
static BYTE     g_attr;
static int      g_mtop, g_mbot;     /* the scrolling region */
static BOOL     g_origin, g_appcur, g_appkey, g_graphics;
static BOOL     g_wrapmode = TRUE;
static int      g_srow, g_scol;     /* saved */
static BYTE     g_sattr;
static BOOL     g_tabs[MAXCOLS];
static int      g_state;
static int      g_param[MAXPARAM];
static int      g_nparam;
static BOOL     g_private;

#define S_NORMAL        0
#define S_ESC           1
#define S_CSI           2
#define S_Y1            3
#define S_Y2            4
#define S_CHARSET       5
#define S_HASH          6

/* the selection, in logical lines and columns, start <= end */
static BOOL     g_sel;
static int      g_sl0, g_sc0, g_sl1, g_sc1;
static BOOL     g_dragging;
static int      g_al, g_ac;         /* where the drag was anchored */

/* the cursor drawn by inverting, which is how the real one drew it */
static BOOL     g_cur_on;           /* drawn just now */
static BOOL     g_cur_phase = TRUE;

/* ---- the ring of lines ------------------------------------------------ */

static int phys(int logical)
{
    return (g_head + logical) % g_nlines;
}

static char FAR *line_chr(int logical)
{
    return g_chr + (long)phys(logical) * g_cols;
}

static BYTE FAR *line_att(int logical)
{
    return g_att + (long)phys(logical) * g_cols;
}

static int screen_line(int row)     /* a screen row's logical line */
{
    return g_used - ROWS + row;
}

static void blank(int logical, int from, int to)
{
    char FAR *c = line_chr(logical);
    BYTE FAR *a = line_att(logical);
    int i;

    for (i = from; i < to && i < g_cols; i++) { c[i] = ' '; a[i] = 0; }
}

/* Whether the buffer is the shape the settings now ask for. A new
   column count or a new number of lines is a new buffer; anything else
   keeps what is on the screen. */
BOOL emu_fits(void)
{
    int cols = TB(T_COLS) == 32 ? 132 : 80;
    WORD want = TW(T_BUFLINES);

    if (!g_chr || cols != g_cols) return FALSE;
    if (want < ROWS) want = ROWS;
    if (want > (WORD)(32767 / (cols + 2))) want = (WORD)(32767 / (cols + 2));
    return want == (WORD)g_nlines;
}

BOOL emu_init(void)
{
    WORD want = TW(T_BUFLINES);
    long cells;

    emu_free();
    g_cols = TB(T_COLS) == 32 ? 132 : 80;
    if (want < ROWS) want = ROWS;
    if (want > (WORD)(32767 / (g_cols + 2)))
        want = (WORD)(32767 / (g_cols + 2));
    g_nlines = want;

    cells = (long)g_nlines * g_cols;
    g_hchr = GlobalAlloc(GMEM_MOVEABLE, cells);
    g_hatt = GlobalAlloc(GMEM_MOVEABLE, cells);
    if (!g_hchr || !g_hatt) { emu_free(); return FALSE; }
    g_chr = (char FAR *)GlobalLock(g_hchr);
    g_att = (BYTE FAR *)GlobalLock(g_hatt);
    _fmemset(g_chr, ' ', (size_t)cells);
    _fmemset(g_att, 0, (size_t)cells);
    g_head = 0;
    g_used = ROWS;
    g_top = 0;
    g_left = 0;
    g_sel = FALSE;
    emu_reset();
    return TRUE;
}

void emu_free(void)
{
    if (g_hchr) { GlobalUnlock(g_hchr); GlobalFree(g_hchr); }
    if (g_hatt) { GlobalUnlock(g_hatt); GlobalFree(g_hatt); }
    g_hchr = g_hatt = 0;
    g_chr = NULL;
    g_att = NULL;
}

void emu_reset(void)
{
    int i;

    g_row = g_col = 0;
    g_pending = FALSE;
    g_attr = 0;
    g_mtop = 0;
    g_mbot = ROWS - 1;
    g_origin = g_appcur = g_appkey = g_graphics = FALSE;
    g_wrapmode = TRUE;
    g_srow = g_scol = 0;
    g_sattr = 0;
    g_state = S_NORMAL;
    for (i = 0; i < MAXCOLS; i++) g_tabs[i] = (i % 8) == 0 && i;
}

void emu_clear_buffer(void)
{
    if (!g_chr) return;
    _fmemset(g_chr, ' ', (size_t)((long)g_nlines * g_cols));
    _fmemset(g_att, 0, (size_t)((long)g_nlines * g_cols));
    g_head = 0;
    g_used = ROWS;
    g_top = 0;
    g_row = g_col = 0;
    g_pending = FALSE;
    g_sel = FALSE;
    emu_layout();
    InvalidateRect(g_term, NULL, TRUE);
}

/* ---- the font and the cell -------------------------------------------- */

void emu_font(void)
{
    LOGFONT lf;
    TEXTMETRIC tm;
    HDC dc;
    HFONT old;
    int i;

    if (g_font) DeleteObject(g_font);
    if (g_fbold) DeleteObject(g_fbold);

    _fmemset(&lf, 0, sizeof lf);
    dc = GetDC(g_term);
    lf.lfHeight = -MulDiv(TW(T_FONTSIZE) ? TW(T_FONTSIZE) : 8,
                          GetDeviceCaps(dc, LOGPIXELSY), 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    lstrcpy(lf.lfFaceName, TS(T_FONT));
    g_font = CreateFontIndirect(&lf);
    lf.lfWeight = FW_BOLD;
    g_fbold = CreateFontIndirect(&lf);

    old = SelectObject(dc, g_font);
    GetTextMetrics(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(g_term, dc);

    g_cellh = tm.tmHeight;
    g_cellw = tm.tmMaxCharWidth;
    if (g_cellw < 1) g_cellw = 1;
    for (i = 0; i < MAXCOLS; i++) g_dx[i] = g_cellw;
}

/* ---- scrolling the view ----------------------------------------------- */

static int vis_rows(void)
{
    RECT r;

    GetClientRect(g_term, &r);
    return r.bottom / g_cellh;
}

static int vis_cols(void)
{
    RECT r;

    GetClientRect(g_term, &r);
    return r.right / g_cellw;
}

void emu_layout(void)
{
    int vmax = g_used - vis_rows(), hmax = g_cols - vis_cols();

    /* Never an empty range: the real one keeps both bars and their
       thumbs on a window larger than its screen, photographed maximised
       (17.9) - and an empty range removes a window's bar (17.9, PIF
       Editor). scroll_to still stops at what the screen can show. */
    if (vmax < 1) vmax = 1;
    if (hmax < 1) hmax = 1;
    if (g_top > vmax) g_top = vmax;
    if (g_left > hmax) g_left = hmax;
    SetScrollRange(g_term, SB_VERT, 0, vmax, FALSE);
    SetScrollPos(g_term, SB_VERT, g_top, TRUE);
    SetScrollRange(g_term, SB_HORZ, 0, hmax, FALSE);
    SetScrollPos(g_term, SB_HORZ, g_left, TRUE);
}

/* Output arrives: the view moves only as far as keeps the cursor's line
   in it. The real one starts with the TOP of the screen shown and its
   thumb at the top, and stays there while text arrives on the first
   rows - measured off 16.26's photograph of it running here - so the
   rule is the cursor rather than the bottom of the screen. */
static void follow(void)
{
    int line = screen_line(g_row), vis = vis_rows(), want = g_top;

    if (vis < 1) vis = 1;
    if (line < want) want = line;
    if (line >= want + vis) want = line - vis + 1;
    if (want > g_used - vis) want = g_used - vis;
    if (want < 0) want = 0;
    if (g_top != want) {
        g_top = want;
        SetScrollPos(g_term, SB_VERT, g_top, TRUE);
        InvalidateRect(g_term, NULL, FALSE);
    }
}

/* ---- drawing ----------------------------------------------------------- */

static void cell_rect(int logical, int col, RECT *r)
{
    r->left = (col - g_left) * g_cellw;
    r->top = (logical - g_top) * g_cellh;
    r->right = r->left + g_cellw;
    r->bottom = r->top + g_cellh;
}

static void draw_cursor(HDC dc)
{
    RECT r;
    int line = screen_line(g_row), col = g_col < g_cols ? g_col : g_cols - 1;

    cell_rect(line, col, &r);
    if (TB(T_CURSOR) == 42) r.top = r.bottom - 2;
    InvertRect(dc, &r);
}

static void cursor_hide(void)
{
    HDC dc;

    if (!g_cur_on) return;
    dc = GetDC(g_term);
    draw_cursor(dc);
    ReleaseDC(g_term, dc);
    g_cur_on = FALSE;
}

static void cursor_show(void)
{
    HDC dc;

    if (g_cur_on || !g_cur_phase || GetFocus() != g_term) return;
    dc = GetDC(g_term);
    draw_cursor(dc);
    ReleaseDC(g_term, dc);
    g_cur_on = TRUE;
}

/* The timer's half second: a blinking cursor changes phase. */
void emu_blink(void)
{
    if (!TB(T_BLINK)) {
        g_cur_phase = TRUE;
        cursor_show();
        return;
    }
    if (g_cur_on) { cursor_hide(); g_cur_phase = FALSE; }
    else { g_cur_phase = TRUE; cursor_show(); }
}

static BOOL in_sel(int line, int col)
{
    if (!g_sel) return FALSE;
    if (line < g_sl0 || line > g_sl1) return FALSE;
    if (line == g_sl0 && col < g_sc0) return FALSE;
    if (line == g_sl1 && col >= g_sc1) return FALSE;
    return TRUE;
}

static void draw_line_cell(HDC dc, char ch, int x, int y, COLORREF ink)
{
    int cx = x + g_cellw / 2, cy = y + g_cellh / 2;
    int x1 = x + g_cellw, y1 = y + g_cellh;
    BOOL l = FALSE, rt = FALSE, up = FALSE, dn = FALSE;
    HPEN pen = CreatePen(PS_SOLID, 1, ink), old = SelectObject(dc, pen);
    int hy = cy;

    switch (ch) {
    case 'j': l = up = TRUE; break;
    case 'k': l = dn = TRUE; break;
    case 'l': rt = dn = TRUE; break;
    case 'm': rt = up = TRUE; break;
    case 'n': l = rt = up = dn = TRUE; break;
    case 't': rt = up = dn = TRUE; break;
    case 'u': l = up = dn = TRUE; break;
    case 'v': l = rt = up = TRUE; break;
    case 'w': l = rt = dn = TRUE; break;
    case 'x': up = dn = TRUE; break;
    default:                /* o to s: the five scan lines */
        l = rt = TRUE;
        hy = y + (ch - 'o') * (g_cellh - 1) / 4;
        break;
    }
    if (l)  { MoveTo(dc, x, hy);  LineTo(dc, cx + 1, hy); }
    if (rt) { MoveTo(dc, cx, hy); LineTo(dc, x1, hy); }
    if (up) { MoveTo(dc, cx, y);  LineTo(dc, cx, cy + 1); }
    if (dn) { MoveTo(dc, cx, cy); LineTo(dc, cx, y1); }
    SelectObject(dc, old);
    DeleteObject(pen);
}

static void paint_row(HDC dc, int line, int y, COLORREF fg, COLORREF bg)
{
    char FAR *c = line_chr(line);
    BYTE FAR *a = line_att(line);
    int i = g_left, j;
    RECT r;

    while (i < g_cols) {
        BYTE at = a[i];
        BOOL sel = in_sel(line, i);

        for (j = i + 1; j < g_cols && a[j] == at && in_sel(line, j) == sel;
             j++) ;
        SelectObject(dc, (at & A_BOLD) ? g_fbold : g_font);
        if (((at & A_REVERSE) != 0) ^ sel) {
            SetTextColor(dc, bg);
            SetBkColor(dc, fg);
        } else {
            SetTextColor(dc, fg);
            SetBkColor(dc, bg);
        }
        r.left = (i - g_left) * g_cellw;
        r.right = (j - g_left) * g_cellw;
        r.top = y;
        r.bottom = y + g_cellh;
        if (at & A_LINE) {
            static const char blanks[MAXCOLS + 1] =
                "                                                                "
                "                                                                "
                "    ";
            int k;

            ExtTextOut(dc, r.left, y, ETO_OPAQUE | ETO_CLIPPED, &r, blanks,
                       j - i, g_dx);
            for (k = i; k < j; k++)
                draw_line_cell(dc, c[k], (k - g_left) * g_cellw, y,
                               GetTextColor(dc));
        } else {
            ExtTextOut(dc, r.left, y, ETO_OPAQUE | ETO_CLIPPED, &r, c + i,
                       j - i, g_dx);
        }
        if (at & A_UNDER) {
            /* A line along the cell's bottom row, which is where the
               real one's is - it makes one font and draws the line
               itself, photographed (17.9). */
            HPEN pen = CreatePen(PS_SOLID, 1, GetTextColor(dc));
            HPEN was = SelectObject(dc, pen);

            MoveTo(dc, r.left, y + g_cellh - 1);
            LineTo(dc, r.right, y + g_cellh - 1);
            SelectObject(dc, was);
            DeleteObject(pen);
        }
        i = j;
    }
}

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc;
    COLORREF fg = GetSysColor(COLOR_WINDOWTEXT);
    COLORREF bg = GetSysColor(COLOR_WINDOW);
    HFONT old;
    RECT r, rest;
    int line, y;

    /* An inverted cursor outside the update region would stay inverted,
       and be inverted again by cursor_show - so it goes first. */
    cursor_hide();
    dc = BeginPaint(hwnd, &ps);
    old = SelectObject(dc, g_font);
    GetClientRect(hwnd, &r);
    for (line = g_top, y = 0; line < g_used && y < r.bottom;
         line++, y += g_cellh)
        paint_row(dc, line, y, fg, bg);
    rest = r;
    rest.top = y;
    if (rest.top < rest.bottom) {
        HBRUSH b = CreateSolidBrush(bg);

        FillRect(dc, &rest, b);
        DeleteObject(b);
    }
    rest = r;
    rest.left = (g_cols - g_left) * g_cellw;
    rest.bottom = y;
    if (rest.left < rest.right) {
        HBRUSH b = CreateSolidBrush(bg);

        FillRect(dc, &rest, b);
        DeleteObject(b);
    }
    SelectObject(dc, old);
    EndPaint(hwnd, &ps);
    cursor_show();
}

static void touch_line(int line)
{
    RECT r;

    if (line < g_top) return;
    GetClientRect(g_term, &r);
    r.top = (line - g_top) * g_cellh;
    r.bottom = r.top + g_cellh;
    InvalidateRect(g_term, &r, FALSE);
}

/* ---- the screen operations the emulations share ------------------------ */

/* Lines top..bot of the screen up by one, the new bottom blank. A
   full-screen scroll pushes the top line into the buffer. */
static void scroll_up(int top, int bot)
{
    int r;

    if (top == 0 && bot == ROWS - 1) {
        if (g_used < g_nlines) {
            g_used++;
        } else {
            g_head = (g_head + 1) % g_nlines;
            if (g_sel) {
                g_sl0--; g_sl1--;
                if (g_sl0 < 0) g_sel = FALSE;
            }
        }
        blank(screen_line(ROWS - 1), 0, g_cols);
        emu_layout();
        follow();
        InvalidateRect(g_term, NULL, FALSE);
        return;
    }
    for (r = top; r < bot; r++) {
        _fmemcpy(line_chr(screen_line(r)), line_chr(screen_line(r + 1)),
                 g_cols);
        _fmemcpy(line_att(screen_line(r)), line_att(screen_line(r + 1)),
                 g_cols);
    }
    blank(screen_line(bot), 0, g_cols);
    InvalidateRect(g_term, NULL, FALSE);
}

static void scroll_down(int top, int bot)
{
    int r;

    for (r = bot; r > top; r--) {
        _fmemcpy(line_chr(screen_line(r)), line_chr(screen_line(r - 1)),
                 g_cols);
        _fmemcpy(line_att(screen_line(r)), line_att(screen_line(r - 1)),
                 g_cols);
    }
    blank(screen_line(top), 0, g_cols);
    InvalidateRect(g_term, NULL, FALSE);
}

static void index_down(void)
{
    if (g_row == g_mbot) scroll_up(g_mtop, g_mbot);
    else if (g_row < ROWS - 1) g_row++;
}

static void index_up(void)
{
    if (g_row == g_mtop) scroll_down(g_mtop, g_mbot);
    else if (g_row > 0) g_row--;
}

static void put_att(char ch, BYTE att)
{
    int line;

    if (g_pending) {
        g_pending = FALSE;
        if (g_wrapmode && TB(T_WRAP)) {
            g_col = 0;
            index_down();
        } else {
            g_col = g_cols - 1;
        }
    }
    line = screen_line(g_row);
    line_chr(line)[g_col] = ch;
    line_att(line)[g_col] = att;
    touch_line(line);
    if (g_col < g_cols - 1) g_col++;
    else g_pending = TRUE;
}

static void put(char ch)
{
    put_att(ch, g_attr);
}

/* The DEC line-drawing characters, j to x: corners, tees, the cross, the
   five scan lines and the vertical. The real one DRAWS them - one-pixel
   lines through the middle of the cell, photographed (17.9) - so the
   cell keeps the character and says so in its attribute. */
static BOOL is_line(BYTE c)
{
    return c >= 0x6A && c <= 0x78;
}

static char line_ascii(char c)
{
    if (c == 'x') return '|';
    if (c >= 'o' && c <= 's') return '-';
    return '+';
}

static void erase_line(int mode)
{
    int line = screen_line(g_row);

    if (mode == 0) blank(line, g_col, g_cols);
    else if (mode == 1) blank(line, 0, g_col + 1);
    else blank(line, 0, g_cols);
    touch_line(line);
}

static void erase_screen(int mode)
{
    int r;

    erase_line(mode);
    if (mode == 0)
        for (r = g_row + 1; r < ROWS; r++) blank(screen_line(r), 0, g_cols);
    else if (mode == 1)
        for (r = 0; r < g_row; r++) blank(screen_line(r), 0, g_cols);
    else
        for (r = 0; r < ROWS; r++) blank(screen_line(r), 0, g_cols);
    InvalidateRect(g_term, NULL, FALSE);
}

static void goto_rc(int row, int col)
{
    int base = g_origin ? g_mtop : 0, lim = g_origin ? g_mbot : ROWS - 1;

    row += base;
    if (row < base) row = base;
    if (row > lim) row = lim;
    if (col < 0) col = 0;
    if (col > g_cols - 1) col = g_cols - 1;
    g_row = row;
    g_col = col;
    g_pending = FALSE;
}

/* ---- national characters and the IBM set ------------------------------- */

static char national(char c)
{
    static const char plain[] = "#@[\\]^_`{|}~";
    static char map[16];
    static int loaded = -1;
    const char *p;

    if (TB(T_TRANSL) <= 1) return c;
    if (loaded != TB(T_TRANSL)) {
        map[0] = 0;
        LoadString(g_inst, 20512 + TB(T_TRANSL) - 1, map, sizeof map);
        loaded = TB(T_TRANSL);
    }
    for (p = plain; *p; p++)
        if (*p == c && map[p - plain]) return map[p - plain];
    return c;
}

static char shown(BYTE c)
{
    char s[2], d[2];

    if (g_graphics && c >= 0x5F && c <= 0x7E) {
        /* DEC Special Graphics, as the nearest ASCII */
        switch (c) {
        case 0x5F: return ' ';
        case 0x60: return '*';              /* diamond */
        case 0x61: return '#';              /* checkerboard */
        case 0x66: return 'o';              /* degree */
        case 0x67: return '+';              /* plus or minus */
        case 0x79: return '<';
        case 0x7A: return '>';
        case 0x7E: return '.';
        }
        return (char)c;
    }
    if (c >= 0x80 && TB(T_IBM)) {
        s[0] = (char)c; s[1] = 0;
        OemToAnsi(s, d);
        return d[0];
    }
    if (c < 0x80) return national((char)c);
    return (char)c;
}

/* ---- the three emulations ----------------------------------------------- */

static void reply(const char *s)
{
    com_send(s, lstrlen((LPSTR)s));
}

static int param(int i, int dflt)
{
    return (i < g_nparam && g_param[i]) ? g_param[i] : dflt;
}

static void csi(char final)
{
    int i, n;
    char buf[24];

    switch (final) {
    case 'A': n = param(0, 1); g_row -= n;
              if (g_row < g_mtop) g_row = g_mtop; g_pending = FALSE; break;
    case 'B': n = param(0, 1); g_row += n;
              if (g_row > g_mbot) g_row = g_mbot; g_pending = FALSE; break;
    case 'C': n = param(0, 1); g_col += n;
              if (g_col > g_cols - 1) g_col = g_cols - 1; g_pending = FALSE;
              break;
    case 'D': n = param(0, 1); g_col -= n;
              if (g_col < 0) g_col = 0; g_pending = FALSE; break;
    case 'H':
    case 'f': goto_rc(param(0, 1) - 1, param(1, 1) - 1); break;
    case 'J': erase_screen(g_nparam ? g_param[0] : 0); break;
    case 'K': erase_line(g_nparam ? g_param[0] : 0); break;
    case 'm':
        if (!g_nparam) g_attr = 0;
        for (i = 0; i < g_nparam; i++)
            switch (g_param[i]) {
            case 0: g_attr = 0; break;
            case 1: g_attr |= A_BOLD; break;
            case 4: g_attr |= A_UNDER; break;
            case 5: g_attr |= A_BLINK; break;
            case 7: g_attr |= A_REVERSE; break;
            }
        break;
    case 'r':
        g_mtop = param(0, 1) - 1;
        g_mbot = param(1, ROWS) - 1;
        if (g_mtop < 0) g_mtop = 0;
        if (g_mbot > ROWS - 1) g_mbot = ROWS - 1;
        if (g_mtop >= g_mbot) { g_mtop = 0; g_mbot = ROWS - 1; }
        goto_rc(0, 0);
        break;
    case 'h':
    case 'l':
        for (i = 0; i < g_nparam; i++) {
            BOOL on = final == 'h';

            if (!g_private) continue;
            switch (g_param[i]) {
            case 1: g_appcur = on; break;
            case 6: g_origin = on; goto_rc(0, 0); break;
            case 7: g_wrapmode = on; break;
            }
        }
        break;
    case 'n':
        if (param(0, 0) == 5) reply("\033[0n");
        else if (param(0, 0) == 6) {
            sprintf(buf, "\033[%d;%dR", g_row + 1, g_col + 1);
            reply(buf);
        }
        break;
    case 'c':
        if (param(0, 0) == 0) reply("\033[?1;2c");
        break;
    case 'g':
        if (param(0, 0) == 0) g_tabs[g_col] = FALSE;
        else if (param(0, 0) == 3)
            for (i = 0; i < MAXCOLS; i++) g_tabs[i] = FALSE;
        break;
    }
}

static void esc_vt100(char c)
{
    switch (c) {
    case '[': g_state = S_CSI; g_nparam = 0; g_private = FALSE;
              g_param[0] = 0; return;
    case '(': case ')': g_state = S_CHARSET; return;
    case '#': g_state = S_HASH; return;
    case 'D': index_down(); break;
    case 'M': index_up(); break;
    case 'E': g_col = 0; index_down(); break;
    case '7': g_srow = g_row; g_scol = g_col; g_sattr = g_attr; break;
    case '8': g_row = g_srow; g_col = g_scol; g_attr = g_sattr;
              g_pending = FALSE; break;
    case 'H': g_tabs[g_col] = TRUE; break;
    case '=': g_appkey = TRUE; break;
    case '>': g_appkey = FALSE; break;
    case 'c': emu_reset(); erase_screen(2); break;
    case 'Z': reply("\033[?1;2c"); break;
    }
    g_state = S_NORMAL;
}

static void esc_vt52(char c)
{
    switch (c) {
    case 'A': if (g_row > 0) g_row--; break;
    case 'B': if (g_row < ROWS - 1) g_row++; break;
    case 'C': if (g_col < g_cols - 1) g_col++; break;
    case 'D': if (g_col > 0) g_col--; break;
    case 'F': g_graphics = TRUE; break;
    case 'G': g_graphics = FALSE; break;
    case 'H': g_row = g_col = 0; break;
    case 'I': index_up(); break;
    case 'J': erase_screen(0); break;
    case 'K': erase_line(0); break;
    case 'Y': g_state = S_Y1; return;
    case 'Z': reply("\033/Z"); break;
    case '=': g_appkey = TRUE; break;
    case '>': g_appkey = FALSE; break;
    }
    g_pending = FALSE;
    g_state = S_NORMAL;
}

static void control(BYTE c)
{
    switch (c) {
    case 7:  if (TB(T_SOUND)) term_beep(); break;
    case 8:  if (g_col > 0) g_col--; g_pending = FALSE; break;
    case 9:
        do g_col++; while (g_col < g_cols - 1 && !g_tabs[g_col]);
        if (g_col > g_cols - 1) g_col = g_cols - 1;
        g_pending = FALSE;
        break;
    case 10: case 11: case 12:
        if (TB(T_CRIN)) g_col = 0;
        index_down();
        g_pending = FALSE;
        break;
    case 13: g_col = 0; g_pending = FALSE; break;
    case 5:
        if (TB(T_EMUL) == EM_VT100) {
            char ans[40];
            int i, n = 0;

            for (i = 0; TS(T_ANSWER)[i] && n < 38; i++) {
                if (TS(T_ANSWER)[i] == '^' && TS(T_ANSWER)[i + 1]) {
                    ans[n++] = (char)(TS(T_ANSWER)[++i] & 0x1F);
                } else {
                    ans[n++] = TS(T_ANSWER)[i];
                }
            }
            com_send(ans, n);
        }
        break;
    case 14: if (TB(T_EMUL) == EM_VT100) g_graphics = TRUE; break;
    case 15: if (TB(T_EMUL) == EM_VT100) g_graphics = FALSE; break;
    case 24: case 26: g_state = S_NORMAL; break;
    case 27:
        if (TB(T_EMUL) != EM_TTY) g_state = S_ESC;
        break;
    }
}

static void one(BYTE c)
{
    switch (g_state) {
    case S_ESC:
        if (c < 32) { control(c); return; }
        if (TB(T_EMUL) == EM_VT52) esc_vt52((char)c);
        else esc_vt100((char)c);
        return;
    case S_CSI:
        if (c >= '0' && c <= '9') {
            if (!g_nparam) g_nparam = 1;
            g_param[g_nparam - 1] = g_param[g_nparam - 1] * 10 + (c - '0');
            return;
        }
        if (c == ';') {
            if (!g_nparam) g_nparam = 1;
            if (g_nparam < MAXPARAM) g_param[g_nparam++] = 0;
            return;
        }
        if (c == '?') { g_private = TRUE; return; }
        if (c < 32) { control(c); return; }
        g_state = S_NORMAL;
        csi((char)c);
        return;
    case S_Y1:
        g_param[0] = c - 32;
        g_state = S_Y2;
        return;
    case S_Y2:
        g_state = S_NORMAL;
        goto_rc(g_param[0], c - 32);
        return;
    case S_CHARSET:
        g_graphics = (c == '0');
        g_state = S_NORMAL;
        return;
    case S_HASH:
        g_state = S_NORMAL;
        return;
    }
    if (c < 32 || c == 127) { control(c); return; }
    if (g_graphics && is_line(c)) { put_att((char)c, (BYTE)(g_attr | A_LINE)); return; }
    put(shown(c));
}

void emu_feed(const char FAR *p, int n)
{
    if (!g_chr) return;
    cursor_hide();
    while (n-- > 0) one((BYTE)*p++);
    follow();
    cursor_show();
}

/* Text shown but not from the line - local echo and View Text File. */
void emu_local(const char FAR *p, int n)
{
    emu_feed(p, n);
}

/* ---- keys the remote is sent ------------------------------------------ */

int emu_key(WPARAM vk)
{
    char s[4];
    int n = 0;
    BOOL vt52 = TB(T_EMUL) == EM_VT52;

    if (TB(T_EMUL) == EM_TTY) return FALSE;
    switch (vk) {
    case VK_UP: case VK_DOWN: case VK_RIGHT: case VK_LEFT: {
        char d = vk == VK_UP ? 'A' : vk == VK_DOWN ? 'B'
               : vk == VK_RIGHT ? 'C' : 'D';

        s[n++] = 27;
        if (!vt52) s[n++] = g_appcur ? 'O' : '[';
        s[n++] = d;
        break;
    }
    case VK_F1: case VK_F2: case VK_F3: case VK_F4:
        s[n++] = 27;
        if (!vt52) s[n++] = 'O';
        s[n++] = (char)('P' + (vk - VK_F1));
        break;
    default:
        return FALSE;
    }
    com_send(s, n);
    return TRUE;
}

/* ---- the selection ------------------------------------------------------ */

static void hit(LPARAM lp, int *line, int *col)
{
    int x = (int)(short)LOWORD(lp), y = (int)(short)HIWORD(lp);

    *line = g_top + (y < 0 ? -1 : y / g_cellh);
    *col = g_left + (x < 0 ? 0 : (x + g_cellw / 2) / g_cellw);
    if (*line < 0) *line = 0;
    if (*line > g_used - 1) *line = g_used - 1;
    if (*col > g_cols) *col = g_cols;
}

static void set_sel(int l0, int c0, int l1, int c1)
{
    if (l1 < l0 || (l1 == l0 && c1 < c0)) {
        int t = l0; l0 = l1; l1 = t;
        t = c0; c0 = c1; c1 = t;
    }
    g_sel = !(l0 == l1 && c0 == c1);
    g_sl0 = l0; g_sc0 = c0; g_sl1 = l1; g_sc1 = c1;
    InvalidateRect(g_term, NULL, FALSE);
}

BOOL emu_has_selection(void)
{
    return g_sel;
}

void emu_select_all(void)
{
    set_sel(0, 0, g_used - 1, g_cols);
}

HGLOBAL emu_selection(void)
{
    HGLOBAL h;
    char FAR *out;
    long size;
    int line, c0, c1, end;
    char FAR *c;

    if (!g_sel) return 0;
    size = (long)(g_sl1 - g_sl0 + 1) * (g_cols + 2) + 1;
    h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, size);
    if (!h) return 0;
    out = (char FAR *)GlobalLock(h);
    for (line = g_sl0; line <= g_sl1; line++) {
        c = line_chr(line);
        c0 = line == g_sl0 ? g_sc0 : 0;
        c1 = line == g_sl1 ? g_sc1 : g_cols;
        end = c1;
        while (end > c0 && c[end - 1] == ' ') end--;
        {
            BYTE FAR *a = line_att(line);
            int k;

            for (k = c0; k < end; k++)
                *out++ = (a[k] & A_LINE) ? line_ascii(c[k]) : c[k];
        }
        if (line < g_sl1) { *out++ = '\r'; *out++ = '\n'; }
    }
    *out = 0;
    GlobalUnlock(h);
    return h;
}

/* ---- the window --------------------------------------------------------- */

static void scroll_to(int bar, int pos)
{
    RECT r;
    int max = bar == SB_VERT ? g_used - vis_rows() : g_cols - vis_cols();

    if (max < 0) max = 0;
    if (pos < 0) pos = 0;
    if (pos > max) pos = max;
    if (bar == SB_VERT) g_top = pos;
    else g_left = pos;
    SetScrollPos(g_term, bar, pos, TRUE);
    GetClientRect(g_term, &r);
    InvalidateRect(g_term, &r, FALSE);
}

static void on_scroll(int bar, WPARAM code, LPARAM lp)
{
    int pos = bar == SB_VERT ? g_top : g_left;
    int page = bar == SB_VERT ? vis_rows() : vis_cols();

    switch (code) {
    case SB_LINEUP:     pos--; break;
    case SB_LINEDOWN:   pos++; break;
    case SB_PAGEUP:     pos -= page; break;
    case SB_PAGEDOWN:   pos += page; break;
    case SB_TOP:        pos = 0; break;
    case SB_BOTTOM:     pos = 32000; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: pos = LOWORD(lp); break;
    default: return;
    }
    cursor_hide();
    scroll_to(bar, pos);
}

LONG FAR PASCAL _export TermProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    int line, col;

    switch (msg) {
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_SIZE:
        if (g_chr) { emu_layout(); follow(); }
        return 0;
    case WM_VSCROLL:
        on_scroll(SB_VERT, wp, lp);
        return 0;
    case WM_HSCROLL:
        on_scroll(SB_HORZ, wp, lp);
        return 0;
    case WM_SETFOCUS:
        g_cur_phase = TRUE;
        cursor_show();
        return 0;
    case WM_KILLFOCUS:
        cursor_hide();
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        hit(lp, &line, &col);
        if (wp & MK_SHIFT && g_sel) {
            set_sel(g_al, g_ac, line, col);
        } else {
            g_al = line; g_ac = col;
            set_sel(line, col, line, col);
        }
        g_dragging = TRUE;
        SetCapture(hwnd);
        return 0;
    case WM_MOUSEMOVE:
        if (!g_dragging) return 0;
        hit(lp, &line, &col);
        set_sel(g_al, g_ac, line, col);
        return 0;
    case WM_LBUTTONUP:
        if (g_dragging) { g_dragging = FALSE; ReleaseCapture(); }
        return 0;
    case WM_LBUTTONDBLCLK: {
        char FAR *c;
        int a, b;

        hit(lp, &line, &col);
        c = line_chr(line);
        if (col >= g_cols) col = g_cols - 1;
        a = b = col;
        while (a > 0 && c[a - 1] != ' ') a--;
        while (b < g_cols && c[b] != ' ') b++;
        set_sel(line, a, line, b);
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}
