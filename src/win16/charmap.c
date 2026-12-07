/*
 * charmap.c - Character Map, written here.
 *
 * Milestone 17.9's first application, and the smallest of that group:
 * the real CHARMAP.EXE imports 115 entry points and all of them have
 * been answered here since 16.16, which is what made it the place to
 * start. Decision 9 means the distribution can only carry a Character
 * Map written here, and the Accessories group in the reference capture
 * has its icon in it.
 *
 * The method is 17.1's: **everything that could be measured was
 * measured out of the real CHARMAP.EXE**, a binary its owner lawfully
 * holds - and for this one that meant reading its CODE as well as its
 * resources, because almost nothing about the character grid is in a
 * resource at all.
 *
 * Measured, and where from:
 *
 *   - the DIALOG, control for control (`dlgscan.py --dump`): eight
 *     controls, a template that names its own CLASS - so the dialog is
 *     the program's main window - and 8-point MS Sans Serif, whose
 *     base units at 96 dpi are this kernel's own 6 by 13;
 *   - the STRINGS at their real ids (`nedump -s`), of which 100 to 108
 *     are the description of the control WITH THAT ID;
 *   - **the GRID's AREA**, off the trace of its CreateWindow and read
 *     back out of the code that computes it: x = 1, y = the Close
 *     button's bottom + 1, width = the Close button's left - 1, height
 *     = the client's bottom - the status line - the Close button's
 *     bottom - 1;
 *   - **the CELL**, which is that area divided by one MORE than the
 *     columns and rows it holds - (w - 1) / 33 by (h - 2) / 8 - and the
 *     grid that is 32 by 7 of them plus a rule, centred in the area.
 *     The spare column and row are what leave room for the zoom;
 *   - **the ZOOM**, which is 2 (cw + 2) by 2 (ch + 2), centred on the
 *     cell it magnifies, drawn on the DIALOG rather than the grid so it
 *     may overhang it: a one-pixel frame in COLOR_WINDOWFRAME, a
 *     two-pixel drop shadow right and below in the same pen, and the
 *     character opaque in a font of the zoom's height less five. It is
 *     shown for as long as the mouse button is held;
 *   - the SELECTION, four one-pixel PatBlt lines just OUTSIDE the
 *     cell's rules, black to show and white to take away, with a
 *     DrawFocusRect inside the cell while the grid has the focus;
 *   - each character's place in its cell: `(cw - width) / 2 - 1` from
 *     GetCharWidth, and `(ch - tmHeight + 4) / 2` down, drawn with
 *     ETO_OPAQUE | ETO_CLIPPED, in a font of the cell's height less 3;
 *   - **the STATUS LINE**, twice the pixel height of an 8-point font,
 *     button face, holding two sunken panes inset eight pixels: the
 *     focused control's description in 22/32 of the width and the
 *     keystroke in 8/32 at the right;
 *   - the KEYSTROKE, from VkKeyScan - the character itself when no
 *     modifier but Shift reaches it, "Ctrl+", "Ctrl+Alt+" or
 *     "Shift+Ctrl+Alt+" before the key when one does, "Spacebar" for
 *     the space, and "Alt+0" and the decimal code when no key reaches
 *     it at all;
 *   - the settings, `[MSCharMap] Font=` in WIN.INI, and the clipboard,
 *     which gets CF_TEXT and a "Rich Text Format" copy naming the face.
 *
 * Chosen here, and recorded under "Fidelity: still unverified": the
 * font combo carries strings rather than drawing the TrueType glyph the
 * real one draws beside a TrueType name, because that glyph is artwork
 * nobody here has drawn - and the Characters to Copy field shows the
 * SYSTEM font, because this kernel's EDIT control does not take
 * WM_SETFONT.
 *
 * The form is a Win16 NE through the thunks, which milestone 17 leaves
 * open per application, for the reason CLAUDE.md records: a program
 * that goes that way is a test of the runtime as well as a deliverable.
 */

#include <windows.h>
#include <string.h>

/* ---- the real one's own ids ---------------------------------------- */

