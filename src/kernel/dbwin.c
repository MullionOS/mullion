/*
 * dbwin.c - DEBUG MESSAGES: the kernel's log, live, in a window.
 *
 * Asked for in November 2026 by the person whose project this is, while
 * the ProBook's Wi-Fi was being chased one boot log at a time: something
 * to watch what the system logs as it runs, beside whatever is being
 * tried, rather than a stick to pull out afterwards.
 *
 * **ITS MODEL IS DBWIN.EXE**, the "Debug Messages" window Microsoft
 * shipped with the Windows 3.1 SDK for exactly this - a developer kept it
 * open beside a program to read what the debug kernel said. Nothing of it
 * was measured: it is a developer's tool in a developer's shape, a menu
 * over a window of lines, and this one adds what the log here needs -
 * a filter line, because a whole boot is thousands of lines and the ones
 * wanted are usually one prefix's.
 *
 * Native, for the MS-DOS Prompt's and Help's reason, and because what it
 * shows is the kernel's own ring (bootlog.c), read a fifth of a second at
 * a time from where it left off. It copies the lines into a buffer of its
 * own, so the view holds more than the window and survives the ring
 * wrapping, and it logs nothing itself, so that it cannot feed on its own
 * output.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "types.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "vk.h"
#include "vfs.h"
#include "kalloc.h"
#include "scroll.h"
#include "wintimer.h"
#include "clipboard.h"
#include "win16kernel.h"
#include "win16seg.h"
#include "bootlog.h"
#include "serial.h"
#include "dialog.h"
#include "dbwin.h"

#define TEXT_MAX    (4u << 20)      /* the lines kept, as text */
#define LINES_MAX   30000           /* a scroll bar's range is 16 bits */
#define LINE_LEN    240             /* longer lines are cut there */
#define COPY_MAX    60000           /* a Win16 global block is 64K */
#define FILTER_LEN  64

#define IDM_SAVE    101
#define IDM_EXIT    102
#define IDM_COPY    201
#define IDM_CLEAR   202
#define IDM_PAUSE   301
#define IDM_TOP     302
#define IDM_ABOUT   401

#define IDC_LABEL   1
#define IDC_FILTER  2
#define IDC_VIEW    3

#define STRIP_H     24              /* the filter line above the view */
#define TIMER_ID    1
#define TIMER_MS    200

static HWND     g_frame, g_view, g_edit;
static char    *g_text;             /* every line, NUL-terminated */
static uint32_t g_used;
static uint32_t g_off[LINES_MAX];   /* where each line starts in g_text */
static int      g_nlines;
static int      g_viewidx[LINES_MAX];   /* the lines the filter keeps */
static int      g_nview;
static char     g_filter[FILTER_LEN];
static char     g_part[LINE_LEN + 1];   /* a line still being written */
static int      g_plen;
static uint64_t g_pos;              /* how far into the ring this has read */
static int      g_top, g_hx;        /* first row shown; pixels scrolled */
static int      g_paused, g_ontop;
static char     g_chunk[16384];

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* Whether `line` holds the filter anywhere, ignoring case. */
static int keeps(const char *line)
{
    int i, j, n = slen(g_filter);

    if (!n) return 1;
    for (i = 0; line[i]; i++) {
        for (j = 0; j < n && line[i + j] &&
                    lower(line[i + j]) == lower(g_filter[j]); j++) {}
        if (j == n) return 1;
    }
    return 0;
}

static int rows(void)
{
    RECT r;

    GetClientRect(g_view, &r);
    return r.bottom / FONT_HEIGHT;
}

static void scrollbars(void)
{
    RECT r;
    int vmax = g_nview - rows(), hmax;

    if (vmax < 0) vmax = 0;
    if (g_top > vmax) g_top = vmax;
    if (g_top < 0) g_top = 0;
    SetScrollRange(g_view, SB_VERT, 0, vmax, FALSE);
    SetScrollPos(g_view, SB_VERT, g_top, TRUE);

    GetClientRect(g_view, &r);
    hmax = LINE_LEN * 6 - r.right;          /* about LINE_LEN characters */
    if (hmax < 0) hmax = 0;
    if (g_hx > hmax) g_hx = hmax;
    SetScrollRange(g_view, SB_HORZ, 0, hmax / 8, FALSE);
    SetScrollPos(g_view, SB_HORZ, g_hx / 8, TRUE);
}

static void refilter(void)
{
    int i;

    g_nview = 0;
    for (i = 0; i < g_nlines; i++)
        if (keeps(g_text + g_off[i])) g_viewidx[g_nview++] = i;
    g_top = g_nview - rows();
    scrollbars();
    InvalidateRect(g_view, NULL, TRUE);
}

