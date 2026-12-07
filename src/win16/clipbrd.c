/*
 * clipbrd.c - ClipBook Viewer, written here. Milestone 17.9.
 *
 * Decision 9: CLIPBRD.EXE is Microsoft's and this is not it. What this
 * is is a program that looks and behaves like the one Windows for
 * Workgroups 3.11 put in Main: an MDI frame with a toolbar and a status
 * line, a Clipboard window that shows what is on the clipboard, and a
 * Local ClipBook that keeps clipboard contents as named pages.
 *
 * **WHAT IS MEASURED** is everything a capture of the real one running
 * on this kernel shows, and everything its resources say:
 *
 *   - the menu, item for item and id for id, and its accelerators;
 *   - the toolbar: twenty-seven grey rows and a black rule, six buttons
 *     of 24 by 22 with cut corners at 8, 31 and 54 and then 85, 108 and
 *     131 from the frame's left, two rows down; a raised bevel of one
 *     white line and two shadow lines; the 16 by 15 picture four in and
 *     three down; a disabled picture embossed in white and shadow; a
 *     checked button flat with its picture one pixel down and right;
 *   - the status line: a white rule and sixteen grey rows; two panes of
 *     94 and 390 pixels eight apart, each a shadow line along its top
 *     and down its left; the text three in and three down; and in
 *     MenuHelp's simple mode one line of text with no panes at all;
 *   - the MenuHelp strings, which are 4096 plus a command's id and 4352
 *     plus a popup's position, and the format strings and their ids;
 *   - the Clipboard window's text at (3, 3) of its client area, and the
 *     window starting minimised;
 *   - the Paste dialog, control for control.
 *
 * **WHAT IS CHOSEN** is recorded in CLAUDE.md under "Fidelity: still
 * unverified": the Local ClipBook's store (a .CLP file per page and an
 * index in CLIPBOOK.INI, where the real one keeps them through ClipSrv),
 * the thumbnail and contents-list geometry, a checked button that is
 * enabled, and the format the Clipboard window picks by default.
 *
 * **THE NETWORK IS A NON-GOAL**, so Share, Stop Sharing, Connect and
 * Disconnect are greyed and never ungreyed, and the Paste dialog's
 * Share Item Now is greyed with them. The real one reaches every one of
 * those through ClipSrv over NetDDE - and its Local ClipBook as well,
 * which is why the real binary on this kernel shows the Clipboard
 * window alone and says it could not connect.
 *
 * The .CLP format is the documented 3.1 one: a word 0xC350, a count,
 * then per format its id, the length and offset of its data, and a
 * name of seventy-nine characters. A bitmap is its BITMAP structure
 * and then its bits, a picture its METAFILEPICT and then the metafile,
 * a palette its LOGPALETTE. File - Save As on the real one goes through
 * the server too, so this could not be checked against a file it wrote.
 */

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <string.h>

int FAR PASCAL ShellAbout(HWND, LPSTR, LPSTR, HICON);

/* ---- the menu's ids, measured --------------------------------------- */
#define IDM_ABOUT      20
#define IDM_EXIT       21
#define IDM_COPY       22
#define IDM_DELETE     23
#define IDM_SHARE      24
#define IDM_OPEN       27
#define IDM_SAVEAS     28
#define IDM_CONNECT    30
#define IDM_DISCONNECT 31
#define IDM_CONTENTS   32
#define IDM_SEARCH     33
#define IDM_HELPHELP   34
#define IDM_PASTE      35
#define IDM_UNSHARE    36
#define IDM_TOOLBAR    37
#define IDM_STATUSBAR  38
#define IDM_TILEV      39
#define IDM_CASCADE    40
#define IDM_ARRANGE    41
#define IDM_REFRESH    44
#define IDM_TOC        45
#define IDM_THUMBS     46
#define IDM_FULLPAGE   47
#define IDM_TILEH      48
#define IDM_PREVPAGE   204
#define IDM_NEXTPAGE   205
#define IDM_DEFFMT     400          /* 4096 + 400 is its help string */
#define IDM_FMT0       401          /* the formats listed after it */
#define IDM_FIRSTCHILD 3000

#define MENU_HELP_CMD   4096
#define MENU_HELP_POPUP 4352

#define POPUP_VIEW      2
#define POPUP_WINDOW    3
#define VIEW_BASE_ITEMS 6           /* what the resource itself carries */

#define IDD_PASTE      300
#define IDC_PAGENAME   301
#define IDC_PASTEHELP  303
#define IDC_SHARENOW   304

/* ---- geometry, measured -------------------------------------------- */
#define TB_HEIGHT      28           /* 27 grey rows and the black rule */
#define TB_BTN_W       24
#define TB_BTN_H       22
#define TB_TOP         2
#define GLYPH_W        16
#define GLYPH_H        15
#define GLYPH_X        4
#define GLYPH_Y        3
#define NTOOLS         6

#define SB_HEIGHT      17           /* a white rule and 16 grey rows */
#define SB_PANE_TOP    2
#define SB_PANE_H      13
#define SB_PANE1_X     8
#define SB_PANE1_W     94
#define SB_PANE_GAP    8
#define SB_PANE2_W     390
#define SB_TEXT_DX     3
#define SB_TEXT_DY     3
#define SB_SIMPLE_X    4

#define CLIP_TEXT_X    3
#define CLIP_TEXT_Y    3

/* ---- chosen, and recorded as chosen --------------------------------- */
#define THUMB_CELL_W   100
#define THUMB_CELL_H   96
#define THUMB_PIC_W    80
#define THUMB_PIC_H    60
#define TOC_ITEM_H     18

#define MAX_FMTS       16
#define MAX_PAGES      64
#define MAX_DATA       0xFFF0L
#define CLP_ID         0xC350
#define CLP_NAME       79
#define CLP_ENTRY      (2 + 4 + 4 + CLP_NAME)

#define KIND_CLIP      0
#define KIND_BOOK      1

#define VIEW_TOC       0
#define VIEW_THUMBS    1
#define VIEW_PAGE      2

static const int tool_x[NTOOLS] = { 8, 31, 54, 85, 108, 131 };
static const UINT tool_cmd[NTOOLS] = {
    IDM_COPY, IDM_PASTE, IDM_DELETE, IDM_TOC, IDM_THUMBS, IDM_FULLPAGE
};

/* ---- state ---------------------------------------------------------- */
static HINSTANCE g_inst;
static HWND g_frame, g_client, g_tool, g_status;
static HWND g_clipwnd, g_bookwnd, g_list;
static HWND g_next_viewer;
static HACCEL g_accel;
static HICON g_icon_app, g_icon_clip, g_icon_book;
static BOOL g_show_tool = TRUE, g_show_status = TRUE;

static BOOL g_tool_on[NTOOLS], g_tool_checked[NTOOLS];
static int  g_tool_down = -1, g_tool_hot = -1;
static char g_glyph[NTOOLS][GLYPH_H][GLYPH_W];  /* 0 ink, 1 white, 2 face */

static char g_help[160];                        /* MenuHelp's simple mode */

static UINT g_clip_fmt;                         /* 0 means the default */
static UINT g_view_fmts[MAX_FMTS];
static int  g_nview_fmts;

static int  g_view = VIEW_TOC;
static int  g_sel = -1;
static int  g_sx[2], g_sy[2];                   /* scroll, per kind */
static int  g_cx[2], g_cy[2];                   /* content extent */

struct page {
    char name[48];
    char file[13];
};
static struct page g_pages[MAX_PAGES];
static int g_npages;

/* A set of formats held as the handles SetClipboardData would take. */
struct fmtset {
    int    n;
    UINT   fmt[MAX_FMTS];
    HANDLE h[MAX_FMTS];
};
static struct fmtset g_pageset;                 /* the page Full Page shows */
static int g_pageset_of = -1;

static char g_windir[128];

/* ------------------------------------------------------------------ */
/* Small things                                                        */
/* ------------------------------------------------------------------ */

static void str(int id, char *buf, int n)
{
    if (!LoadString(g_inst, id, buf, n)) buf[0] = 0;
}

/*
 * A system colour as a brush. **3.1's FillRect takes a BRUSH**: the
 * COLOR_x + 1 spelling is a class background's, and handed to FillRect
 * it fills nothing - which is how the first thumbnail's caption came out
 * white on white.
 */
static void fill_sys(HDC hdc, const RECT *r, int index)
{
    HBRUSH b = CreateSolidBrush(GetSysColor(index));

    FillRect(hdc, r, b);
    DeleteObject(b);
}

static void message(int id, UINT style)
{
    char text[200], title[40];

    str(id, text, sizeof text);
    str(22, title, sizeof title);
    MessageBox(g_frame, text, title, style);
}

/* A menu item's text without its ampersand, for "%s" in a help line. */
static void strip_amp(const char *in, char *out, int n)
{
    int i = 0;

    while (*in && i < n - 1) {
        if (*in == '&') { in++; continue; }
        out[i++] = *in++;
    }
    out[i] = 0;
}

static void copy_n(char *out, const char *in, int n)
{
    int i = 0;

    while (in[i] && i < n - 1) { out[i] = in[i]; i++; }
    out[i] = 0;
}

static void path_of(const char *file, char *out)
{
    lstrcpy(out, g_windir);
    if (out[0] && out[lstrlen(out) - 1] != '\\') lstrcat(out, "\\");
    lstrcat(out, file);
}

static HWND active_child(void)
{
    return g_client ? (HWND)LOWORD(SendMessage(g_client, WM_MDIGETACTIVE,
                                               0, 0L)) : 0;
}