#define IDC_HELP        100
#define IDC_CLOSE       101
#define IDC_COPY        102
#define IDC_SELECT      103
#define IDC_CHARS       104
#define IDC_FONT        105
#define IDC_GRID        108

#define IDS_KEYSTROKE   114
#define IDS_SPACEBAR    115
#define IDS_CTRL        116
#define IDS_CTRLALT     117
#define IDS_SHCTRLALT   118
#define IDS_ALT0        119
#define IDS_RTF         113
#define IDS_HELPFILE    112

/* ---- the grid, out of its data segment ------------------------------ */

#define COLS            32
#define ROWS            7
#define FIRST           0x20
#define NCHARS          (COLS * ROWS)       /* 0x20 to 0xFF */

/* ---- state ---------------------------------------------------------- */

static HANDLE g_inst;
static HWND   g_dlg;
static HWND   g_grid;

static HFONT  g_status_font;
static int    g_status_h;                   /* twice an 8-point font */
static int    g_desc_w, g_key_w;            /* the two panes */

static HFONT  g_cell_font;
static HFONT  g_zoom_font;
static int    g_cw, g_ch;                   /* a cell, rule included */
static int    g_zw, g_zh;                   /* the zoom */
static int    g_gw, g_gh;                   /* the grid inside its margin */
static signed char g_xoff[NCHARS];          /* each character's place */
static int    g_ytext;
static int    g_zytext;

static BYTE   g_sel = 'A';                  /* the selected character */
static BOOL   g_focus;                      /* the grid has the focus */
static BOOL   g_drag;                       /* the button is held */
static BOOL   g_zoomed;                     /* a zoom is on the screen */
static int    g_zx, g_zy;                   /* where it is, dialog client */
static HDC    g_save_dc;                    /* what was under it */
static HBITMAP g_save_bm, g_save_old;

static HWND   g_last_focus;                 /* what the status line names */
static BYTE   g_charset;
static BYTE   g_family;
static char   g_face[LF_FACESIZE];

/* ---- small helpers -------------------------------------------------- */

static void fill(HDC hdc, int x, int y, int w, int h, HBRUSH b)
{
    RECT r;

    r.left = x;
    r.top = y;
    r.right = x + w;
    r.bottom = y + h;
    FillRect(hdc, &r, b);
}

/* Where a character's cell is, inside the grid window: the rules are at
   1 + n * cw, and the cell is what lies between two of them. */
static void cell_rect(BYTE c, RECT *r)
{
    int i = c - FIRST;

    r->left = 2 + (i % COLS) * g_cw;
    r->top = 2 + (i / COLS) * g_ch;
    r->right = r->left + g_cw - 1;
    r->bottom = r->top + g_ch - 1;
}

/* Which character is under a point in the grid, clamped to the grid -
   a drag that leaves it keeps the edge cell rather than losing it. */
static BYTE char_at(int x, int y)
{
    int col = (x - 1) / g_cw, row = (y - 1) / g_ch;

    if (x < 1) col = 0;
    if (y < 1) row = 0;
    if (col >= COLS) col = COLS - 1;
    if (row >= ROWS) row = ROWS - 1;
    return (BYTE)(FIRST + row * COLS + col);
}

/* ---- the status line ------------------------------------------------ */

/*
 * The keystroke that types a character, which is VkKeyScan's question:
 * its high byte is the shift state that reaches the key, and the three
 * modifier strings are the real one's own. A character Shift alone
 * reaches is shown as itself, which is why there is no "Shift+" string
 * among them.
 */