/* The oldest half dropped, when the buffer or the line table is full. */
static void drop_oldest(void)
{
    int keep_from = g_nlines / 2, i;
    uint32_t base = g_off[keep_from], j;

    for (j = base; j < g_used; j++) g_text[j - base] = g_text[j];
    g_used -= base;
    for (i = keep_from; i < g_nlines; i++) g_off[i - keep_from] = g_off[i] - base;
    g_nlines -= keep_from;
    refilter();
}

/* One whole line, kept; TRUE when it is one the filter shows. */
static int add_line(const char *s, int n)
{
    int i;

    if (g_nlines >= LINES_MAX || g_used + (uint32_t)n + 1 > TEXT_MAX)
        drop_oldest();
    g_off[g_nlines] = g_used;
    for (i = 0; i < n; i++) g_text[g_used++] = s[i];
    g_text[g_used++] = 0;
    if (keeps(g_text + g_off[g_nlines])) {
        g_viewidx[g_nview++] = g_nlines++;
        return 1;
    }
    g_nlines++;
    return 0;
}

/* Everything written since the last look, split into lines. */
static void pull(void)
{
    int at_bottom = g_top >= g_nview - rows(), shown = 0;
    uint32_t n, i;

    while ((n = bootlog_copy(&g_pos, g_chunk, sizeof g_chunk)) > 0) {
        for (i = 0; i < n; i++) {
            char c = g_chunk[i];

            if (c == '\r') continue;
            if (c == '\n') {
                shown |= add_line(g_part, g_plen);
                g_plen = 0;
            } else if (g_plen < LINE_LEN) {
                g_part[g_plen++] = c >= ' ' && c < 127 ? c : '.';
            }
        }
    }
    if (!shown) return;
    if (at_bottom && !g_paused) g_top = g_nview - rows();
    scrollbars();
    InvalidateRect(g_view, NULL, TRUE);
}

static int g_cap_n = -1, g_cap_p = -1;     /* what the caption says */

static void caption(void)
{
    char t[80], num[12];
    int i = 0, k = 0, v = g_nview;
    const char *a = "Debug Messages", *b = g_paused ? " (paused)" : "";

    if (v == g_cap_n && g_paused == g_cap_p) return;
    g_cap_n = v;
    g_cap_p = g_paused;

    while (a[k]) t[i++] = a[k++];
    for (k = 0; b[k]; k++) t[i++] = b[k];
    t[i++] = ' '; t[i++] = '-'; t[i++] = ' ';
    k = 0;
    do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) t[i++] = num[--k];
    for (a = " lines"; *a; a++) t[i++] = *a;
    t[i] = 0;
    SetWindowText(g_frame, t);
}

/* ---- the view ------------------------------------------------------- */