static int kind_of(HWND h)
{
    if (h && h == g_clipwnd) return KIND_CLIP;
    if (h && h == g_bookwnd) return KIND_BOOK;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Formats                                                             */
/* ------------------------------------------------------------------ */

/* The format's own name as the menu shows it, ampersand and all. */
static void format_name(UINT fmt, char *buf, int n)
{
    buf[0] = 0;
    if (fmt >= 1 && fmt <= 12) str(fmt, buf, n);
    else if (fmt >= CF_OWNERDISPLAY && fmt <= CF_DSPMETAFILEPICT)
        str(128 + (fmt - CF_OWNERDISPLAY), buf, n);
    else if (fmt >= 0xC000) GetClipboardFormatName(fmt, buf, n);
    if (!buf[0]) wsprintf(buf, "Format %u", fmt);
}

static BOOL displayable(UINT fmt)
{
    switch (fmt) {
    case CF_TEXT: case CF_OEMTEXT: case CF_DSPTEXT:
    case CF_BITMAP: case CF_DSPBITMAP: case CF_DIB:
    case CF_METAFILEPICT: case CF_DSPMETAFILEPICT:
        return TRUE;
    }
    return FALSE;
}

/* What the window shows when it is not told: text first, then a
   picture, then a bitmap. Chosen; see the header. */
static UINT default_format(const UINT *have, int n)
{
    static const UINT order[] = {
        CF_TEXT, CF_DSPTEXT, CF_OEMTEXT, CF_METAFILEPICT,
        CF_DSPMETAFILEPICT, CF_BITMAP, CF_DSPBITMAP, CF_DIB
    };
    int i, j;

    for (i = 0; i < (int)(sizeof order / sizeof order[0]); i++)
        for (j = 0; j < n; j++)
            if (have[j] == order[i]) return order[i];
    return n ? have[0] : 0;
}

static int clip_formats(UINT *out, int max)
{
    int n = 0;
    UINT f = 0;

    if (!OpenClipboard(g_frame)) return 0;
    while ((f = EnumClipboardFormats(f)) != 0 && n < max) out[n++] = f;
    CloseClipboard();
    return n;
}

/* ------------------------------------------------------------------ */
/* Drawing a format                                                    */
/* ------------------------------------------------------------------ */

/*
 * One routine draws a format wherever it is drawn - the Clipboard
 * window, a page at full size, and a thumbnail - and measures it as
 * well, which is what the scroll bars are set from. `fit` scales a
 * bitmap or a picture into `rc` rather than drawing it at its own size.
 */
static void draw_text_block(HDC hdc, LPSTR text, int x, int y,
                            int *cx, int *cy, BOOL paint, const RECT *clip)
{
    TEXTMETRIC tm;
    LPSTR p = text, start;
    int line = 0, wmax = 0;

    GetTextMetrics(hdc, &tm);
    while (*p) {
        int len;
        DWORD ext;

        start = p;
        while (*p && *p != '\r' && *p != '\n') p++;
        len = (int)(p - start);
        ext = GetTextExtent(hdc, start, len);
        if ((int)LOWORD(ext) > wmax) wmax = LOWORD(ext);
        if (paint) {
            int ly = y + line * tm.tmHeight;
            if (!clip || (ly + tm.tmHeight > clip->top && ly < clip->bottom))
                TabbedTextOut(hdc, x, ly, start, len, 0, NULL, x);
        }
        line++;
        if (*p == '\r') p++;
        if (*p == '\n') p++;
    }
    if (cx) *cx = wmax + CLIP_TEXT_X * 2;
    if (cy) *cy = line * tm.tmHeight + CLIP_TEXT_Y * 2;
}

static void draw_unshowable(HDC hdc, const RECT *rc, UINT fmt)
{
    char text[200];
    RECT r = *rc;

    str(fmt == CF_OWNERDISPLAY || fmt >= 0xC000 ? 203 : 207,
        text, sizeof text);
    InflateRect(&r, -8, -8);
    SetBkMode(hdc, TRANSPARENT);
    DrawText(hdc, text, -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
}

/* The pixel size a picture asks for, or 0 when it asks to be fitted. */
static void picture_size(HDC hdc, METAFILEPICT FAR *mfp, int *w, int *h)
{
    *w = *h = 0;
    if (mfp->xExt > 0 && mfp->yExt > 0) {
        if (mfp->mm == MM_ISOTROPIC || mfp->mm == MM_ANISOTROPIC) {
            *w = MulDiv(mfp->xExt, GetDeviceCaps(hdc, LOGPIXELSX), 2540);
            *h = MulDiv(mfp->yExt, GetDeviceCaps(hdc, LOGPIXELSY), 2540);
        }
    }
}

static void draw_format(HDC hdc, UINT fmt, HANDLE h, const RECT *rc,
                        int sx, int sy, BOOL fit, BOOL paint,
                        int *cx, int *cy)
{
    if (cx) *cx = 0;
    if (cy) *cy = 0;
    if (!h) return;

    switch (fmt) {
    case CF_TEXT:
    case CF_DSPTEXT:
    case CF_OEMTEXT: {
        LPSTR t = (LPSTR)GlobalLock(h);
        HFONT old = 0;

        if (!t) return;
        if (fmt == CF_OEMTEXT)
            old = SelectObject(hdc, GetStockObject(OEM_FIXED_FONT));
        SetBkMode(hdc, TRANSPARENT);
        draw_text_block(hdc, t, rc->left + CLIP_TEXT_X - sx,
                        rc->top + CLIP_TEXT_Y - sy, cx, cy, paint, rc);
        if (old) SelectObject(hdc, old);
        GlobalUnlock(h);
        break;
    }

    case CF_BITMAP:
    case CF_DSPBITMAP: {
        BITMAP bm;
        HDC mem;
        HBITMAP old;

        if (!GetObject(h, sizeof bm, (LPSTR)&bm)) return;
        if (cx) *cx = bm.bmWidth;
        if (cy) *cy = bm.bmHeight;
        if (!paint) return;
        mem = CreateCompatibleDC(hdc);
        old = SelectObject(mem, h);
        if (fit)
            StretchBlt(hdc, rc->left, rc->top, rc->right - rc->left,
                       rc->bottom - rc->top, mem, 0, 0, bm.bmWidth,
                       bm.bmHeight, SRCCOPY);
        else
            BitBlt(hdc, rc->left - sx, rc->top - sy, bm.bmWidth,
                   bm.bmHeight, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
        break;
    }

    case CF_DIB: {
        BITMAPINFOHEADER FAR *bi = (BITMAPINFOHEADER FAR *)GlobalLock(h);
        int ncol, w, ht;
        LPSTR bits;

        if (!bi) return;
        w = (int)bi->biWidth;
        ht = (int)bi->biHeight;
        ncol = bi->biClrUsed ? (int)bi->biClrUsed
             : (bi->biBitCount <= 8 ? 1 << bi->biBitCount : 0);
        bits = (LPSTR)bi + bi->biSize + ncol * 4;
        if (cx) *cx = w;
        if (cy) *cy = ht;
        if (paint) {
            if (fit)
                StretchDIBits(hdc, rc->left, rc->top, rc->right - rc->left,
                              rc->bottom - rc->top, 0, 0, w, ht, bits,
                              (BITMAPINFO FAR *)bi, DIB_RGB_COLORS, SRCCOPY);
            else
                SetDIBitsToDevice(hdc, rc->left - sx, rc->top - sy, w, ht,
                                  0, 0, 0, ht, bits, (BITMAPINFO FAR *)bi,
                                  DIB_RGB_COLORS);
        }
        GlobalUnlock(h);
        break;
    }

    case CF_METAFILEPICT:
    case CF_DSPMETAFILEPICT: {
        METAFILEPICT FAR *mfp = (METAFILEPICT FAR *)GlobalLock(h);
        int w, ht, saved;

        if (!mfp) return;
        picture_size(hdc, mfp, &w, &ht);
        if (cx) *cx = w;
        if (cy) *cy = ht;
        if (paint) {
            saved = SaveDC(hdc);
            if (mfp->mm == MM_ISOTROPIC || mfp->mm == MM_ANISOTROPIC) {
                int vw = (fit || !w) ? rc->right - rc->left : w;
                int vh = (fit || !ht) ? rc->bottom - rc->top : ht;

                SetMapMode(hdc, mfp->mm);
                SetViewportOrg(hdc, rc->left - (fit ? 0 : sx),
                               rc->top - (fit ? 0 : sy));
                SetViewportExt(hdc, vw, vh);
            } else {
                SetMapMode(hdc, mfp->mm);
                SetViewportOrg(hdc, rc->left - sx, rc->top - sy);
            }
            PlayMetaFile(hdc, mfp->hMF);
            RestoreDC(hdc, saved);
        }
        GlobalUnlock(h);
        break;
    }

    default:
        if (paint) draw_unshowable(hdc, rc, fmt);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* The .CLP file                                                       */
/* ------------------------------------------------------------------ */

static void free_handle(UINT fmt, HANDLE h)
{
    if (!h) return;
    switch (fmt) {
    case CF_BITMAP: case CF_DSPBITMAP: case CF_PALETTE:
        DeleteObject(h);
        break;
    case CF_METAFILEPICT: case CF_DSPMETAFILEPICT: {
        METAFILEPICT FAR *m = (METAFILEPICT FAR *)GlobalLock(h);
        if (m) {
            if (m->hMF) DeleteMetaFile(m->hMF);
            GlobalUnlock(h);
        }
        GlobalFree(h);
        break;
    }
    default:
        GlobalFree(h);
        break;
    }
}

static void free_set(struct fmtset *s)
{
    int i;

    for (i = 0; i < s->n; i++) free_handle(s->fmt[i], s->h[i]);
    s->n = 0;
}

/*
 * A format's data as bytes, in the file's shape, in a new global block
 * the caller frees. Zero when there is nothing to write - an owner's
 * display format is only the owner's to draw.
 */
static HANDLE format_bytes(UINT fmt, HANDLE h, DWORD *len)
{
    HANDLE out = 0;
    LPSTR p;

    *len = 0;
    if (!h) return 0;

    switch (fmt) {
    case CF_OWNERDISPLAY:
        return 0;

    case CF_BITMAP:
    case CF_DSPBITMAP: {
        BITMAP bm;
        DWORD bytes;

        if (!GetObject(h, sizeof bm, (LPSTR)&bm)) return 0;
        bytes = (DWORD)bm.bmWidthBytes * bm.bmHeight * bm.bmPlanes;
        if (bytes + sizeof bm > MAX_DATA) return 0;
        out = GlobalAlloc(GMEM_MOVEABLE, bytes + sizeof bm);
        if (!out) return 0;
        p = (LPSTR)GlobalLock(out);
        bm.bmBits = NULL;
        _fmemcpy(p, &bm, sizeof bm);
        GetBitmapBits(h, bytes, p + sizeof bm);
        GlobalUnlock(out);
        *len = bytes + sizeof bm;
        return out;
    }

    case CF_METAFILEPICT:
    case CF_DSPMETAFILEPICT: {
        METAFILEPICT FAR *m = (METAFILEPICT FAR *)GlobalLock(h);
        METAFILEPICT head;
        HANDLE copy, bits;
        DWORD n;

        if (!m) return 0;
        head = *m;
        GlobalUnlock(h);
        copy = CopyMetaFile(head.hMF, NULL);
        if (!copy) return 0;
        bits = GetMetaFileBits(copy);           /* consumes the copy */
        if (!bits) return 0;
        n = GlobalSize(bits);
        if (n + sizeof head > MAX_DATA) { GlobalFree(bits); return 0; }
        out = GlobalAlloc(GMEM_MOVEABLE, n + sizeof head);
        if (out) {
            p = (LPSTR)GlobalLock(out);
            head.hMF = 0;
            _fmemcpy(p, &head, sizeof head);
            _fmemcpy(p + sizeof head, GlobalLock(bits), (size_t)n);
            GlobalUnlock(bits);
            GlobalUnlock(out);
            *len = n + sizeof head;
        }
        GlobalFree(bits);
        return out;
    }

    case CF_PALETTE: {
        WORD count = 0;
        LOGPALETTE FAR *lp;
        DWORD n;

        GetObject(h, sizeof count, (LPSTR)&count);
        if (!count) return 0;
        n = 4 + (DWORD)count * 4;
        out = GlobalAlloc(GMEM_MOVEABLE, n);
        if (!out) return 0;
        lp = (LOGPALETTE FAR *)GlobalLock(out);
        lp->palVersion = 0x300;
        lp->palNumEntries = count;
        GetPaletteEntries(h, 0, count, lp->palPalEntry);
        GlobalUnlock(out);
        *len = n;
        return out;
    }

    default: {
        DWORD n = GlobalSize(h);

        if (!n || n > MAX_DATA) return 0;
        out = GlobalAlloc(GMEM_MOVEABLE, n);
        if (!out) return 0;
        _fmemcpy(GlobalLock(out), GlobalLock(h), (size_t)n);
        GlobalUnlock(h);
        GlobalUnlock(out);
        *len = n;
        return out;
    }
    }
}

/* Bytes out of a file back into the handle the format is held as. */
static HANDLE format_handle(UINT fmt, HANDLE data, DWORD len)
{
    LPSTR p;
    HANDLE h = 0;

    switch (fmt) {
    case CF_BITMAP:
    case CF_DSPBITMAP: {
        BITMAP bm;

        if (len < sizeof bm) break;
        p = (LPSTR)GlobalLock(data);
        _fmemcpy(&bm, p, sizeof bm);
        h = CreateBitmap(bm.bmWidth, bm.bmHeight, bm.bmPlanes,
                         bm.bmBitsPixel, p + sizeof bm);
        GlobalUnlock(data);
        break;
    }

    case CF_METAFILEPICT:
    case CF_DSPMETAFILEPICT: {
        METAFILEPICT head;
        HANDLE bits;
        HMETAFILE mf;

        if (len <= sizeof head) break;
        p = (LPSTR)GlobalLock(data);
        _fmemcpy(&head, p, sizeof head);
        bits = GlobalAlloc(GMEM_MOVEABLE, len - sizeof head);
        if (bits) {
            _fmemcpy(GlobalLock(bits), p + sizeof head,
                     (size_t)(len - sizeof head));
            GlobalUnlock(bits);
        }
        GlobalUnlock(data);
        if (!bits) break;
        mf = SetMetaFileBits(bits);
        if (!mf) { GlobalFree(bits); break; }
        h = GlobalAlloc(GMEM_MOVEABLE, sizeof head);
        if (!h) { DeleteMetaFile(mf); break; }
        head.hMF = mf;
        _fmemcpy(GlobalLock(h), &head, sizeof head);
        GlobalUnlock(h);
        break;
    }

    case CF_PALETTE:
        h = CreatePalette((LOGPALETTE FAR *)GlobalLock(data));
        GlobalUnlock(data);
        break;

    default:
        return data;            /* the block IS the handle */
    }

    GlobalFree(data);
    return h;
}

static BOOL read_exact(HFILE f, void FAR *buf, UINT n)
{
    return _lread(f, buf, n) == n;
}

/* A .CLP file into handles. FALSE when it is not one. */
static BOOL read_clp(const char *path, struct fmtset *s)
{
    OFSTRUCT of;
    HFILE f;
    WORD id, count, i;
    char entry[CLP_ENTRY];

    s->n = 0;
    f = OpenFile(path, &of, OF_READ);
    if (f == HFILE_ERROR) return FALSE;
    if (!read_exact(f, &id, 2) || id != CLP_ID ||
        !read_exact(f, &count, 2)) {
        _lclose(f);
        return FALSE;
    }

    for (i = 0; i < count && s->n < MAX_FMTS; i++) {
        UINT fmt;
        DWORD len, off;
        HANDLE data;

        _llseek(f, 4L + (long)i * CLP_ENTRY, 0);
        if (!read_exact(f, entry, CLP_ENTRY)) break;
        fmt = *(WORD *)entry;
        len = *(DWORD *)(entry + 2);
        off = *(DWORD *)(entry + 6);
        entry[CLP_ENTRY - 1] = 0;
        if (fmt >= 0xC000) fmt = RegisterClipboardFormat(entry + 10);
        if (!len || len > MAX_DATA || !fmt) continue;

        data = GlobalAlloc(GMEM_MOVEABLE, len);
        if (!data) continue;
        _llseek(f, (long)off, 0);
        if (_lread(f, GlobalLock(data), (UINT)len) != (UINT)len) {
            GlobalUnlock(data);
            GlobalFree(data);
            continue;
        }
        GlobalUnlock(data);
        data = format_handle(fmt, data, len);
        if (!data) continue;
        s->fmt[s->n] = fmt;
        s->h[s->n] = data;
        s->n++;
    }
    _lclose(f);
    return s->n > 0;
}

/* What is on the clipboard, into a .CLP file. FALSE on any failure. */
static BOOL write_clp(const char *path)
{
    OFSTRUCT of;
    HFILE f;
    UINT have[MAX_FMTS];
    WORD n = 0, i, written = 0;
    DWORD off;
    BOOL ok = TRUE;

    if (!OpenClipboard(g_frame)) { message(209, MB_OK); return FALSE; }
    {
        UINT fm = 0;
        while ((fm = EnumClipboardFormats(fm)) != 0 && n < MAX_FMTS)
            if (fm != CF_OWNERDISPLAY) have[n++] = fm;
    }

    f = OpenFile(path, &of, OF_CREATE | OF_WRITE);
    if (f == HFILE_ERROR) { CloseClipboard(); return FALSE; }

    off = 4L + (DWORD)n * CLP_ENTRY;
    _llseek(f, (long)off, 0);
    for (i = 0; i < n; i++) {
        char entry[CLP_ENTRY];
        DWORD len = 0;
        HANDLE b = format_bytes(have[i], GetClipboardData(have[i]), &len);

        if (!b) continue;
        if (_lwrite(f, GlobalLock(b), (UINT)len) != (UINT)len) ok = FALSE;
        GlobalUnlock(b);
        GlobalFree(b);

        _fmemset(entry, 0, sizeof entry);
        *(WORD *)entry = (WORD)have[i];
        *(DWORD *)(entry + 2) = len;
        *(DWORD *)(entry + 6) = off;
        if (have[i] >= 0xC000)
            GetClipboardFormatName(have[i], entry + 10, CLP_NAME);
        _llseek(f, 4L + (long)written * CLP_ENTRY, 0);
        if (_lwrite(f, entry, CLP_ENTRY) != CLP_ENTRY) ok = FALSE;
        written++;
        off += len;
        _llseek(f, (long)off, 0);
    }
    CloseClipboard();

    {
        WORD head[2];
        head[0] = CLP_ID;
        head[1] = written;
        _llseek(f, 0L, 0);
        if (_lwrite(f, (LPSTR)head, 4) != 4) ok = FALSE;
    }
    _lclose(f);
    return ok && written;
}

/* A set onto the clipboard. The handles become the clipboard's. */
static BOOL set_clipboard(struct fmtset *s)
{
    int i;

    if (!OpenClipboard(g_frame)) { message(209, MB_OK); return FALSE; }
    EmptyClipboard();
    for (i = 0; i < s->n; i++) SetClipboardData(s->fmt[i], s->h[i]);
    CloseClipboard();
    s->n = 0;
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* The Local ClipBook's pages                                          */
/* ------------------------------------------------------------------ */

static void ini_path(char *out)
{
    path_of("CLIPBOOK.INI", out);
}

static void load_pages(void)
{
    char ini[160], key[16], val[80];
    int n, i;

    ini_path(ini);
    n = GetPrivateProfileInt("Pages", "Count", 0, ini);
    g_npages = 0;
    for (i = 1; i <= n && g_npages < MAX_PAGES; i++) {
        char *comma;

        wsprintf(key, "Page%d", i);
        GetPrivateProfileString("Pages", key, "", val, sizeof val, ini);
        comma = strchr(val, ',');
        if (!comma) continue;
        *comma = 0;
        copy_n(g_pages[g_npages].file, val, sizeof g_pages[0].file);
        copy_n(g_pages[g_npages].name, comma + 1, sizeof g_pages[0].name);
        g_npages++;
    }
}

static void save_pages(void)
{
    char ini[160], key[16], val[80];
    int i;

    ini_path(ini);
    WritePrivateProfileString("Pages", NULL, NULL, ini);
    wsprintf(val, "%d", g_npages);
    WritePrivateProfileString("Pages", "Count", val, ini);
    for (i = 0; i < g_npages; i++) {
        wsprintf(key, "Page%d", i + 1);
        wsprintf(val, "%s,%s", (LPSTR)g_pages[i].file,
                 (LPSTR)g_pages[i].name);
        WritePrivateProfileString("Pages", key, val, ini);
    }
}

/* A file name no page has: CBK0001.CLP upwards. */
static BOOL new_page_file(char *out)
{
    int n, i;

    for (n = 1; n < 10000; n++) {
        BOOL used = FALSE;

        wsprintf(out, "CBK%04d.CLP", n);
        for (i = 0; i < g_npages; i++)
            if (!lstrcmpi(g_pages[i].file, out)) used = TRUE;
        if (!used) return TRUE;
    }
    return FALSE;
}

static void drop_pageset(void)
{
    free_set(&g_pageset);
    g_pageset_of = -1;
}

static struct fmtset *page_set(int index)
{
    char path[160];

    if (index < 0 || index >= g_npages) return NULL;
    if (g_pageset_of == index) return &g_pageset;
    drop_pageset();
    path_of(g_pages[index].file, path);
    if (!read_clp(path, &g_pageset)) return NULL;
    g_pageset_of = index;
    return &g_pageset;
}

/* ------------------------------------------------------------------ */
/* Keeping the menu, the toolbar and the status line true              */
/* ------------------------------------------------------------------ */

static void status_update(void);
static void book_layout(void);

static void tool_set(int i, BOOL on, BOOL checked)
{
    if (g_tool_on[i] != on || g_tool_checked[i] != checked) {
        RECT r;

        g_tool_on[i] = on;
        g_tool_checked[i] = checked;
        if (g_tool) {
            r.left = tool_x[i];
            r.top = TB_TOP;
            r.right = r.left + TB_BTN_W;
            r.bottom = r.top + TB_BTN_H;
            InvalidateRect(g_tool, &r, FALSE);
        }
    }
}

static void enable(HMENU m, UINT id, BOOL on)
{
    EnableMenuItem(m, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
}

static void check(HMENU m, UINT id, BOOL on)
{
    CheckMenuItem(m, id, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
}

/*
 * Which commands make sense now, decided once and applied to both the
 * menu and the toolbar so that the two cannot disagree. The real one
 * greys Copy with the Clipboard window active and leaves Paste on, and
 * shows Full Page checked and greyed there - a Clipboard has one page.
 */
static void update_ui(void)
{
    HMENU m = GetMenu(g_frame);
    int kind = kind_of(active_child());
    BOOL clip_has = CountClipboardFormats() > 0;
    BOOL page = (kind == KIND_BOOK && g_sel >= 0 && g_sel < g_npages);

    BOOL copy = page;
    BOOL paste = clip_has && g_bookwnd != 0;
    BOOL del = (kind == KIND_CLIP && clip_has) || page;
    BOOL views = (kind == KIND_BOOK);

    if (m) {
        enable(m, IDM_COPY, copy);
        enable(m, IDM_PASTE, paste);
        enable(m, IDM_DELETE, del);
        enable(m, IDM_OPEN, kind == KIND_CLIP);
        enable(m, IDM_SAVEAS, kind == KIND_CLIP && clip_has);
        enable(m, IDM_SHARE, FALSE);
        enable(m, IDM_UNSHARE, FALSE);
        enable(m, IDM_CONNECT, FALSE);
        enable(m, IDM_DISCONNECT, FALSE);
        enable(m, IDM_TOC, views);
        enable(m, IDM_THUMBS, views);
        /* The real one: enabled and ticked on the MENU with the Clipboard
           active, greyed on the toolbar. Both photographed. */
        enable(m, IDM_FULLPAGE, !views || page);
        check(m, IDM_TOC, views && g_view == VIEW_TOC);
        check(m, IDM_THUMBS, views && g_view == VIEW_THUMBS);
        check(m, IDM_FULLPAGE, !views || g_view == VIEW_PAGE);
        check(m, IDM_TOOLBAR, g_show_tool);
        check(m, IDM_STATUSBAR, g_show_status);
    }

    tool_set(0, copy, FALSE);
    tool_set(1, paste, FALSE);
    tool_set(2, del, FALSE);
    tool_set(3, views, views && g_view == VIEW_TOC);
    tool_set(4, views, views && g_view == VIEW_THUMBS);
    tool_set(5, views && page, !views || g_view == VIEW_PAGE);
    status_update();
}

/*
 * The formats on the View menu, after Default Format, rebuilt each time
 * the menu opens because what is on the clipboard changes underneath
 * it. Only while the Clipboard window is active, as the real one does.
 */
static void build_view_menu(void)
{
    HMENU bar = GetMenu(g_frame);
    HMENU view = bar ? GetSubMenu(bar, POPUP_VIEW) : 0;
    UINT have[MAX_FMTS];
    int n, i;
    char text[80];

    if (!view) return;
    while (GetMenuItemCount(view) > VIEW_BASE_ITEMS)
        DeleteMenu(view, VIEW_BASE_ITEMS, MF_BYPOSITION);
    g_nview_fmts = 0;

    if (kind_of(active_child()) != KIND_CLIP) return;
    n = clip_formats(have, MAX_FMTS);
    if (!n) return;

    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    str(34, text, sizeof text);
    AppendMenu(view, MF_STRING | (g_clip_fmt ? 0 : MF_CHECKED),
               IDM_DEFFMT, text);
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    for (i = 0; i < n; i++) {
        UINT flags = MF_STRING;

        format_name(have[i], text, sizeof text);
        if (!displayable(have[i])) flags |= MF_GRAYED;
        if (g_clip_fmt == have[i]) flags |= MF_CHECKED;
        AppendMenu(view, flags, IDM_FMT0 + i, text);
        g_view_fmts[g_nview_fmts++] = have[i];
    }
}

/* ------------------------------------------------------------------ */
/* Scrolling                                                           */
/* ------------------------------------------------------------------ */

static void set_bars(HWND h, int kind)
{
    RECT rc;
    int w, ht;

    GetClientRect(h, &rc);
    w = rc.right;
    ht = rc.bottom;
    if (g_sx[kind] > g_cx[kind] - w) g_sx[kind] = g_cx[kind] - w;
    if (g_sy[kind] > g_cy[kind] - ht) g_sy[kind] = g_cy[kind] - ht;
    if (g_sx[kind] < 0) g_sx[kind] = 0;
    if (g_sy[kind] < 0) g_sy[kind] = 0;
    SetScrollRange(h, SB_HORZ, 0, g_cx[kind] > w ? g_cx[kind] - w : 0,
                   FALSE);
    SetScrollPos(h, SB_HORZ, g_sx[kind], TRUE);
    SetScrollRange(h, SB_VERT, 0, g_cy[kind] > ht ? g_cy[kind] - ht : 0,
                   FALSE);
    SetScrollPos(h, SB_VERT, g_sy[kind], TRUE);
}

/* What the window shows, measured, and its bars set from it. */
static void measure(HWND h)
{
    int kind = kind_of(h);
    HDC hdc;
    RECT rc;

    if (kind < 0 || IsIconic(h)) return;
    g_cx[kind] = g_cy[kind] = 0;
    hdc = GetDC(h);
    GetClientRect(h, &rc);

    if (kind == KIND_CLIP) {
        UINT have[MAX_FMTS], fmt;
        int n = clip_formats(have, MAX_FMTS);

        fmt = g_clip_fmt ? g_clip_fmt : default_format(have, n);
        if (fmt && OpenClipboard(g_frame)) {
            draw_format(hdc, fmt, GetClipboardData(fmt), &rc, 0, 0,
                        FALSE, FALSE, &g_cx[kind], &g_cy[kind]);
            CloseClipboard();
        }
    } else if (g_view == VIEW_PAGE) {
        struct fmtset *s = page_set(g_sel);

        if (s && s->n) {
            UINT fmt = default_format(s->fmt, s->n);
            int i;

            for (i = 0; i < s->n; i++)
                if (s->fmt[i] == fmt)
                    draw_format(hdc, fmt, s->h[i], &rc, 0, 0, FALSE,
                                FALSE, &g_cx[kind], &g_cy[kind]);
        }
    } else if (g_view == VIEW_THUMBS) {
        int per = rc.right / THUMB_CELL_W;
        if (per < 1) per = 1;
        g_cy[kind] = ((g_npages + per - 1) / per) * THUMB_CELL_H;
    }

    ReleaseDC(h, hdc);
    set_bars(h, kind);
}

static void scroll(HWND h, int bar, WPARAM code, int thumb)
{
    int kind = kind_of(h);
    RECT rc;
    int *pos, page, line, old;

    if (kind < 0) return;
    GetClientRect(h, &rc);
    pos = (bar == SB_VERT) ? &g_sy[kind] : &g_sx[kind];
    page = (bar == SB_VERT) ? rc.bottom : rc.right;
    line = (bar == SB_VERT) ? 13 : 8;
    old = *pos;

    switch (code) {
    case SB_LINEUP:        *pos -= line; break;
    case SB_LINEDOWN:      *pos += line; break;
    case SB_PAGEUP:        *pos -= page; break;
    case SB_PAGEDOWN:      *pos += page; break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK:    *pos = thumb; break;
    case SB_TOP:           *pos = 0;     break;
    case SB_BOTTOM:        *pos = 0x7FFF; break;
    default: return;
    }
    set_bars(h, kind);
    if (*pos != old) InvalidateRect(h, NULL, TRUE);
}

/* ------------------------------------------------------------------ */
/* The toolbar                                                         */
/* ------------------------------------------------------------------ */

/* The pictures, read once out of our own bitmap resource. */
static void load_glyphs(void)
{
    HBITMAP bm = LoadBitmap(g_inst, "CB_TOOL");
    HDC screen, mem;
    HBITMAP old;
    int i, x, y;

    if (!bm) return;
    screen = GetDC(0);
    mem = CreateCompatibleDC(screen);
    old = SelectObject(mem, bm);
    for (i = 0; i < NTOOLS; i++)
        for (y = 0; y < GLYPH_H; y++)
            for (x = 0; x < GLYPH_W; x++) {
                COLORREF c = GetPixel(mem, i * GLYPH_W + x, y);
                g_glyph[i][y][x] = c == RGB(0, 0, 0) ? 0
                                 : c == RGB(255, 255, 255) ? 1 : 2;
            }
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(0, screen);
    DeleteObject(bm);
}

static void hline(HDC hdc, int x, int y, int w, HBRUSH b)
{
    RECT r;
    r.left = x; r.top = y; r.right = x + w; r.bottom = y + 1;
    FillRect(hdc, &r, b);
}

static void vline(HDC hdc, int x, int y, int h, HBRUSH b)
{
    RECT r;
    r.left = x; r.top = y; r.right = x + 1; r.bottom = y + h;
    FillRect(hdc, &r, b);
}

static void draw_glyph(HDC hdc, int i, int x, int y, BOOL on)
{
    int gx, gy;

    if (on) {
        for (gy = 0; gy < GLYPH_H; gy++)
            for (gx = 0; gx < GLYPH_W; gx++)
                if (g_glyph[i][gy][gx] != 2)
                    SetPixel(hdc, x + gx, y + gy,
                             g_glyph[i][gy][gx] ? RGB(255, 255, 255)
                                                : RGB(0, 0, 0));
        return;
    }

    /* Embossed: white one down and right of the ink, then the ink in
       shadow grey - measured off the real one's disabled buttons. */
    for (gy = 0; gy < GLYPH_H; gy++)
        for (gx = 0; gx < GLYPH_W; gx++)
            if (g_glyph[i][gy][gx] == 0)
                SetPixel(hdc, x + gx + 1, y + gy + 1, RGB(255, 255, 255));
    for (gy = 0; gy < GLYPH_H; gy++)
        for (gx = 0; gx < GLYPH_W; gx++)
            if (g_glyph[i][gy][gx] == 0)
                SetPixel(hdc, x + gx, y + gy, RGB(128, 128, 128));
}

static void draw_button(HDC hdc, int i)
{
    HBRUSH black = GetStockObject(BLACK_BRUSH);
    HBRUSH white = GetStockObject(WHITE_BRUSH);
    HBRUSH face = CreateSolidBrush(RGB(192, 192, 192));
    HBRUSH shadow = CreateSolidBrush(RGB(128, 128, 128));
    int x = tool_x[i], y = TB_TOP;
    BOOL flat = g_tool_checked[i] || (g_tool_down == i && g_tool_hot == i);
    RECT r;

    r.left = x + 1; r.top = y + 1;
    r.right = x + TB_BTN_W - 1; r.bottom = y + TB_BTN_H - 1;
    FillRect(hdc, &r, face);

    /* The outline, its corners cut. */
    hline(hdc, x + 1, y, TB_BTN_W - 2, black);
    hline(hdc, x + 1, y + TB_BTN_H - 1, TB_BTN_W - 2, black);
    vline(hdc, x, y + 1, TB_BTN_H - 2, black);
    vline(hdc, x + TB_BTN_W - 1, y + 1, TB_BTN_H - 2, black);

    if (!flat) {
        hline(hdc, x + 1, y + 1, TB_BTN_W - 3, white);
        vline(hdc, x + 1, y + 1, TB_BTN_H - 3, white);
        vline(hdc, x + TB_BTN_W - 2, y + 1, TB_BTN_H - 2, shadow);
        vline(hdc, x + TB_BTN_W - 3, y + 2, TB_BTN_H - 3, shadow);
        hline(hdc, x + 1, y + TB_BTN_H - 2, TB_BTN_W - 2, shadow);
        hline(hdc, x + 2, y + TB_BTN_H - 3, TB_BTN_W - 3, shadow);
    }

    draw_glyph(hdc, i, x + GLYPH_X + (flat ? 1 : 0),
               y + GLYPH_Y + (flat ? 1 : 0), g_tool_on[i]);

    DeleteObject(face);
    DeleteObject(shadow);
}

static int tool_at(int x, int y)
{
    int i;

    if (y < TB_TOP || y >= TB_TOP + TB_BTN_H) return -1;
    for (i = 0; i < NTOOLS; i++)
        if (x >= tool_x[i] && x < tool_x[i] + TB_BTN_W) return i;
    return -1;
}

long FAR PASCAL _export ToolWndProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc;
        HBRUSH face;
        int i;

        BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &rc);
        face = CreateSolidBrush(RGB(192, 192, 192));
        rc.bottom = TB_HEIGHT - 1;
        FillRect(ps.hdc, &rc, face);
        DeleteObject(face);
        hline(ps.hdc, 0, TB_HEIGHT - 1, rc.right, GetStockObject(BLACK_BRUSH));
        for (i = 0; i < NTOOLS; i++) draw_button(ps.hdc, i);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int i = tool_at((int)(short)LOWORD(lp), (int)(short)HIWORD(lp));

        if (i < 0 || !g_tool_on[i]) return 0;
        g_tool_down = g_tool_hot = i;
        SetCapture(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g_tool_down >= 0) {
            int hot = tool_at((int)(short)LOWORD(lp),
                              (int)(short)HIWORD(lp));
            hot = (hot == g_tool_down) ? hot : -1;
            if (hot != g_tool_hot) {
                g_tool_hot = hot;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_tool_down >= 0) {
            int i = g_tool_down;
            BOOL fire = (g_tool_hot == i);

            g_tool_down = g_tool_hot = -1;
            ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (fire && g_tool_on[i])
                PostMessage(g_frame, WM_COMMAND, tool_cmd[i], 0L);
        }
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* The status line                                                     */
/* ------------------------------------------------------------------ */

static void pane(HDC hdc, int x, int w, const char *text, HBRUSH shadow)
{
    RECT r;

    hline(hdc, x, SB_PANE_TOP, w, shadow);
    vline(hdc, x, SB_PANE_TOP, SB_PANE_H, shadow);
    r.left = x + SB_TEXT_DX;
    r.top = SB_TEXT_DY;
    r.right = x + w;
    r.bottom = SB_HEIGHT;
    DrawText(hdc, text, -1, &r, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
}

static void status_text(char *one, char *two, int n)
{
    HWND a = active_child();
    int kind = kind_of(a);

    one[0] = two[0] = 0;
    if (a) GetWindowText(a, one, n);
    if (kind == KIND_BOOK) {
        char f[40];

        if (g_view == VIEW_PAGE && g_sel >= 0) {
            str(43, f, sizeof f);
            wsprintf(two, f, g_sel + 1, g_npages);
        } else if (g_npages == 1) {
            str(41, two, n);
        } else {
            str(42, f, sizeof f);
            wsprintf(two, f, g_npages);
        }
    }
}

long FAR PASCAL _export StatusWndProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT rc;
        HBRUSH face, shadow;
        HFONT old;

        BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &rc);
        face = CreateSolidBrush(RGB(192, 192, 192));
        shadow = CreateSolidBrush(RGB(128, 128, 128));
        FillRect(ps.hdc, &rc, face);
        hline(ps.hdc, 0, 0, rc.right, GetStockObject(WHITE_BRUSH));
        SetBkMode(ps.hdc, TRANSPARENT);
        old = SelectObject(ps.hdc, GetStockObject(SYSTEM_FONT));

        if (g_help[0]) {
            /* MenuHelp's simple mode: one line, no panes. Measured. */
            TextOut(ps.hdc, SB_SIMPLE_X, SB_TEXT_DY, g_help,
                    lstrlen(g_help));
        } else {
            char one[64], two[64];

            status_text(one, two, sizeof one);
            pane(ps.hdc, SB_PANE1_X, SB_PANE1_W, one, shadow);
            pane(ps.hdc, SB_PANE1_X + SB_PANE1_W + SB_PANE_GAP,
                 SB_PANE2_W, two, shadow);
        }

        SelectObject(ps.hdc, old);
        DeleteObject(face);
        DeleteObject(shadow);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

static void status_update(void)
{
    if (g_status) InvalidateRect(g_status, NULL, FALSE);
}

/*
 * WM_MENUSELECT, which is the whole of COMMCTRL's MenuHelp: a popup is
 * described by its position, a command by its id, a format by its name
 * and a window by its title. A close says 0xFFFF and puts the panes
 * back.
 */
static void menu_help(WPARAM wp, LPARAM lp)
{
    UINT flags = LOWORD(lp);
    HMENU in = (HMENU)HIWORD(lp);
    char text[160], name[80];

    g_help[0] = 0;
    if (flags == 0xFFFF && !in) {
        status_update();
        return;
    }

    if (flags & MF_SYSMENU) {
        lstrcpy(g_help, " ");
    } else if (flags & MF_POPUP) {
        HMENU bar = GetMenu(g_frame);
        int i, n = bar ? GetMenuItemCount(bar) : 0;

        for (i = 0; i < n; i++)
            if (GetSubMenu(bar, i) == (HMENU)wp) {
                str(MENU_HELP_POPUP + i, g_help, sizeof g_help);
                break;
            }
    } else if (wp >= IDM_FMT0 && wp < IDM_FMT0 + (UINT)g_nview_fmts) {
        format_name(g_view_fmts[wp - IDM_FMT0], text, sizeof text);
        strip_amp(text, name, sizeof name);
        str(31, text, sizeof text);
        wsprintf(g_help, text, (LPSTR)name);
    } else if (wp >= IDM_FIRSTCHILD) {
        GetMenuString(in, wp, text, sizeof text, MF_BYCOMMAND);
        strip_amp(text, name, sizeof name);
        /* The Window menu numbers its items, "1 Clipboard". */
        str(32, text, sizeof text);
        wsprintf(g_help, text,
                 (LPSTR)(name[0] && name[1] == ' ' ? name + 2 : name));
    } else if (wp) {
        str(MENU_HELP_CMD + wp, g_help, sizeof g_help);
    }
    if (!g_help[0]) lstrcpy(g_help, " ");
    status_update();
}

/* ------------------------------------------------------------------ */
/* The two document windows                                           */
/* ------------------------------------------------------------------ */

static void draw_page_glyph(HDC hdc, int x, int y, BOOL sel)
{
    HBRUSH white = GetStockObject(WHITE_BRUSH);
    HBRUSH black = GetStockObject(BLACK_BRUSH);
    RECT r;

    r.left = x + 2; r.top = y + 1; r.right = x + 12; r.bottom = y + 15;
    (void)sel;
    FillRect(hdc, &r, white);
    FrameRect(hdc, &r, black);
    hline(hdc, x + 4, y + 4, 6, black);
    hline(hdc, x + 4, y + 7, 6, black);
    hline(hdc, x + 4, y + 10, 4, black);
}

static void thumb_rect(int i, int per, int sy, RECT *cell)
{
    cell->left = (i % per) * THUMB_CELL_W;
    cell->top = (i / per) * THUMB_CELL_H - sy;
    cell->right = cell->left + THUMB_CELL_W;
    cell->bottom = cell->top + THUMB_CELL_H;
}

static void paint_thumbs(HWND h, HDC hdc)
{
    RECT rc;
    int per, i;
    TEXTMETRIC tm;

    GetClientRect(h, &rc);
    per = rc.right / THUMB_CELL_W;
    if (per < 1) per = 1;
    GetTextMetrics(hdc, &tm);

    for (i = 0; i < g_npages; i++) {
        RECT cell, pic, cap;
        struct fmtset s;
        char path[160];

        thumb_rect(i, per, g_sy[KIND_BOOK], &cell);
        if (cell.bottom < 0 || cell.top > rc.bottom) continue;
        pic.left = cell.left + (THUMB_CELL_W - THUMB_PIC_W) / 2;
        pic.top = cell.top + 6;
        pic.right = pic.left + THUMB_PIC_W;
        pic.bottom = pic.top + THUMB_PIC_H;

        FrameRect(hdc, &pic, GetStockObject(BLACK_BRUSH));
        InflateRect(&pic, -1, -1);
        path_of(g_pages[i].file, path);
        if (read_clp(path, &s)) {
            UINT fmt = default_format(s.fmt, s.n);
            int j, saved = SaveDC(hdc);

            IntersectClipRect(hdc, pic.left, pic.top, pic.right, pic.bottom);
            for (j = 0; j < s.n; j++)
                if (s.fmt[j] == fmt)
                    draw_format(hdc, fmt, s.h[j], &pic, 0, 0,
                                fmt != CF_TEXT && fmt != CF_OEMTEXT &&
                                fmt != CF_DSPTEXT, TRUE, NULL, NULL);
            RestoreDC(hdc, saved);
            free_set(&s);
        }

        cap.left = cell.left + 2;
        cap.right = cell.right - 2;
        cap.top = pic.bottom + 4;
        cap.bottom = cap.top + tm.tmHeight;
        if (i == g_sel) {
            DWORD ext = GetTextExtent(hdc, g_pages[i].name,
                                      lstrlen(g_pages[i].name));
            RECT hi = cap;
            int w = LOWORD(ext) + 4;

            if (w < cap.right - cap.left) {
                hi.left = cap.left + (cap.right - cap.left - w) / 2;
                hi.right = hi.left + w;
            }
            fill_sys(hdc, &hi, COLOR_HIGHLIGHT);
            SetTextColor(hdc, GetSysColor(COLOR_HIGHLIGHTTEXT));
        } else {
            SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
        }
        SetBkMode(hdc, TRANSPARENT);
        DrawText(hdc, g_pages[i].name, -1, &cap,
                 DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
}

static void paint_child(HWND h, HDC hdc)
{
    int kind = kind_of(h);
    RECT rc;

    GetClientRect(h, &rc);
    if (kind == KIND_CLIP) {
        UINT have[MAX_FMTS], fmt;
        int n = clip_formats(have, MAX_FMTS);

        fmt = g_clip_fmt ? g_clip_fmt : default_format(have, n);
        if (!fmt) return;
        if (!OpenClipboard(g_frame)) return;
        {
            HANDLE d = GetClipboardData(fmt);

            if (d)
                draw_format(hdc, fmt, d, &rc, g_sx[kind], g_sy[kind],
                            FALSE, TRUE, NULL, NULL);
            else {
                char text[160];
                RECT r = rc;
                str(208, text, sizeof text);
                InflateRect(&r, -8, -8);
                DrawText(hdc, text, -1, &r, DT_CENTER | DT_WORDBREAK);
            }
        }
        CloseClipboard();
    } else if (kind == KIND_BOOK) {
        if (g_view == VIEW_THUMBS) {
            paint_thumbs(h, hdc);
        } else if (g_view == VIEW_PAGE) {
            struct fmtset *s = page_set(g_sel);

            if (s) {
                UINT fmt = default_format(s->fmt, s->n);
                int i;

                for (i = 0; i < s->n; i++)
                    if (s->fmt[i] == fmt)
                        draw_format(hdc, fmt, s->h[i], &rc, g_sx[kind],
                                    g_sy[kind], FALSE, TRUE, NULL, NULL);
            }
        }
    }
}

static void list_fill(void)
{
    int i;

    if (!g_list) return;
    SendMessage(g_list, WM_SETREDRAW, FALSE, 0L);
    SendMessage(g_list, LB_RESETCONTENT, 0, 0L);
    for (i = 0; i < g_npages; i++)
        SendMessage(g_list, LB_ADDSTRING, 0, (LONG)(LPSTR)g_pages[i].name);
    SendMessage(g_list, LB_SETCURSEL, g_sel, 0L);
    SendMessage(g_list, WM_SETREDRAW, TRUE, 0L);
    InvalidateRect(g_list, NULL, TRUE);
}

static void book_layout(void)
{
    RECT rc;

    if (!g_bookwnd || !g_list) return;
    GetClientRect(g_bookwnd, &rc);
    if (g_view == VIEW_TOC && !IsIconic(g_bookwnd)) {
        MoveWindow(g_list, 0, 0, rc.right, rc.bottom, TRUE);
        ShowWindow(g_list, SW_SHOW);
        SetScrollRange(g_bookwnd, SB_HORZ, 0, 0, FALSE);
        SetScrollRange(g_bookwnd, SB_VERT, 0, 0, TRUE);
    } else {
        ShowWindow(g_list, SW_HIDE);
        measure(g_bookwnd);
    }
}

static void set_view(int v)
{
    if (v == VIEW_PAGE && (g_sel < 0 || g_sel >= g_npages)) return;
    g_view = v;
    g_sx[KIND_BOOK] = g_sy[KIND_BOOK] = 0;
    book_layout();
    if (g_view == VIEW_TOC && g_list) SetFocus(g_list);
    else if (g_bookwnd) SetFocus(g_bookwnd);
    InvalidateRect(g_bookwnd, NULL, TRUE);
    update_ui();
}

static void select_page(int i)
{
    if (i < 0 || i >= g_npages) return;
    if (i != g_sel) {
        g_sel = i;
        if (g_list) SendMessage(g_list, LB_SETCURSEL, i, 0L);
        if (g_view != VIEW_TOC) {
            g_sx[KIND_BOOK] = g_sy[KIND_BOOK] = 0;
            measure(g_bookwnd);
            InvalidateRect(g_bookwnd, NULL, TRUE);
        }
    }
    update_ui();
}

long FAR PASCAL _export ChildWndProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    int kind = kind_of(hwnd);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;

        BeginPaint(hwnd, &ps);
        if (IsIconic(hwnd))
            DrawIcon(ps.hdc, 0, 0,
                     kind == KIND_BOOK ? g_icon_book : g_icon_clip);
        else
            paint_child(hwnd, ps.hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SIZE:
        if (kind == KIND_BOOK) book_layout();
        else measure(hwnd);
        break;

    case WM_HSCROLL:
    case WM_VSCROLL:
        scroll(hwnd, msg == WM_VSCROLL ? SB_VERT : SB_HORZ, wp,
               (int)(short)LOWORD(lp));
        return 0;

    case WM_MDIACTIVATE:
        if (wp) {
            if (kind == KIND_BOOK && g_view == VIEW_TOC && g_list)
                SetFocus(g_list);
        }
        update_ui();
        break;

    case WM_SETFOCUS:
        if (kind == KIND_BOOK && g_view == VIEW_TOC && g_list
            && IsWindowVisible(g_list))
            SetFocus(g_list);
        break;

    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT FAR *mi = (MEASUREITEMSTRUCT FAR *)lp;
        mi->itemHeight = TOC_ITEM_H;
        return TRUE;
    }

    case WM_DRAWITEM: {
        DRAWITEMSTRUCT FAR *di = (DRAWITEMSTRUCT FAR *)lp;
        RECT r = di->rcItem;
        BOOL sel = (di->itemState & ODS_SELECTED) != 0;
        int i = (int)di->itemID;

        fill_sys(di->hDC, &r, sel ? COLOR_HIGHLIGHT : COLOR_WINDOW);
        if (i < 0 || i >= g_npages) return TRUE;
        draw_page_glyph(di->hDC, r.left + 2, r.top + 1, sel);
        SetBkMode(di->hDC, TRANSPARENT);
        SetTextColor(di->hDC, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT
                                              : COLOR_WINDOWTEXT));
        r.left += 22;
        DrawText(di->hDC, g_pages[i].name, -1, &r,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        return TRUE;
    }

    case WM_COMMAND:
        if (g_list && (HWND)LOWORD(lp) == g_list) {
            if (HIWORD(lp) == LBN_SELCHANGE)
                select_page((int)SendMessage(g_list, LB_GETCURSEL, 0, 0L));
            else if (HIWORD(lp) == LBN_DBLCLK)
                set_view(VIEW_PAGE);
            return 0;
        }
        break;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (kind == KIND_BOOK && g_view == VIEW_THUMBS) {
            RECT rc;
            int per, x = (int)(short)LOWORD(lp), y = (int)(short)HIWORD(lp);
            int col, row, i;

            GetClientRect(hwnd, &rc);
            per = rc.right / THUMB_CELL_W;
            if (per < 1) per = 1;
            col = x / THUMB_CELL_W;
            row = (y + g_sy[KIND_BOOK]) / THUMB_CELL_H;
            i = row * per + col;
            SetFocus(hwnd);
            if (col < per && i < g_npages) {
                select_page(i);
                InvalidateRect(hwnd, NULL, TRUE);
                if (msg == WM_LBUTTONDBLCLK) set_view(VIEW_PAGE);
            }
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (kind == KIND_BOOK && g_view == VIEW_THUMBS && g_npages) {
            RECT rc;
            int per, i = g_sel < 0 ? 0 : g_sel;

            GetClientRect(hwnd, &rc);
            per = rc.right / THUMB_CELL_W;
            if (per < 1) per = 1;
            switch (wp) {
            case VK_LEFT:  i--; break;
            case VK_RIGHT: i++; break;
            case VK_UP:    i -= per; break;
            case VK_DOWN:  i += per; break;
            case VK_HOME:  i = 0; break;
            case VK_END:   i = g_npages - 1; break;
            default: return 0;
            }
            if (i < 0) i = 0;
            if (i >= g_npages) i = g_npages - 1;
            select_page(i);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (wp == VK_PRIOR || wp == VK_NEXT)
            scroll(hwnd, SB_VERT, wp == VK_PRIOR ? SB_PAGEUP : SB_PAGEDOWN,
                   0);
        else if (wp == VK_UP || wp == VK_DOWN)
            scroll(hwnd, SB_VERT, wp == VK_UP ? SB_LINEUP : SB_LINEDOWN, 0);
        else if (wp == VK_LEFT || wp == VK_RIGHT)
            scroll(hwnd, SB_HORZ, wp == VK_LEFT ? SB_LINEUP : SB_LINEDOWN,
                   0);
        return 0;

    case WM_CLOSE:
        /* The two windows are the program's; closing one minimises it,
           as the real one's Clipboard window does. */
        ShowWindow(hwnd, SW_MINIMIZE);
        return 0;
    }
    return DefMDIChildProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static char g_pastename[48];

BOOL FAR PASCAL _export PasteProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    switch (msg) {
    case WM_INITDIALOG:
        EnableWindow(GetDlgItem(dlg, IDC_SHARENOW), FALSE);
        SendDlgItemMessage(dlg, IDC_PAGENAME, EM_LIMITTEXT,
                           sizeof g_pastename - 1, 0L);
        SetFocus(GetDlgItem(dlg, IDC_PAGENAME));
        return FALSE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK: {
            char name[48];
            int i;

            GetDlgItemText(dlg, IDC_PAGENAME, name, sizeof name);
            if (!name[0]) {
                SetFocus(GetDlgItem(dlg, IDC_PAGENAME));
                return TRUE;
            }
            if (strchr(name, '=') || strchr(name, ',')) {
                message(49, MB_OK | MB_ICONEXCLAMATION);
                SetFocus(GetDlgItem(dlg, IDC_PAGENAME));
                return TRUE;
            }
            for (i = 0; i < g_npages; i++)
                if (!lstrcmpi(g_pages[i].name, name)) {
                    message(36, MB_OK | MB_ICONEXCLAMATION);
                    SetFocus(GetDlgItem(dlg, IDC_PAGENAME));
                    return TRUE;
                }
            lstrcpy(g_pastename, name);
            EndDialog(dlg, TRUE);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dlg, FALSE);
            return TRUE;
        case IDC_PASTEHELP:
            WinHelp(g_frame, "clipbrd.hlp", HELP_INDEX, 0L);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void cmd_paste(void)
{
    FARPROC proc;
    char file[16], path[160];
    int ok;

    if (g_npages >= MAX_PAGES) { message(52, MB_OK); return; }
    proc = MakeProcInstance((FARPROC)PasteProc, g_inst);
    ok = DialogBox(g_inst, MAKEINTRESOURCE(IDD_PASTE), g_frame,
                   (DLGPROC)proc);
    FreeProcInstance(proc);
    if (!ok) return;

    if (!new_page_file(file)) { message(52, MB_OK); return; }
    path_of(file, path);
    if (!write_clp(path)) { message(53, MB_OK); return; }

    lstrcpy(g_pages[g_npages].file, file);
    lstrcpy(g_pages[g_npages].name, g_pastename);
    g_npages++;
    save_pages();
    list_fill();
    if (g_bookwnd) {
        select_page(g_npages - 1);
        measure(g_bookwnd);
        InvalidateRect(g_bookwnd, NULL, TRUE);
    }
    update_ui();
}

static void cmd_delete(void)
{
    char text[160], fmt[60], title[40];
    int kind = kind_of(active_child());

    if (kind == KIND_CLIP) {
        str(213, text, sizeof text);
        str(212, title, sizeof title);
        if (MessageBox(g_frame, text, title, MB_YESNO | MB_ICONEXCLAMATION)
            != IDYES)
            return;
        if (!OpenClipboard(g_frame)) { message(209, MB_OK); return; }
        if (!EmptyClipboard()) message(204, MB_OK);
        CloseClipboard();
        return;
    }

    if (kind == KIND_BOOK && g_sel >= 0 && g_sel < g_npages) {
        OFSTRUCT of;
        char path[160];
        int i;

        str(45, fmt, sizeof fmt);
        wsprintf(text, fmt, (LPSTR)g_pages[g_sel].name);
        str(44, title, sizeof title);
        if (MessageBox(g_frame, text, title, MB_YESNO | MB_ICONEXCLAMATION)
            != IDYES)
            return;
        drop_pageset();
        path_of(g_pages[g_sel].file, path);
        OpenFile(path, &of, OF_DELETE);
        for (i = g_sel; i < g_npages - 1; i++) g_pages[i] = g_pages[i + 1];
        g_npages--;
        save_pages();
        if (g_sel >= g_npages) g_sel = g_npages - 1;
        if (g_view == VIEW_PAGE && g_sel < 0) g_view = VIEW_TOC;
        list_fill();
        book_layout();
        InvalidateRect(g_bookwnd, NULL, TRUE);
        update_ui();
    }
}

static void cmd_copy(void)
{
    struct fmtset s;
    char path[160];

    if (g_sel < 0 || g_sel >= g_npages) return;
    path_of(g_pages[g_sel].file, path);
    if (!read_clp(path, &s)) { message(54, MB_OK); return; }
    if (!set_clipboard(&s)) free_set(&s);
}

static BOOL file_dialog(BOOL save, char *file, int n)
{
    OPENFILENAME ofn;
    char filter[80], *p;
    int len;

    str(46, filter, sizeof filter);
    len = lstrlen(filter);
    p = filter + len + 1;
    lstrcpy(p, "*.CLP");
    p[6] = 0;

    _fmemset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_frame;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = file;
    ofn.nMaxFile = n;
    ofn.lpstrDefExt = "CLP";
    ofn.Flags = OFN_HIDEREADONLY | (save ? OFN_OVERWRITEPROMPT
                                         : OFN_FILEMUSTEXIST);
    file[0] = 0;
    return save ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
}

static void cmd_open(void)
{
    char file[144];
    struct fmtset s;

    if (!file_dialog(FALSE, file, sizeof file)) return;
    if (CountClipboardFormats() > 0) {
        char text[160], title[40];

        str(213, text, sizeof text);
        str(212, title, sizeof title);
        if (MessageBox(g_frame, text, title, MB_YESNO | MB_ICONEXCLAMATION)
            != IDYES)
            return;
    }
    if (!read_clp(file, &s)) { message(54, MB_OK); return; }
    if (!set_clipboard(&s)) free_set(&s);
}

static void cmd_saveas(void)
{
    char file[144];

    if (!file_dialog(TRUE, file, sizeof file)) return;
    if (!write_clp(file)) message(53, MB_OK);
}

static void layout(HWND frame)
{
    RECT rc;
    int top, bottom;

    GetClientRect(frame, &rc);
    top = g_show_tool ? TB_HEIGHT : 0;
    bottom = rc.bottom - (g_show_status ? SB_HEIGHT : 0);
    if (g_tool) {
        MoveWindow(g_tool, 0, 0, rc.right, TB_HEIGHT, TRUE);
        ShowWindow(g_tool, g_show_tool ? SW_SHOW : SW_HIDE);
    }
    if (g_status) {
        MoveWindow(g_status, 0, rc.bottom - SB_HEIGHT, rc.right, SB_HEIGHT,
                   TRUE);
        ShowWindow(g_status, g_show_status ? SW_SHOW : SW_HIDE);
    }
    if (g_client)
        MoveWindow(g_client, 0, top, rc.right,
                   bottom > top ? bottom - top : 0, TRUE);
}

static void command(HWND hwnd, UINT id)
{
    switch (id) {
    case IDM_EXIT:
        PostMessage(hwnd, WM_CLOSE, 0, 0L);
        break;
    case IDM_OPEN:     cmd_open();   break;
    case IDM_SAVEAS:   cmd_saveas(); break;
    case IDM_COPY:     cmd_copy();   break;
    case IDM_PASTE:    cmd_paste();  break;
    case IDM_DELETE:   cmd_delete(); break;

    case IDM_TOOLBAR:
        g_show_tool = !g_show_tool;
        layout(hwnd);
        update_ui();
        break;
    case IDM_STATUSBAR:
        g_show_status = !g_show_status;
        layout(hwnd);
        update_ui();
        break;

    case IDM_TOC:      set_view(VIEW_TOC);    break;
    case IDM_THUMBS:   set_view(VIEW_THUMBS); break;
    case IDM_FULLPAGE:
        if (kind_of(active_child()) == KIND_BOOK) set_view(VIEW_PAGE);
        break;
    case IDM_PREVPAGE:
        if (g_view == VIEW_PAGE && g_sel > 0) select_page(g_sel - 1);
        break;
    case IDM_NEXTPAGE:
        if (g_view == VIEW_PAGE && g_sel + 1 < g_npages)
            select_page(g_sel + 1);
        break;

    case IDM_DEFFMT:
        g_clip_fmt = 0;
        g_sx[KIND_CLIP] = g_sy[KIND_CLIP] = 0;
        measure(g_clipwnd);
        InvalidateRect(g_clipwnd, NULL, TRUE);
        break;

    case IDM_CASCADE:
        SendMessage(g_client, WM_MDICASCADE, 0, 0L);
        break;
    case IDM_TILEH:
        SendMessage(g_client, WM_MDITILE, MDITILE_HORIZONTAL, 0L);
        break;
    case IDM_TILEV:
        SendMessage(g_client, WM_MDITILE, MDITILE_VERTICAL, 0L);
        break;
    case IDM_ARRANGE:
        SendMessage(g_client, WM_MDIICONARRANGE, 0, 0L);
        break;
    case IDM_REFRESH:
        load_pages();
        drop_pageset();
        if (g_sel >= g_npages) g_sel = g_npages - 1;
        list_fill();
        if (g_clipwnd) { measure(g_clipwnd); InvalidateRect(g_clipwnd, NULL, TRUE); }
        if (g_bookwnd) { book_layout(); InvalidateRect(g_bookwnd, NULL, TRUE); }
        update_ui();
        break;

    case IDM_CONTENTS:
        WinHelp(hwnd, "clipbrd.hlp", HELP_INDEX, 0L);
        break;
    case IDM_SEARCH:
        WinHelp(hwnd, "clipbrd.hlp", HELP_PARTIALKEY, (DWORD)(LPSTR)"");
        break;
    case IDM_HELPHELP:
        WinHelp(hwnd, NULL, HELP_HELPONHELP, 0L);
        break;
    case IDM_ABOUT: {
        char name[40];
        str(22, name, sizeof name);
        ShellAbout(hwnd, name, "", g_icon_app);
        break;
    }

    default:
        if (id >= IDM_FMT0 && id < IDM_FMT0 + (UINT)g_nview_fmts) {
            g_clip_fmt = g_view_fmts[id - IDM_FMT0];
            g_sx[KIND_CLIP] = g_sy[KIND_CLIP] = 0;
            measure(g_clipwnd);
            InvalidateRect(g_clipwnd, NULL, TRUE);
        }
        break;
    }
}

/* ------------------------------------------------------------------ */
/* The frame                                                           */
/* ------------------------------------------------------------------ */

static HWND make_child(int kind, int title, DWORD style)
{
    MDICREATESTRUCT mcs;
    char text[40];

    str(title, text, sizeof text);
    mcs.szClass = "CBChild";
    mcs.szTitle = text;
    mcs.hOwner = g_inst;
    mcs.x = mcs.y = mcs.cx = mcs.cy = CW_USEDEFAULT;
    mcs.style = style | WS_HSCROLL | WS_VSCROLL;
    mcs.lParam = (LONG)kind;
    return (HWND)LOWORD(SendMessage(g_client, WM_MDICREATE, 0,
                                    (LONG)(LPSTR)&mcs));
}

long FAR PASCAL _export FrameWndProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    switch (msg) {
    case WM_CREATE: {
        CLIENTCREATESTRUCT ccs;
        HMENU bar = GetMenu(hwnd);

        g_frame = hwnd;
        ccs.hWindowMenu = bar ? GetSubMenu(bar, POPUP_WINDOW) : 0;
        ccs.idFirstChild = IDM_FIRSTCHILD;
        g_client = CreateWindow("MDICLIENT", NULL,
                                WS_CHILD | WS_CLIPCHILDREN | WS_VISIBLE |
                                WS_HSCROLL | WS_VSCROLL,
                                0, 0, 0, 0, hwnd, (HMENU)1, g_inst,
                                (LPSTR)&ccs);
        g_tool = CreateWindow("CBTool", NULL, WS_CHILD | WS_VISIBLE,
                              0, 0, 0, 0, hwnd, (HMENU)2, g_inst, NULL);
        g_status = CreateWindow("CBStatus", NULL, WS_CHILD | WS_VISIBLE,
                                0, 0, 0, 0, hwnd, (HMENU)3, g_inst, NULL);
        g_next_viewer = SetClipboardViewer(hwnd);
        return 0;
    }

    case WM_SIZE:
        layout(hwnd);
        return 0;               /* not DefFrameProc: the client is ours */

    case WM_INITMENU:
        build_view_menu();
        update_ui();
        break;

    case WM_MENUSELECT:
        menu_help(wp, lp);
        break;

    case WM_COMMAND:
        command(hwnd, wp);
        break;              /* DefFrameProc for the Window menu's ids */

    case WM_DRAWCLIPBOARD:
        if (g_clipwnd) {
            g_sx[KIND_CLIP] = g_sy[KIND_CLIP] = 0;
            if (g_clip_fmt && !IsClipboardFormatAvailable(g_clip_fmt))
                g_clip_fmt = 0;
            measure(g_clipwnd);
            InvalidateRect(g_clipwnd, NULL, TRUE);
        }
        update_ui();
        if (g_next_viewer) SendMessage(g_next_viewer, msg, wp, lp);
        return 0;

    case WM_CHANGECBCHAIN:
        if ((HWND)wp == g_next_viewer) g_next_viewer = (HWND)LOWORD(lp);
        else if (g_next_viewer) SendMessage(g_next_viewer, msg, wp, lp);
        return 0;

    case WM_CLOSE:
        WinHelp(hwnd, "clipbrd.hlp", HELP_QUIT, 0L);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        ChangeClipboardChain(hwnd, g_next_viewer);
        drop_pageset();
        PostQuitMessage(0);
        return 0;
    }
    return DefFrameProc(hwnd, g_client, msg, wp, lp);
}

static BOOL register_classes(HINSTANCE inst)
{
    WNDCLASS wc;

    _fmemset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = FrameWndProc;
    wc.hInstance = inst;
    wc.hIcon = g_icon_app;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = 0;
    wc.lpszMenuName = MAKEINTRESOURCE(8);
    wc.lpszClassName = "ClipBook";
    if (!RegisterClass(&wc)) return FALSE;

    /* No class icon: each window draws its own, a clipboard or a book,
       which is why 3.1 let a class leave the icon out. */
    _fmemset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = ChildWndProc;
    wc.cbWndExtra = 2;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "CBChild";
    if (!RegisterClass(&wc)) return FALSE;

    _fmemset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = ToolWndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "CBTool";
    if (!RegisterClass(&wc)) return FALSE;

    _fmemset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = StatusWndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "CBStatus";
    return RegisterClass(&wc);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    MSG msg;
    char title[40];
    HWND frame;

    (void)cmdline;
    g_inst = inst;
    g_icon_app = LoadIcon(inst, "CB_ICON");
    g_icon_clip = LoadIcon(inst, "CB_CLIP");
    g_icon_book = LoadIcon(inst, "CB_BOOK");
    GetWindowsDirectory(g_windir, sizeof g_windir);

    if (!prev && !register_classes(inst)) return 0;
    load_glyphs();
    load_pages();
    if (g_npages) g_sel = 0;

    str(22, title, sizeof title);
    frame = CreateWindow("ClipBook", title,
                         WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                         CW_USEDEFAULT, 0, CW_USEDEFAULT, 0,
                         NULL, NULL, inst, NULL);
    if (!frame) return 0;
    g_accel = LoadAccelerators(inst, MAKEINTRESOURCE(1));

    ShowWindow(frame, show);
    UpdateWindow(frame);

    /* The Local ClipBook open and the Clipboard minimised, which is how
       the shipped one started. Chosen: the real one here has no Local
       ClipBook to show, its server being unreachable. */
    g_clipwnd = make_child(KIND_CLIP, 28, WS_MINIMIZE);
    g_bookwnd = make_child(KIND_BOOK, 27, 0);
    if (g_bookwnd) {
        RECT rc;

        GetClientRect(g_bookwnd, &rc);
        g_list = CreateWindow("LISTBOX", NULL,
                              WS_CHILD | WS_VSCROLL | LBS_NOTIFY |
                              LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                              LBS_NOINTEGRALHEIGHT,
                              0, 0, rc.right, rc.bottom, g_bookwnd,
                              (HMENU)10, inst, NULL);
        list_fill();
        book_layout();
        if (g_list) SetFocus(g_list);
    }
    update_ui();

    while (GetMessage(&msg, NULL, 0, 0)) {
        if (TranslateMDISysAccel(g_client, &msg)) continue;
        if (g_accel && TranslateAccelerator(g_frame, g_accel, &msg))
            continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return (int)msg.wParam;
}