static void keystroke(BYTE c, char *out)
{
    char tail[16];
    int k = VkKeyScan(c);
    int shift = (k >> 8) & 0xFF;
    int id = 0;

    LoadString(g_inst, IDS_KEYSTROKE, out, 32);
    if (c == ' ') {
        LoadString(g_inst, IDS_SPACEBAR, tail, sizeof tail);
        lstrcat(out, tail);
        return;
    }
    if (k == -1 || c >= 0x80) {
        LoadString(g_inst, IDS_ALT0, tail, sizeof tail);
        lstrcat(out, tail);
        wsprintf(tail, "%d", (int)c);
        lstrcat(out, tail);
        return;
    }
    if (shift == 2) id = IDS_CTRL;
    else if (shift == 6) id = IDS_CTRLALT;
    else if (shift == 7) id = IDS_SHCTRLALT;
    if (id) {
        LoadString(g_inst, id, tail, sizeof tail);
        lstrcat(out, tail);
        tail[0] = (char)MapVirtualKey(k & 0xFF, 2);
    } else {
        tail[0] = (char)c;
    }
    tail[1] = 0;
    lstrcat(out, tail);
}

/* One sunken pane: shadow along the top and left, highlight along the
   bottom and right, each a pixel wide. */
static void pane(HDC hdc, RECT *p, HBRUSH shadow, HBRUSH light)
{
    fill(hdc, p->left, p->top, p->right - p->left, 1, shadow);
    fill(hdc, p->left, p->top, 1, p->bottom - p->top, shadow);
    fill(hdc, p->left, p->bottom - 1, p->right - p->left, 1, light);
    fill(hdc, p->right - 1, p->top, 1, p->bottom - p->top, light);
}

static void pane_text(HDC hdc, RECT *p, const char *s)
{
    RECT t;
    TEXTMETRIC tm;

    GetTextMetrics(hdc, &tm);
    t.left = p->left + 1;
    t.top = p->top + 1;
    t.right = p->right - 1;
    t.bottom = p->bottom - 1;
    ExtTextOut(hdc, t.left + 2, t.top + (t.bottom - t.top - tm.tmHeight) / 2,
               ETO_OPAQUE | ETO_CLIPPED, &t, s, lstrlen(s), NULL);
}

static void status_rects(RECT *desc, RECT *key)
{
    RECT c;

    GetClientRect(g_dlg, &c);
    desc->left = 8;
    desc->right = 8 + g_desc_w;
    desc->top = c.bottom - g_status_h + 2;
    desc->bottom = c.bottom - 3;
    key->right = c.right - 9;
    key->left = key->right - g_key_w;
    key->top = desc->top;
    key->bottom = desc->bottom;
}

static void paint_status(HDC hdc)
{
    RECT c, d, k;
    HBRUSH face = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
    HBRUSH shadow = CreateSolidBrush(GetSysColor(COLOR_BTNSHADOW));
    HBRUSH light = CreateSolidBrush(GetSysColor(COLOR_BTNHIGHLIGHT));
    HFONT old;
    char s[96];
    int id = g_last_focus ? GetDlgCtrlID(g_last_focus) : 0;

    GetClientRect(g_dlg, &c);
    fill(hdc, 0, c.bottom - g_status_h, c.right, g_status_h, face);
    status_rects(&d, &k);
    pane(hdc, &d, shadow, light);
    pane(hdc, &k, shadow, light);

    old = SelectObject(hdc, g_status_font);
    SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
    SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));
    s[0] = 0;
    if (id) LoadString(g_inst, id, s, sizeof s);
    pane_text(hdc, &d, s);
    keystroke(g_sel, s);
    pane_text(hdc, &k, s);
    SelectObject(hdc, old);

    DeleteObject(face);
    DeleteObject(shadow);
    DeleteObject(light);
}

static void refresh_status(void)
{
    HDC hdc = GetDC(g_dlg);

    paint_status(hdc);
    ReleaseDC(g_dlg, hdc);
}

/* ---- the fonts ------------------------------------------------------ */