static LRESULT view_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        int r, n = rows() + 1;

        SetBkMode(dc, TRANSPARENT);
        for (r = 0; r < n && g_top + r < g_nview; r++) {
            const char *s = g_text + g_off[g_viewidx[g_top + r]];

            TextOut(dc, 2 - g_hx, r * FONT_HEIGHT, s, slen(s));
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        int page = rows() > 1 ? rows() - 1 : 1;

        switch (wp) {
        case SB_LINEUP:        g_top--; break;
        case SB_LINEDOWN:      g_top++; break;
        case SB_PAGEUP:        g_top -= page; break;
        case SB_PAGEDOWN:      g_top += page; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: g_top = (int)LOWORD(lp); break;
        case SB_TOP:           g_top = 0; break;
        case SB_BOTTOM:        g_top = g_nview; break;
        default:               return 0;
        }
        scrollbars();
        InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case WM_HSCROLL:
        switch (wp) {
        case SB_LINEUP:        g_hx -= 8; break;
        case SB_LINEDOWN:      g_hx += 8; break;
        case SB_PAGEUP:        g_hx -= 160; break;
        case SB_PAGEDOWN:      g_hx += 160; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: g_hx = (int)LOWORD(lp) * 8; break;
        case SB_TOP:           g_hx = 0; break;
        default:               return 0;
        }
        if (g_hx < 0) g_hx = 0;
        scrollbars();
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        return 0;
    case WM_KEYDOWN:
        switch (wp) {
        case VK_UP:    SendMessage(h, WM_VSCROLL, SB_LINEUP, 0); break;
        case VK_DOWN:  SendMessage(h, WM_VSCROLL, SB_LINEDOWN, 0); break;
        case VK_PRIOR: SendMessage(h, WM_VSCROLL, SB_PAGEUP, 0); break;
        case VK_NEXT:  SendMessage(h, WM_VSCROLL, SB_PAGEDOWN, 0); break;
        case VK_HOME:  SendMessage(h, WM_VSCROLL, SB_TOP, 0); break;
        case VK_END:   SendMessage(h, WM_VSCROLL, SB_BOTTOM, 0); break;
        case VK_LEFT:  SendMessage(h, WM_HSCROLL, SB_LINEUP, 0); break;
        case VK_RIGHT: SendMessage(h, WM_HSCROLL, SB_LINEDOWN, 0); break;
        }
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

/* ---- File and Edit -------------------------------------------------- */

/* What the view shows, as CRLF lines, into `out` - the LAST ones that
   fit when not all do. Returns the bytes written. */
static uint32_t gather(char *out, uint32_t max, int *count)
{
    uint32_t need = 0, n = 0;
    int first = g_nview, i;

    while (first > 0) {
        uint32_t l = (uint32_t)slen(g_text + g_off[g_viewidx[first - 1]]) + 2;

        if (need + l > max) break;
        need += l;
        first--;
    }
    for (i = first; i < g_nview; i++) {
        const char *s = g_text + g_off[g_viewidx[i]];

        while (*s) out[n++] = *s++;
        out[n++] = '\r';
        out[n++] = '\n';
    }
    *count = g_nview - first;
    return n;
}

static void copy_view(void)
{
    WORD hmem;
    char *p;
    int count;
    uint32_t n;

    if (!g_nview || !OpenClipboard(g_frame)) return;
    EmptyClipboard();
    hmem = W16GlobalAlloc(0, COPY_MAX + 1);
    p = hmem ? (char *)w16_ptr(W16GlobalLock(hmem)) : NULL;
    if (p) {
        n = gather(p, COPY_MAX, &count);
        p[n] = 0;
        SetClipboardData(CF_TEXT, hmem);
    } else if (hmem) {
        W16GlobalFree(hmem);
    }
    CloseClipboard();
}

/* The view saved as C:\DBWINnnn.TXT, the first number free. */
static void save_view(void)
{
    char path[20] = "C:\\DBWIN000.TXT", msg[96];
    struct vfs_dirent de;
    struct vfs_file *f;
    char *buf;
    uint32_t n;
    int i, count, k;

    for (i = 1; i < 1000; i++) {
        path[8] = (char)('0' + i / 100);
        path[9] = (char)('0' + i / 10 % 10);
        path[10] = (char)('0' + i % 10);
        if (vfs_stat(path, &de) != 0) break;
    }
    buf = (char *)kalloc(TEXT_MAX + 2 * LINES_MAX);
    if (!buf || i == 1000 || !vfs_writable(path) ||
        vfs_create(path, &f) != 0) {
        if (buf) kfree(buf);
        MessageBox(g_frame, "The view could not be saved: drive C: cannot "
                   "be written to.", "Debug Messages", MB_OK);
        return;
    }
    n = gather(buf, TEXT_MAX + 2 * LINES_MAX, &count);
    vfs_write(f, buf, n);
    vfs_close(f);
    kfree(buf);

    k = 0;
    for (i = 0; "Saved the lines shown to "[i]; i++)
        msg[k++] = "Saved the lines shown to "[i];
    for (i = 0; path[i]; i++) msg[k++] = path[i];
    msg[k++] = '.';
    msg[k] = 0;
    MessageBox(g_frame, msg, "Debug Messages", MB_OK);
}

/* ---- the frame ------------------------------------------------------ */

static void layout(void)
{
    RECT r;

    GetClientRect(g_frame, &r);
    MoveWindow(GetDlgItem(g_frame, IDC_LABEL), 6, 6, 196, FONT_HEIGHT, TRUE);
    MoveWindow(g_edit, 206, 3, r.right - 212 > 40 ? r.right - 212 : 40,
               FONT_HEIGHT + 6, TRUE);
    MoveWindow(g_view, 0, STRIP_H, r.right,
               r.bottom - STRIP_H > 0 ? r.bottom - STRIP_H : 0, TRUE);
    scrollbars();
}

static LRESULT frame_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        if (g_view) layout();
        break;
    case WM_TIMER:
        pull();
        caption();
        return 0;
    case WM_SETFOCUS:
        if (g_edit) SetFocus(g_edit);
        return 0;
    case WM_INITMENU:
        menu_set_state((HMENU)wp, IDM_PAUSE,
                       (UINT)(g_paused ? MF_CHECKED : MF_UNCHECKED),
                       MF_CHECKED);
        menu_set_state((HMENU)wp, IDM_TOP,
                       (UINT)(g_ontop ? MF_CHECKED : MF_UNCHECKED),
                       MF_CHECKED);
        return 0;
    case WM_COMMAND:
        switch (wp) {
        case IDC_FILTER:
            if (HIWORD(lp) == EN_CHANGE) {
                GetWindowText(g_edit, g_filter, FILTER_LEN);
                refilter();
                caption();
            }
            return 0;
        case IDM_SAVE:  save_view(); return 0;
        case IDM_EXIT:  DestroyWindow(h); return 0;
        case IDM_COPY:  copy_view(); return 0;
        case IDM_CLEAR:
            g_nlines = g_nview = 0;
            g_used = 0;
            refilter();
            caption();
            return 0;
        case IDM_PAUSE:
            g_paused = !g_paused;
            if (!g_paused) {
                g_top = g_nview;
                scrollbars();
                InvalidateRect(g_view, NULL, TRUE);
            }
            caption();
            return 0;
        case IDM_TOP:
            g_ontop = !g_ontop;
            win_set_topmost(h, g_ontop);
            return 0;
        case IDM_ABOUT:
            MessageBox(h, "Debug Messages\n\nThe system's log as it is "
                       "written, after DBWIN.EXE in the 3.1 SDK. "
                       "Type in the box to show only the lines that "
                       "contain what you typed.", "About Debug Messages",
                       MB_OK);
            return 0;
        }
        break;
    case WM_DESTROY:
        win_kill_timer(h, TIMER_ID);
        g_frame = g_view = g_edit = 0;
        break;
    }
    return DefWindowProc(h, msg, wp, lp);
}