static void make_fonts(void)
{
    LOGFONT lf;
    HDC hdc;
    HFONT old;
    TEXTMETRIC tm;
    int w[NCHARS], i;

    if (g_cell_font) DeleteObject(g_cell_font);
    if (g_zoom_font) DeleteObject(g_zoom_font);

    memset(&lf, 0, sizeof lf);
    lf.lfCharSet = g_charset;
    lf.lfPitchAndFamily = g_family;
    lstrcpy(lf.lfFaceName, g_face);
    lf.lfHeight = g_ch - 3;
    g_cell_font = CreateFontIndirect(&lf);
    lf.lfHeight = g_zh - 5;
    g_zoom_font = CreateFontIndirect(&lf);

    hdc = GetDC(g_grid);
    old = SelectObject(hdc, g_cell_font);
    GetTextMetrics(hdc, &tm);
    g_ytext = (g_ch - tm.tmHeight + 4) / 2;
    GetCharWidth(hdc, FIRST, 0xFF, w);
    for (i = 0; i < NCHARS; i++)
        g_xoff[i] = (signed char)((g_cw - w[i]) / 2 - 1);
    SelectObject(hdc, g_zoom_font);
    GetTextMetrics(hdc, &tm);
    g_zytext = (g_zh - tm.tmHeight) / 2 - 1;
    SelectObject(hdc, old);
    ReleaseDC(g_grid, hdc);
}

/* The face the combo is showing, and the charset and family it was
   enumerated with, which CB_SETITEMDATA keeps beside each name. */
static void take_font(void)
{
    HWND combo = GetDlgItem(g_dlg, IDC_FONT);
    int i = (int)SendMessage(combo, CB_GETCURSEL, 0, 0);
    DWORD d;

    if (i < 0) return;
    SendMessage(combo, CB_GETLBTEXT, i, (LONG)(LPSTR)g_face);
    d = SendMessage(combo, CB_GETITEMDATA, i, 0);
    g_charset = (BYTE)(d >> 8);
    g_family = (BYTE)d;
}

int FAR PASCAL _export FontProc(LOGFONT FAR *lf, TEXTMETRIC FAR *tm,
                                int type, LONG data)
{
    HWND combo = (HWND)LOWORD(data);
    int i;

    (void)tm;
    (void)type;
    i = (int)SendMessage(combo, CB_ADDSTRING, 0,
                         (LONG)(LPSTR)lf->lfFaceName);
    if (i >= 0)
        SendMessage(combo, CB_SETITEMDATA, i,
                    ((LONG)lf->lfCharSet << 8) | lf->lfPitchAndFamily);
    return 1;
}

static void fill_fonts(void)
{
    HWND combo = GetDlgItem(g_dlg, IDC_FONT);
    char want[LF_FACESIZE], have[LF_FACESIZE];
    FARPROC proc = MakeProcInstance((FARPROC)FontProc, g_inst);
    HDC hdc = GetDC(g_dlg);
    int i, n, pick = 0;

    /* the header without STRICT spells the caller's data an LPSTR */
    EnumFontFamilies(hdc, NULL, (FONTENUMPROC)proc,
                     (LPSTR)MAKELONG(combo, 0));
    ReleaseDC(g_dlg, hdc);
    FreeProcInstance(proc);

    GetProfileString("MSCharMap", "Font", "", want, sizeof want);
    n = (int)SendMessage(combo, CB_GETCOUNT, 0, 0);
    for (i = 0; i < n && want[0]; i++) {
        SendMessage(combo, CB_GETLBTEXT, i, (LONG)(LPSTR)have);
        if (!lstrcmpi(have, want)) {
            pick = i;
            break;
        }
    }
    SendMessage(combo, CB_SETCURSEL, pick, 0);
    take_font();
}

/* ---- drawing the grid ------------------------------------------------ */

/* The four lines just outside a cell's rules: black to show the
   selection, white to take it away. */
static void sel_box(HDC hdc, BYTE c, BOOL on)
{
    RECT r;
    HBRUSH b = GetStockObject(on ? BLACK_BRUSH : WHITE_BRUSH);

    cell_rect(c, &r);
    fill(hdc, r.left, r.top - 2, g_cw - 1, 1, b);
    fill(hdc, r.left, r.bottom + 1, g_cw - 1, 1, b);
    fill(hdc, r.left - 2, r.top, 1, g_ch - 1, b);
    fill(hdc, r.right + 1, r.top, 1, g_ch - 1, b);
}

static void draw_cell(HDC hdc, BYTE c)
{
    RECT r;
    char s[1];
    int i = c - FIRST;

    cell_rect(c, &r);
    s[0] = (char)c;
    ExtTextOut(hdc, r.left - 1 + g_xoff[i] + 1,
               (i / COLS) * g_ch + g_ytext, ETO_OPAQUE | ETO_CLIPPED,
               &r, s, 1, NULL);
}

static void grid_paint(HDC hdc)
{
    HFONT old = SelectObject(hdc, g_cell_font);
    HBRUSH black = GetStockObject(BLACK_BRUSH);
    int i;

    for (i = 0; i <= COLS; i++)
        fill(hdc, 1 + i * g_cw, 1, 1, g_gh, black);
    for (i = 0; i <= ROWS; i++)
        fill(hdc, 1, 1 + i * g_ch, g_gw, 1, black);

    SetBkColor(hdc, RGB(255, 255, 255));
    SetTextColor(hdc, RGB(0, 0, 0));
    for (i = 0; i < NCHARS; i++)
        draw_cell(hdc, (BYTE)(FIRST + i));
    SelectObject(hdc, old);

    sel_box(hdc, g_sel, TRUE);
    if (g_focus) {
        RECT r;

        cell_rect(g_sel, &r);
        DrawFocusRect(hdc, &r);
    }
}

/* Move the selection, taking the old box and focus rectangle away and
   drawing the new - the whole grid is never repainted for it. */
static void select_char(BYTE c)
{
    HDC hdc;
    RECT r;

    if (c == g_sel) return;
    hdc = GetDC(g_grid);
    if (g_focus) {
        cell_rect(g_sel, &r);
        DrawFocusRect(hdc, &r);
    }
    sel_box(hdc, g_sel, FALSE);
    g_sel = c;
    sel_box(hdc, g_sel, TRUE);
    if (g_focus) {
        cell_rect(g_sel, &r);
        DrawFocusRect(hdc, &r);
    }
    ReleaseDC(g_grid, hdc);
    refresh_status();
}

/* ---- the zoom ------------------------------------------------------- */

static void zoom_hide(void)
{
    HDC hdc;

    if (!g_zoomed) return;
    hdc = GetDC(g_dlg);
    BitBlt(hdc, g_zx, g_zy, g_zw, g_zh, g_save_dc, 0, 0, SRCCOPY);
    ReleaseDC(g_dlg, hdc);
    g_zoomed = FALSE;
}

/*
 * The zoom is drawn on the DIALOG, so that over a cell at the grid's
 * edge it overhangs the grid rather than being clipped by it, and what
 * was under it is kept in a bitmap and put back when it moves. Its
 * place is the measured one: centred on the cell it magnifies.
 */
static void zoom_show(BYTE c)
{
    HDC hdc;
    RECT r;
    POINT p;
    HPEN pen, oldpen;
    HFONT oldfont;
    char s[1];
    int x0, y0, x1, y1;

    zoom_hide();
    cell_rect(c, &r);
    p.x = r.left;
    p.y = r.top;
    ClientToScreen(g_grid, &p);
    ScreenToClient(g_dlg, &p);
    g_zx = p.x - 2 + (g_cw - g_zw) / 2;
    g_zy = p.y - 2 + (g_ch - g_zh) / 2;

    hdc = GetDC(g_dlg);
    BitBlt(g_save_dc, 0, 0, g_zw, g_zh, hdc, g_zx, g_zy, SRCCOPY);

    /* the frame, and inside it the character, opaque */
    x0 = g_zx;
    y0 = g_zy;
    x1 = g_zx + g_zw - 3;               /* the frame's right and bottom */
    y1 = g_zy + g_zh - 3;
    r.left = x0 + 1;
    r.top = y0 + 1;
    r.right = x1;
    r.bottom = y1;
    oldfont = SelectObject(hdc, g_zoom_font);
    SetBkColor(hdc, RGB(255, 255, 255));
    SetTextColor(hdc, RGB(0, 0, 0));
    s[0] = (char)c;
    {
        DWORD ext = GetTextExtent(hdc, s, 1);

        ExtTextOut(hdc, x0 + (g_zw - (int)LOWORD(ext)) / 2 - 1,
                   y0 + g_zytext, ETO_OPAQUE | ETO_CLIPPED, &r, s, 1, NULL);
    }
    SelectObject(hdc, oldfont);

    pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_WINDOWFRAME));
    oldpen = SelectObject(hdc, pen);
    MoveTo(hdc, x0, y0);
    LineTo(hdc, x0, y1);
    LineTo(hdc, x1, y1);
    LineTo(hdc, x1, y0);
    LineTo(hdc, x0, y0);
    /* and the shadow, two pixels right and below */
    MoveTo(hdc, x1 + 1, y0 + 1);
    LineTo(hdc, x1 + 1, y1 + 1);
    LineTo(hdc, x0, y1 + 1);
    MoveTo(hdc, x1 + 2, y0 + 2);
    LineTo(hdc, x1 + 2, y1 + 2);
    LineTo(hdc, x0 + 1, y1 + 2);
    SelectObject(hdc, oldpen);
    DeleteObject(pen);

    ReleaseDC(g_dlg, hdc);
    g_zoomed = TRUE;
}