void dbwin_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = frame_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = IDI_APP;
    wc.hCursor       = 0;
    /* White, as a 3.1 window's client is - see "Looking like 1993". */
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "DbWin";
    RegisterClass(&wc);

    wc.lpfnWndProc   = view_proc;
    wc.hIcon         = 0;
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = "DbWinView";
    RegisterClass(&wc);
}

void dbwin_open(void)
{
    HMENU bar, file, edit, opt, help;

    if (g_frame) {
        SetActiveWindow(g_frame);
        return;
    }
    if (!g_text) {
        g_text = (char *)kalloc(TEXT_MAX);
        if (!g_text) {
            MessageBox(0, "There is not enough memory for Debug Messages.",
                       "Debug Messages", MB_OK);
            return;
        }
    }
    /* From the oldest line the ring still holds, every time it opens. */
    g_nlines = g_nview = 0;
    g_used = 0;
    g_plen = 0;
    g_pos = 0;
    g_top = g_hx = 0;
    g_paused = 0;
    g_filter[0] = 0;
    g_cap_n = g_cap_p = -1;

    bar  = CreateMenu();
    file = CreatePopupMenu();
    edit = CreatePopupMenu();
    opt  = CreatePopupMenu();
    help = CreatePopupMenu();
    AppendMenu(file, 0, IDM_SAVE, "&Save Buffer");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, 0, IDM_EXIT, "E&xit");
    AppendMenu(edit, 0, IDM_COPY, "&Copy");
    AppendMenu(edit, 0, IDM_CLEAR, "C&lear Buffer");
    AppendMenu(opt, 0, IDM_PAUSE, "&Pause");
    AppendMenu(opt, 0, IDM_TOP, "Always on &Top");
    AppendMenu(help, 0, IDM_ABOUT, "&About Debug Messages...");
    AppendMenu(bar, MF_POPUP, (UINT)file, "&File");
    AppendMenu(bar, MF_POPUP, (UINT)edit, "&Edit");
    AppendMenu(bar, MF_POPUP, (UINT)opt, "&Options");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");

    g_frame = CreateWindow("DbWin", "Debug Messages", WS_OVERLAPPEDWINDOW,
                           60, 60, 600, 360, 0, bar, 0, NULL);
    if (!g_frame) return;
    CreateWindow("STATIC", "Show only lines containing:",
                 WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 6, 6, 196, FONT_HEIGHT,
                 g_frame, (HMENU)IDC_LABEL, 0, NULL);
    g_edit = CreateWindow("EDIT", "", WS_CHILD | WS_VISIBLE | WS_BORDER |
                          ES_AUTOHSCROLL, 206, 3, 200, FONT_HEIGHT + 6,
                          g_frame, (HMENU)IDC_FILTER, 0, NULL);
    SendMessage(g_edit, EM_LIMITTEXT, FILTER_LEN - 1, 0);
    g_view = CreateWindow("DbWinView", "", WS_CHILD | WS_VISIBLE |
                          WS_VSCROLL | WS_HSCROLL, 0, STRIP_H, 600, 300,
                          g_frame, (HMENU)IDC_VIEW, 0, NULL);
    layout();
    pull();
    caption();
    win_set_timer(g_frame, TIMER_ID, TIMER_MS, 0);
    ShowWindow(g_frame, SW_SHOWNORMAL);
    SetActiveWindow(g_frame);
    SetFocus(g_edit);
}