/* ---- the grid window ------------------------------------------------ */

static void append_char(void)
{
    HWND e = GetDlgItem(g_dlg, IDC_CHARS);
    char s[2];
    int n = GetWindowTextLength(e);

    s[0] = (char)g_sel;
    s[1] = 0;
    SendMessage(e, EM_SETSEL, 0, MAKELONG(n, n));
    SendMessage(e, EM_REPLACESEL, 0, (LONG)(LPSTR)s);
    EnableWindow(GetDlgItem(g_dlg, IDC_COPY), TRUE);
}

long FAR PASCAL _export GridProc(HWND hwnd, UINT msg, UINT wParam,
                                 LONG lParam)
{
    PAINTSTRUCT ps;
    int i;

    switch (msg) {
    case WM_PAINT:
        BeginPaint(hwnd, &ps);
        grid_paint(ps.hdc);
        EndPaint(hwnd, &ps);
        return 0;

    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        g_focus = (msg == WM_SETFOCUS);
        {
            HDC hdc = GetDC(hwnd);
            RECT r;

            cell_rect(g_sel, &r);
            DrawFocusRect(hdc, &r);
            ReleaseDC(hwnd, hdc);
        }
        return 0;

    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        SetCapture(hwnd);
        ShowCursor(FALSE);
        g_drag = TRUE;
        select_char(char_at(LOWORD(lParam), HIWORD(lParam)));
        zoom_show(g_sel);
        return 0;

    case WM_MOUSEMOVE:
        if (g_drag) {
            BYTE c = char_at((int)LOWORD(lParam), (int)HIWORD(lParam));

            if (c != g_sel) {
                zoom_hide();
                select_char(c);
                zoom_show(c);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_drag) {
            g_drag = FALSE;
            zoom_hide();
            ReleaseCapture();
            ShowCursor(TRUE);
        }
        return 0;

    case WM_LBUTTONDBLCLK:
        select_char(char_at(LOWORD(lParam), HIWORD(lParam)));
        append_char();
        return 0;

    case WM_KEYDOWN:
        if (g_drag) return 0;
        i = g_sel - FIRST;
        switch (wParam) {
        case VK_LEFT:  i = (i + NCHARS - 1) % NCHARS; break;
        case VK_RIGHT: i = (i + 1) % NCHARS; break;
        case VK_UP:    if (i >= COLS) i -= COLS; break;
        case VK_DOWN:  if (i < NCHARS - COLS) i += COLS; break;
        case VK_HOME:  i = 0; break;
        case VK_END:   i = NCHARS - 1; break;
        default:       return DefWindowProc(hwnd, msg, wParam, lParam);
        }
        select_char((BYTE)(FIRST + i));
        return 0;

    case WM_CHAR:
        if ((BYTE)wParam >= FIRST) select_char((BYTE)wParam);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

/* ---- the dialog ----------------------------------------------------- */

/*
 * The grid's place and size: the area is the measured one, and the
 * cell divides it by one more column and row than it holds.
 */
static void make_grid(void)
{
    RECT c, b;
    POINT p;
    int ax, ay, aw, ah, x, y;

    GetClientRect(g_dlg, &c);
    GetWindowRect(GetDlgItem(g_dlg, IDC_CLOSE), &b);
    p.x = b.left;
    p.y = b.top;
    ScreenToClient(g_dlg, &p);
    b.left = p.x;
    b.top = p.y;
    p.x = b.right;
    p.y = b.bottom;
    ScreenToClient(g_dlg, &p);
    b.right = p.x;
    b.bottom = p.y;

    ax = 1;
    ay = b.bottom + 1;
    aw = b.left - 1;
    ah = c.bottom - g_status_h - b.bottom - 1;

    g_cw = (aw - 1) / (COLS + 1);
    g_ch = (ah - 2) / (ROWS + 1);
    g_gw = g_cw * COLS + 1;
    g_gh = g_ch * ROWS + 1;
    g_zw = (g_cw + 2) * 2;
    g_zh = (g_ch + 2) * 2;

    x = ax - 1 + (aw - g_gw + 1) / 2;
    y = ay - 1 + (ah - g_gh + 1) / 2;

    g_grid = CreateWindow("CharGridWClass", "",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                          x, y, g_gw + 2, g_gh + 2, g_dlg,
                          (HMENU)IDC_GRID, g_inst, NULL);

    g_desc_w = c.right * 22 / 32;
    g_key_w = c.right * 8 / 32;
}

static void copy_chars(void)
{
    HWND e = GetDlgItem(g_dlg, IDC_CHARS);
    int n = GetWindowTextLength(e);
    HANDLE ht, hr;
    LPSTR p;
    char rtfname[32];
    static const char *fam[6] = { "fswiss", "froman", "fswiss",
                                  "fmodern", "fscript", "fdecor" };
    const char *f;
    int i, k;

    if (n <= 0) return;
    ht = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, n + 1);
    hr = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, 4 * n + 160);
    if (!ht || !hr) {
        if (ht) GlobalFree(ht);
        if (hr) GlobalFree(hr);
        return;
    }
    p = GlobalLock(ht);
    GetWindowText(e, p, n + 1);

    /*
     * The RTF names the face, which is the point of it: a program that
     * takes it gets the characters in the font they were chosen from.
     * Its pieces are the real one's - a symbol face is \ftech and the
     * rest go by their family - and a character the format reserves or
     * that is not ASCII is written as \'xx.
     */
    f = (g_charset == SYMBOL_CHARSET) ? "ftech" : fam[(g_family >> 4) % 6];
    {
        LPSTR q = GlobalLock(hr);

        k = wsprintf(q, "{\\rtf1\\ansi {\\fonttbl{\\f0\\%s %s;}}"
                        "\\sectd\\pard\\plain\\f0 ", (LPSTR)f,
                     (LPSTR)g_face);
        for (i = 0; i < n; i++) {
            BYTE c = (BYTE)p[i];

            if (c == '\\' || c == '{' || c == '}' || c >= 0x80)
                k += wsprintf(q + k, "\\'%02x", (int)c);
            else
                q[k++] = (char)c;
        }
        q[k++] = '}';
        q[k] = 0;
        GlobalUnlock(hr);
    }
    GlobalUnlock(ht);

    LoadString(g_inst, IDS_RTF, rtfname, sizeof rtfname);
    if (OpenClipboard(g_dlg)) {
        EmptyClipboard();
        SetClipboardData(CF_TEXT, ht);
        SetClipboardData(RegisterClipboardFormat(rtfname), hr);
        CloseClipboard();
    } else {
        GlobalFree(ht);
        GlobalFree(hr);
    }
}

long FAR PASCAL _export CharMapProc(HWND hwnd, UINT msg, UINT wParam,
                                    LONG lParam)
{
    PAINTSTRUCT ps;
    HDC hdc;

    switch (msg) {
    case WM_INITDIALOG:
        g_dlg = hwnd;
        fill_fonts();
        make_grid();
        make_fonts();
        hdc = GetDC(hwnd);
        g_save_dc = CreateCompatibleDC(hdc);
        g_save_bm = CreateCompatibleBitmap(hdc, g_zw, g_zh);
        g_save_old = SelectObject(g_save_dc, g_save_bm);
        ReleaseDC(hwnd, hdc);
        EnableWindow(GetDlgItem(hwnd, IDC_COPY), FALSE);
        SetFocus(g_grid);
        g_last_focus = g_grid;
        return FALSE;

    case WM_PAINT:
        hdc = BeginPaint(hwnd, &ps);
        paint_status(hdc);
        EndPaint(hwnd, &ps);
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDC_SELECT:
            append_char();
            return 0;
        case IDC_COPY:
            copy_chars();
            return 0;
        case IDC_CLOSE:
        case IDCANCEL:
            DestroyWindow(hwnd);
            return 0;
        case IDC_HELP: {
            char file[32];

            LoadString(g_inst, IDS_HELPFILE, file, sizeof file);
            WinHelp(hwnd, file, HELP_INDEX, 0);
            return 0;
        }
        case IDC_CHARS:
            if (HIWORD(lParam) == EN_CHANGE)
                EnableWindow(GetDlgItem(hwnd, IDC_COPY),
                             GetWindowTextLength((HWND)LOWORD(lParam)) > 0);
            return 0;
        case IDC_FONT:
            if (HIWORD(lParam) == CBN_SELCHANGE) {
                take_font();
                make_fonts();
                InvalidateRect(g_grid, NULL, TRUE);
            }
            return 0;
        }
        break;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        WriteProfileString("MSCharMap", "Font", g_face);
        WinHelp(hwnd, NULL, HELP_QUIT, 0);
        if (g_save_dc) {
            SelectObject(g_save_dc, g_save_old);
            DeleteDC(g_save_dc);
            DeleteObject(g_save_bm);
        }
        if (g_cell_font) DeleteObject(g_cell_font);
        if (g_zoom_font) DeleteObject(g_zoom_font);
        PostQuitMessage(0);
        return 0;
    }
    return DefDlgProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    MSG msg;
    HDC hdc;
    int px;

    (void)cmdline;
    g_inst = inst;

    if (!prev) {
        wc.style         = 0;
        wc.lpfnWndProc   = CharMapProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = DLGWINDOWEXTRA;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "CM_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "MyDlgClass";
        if (!RegisterClass(&wc)) return 0;

        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = GridProc;
        wc.cbWndExtra    = 0;
        wc.hIcon         = NULL;
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszClassName = "CharGridWClass";
        if (!RegisterClass(&wc)) return 0;
    }

    /* the status line's font, 8-point "Helv", and the line twice it */
    hdc = GetDC(NULL);
    px = MulDiv(8, GetDeviceCaps(hdc, LOGPIXELSY), 72);
    ReleaseDC(NULL, hdc);
    g_status_font = CreateFont(-px, 0, 0, 0, 400, 0, 0, 0, 0, 0, 0, 0,
                               VARIABLE_PITCH | FF_SWISS, "Helv");
    g_status_h = px * 2;

    g_dlg = CreateDialog(inst, "CHARMAP", NULL, NULL);
    if (!g_dlg) return 0;
    ShowWindow(g_dlg, show);
    UpdateWindow(g_dlg);

    while (GetMessage(&msg, NULL, 0, 0)) {
        if (!IsDialogMessage(g_dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        /* the status line names the control with the focus, which a
           Tab, a click or a mnemonic may have moved */
        if (IsWindow(g_dlg)) {
            HWND f = GetFocus();

            if (f && f != g_last_focus && IsChild(g_dlg, f)) {
                g_last_focus = f;
                refresh_status();
            }
        }
    }
    if (g_status_font) DeleteObject(g_status_font);
    return msg.wParam;
}
