/*
 * printman.c - PRINT MANAGER: the printers, and the documents waiting for
 * them.
 *
 * Asked for in December 2026 by the person whose project this is, after
 * the first real laptop found the Brother by mDNS and the Print Manager
 * icon in Main still said it could not find its file: the one place a
 * 1993 user looked to see what was printing did nothing.
 *
 * **MEASURED OFF THE REAL ONE, RUNNING ON THIS KERNEL.** WfW 3.11's
 * PRINTMAN.EXE was fourteen entry points from starting - twelve network
 * queue calls, DeletePathname and GDI's GetSpoolJob, all refusals - and
 * with them it runs here as an instrument, the way WINFILE.EXE did for
 * milestone 20. What came off it:
 *
 *   - its MENU 1, item for item, with the network items left out as the
 *     real one leaves them out on a machine with no network;
 *   - the bands: a toolbar of 27 rows and a black rule, a column header
 *     of 13 rows and a rule, rows of 16, and the status line File
 *     Manager has - a black rule, a white one, and a sunken pane at
 *     (8, 3) of it;
 *   - the toolbar: buttons 24 by 22 at y 2, 23 apart within a group with
 *     8 more between groups, the first at x 8 - pause and resume the
 *     printer, set the default, pause and resume a document, delete it,
 *     move it up and down - with the pair that names the printer's state
 *     drawn down for the state it is in;
 *   - the columns' widths, out of what it wrote to WIN.INI: [spooler]
 *     msctls_headerbar=2C01640064009CFF, which is 300, 100, 100 and the
 *     rest; and the other keys it writes there, priority, inactivealert
 *     and windowstate, in its own format;
 *   - a printer row's glyph at x 2 and its name at 34, its status at 18
 *     into the Status column; the header's words at 3 and at 1;
 *   - its Background Printing dialog, out of its template, and the help
 *     line for every menu item, out of its string table.
 *
 * **WHAT IS OURS**: the pictures (decision 9; tools/mkpmglyph.py), the
 * window's opening size, a document row's indent, its Size and Time
 * columns' text positions, the alert sentences in ipp.c, and the keys
 * this file adds to [spooler] beside the real one's.
 *
 * **NATIVE**, for the reason Help and the MS-DOS Prompt are: what it
 * shows is the kernel's own queue (ipp.c), read every half second.
 *
 * **3.1 STARTED PRINT MANAGER WHEN A DOCUMENT WAS PRINTED AND CLOSED IT
 * WHEN THE QUEUE EMPTIED**, as an icon nobody had asked for, and so does
 * this: Program Manager's timer opens it minimised when the queue has
 * something in it, and a Print Manager opened that way and still an icon
 * closes itself once the queue is empty. Closing it with documents
 * waiting cancels them, as 3.1's string 4 says it does.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "types.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "cursor.h"
#include "vk.h"
#include "kalloc.h"
#include "scroll.h"
#include "wintimer.h"
#include "dialog.h"
#include "control.h"
#include "profile.h"
#include "win16kernel.h"
#include "rtc.h"
#include "serial.h"
#include "ipp.h"
#include "prdc.h"
#include "prdlg.h"
#include "fontdlg.h"
#include "winhelp.h"
#include "pmglyph.h"
#include "printman.h"

/* PRINTMAN.EXE's own menu ids. */
#define IDM_PAUSEPR     35
#define IDM_RESUMEPR    36
#define IDM_DEFAULT     22
#define IDM_EXIT        25
#define IDM_PAUSEDOC    2
#define IDM_RESUMEDOC   3
#define IDM_DELETE      4
#define IDM_UP          20
#define IDM_DOWN        21
#define IDM_VTIME       51
#define IDM_VSIZE       52
#define IDM_VSTATUS     53
#define IDM_REFRESH     54
#define IDM_OTHERNET    58
#define IDM_TOOLBAR     12
#define IDM_STATUSBAR   13
#define IDM_FONT        59
#define IDM_COLWIDTHS   60
#define IDM_BACKGROUND  11
#define IDM_SEPARATOR   26
#define IDM_SETUP       8001
#define IDM_HCONTENTS   30
#define IDM_HSEARCH     32
#define IDM_HHELP       31
#define IDM_ABOUT       24

/* The bands, measured. */
#define TOOLBAR_H   28          /* 27 rows and the rule */
#define HEADER_H    14          /* 13 rows and the rule */
#define STATUS_H    18
#define TB_X0       8
#define TB_Y        2
#define TB_W        24
#define TB_H        22
#define TB_PITCH    23
#define TB_GROUPGAP 8
#define NBUTTONS    8

/* A row: the printer's glyph and name, measured; a document's, ours. */
#define PR_GLYPH_X  2
#define PR_TEXT_X   34
#define DOC_GLYPH_X 18
#define DOC_TEXT_X  50
#define STATUS_DX   18          /* into the Status column, measured */
#define COL_DX      4           /* into Size and Time, ours */

#define CR_FACE     RGB(0xC0, 0xC0, 0xC0)
#define CR_SHADOW   RGB(0x80, 0x80, 0x80)
#define CR_HILIGHT  RGB(0xFF, 0xFF, 0xFF)
#define CR_FRAME    RGB(0x00, 0x00, 0x00)
#define CR_SELECT   RGB(0x00, 0x00, 0x80)

#define TIMER_ID    1
#define TIMER_MS    500

#define MAX_PR      16
#define MAX_JOBS    64
#define MAX_ROWS    (MAX_PR + MAX_JOBS)

#define ALERT_ALWAYS 0
#define ALERT_FLASH  1
#define ALERT_IGNORE 2

struct row {
    int pr;                     /* index into g_pr */
    int job;                    /* index into g_job, -1 for the printer */
};

static HWND g_pm, g_list;
static HMENU g_pop[5];
static int  g_toolbar = 1, g_statusbar = 1;
static int  g_show_time = 1, g_show_size = 1, g_show_status = 1;
static int  g_colw[3] = { 300, 100, 100 };
static int  g_priority = 1;
static int  g_alertmode = ALERT_FLASH;
static int  g_auto;                     /* opened by Program Manager */

static struct prdc_printer g_pr[MAX_PR];
static int  g_npr;
static struct ipp_job g_job[MAX_JOBS];
static int  g_njob;
static struct row g_rows[MAX_ROWS];
static int  g_nrows;
static int  g_sel, g_top;
static uint32_t g_seen = 0xFFFFFFFFu;

static char g_alert[320];
static int  g_alert_waiting;            /* flashing until activated */
static const char *g_help;
static int  g_tb_pressed = -1;

static HFONT g_font;
static LOGFONT16 g_lf;
static int  g_rowh = 16, g_text_dy = 2;

/* Dragging a column's right edge in the header. */
static int  g_drag_col = -1, g_drag_x0, g_drag_w0;
static int  g_kbd_cols;                 /* Set Column Widths by keys */

/* [intl], for the Time column. */
static char g_datefmt[16] = "M/d/yy";
static char g_sTime[4] = ":";
static char g_s1159[8] = "AM";
static char g_s2359[8] = "PM";
static int  g_iTime;

/* ------------------------------------------------------------------ */
/* Small things                                                        */
/* ------------------------------------------------------------------ */

static int put_str(char *out, int at, const char *s, int max)
{
    while (s && *s && at < max - 1) out[at++] = *s++;
    out[at] = 0;
    return at;
}

static int put_num(char *out, int at, uint32_t v, int max)
{
    char t[12];
    int n = 0;

    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11);
    while (n && at < max - 1) out[at++] = t[--n];
    out[at] = 0;
    return at;
}

static int put_num2(char *out, int at, uint32_t v, int max)
{
    if (v < 10) at = put_str(out, at, "0", max);
    return put_num(out, at, v, max);
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int same(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return lower(*a) == lower(*b);
}

static void fill_rect(HDC hdc, int x, int y, int w, int h, COLORREF c)
{
    HBRUSH br;
    RECT r;

    if (w <= 0 || h <= 0) return;
    br = CreateSolidBrush(c);
    r.left = (int16_t)x; r.top = (int16_t)y;
    r.right = (int16_t)(x + w); r.bottom = (int16_t)(y + h);
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

static void frame_rect(HDC hdc, int x, int y, int w, int h, COLORREF c)
{
    fill_rect(hdc, x, y, w, 1, c);
    fill_rect(hdc, x, y + h - 1, w, 1, c);
    fill_rect(hdc, x, y, 1, h, c);
    fill_rect(hdc, x + w - 1, y, 1, h, c);
}

static void draw_pixels(HDC hdc, int x, int y, const uint8_t *pix, int w,
                        int h, int grey)
{
    int i, j;

    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) {
            uint8_t v = pix[j * w + i];

            if (!v) continue;
            if (!grey) {
                SetPixel(hdc, x + i, y + j, pm_glyph_pal[v]);
            } else if (pm_glyph_pal[v] != CR_FACE &&
                       pm_glyph_pal[v] != CR_HILIGHT) {
                /* A greyed button's picture is embossed: its ink in the
                   shadow colour over a white copy a pixel down-right. */
                SetPixel(hdc, x + i + 1, y + j + 1, CR_HILIGHT);
            }
        }
    if (grey)
        for (j = 0; j < h; j++)
            for (i = 0; i < w; i++) {
                uint8_t v = pix[j * w + i];

                if (v && pm_glyph_pal[v] != CR_FACE &&
                    pm_glyph_pal[v] != CR_HILIGHT)
                    SetPixel(hdc, x + i, y + j, CR_SHADOW);
            }
}

static void text_at(HDC hdc, int x, int y, const char *s, COLORREF c)
{
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, c);
    TextOut(hdc, x, y, s, -1);
}

static void read_intl(void)
{
    char buf[8];

    profile_get(w16_win_ini(), "Intl", "sShortDate", "M/d/yy",
                g_datefmt, (int)sizeof g_datefmt);
    profile_get(w16_win_ini(), "Intl", "sTime", ":", g_sTime,
                (int)sizeof g_sTime);
    profile_get(w16_win_ini(), "Intl", "s1159", "AM", g_s1159,
                (int)sizeof g_s1159);
    profile_get(w16_win_ini(), "Intl", "s2359", "PM", g_s2359,
                (int)sizeof g_s2359);
    profile_get(w16_win_ini(), "Intl", "iTime", "0", buf, (int)sizeof buf);
    g_iTime = buf[0] == '1';
}

/* "10:42 AM 5/12/26": the time and then the date, as [intl] spells
   each - string 120's "%1%2%3 %4" order. */
static void format_when(char *out, int max, int64_t t)
{
    struct rtc_time d;
    const char *f = g_datefmt;
    int at = 0, i, h;

    out[0] = 0;
    if (!t) return;
    rtc_civil_from_time(t, &d);
    h = d.hour;
    if (!g_iTime) { h %= 12; if (!h) h = 12; }
    at = g_iTime ? put_num2(out, at, (uint32_t)h, max)
                 : put_num(out, at, (uint32_t)h, max);
    at = put_str(out, at, g_sTime, max);
    at = put_num2(out, at, d.minute, max);
    if (!g_iTime) {
        at = put_str(out, at, " ", max);
        at = put_str(out, at, d.hour < 12 ? g_s1159 : g_s2359, max);
    }
    at = put_str(out, at, " ", max);
    for (i = 0; f[i]; i++) {
        char c = f[i];
        int run = 1;
        uint32_t v;

        if (c != 'M' && c != 'm' && c != 'd' && c != 'D' && c != 'y'
            && c != 'Y') {
            if (at < max - 1) { out[at++] = c; out[at] = 0; }
            continue;
        }
        while (f[i + run] == c) run++;
        if (c == 'M' || c == 'm')      v = d.month;
        else if (c == 'd' || c == 'D') v = d.day;
        else v = run > 2 ? (uint32_t)d.year : (uint32_t)(d.year % 100);
        at = run >= 2 ? put_num2(out, at, v, max) : put_num(out, at, v, max);
        i += run - 1;
    }
}

/* ------------------------------------------------------------------ */
/* What is shown                                                       */
/* ------------------------------------------------------------------ */

static int held(int pr) { return ipp_printer_held(g_pr[pr].port); }

/* The selected row's identity, so a rebuild keeps it. */
static void selected_key(char *device, int *job)
{
    device[0] = 0;
    *job = 0;
    if (g_sel < 0 || g_sel >= g_nrows) return;
    put_str(device, 0, g_pr[g_rows[g_sel].pr].device, 64);
    if (g_rows[g_sel].job >= 0) *job = g_job[g_rows[g_sel].job].id;
}

static void rescroll(void);

static void rebuild(void)
{
    char device[64];
    int job, i, k, sel = 0;

    selected_key(device, &job);
    g_npr = prdc_printers(g_pr, MAX_PR);
    g_njob = ipp_jobs(g_job, MAX_JOBS);
    g_nrows = 0;
    for (i = 0; i < g_npr && g_nrows < MAX_ROWS; i++) {
        g_rows[g_nrows].pr = i;
        g_rows[g_nrows].job = -1;
        if (device[0] && !job && same(device, g_pr[i].device)) sel = g_nrows;
        g_nrows++;
        for (k = 0; k < g_njob && g_nrows < MAX_ROWS; k++) {
            if (!same(g_job[k].port, g_pr[i].port)) continue;
            g_rows[g_nrows].pr = i;
            g_rows[g_nrows].job = k;
            if (job && g_job[k].id == job) sel = g_nrows;
            g_nrows++;
        }
    }
    g_sel = g_nrows ? sel : -1;
    rescroll();
}

static int sel_pr(void)
{
    return g_sel >= 0 && g_sel < g_nrows ? g_rows[g_sel].pr : -1;
}

static const struct ipp_job *sel_job(void)
{
    if (g_sel < 0 || g_sel >= g_nrows || g_rows[g_sel].job < 0) return NULL;
    return &g_job[g_rows[g_sel].job];
}

/* A printer's state, a word for the Status column and the status line:
   PRINTMAN.EXE's strings 60 to 62 and 74. */
static const char *pr_state(int pr, int capital)
{
    int k, h = held(pr);

    if (h == IPP_HELD_STALLED) return capital ? "Stalled" : "stalled";
    if (h == IPP_HELD_PAUSED) return capital ? "Paused" : "paused";
    for (k = 0; k < g_njob; k++)
        if (same(g_job[k].port, g_pr[pr].port)
            && g_job[k].state == IPP_JOB_SENDING)
            return capital ? "Printing" : "printing";
    return capital ? "Idle" : "idle";
}

static int pr_jobs(int pr)
{
    int k, n = 0;

    for (k = 0; k < g_njob; k++)
        if (same(g_job[k].port, g_pr[pr].port)) n++;
    return n;
}

/* Where each column starts, nought for one that is hidden. */
static void columns(int *st, int *sz, int *tm, int *end)
{
    int x = g_colw[0];

    *st = *sz = *tm = 0;
    if (g_show_status) { *st = x; x += g_colw[1]; }
    if (g_show_size)   { *sz = x; x += g_colw[2]; }
    if (g_show_time)   { *tm = x; }
    *end = x;
}

/* ------------------------------------------------------------------ */
/* The list                                                            */
/* ------------------------------------------------------------------ */

static int list_rows(void)
{
    RECT c;
    int n;

    if (!g_list) return 1;
    GetClientRect(g_list, &c);
    n = (c.bottom - c.top) / g_rowh;
    return n < 1 ? 1 : n;
}

static void rescroll(void)
{
    int max;

    if (!g_list) return;
    max = g_nrows - list_rows();
    if (max < 0) max = 0;
    if (g_top > max) g_top = max;
    if (g_top < 0) g_top = 0;
    scroll_set_range(g_list, SB_VERT, 0, max, FALSE, 1);
    SetScrollPos(g_list, SB_VERT, g_top, TRUE);
}

static void show_sel(void)
{
    int n = list_rows();

    if (g_sel < 0) return;
    if (g_sel < g_top) g_top = g_sel;
    if (g_sel >= g_top + n) g_top = g_sel - n + 1;
    rescroll();
}

static void status_update(void);
static void toolbar_update(void);

static void changed(void)
{
    if (g_list) InvalidateRect(g_list, NULL, TRUE);
    status_update();
    toolbar_update();
}

static void row_paint(HDC hdc, int r, int y, int width)
{
    const struct row *rw = &g_rows[r];
    int on = r == g_sel, st, sz, tm, end;
    COLORREF ink = on ? CR_HILIGHT : CR_FRAME;
    char t[64];
    HGDIOBJ was = 0;

    columns(&st, &sz, &tm, &end);
    if (on) fill_rect(hdc, 0, y, width, g_rowh, CR_SELECT);
    if (g_font) was = SelectObject(hdc, (HGDIOBJ)g_font);

    if (rw->job < 0) {
        int pr = rw->pr, h = held(pr), n, at;

        draw_pixels(hdc, PR_GLYPH_X, y, &pm_glyph[h == IPP_HELD_STALLED
                        ? PMG_PRINTERSTALLED : h == IPP_HELD_PAUSED
                        ? PMG_PRINTERPAUSED : PMG_PRINTER][0][0], 16, 16, 0);
        /* String 111, "%s on %s". */
        at = put_str(t, 0, g_pr[pr].device, (int)sizeof t);
        at = put_str(t, at, " on ", (int)sizeof t);
        put_str(t, at, g_pr[pr].port, (int)sizeof t);
        text_at(hdc, PR_TEXT_X, y + g_text_dy, t, ink);
        if (st) text_at(hdc, st + STATUS_DX, y + g_text_dy, pr_state(pr, 1),
                        ink);
        n = pr_jobs(pr);
        if (sz && n) {
            /* Strings 124 and 112, "1 job" and "%d jobs". */
            if (n == 1) put_str(t, 0, "1 job", (int)sizeof t);
            else put_str(t, put_num(t, 0, (uint32_t)n, (int)sizeof t),
                         " jobs", (int)sizeof t);
            text_at(hdc, sz + COL_DX, y + g_text_dy, t, ink);
        }
    } else {
        const struct ipp_job *j = &g_job[rw->job];
        uint32_t kb = (j->size + 1023) / 1024;

        draw_pixels(hdc, DOC_GLYPH_X, y, &pm_glyph[j->state == IPP_JOB_PAUSED
                        ? PMG_DOCPAUSED : PMG_DOCUMENT][0][0], 16, 16, 0);
        text_at(hdc, DOC_TEXT_X, y + g_text_dy,
                j->name[0] ? j->name : "(no title)", ink);
        if (st && j->state != IPP_JOB_QUEUED)
            text_at(hdc, st + STATUS_DX, y + g_text_dy,
                    j->state == IPP_JOB_SENDING ? "Printing" : "Paused", ink);
        if (sz) {
            int at = 0;

            /* Strings 113 and 114, "%d%% of %uK" and "%uK". */
            if (j->state == IPP_JOB_SENDING && j->size) {
                at = put_num(t, at, (uint32_t)((uint64_t)j->sent * 100
                                               / j->size), (int)sizeof t);
                at = put_str(t, at, "% of ", (int)sizeof t);
            }
            at = put_num(t, at, kb, (int)sizeof t);
            put_str(t, at, "K", (int)sizeof t);
            text_at(hdc, sz + COL_DX, y + g_text_dy, t, ink);
        }
        if (tm) {
            format_when(t, (int)sizeof t, j->when);
            text_at(hdc, tm + COL_DX, y + g_text_dy, t, ink);
        }
    }
    if (was) SelectObject(hdc, was);
}

static void list_paint(HDC hdc)
{
    RECT c;
    int r, y;

    GetClientRect(g_list, &c);
    for (r = g_top, y = 0; r < g_nrows && y < c.bottom; r++, y += g_rowh)
        row_paint(hdc, r, y, c.right);
}

static void select_row(int r)
{
    if (r >= g_nrows) r = g_nrows - 1;
    if (r < 0) r = g_nrows ? 0 : -1;
    if (r == g_sel) return;
    g_sel = r;
    show_sel();
    changed();
}

static LRESULT list_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);

        if (hdc) { list_paint(hdc); EndPaint(h, &ps); }
        return 0;
    }
    case WM_SIZE:
        rescroll();
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int r = g_top + (int)(int16_t)HIWORD(lp) / g_rowh;

        SetFocus(h);
        if (r < g_nrows) select_row(r);
        return 0;
    }
    case WM_VSCROLL: {
        int n = list_rows(), was = g_top;

        switch (LOWORD(wp)) {
        case SB_LINEUP:   g_top--; break;
        case SB_LINEDOWN: g_top++; break;
        case SB_PAGEUP:   g_top -= n; break;
        case SB_PAGEDOWN: g_top += n; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: g_top = (int)(int16_t)LOWORD(lp); break;
        case SB_TOP:      g_top = 0; break;
        case SB_BOTTOM:   g_top = g_nrows; break;
        }
        rescroll();
        if (g_top != was) InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case WM_KEYDOWN:
        switch (wp) {
        case VK_UP:    select_row(g_sel - 1); return 0;
        case VK_DOWN:  select_row(g_sel + 1); return 0;
        case VK_HOME:  select_row(0); return 0;
        case VK_END:   select_row(g_nrows - 1); return 0;
        case VK_PRIOR: select_row(g_sel - list_rows()); return 0;
        case VK_NEXT:  select_row(g_sel + list_rows()); return 0;
        case VK_DELETE:
            SendMessage(g_pm, WM_COMMAND, IDM_DELETE, 0);
            return 0;
        }
        break;
    }
    return DefWindowProc(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* The frame: toolbar, header and status line                          */
/* ------------------------------------------------------------------ */

static const struct { int pic, cmd, group; } TB[NBUTTONS] = {
    { PMT_PAUSEPRINTER,   IDM_PAUSEPR,   0 },
    { PMT_RESUMEPRINTER,  IDM_RESUMEPR,  0 },
    { PMT_DEFAULTPRINTER, IDM_DEFAULT,   1 },
    { PMT_PAUSEDOC,       IDM_PAUSEDOC,  2 },
    { PMT_RESUMEDOC,      IDM_RESUMEDOC, 2 },
    { PMT_DELETEDOC,      IDM_DELETE,    3 },
    { PMT_MOVEUP,         IDM_UP,        3 },
    { PMT_MOVEDOWN,       IDM_DOWN,      3 },
};

static int tb_x(int i)
{
    return TB_X0 + i * TB_PITCH + TB[i].group * TB_GROUPGAP;
}

/* Whether a command can be done just now: the menu's greying and the
   toolbar's are one question. */
static int can(int cmd)
{
    const struct ipp_job *j = sel_job();
    int pr = sel_pr(), k;

    switch (cmd) {
    case IDM_PAUSEPR:
    case IDM_RESUMEPR:
    case IDM_DEFAULT:
        return pr >= 0;
    case IDM_PAUSEDOC:
        return j && j->state == IPP_JOB_QUEUED;
    case IDM_RESUMEDOC:
        return j && j->state == IPP_JOB_PAUSED;
    case IDM_DELETE:
        return j != NULL;
    case IDM_UP:
    case IDM_DOWN:
        if (!j || j->state == IPP_JOB_SENDING) return 0;
        k = cmd == IDM_UP ? g_sel - 1 : g_sel + 1;
        return k >= 0 && k < g_nrows && g_rows[k].job >= 0
               && g_rows[k].pr == pr
               && g_job[g_rows[k].job].state != IPP_JOB_SENDING;
    }
    return 1;
}

/* The pairs that name a state are drawn down for the state it is in:
   the real one, idle, has Resume Printer down. */
static int tb_down(int i)
{
    const struct ipp_job *j = sel_job();
    int pr = sel_pr();

    if (g_tb_pressed == i) return 1;
    switch (TB[i].cmd) {
    case IDM_PAUSEPR:  return pr >= 0 && held(pr) == IPP_HELD_PAUSED;
    case IDM_RESUMEPR: return pr >= 0 && held(pr) != IPP_HELD_PAUSED;
    case IDM_PAUSEDOC: return j && j->state == IPP_JOB_PAUSED;
    case IDM_RESUMEDOC: return j && j->state != IPP_JOB_PAUSED;
    }
    return 0;
}

static int tb_enabled(int i)
{
    int cmd = TB[i].cmd;

    if (cmd == IDM_PAUSEDOC || cmd == IDM_RESUMEDOC) return sel_job() != NULL;
    return can(cmd);
}

static void paint_button(HDC hdc, int i)
{
    int x = tb_x(i), y = TB_Y, w = TB_W, h = TB_H;
    int down = tb_down(i), en = tb_enabled(i), off = down ? 1 : 0;

    frame_rect(hdc, x, y, w, h, CR_FRAME);
    fill_rect(hdc, x + 1, y + 1, w - 2, h - 2, CR_FACE);
    if (down) {
        int a, b;

        fill_rect(hdc, x + 1, y + 1, w - 2, 1, CR_SHADOW);
        fill_rect(hdc, x + 1, y + 1, 1, h - 2, CR_SHADOW);
        if (g_tb_pressed != i)
            for (b = y + 2; b < y + h - 1; b++)
                for (a = x + 2 + ((b + x) & 1); a < x + w - 1; a += 2)
                    SetPixel(hdc, a, b, CR_HILIGHT);
    } else {
        fill_rect(hdc, x + 1, y + 1, w - 2, 1, CR_HILIGHT);
        fill_rect(hdc, x + 1, y + 1, 1, h - 2, CR_HILIGHT);
        fill_rect(hdc, x + 1, y + h - 3, w - 2, 2, CR_SHADOW);
        fill_rect(hdc, x + w - 3, y + 1, 2, h - 2, CR_SHADOW);
    }
    draw_pixels(hdc, x + 4 + off, y + 3 + off, &pm_tool[TB[i].pic][0][0],
                16, 15, !en);
}

static void paint_toolbar(HDC hdc, const RECT *c)
{
    int i;

    fill_rect(hdc, 0, 0, c->right, TOOLBAR_H - 1, CR_FACE);
    fill_rect(hdc, 0, TOOLBAR_H - 1, c->right, 1, CR_FRAME);
    for (i = 0; i < NBUTTONS; i++) paint_button(hdc, i);
}

static int header_top(void) { return g_toolbar ? TOOLBAR_H : 0; }

/* String 273 to 276: the header's words. */
static void paint_header(HDC hdc, const RECT *c)
{
    int y = header_top(), st, sz, tm, end;
    HGDIOBJ was = 0;

    fill_rect(hdc, 0, y, c->right, HEADER_H - 1, CR_FACE);
    fill_rect(hdc, 0, y + HEADER_H - 1, c->right, 1, CR_FRAME);
    if (g_font) was = SelectObject(hdc, (HGDIOBJ)g_font);
    columns(&st, &sz, &tm, &end);
    text_at(hdc, 3, y, "Printer/Document Name", CR_FRAME);
    if (st) text_at(hdc, st + 1, y, "Status", CR_FRAME);
    if (sz) text_at(hdc, sz + 1, y, "Size", CR_FRAME);
    if (tm) text_at(hdc, tm + 1, y, "Time", CR_FRAME);
    if (g_kbd_cols) {
        /* The edge being set, as a line down the header. */
        int e = g_colw[0];

        if (g_kbd_cols == 2) e = st + g_colw[1];
        if (g_kbd_cols == 3) e = (sz ? sz : st) + g_colw[2];
        fill_rect(hdc, e - 1, y, 2, HEADER_H - 1, CR_FRAME);
    }
    if (was) SelectObject(hdc, was);
}

static void status_text(char *t, int max)
{
    const struct ipp_job *j = sel_job();
    int pr = sel_pr(), at;

    t[0] = 0;
    if (j) {
        /* String 2048, "Document %1 %2", and 2049 to 2052. */
        at = put_str(t, 0, "Document ", max);
        at = put_str(t, at, j->name[0] ? j->name : "(no title)", max);
        put_str(t, at, j->state == IPP_JOB_SENDING ? " is printing."
                     : j->state == IPP_JOB_PAUSED ? " is paused."
                     : " is queued.", max);
    } else if (pr >= 0) {
        /* String 128, "The printer is %1." */
        at = put_str(t, 0, "The printer is ", max);
        at = put_str(t, at, pr_state(pr, 0), max);
        put_str(t, at, ".", max);
    }
}

static void paint_status(HDC hdc, const RECT *c)
{
    char t[160];
    int y = c->bottom - STATUS_H;

    fill_rect(hdc, 0, y, c->right, 1, CR_FRAME);
    fill_rect(hdc, 0, y + 1, c->right, 1, CR_HILIGHT);
    fill_rect(hdc, 0, y + 2, c->right, STATUS_H - 2, CR_FACE);
    if (g_help) {
        text_at(hdc, 3, y + 3, g_help, CR_FRAME);
        return;
    }
    fill_rect(hdc, 8, y + 3, c->right - 16, 1, CR_SHADOW);
    fill_rect(hdc, 8, y + 3, 1, 13, CR_SHADOW);
    if (g_alert_waiting && g_alertmode == ALERT_IGNORE)
        put_str(t, 0, g_alert, (int)sizeof t);
    else
        status_text(t, (int)sizeof t);
    text_at(hdc, 12, y + 4, t, CR_FRAME);
}

static void status_update(void)
{
    RECT c;

    if (!g_pm || !g_statusbar) return;
    GetClientRect(g_pm, &c);
    c.top = (int16_t)(c.bottom - STATUS_H);
    InvalidateRect(g_pm, &c, FALSE);
}

static void toolbar_update(void)
{
    RECT c;

    if (!g_pm || !g_toolbar) return;
    GetClientRect(g_pm, &c);
    c.bottom = TOOLBAR_H;
    InvalidateRect(g_pm, &c, FALSE);
}

static void header_update(void)
{
    RECT c;

    if (!g_pm) return;
    GetClientRect(g_pm, &c);
    c.top = (int16_t)header_top();
    c.bottom = (int16_t)(c.top + HEADER_H);
    InvalidateRect(g_pm, &c, FALSE);
}

static void layout(void)
{
    RECT c;
    int top, bot;

    if (!g_pm || !g_list) return;
    GetClientRect(g_pm, &c);
    top = header_top() + HEADER_H;
    bot = c.bottom - (g_statusbar ? STATUS_H : 0);
    if (bot < top) bot = top;
    MoveWindow(g_list, 0, top, c.right, bot - top, TRUE);
    InvalidateRect(g_pm, NULL, TRUE);
}

/* ------------------------------------------------------------------ */
/* Fonts and columns                                                   */
/* ------------------------------------------------------------------ */

static void font_apply(void)
{
    g_rowh = 16;
    g_text_dy = 2;
    if (g_font) { DeleteObject((HGDIOBJ)g_font); g_font = 0; }
    if (g_lf.lfFaceName[0] && !same(g_lf.lfFaceName, FONT_FACE_NAME))
        g_font = CreateFontIndirect(&g_lf);
    if (g_font) {
        HDC d = GetDC(0);

        if (d) {
            TEXTMETRIC tm;
            HGDIOBJ was = SelectObject(d, (HGDIOBJ)g_font);

            GetTextMetrics(d, &tm);
            SelectObject(d, was);
            ReleaseDC(0, d);
            if (tm.tmHeight > g_rowh) g_rowh = tm.tmHeight;
            g_text_dy = (g_rowh - tm.tmHeight) / 2;
        }
    }
    rescroll();
    if (g_pm) InvalidateRect(g_pm, NULL, TRUE);
    if (g_list) InvalidateRect(g_list, NULL, TRUE);
}

static void font_choose(void)
{
    struct font_choice fc;
    unsigned i;

    for (i = 0; i < sizeof fc; i++) ((char *)&fc)[i] = 0;
    fc.flags = CF_SCREENFONTS;
    if (g_lf.lfFaceName[0]) {
        fc.lf = g_lf;
        fc.flags |= CF_INITTOLOGFONTSTRUCT;
    }
    if (!font_dialog(g_pm, &fc)) return;
    g_lf = fc.lf;
    font_apply();
}

/* The edge a point in the header is on: the column whose width it sets,
   0 to 2, or -1. */
static int edge_at(int x)
{
    int st, sz, tm, end;

    columns(&st, &sz, &tm, &end);
    if (x >= g_colw[0] - 3 && x <= g_colw[0] + 3) return 0;
    if (st && x >= st + g_colw[1] - 3 && x <= st + g_colw[1] + 3) return 1;
    if (sz && x >= sz + g_colw[2] - 3 && x <= sz + g_colw[2] + 3) return 2;
    return -1;
}

static void set_width(int col, int w)
{
    if (w < 24) w = 24;
    if (w > 1200) w = 1200;
    g_colw[col] = w;
    header_update();
    if (g_list) InvalidateRect(g_list, NULL, TRUE);
}

/* ------------------------------------------------------------------ */
/* Settings, in [spooler] as the real one keeps them                    */
/* ------------------------------------------------------------------ */

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0'
         : c >= 'A' && c <= 'F' ? c - 'A' + 10
         : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Little-endian words out of the real one's hex: 2C01 is 300. */
static int hex_words(const char *s, int *out, int max)
{
    int n = 0, i;

    for (i = 0; n < max; i += 4, n++) {
        int a = hexval(s[i]), b = hexval(s[i + 1]), c = hexval(s[i + 2]),
            d = hexval(s[i + 3]);

        if (a < 0 || b < 0 || c < 0 || d < 0) break;
        out[n] = (int)(int16_t)(uint16_t)((c << 12) | (d << 8) | (a << 4) | b);
    }
    return n;
}

static void words_hex(char *out, const int *w, int n)
{
    static const char H[] = "0123456789ABCDEF";
    int i, at = 0;

    for (i = 0; i < n; i++) {
        unsigned v = (unsigned)(uint16_t)w[i];

        out[at++] = H[(v >> 4) & 15]; out[at++] = H[v & 15];
        out[at++] = H[(v >> 12) & 15]; out[at++] = H[(v >> 8) & 15];
    }
    out[at] = 0;
}

static const char *const PRIO[3] = { "low", "medium", "high" };
static const char *const ALERTS[3] = { "always", "flash", "ignore" };

static int yes(const char *key, int def)
{
    char v[8];

    profile_get(w16_win_ini(), "spooler", key, def ? "yes" : "no", v,
                (int)sizeof v);
    return lower(v[0]) == 'y' || v[0] == '1';
}

static void load_settings(RECT *r, int *show)
{
    char v[64];
    int w[11], n, i;

    profile_get(w16_win_ini(), "spooler", "msctls_headerbar", "", v,
                (int)sizeof v);
    n = hex_words(v, w, 4);
    for (i = 0; i < 3 && i < n; i++) if (w[i] > 0) g_colw[i] = w[i];
    profile_get(w16_win_ini(), "spooler", "priority", "medium", v,
                (int)sizeof v);
    for (i = 0; i < 3; i++) if (same(v, PRIO[i])) g_priority = i;
    profile_get(w16_win_ini(), "spooler", "inactivealert", "flash", v,
                (int)sizeof v);
    for (i = 0; i < 3; i++) if (same(v, ALERTS[i])) g_alertmode = i;
    /* WINDOWPLACEMENT as the real one writes it: length, flags, show,
       the two points, and the restored rectangle. */
    profile_get(w16_win_ini(), "spooler", "windowstate", "", v,
                (int)sizeof v);
    if (hex_words(v, w, 11) == 11 && w[0] == 22 && w[9] > w[7] + 100
        && w[10] > w[8] + 80) {
        r->left = (int16_t)w[7]; r->top = (int16_t)w[8];
        r->right = (int16_t)w[9]; r->bottom = (int16_t)w[10];
        *show = w[2];
    }
    /* These are this file's own, beside the real one's. */
    g_show_time = yes("DisplayTime", 1);
    g_show_size = yes("DisplaySize", 1);
    g_show_status = yes("DisplayStatus", 1);
    g_toolbar = yes("Toolbar", 1);
    g_statusbar = yes("StatusBar", 1);
    profile_get(w16_win_ini(), "spooler", "FaceName", "", v, (int)sizeof v);
    if (v[0]) {
        for (i = 0; i < 31 && v[i]; i++) g_lf.lfFaceName[i] = v[i];
        g_lf.lfFaceName[i] = 0;
        g_lf.lfHeight = (int16_t)profile_get_int(w16_win_ini(), "spooler",
                                                 "FaceHeight", 0);
        g_lf.lfWeight = (int16_t)profile_get_int(w16_win_ini(), "spooler",
                                                 "FaceWeight", 400);
    }
}

static void save_settings(void)
{
    char v[64];
    int w[11];
    RECT r;

    w[0] = g_colw[0]; w[1] = g_colw[1]; w[2] = g_colw[2]; w[3] = -100;
    words_hex(v, w, 4);
    profile_write(w16_win_ini(), "spooler", "msctls_headerbar", v);
    profile_write(w16_win_ini(), "spooler", "priority", PRIO[g_priority]);
    profile_write(w16_win_ini(), "spooler", "inactivealert",
                  ALERTS[g_alertmode]);
    if (g_pm && !IsIconic(g_pm)) {
        GetWindowRect(g_pm, &r);
        w[0] = 22; w[1] = 0; w[2] = 1;
        w[3] = w[4] = w[5] = w[6] = 40;
        w[7] = r.left; w[8] = r.top; w[9] = r.right; w[10] = r.bottom;
        words_hex(v, w, 11);
        profile_write(w16_win_ini(), "spooler", "windowstate", v);
    }
    profile_write(w16_win_ini(), "spooler", "DisplayTime",
                  g_show_time ? "yes" : "no");
    profile_write(w16_win_ini(), "spooler", "DisplaySize",
                  g_show_size ? "yes" : "no");
    profile_write(w16_win_ini(), "spooler", "DisplayStatus",
                  g_show_status ? "yes" : "no");
    profile_write(w16_win_ini(), "spooler", "Toolbar", g_toolbar ? "yes" : "no");
    profile_write(w16_win_ini(), "spooler", "StatusBar",
                  g_statusbar ? "yes" : "no");
    if (g_lf.lfFaceName[0]) {
        profile_write(w16_win_ini(), "spooler", "FaceName", g_lf.lfFaceName);
        put_num(v, 0, (uint32_t)(g_lf.lfHeight < 0 ? -g_lf.lfHeight
                                                   : g_lf.lfHeight), 16);
        if (g_lf.lfHeight < 0) {
            char t[16];
            t[0] = '-';
            put_str(t, 1, v, 16);
            profile_write(w16_win_ini(), "spooler", "FaceHeight", t);
        } else {
            profile_write(w16_win_ini(), "spooler", "FaceHeight", v);
        }
        put_num(v, 0, (uint32_t)g_lf.lfWeight, 16);
        profile_write(w16_win_ini(), "spooler", "FaceWeight", v);
    }
}

/* ------------------------------------------------------------------ */
/* Background Printing                                                 */
/* ------------------------------------------------------------------ */

/*
 * **PRINTMAN.EXE's TEMPLATE 11**, 240 by 116 dialog units, control for
 * control at 3.1's two pixels a unit, as prdlg.c draws COMMDLG's. The
 * priority is kept and said and changes nothing - the spooler here is a
 * kernel thread that sends as fast as the network takes it, so there is
 * no time slice to give away - and Send Documents Directly to Network is
 * greyed, being a WfW redirector's.
 */
#define DU(v) ((v) * 2)

#define ID_LOW    110
#define ID_NORMAL 111
#define ID_HIGH   112
#define ID_ALWAYS 100
#define ID_FLASH  101
#define ID_IGNORE 102
#define ID_DIRECT 82
#define ID_HELPBT 93

struct ctl {
    const char *cls;
    DWORD style;
    const char *text;
    int x, y, w, h, id;
};

static const struct ctl BG[] = {
    { "BUTTON", BS_GROUPBOX, "Printing Priority", 4, 2, 184, 48, -1 },
    { "BUTTON", BS_RADIOBUTTON | WS_GROUP | WS_TABSTOP,
      "&Low (Other applications run quickly)", 8, 14, 176, 10, ID_LOW },
    { "BUTTON", BS_RADIOBUTTON, "&Normal", 8, 26, 176, 10, ID_NORMAL },
    { "BUTTON", BS_RADIOBUTTON, "Hi&gh (Documents print quickly)",
      8, 38, 176, 10, ID_HIGH },
    { "BUTTON", BS_GROUPBOX, "Message Notification When Inactive",
      4, 52, 184, 48, -1 },
    { "BUTTON", BS_RADIOBUTTON | WS_GROUP | WS_TABSTOP,
      "&Display all warnings", 8, 64, 176, 10, ID_ALWAYS },
    { "BUTTON", BS_RADIOBUTTON, "&Flash Print Manager window",
      8, 76, 176, 10, ID_FLASH },
    { "BUTTON", BS_RADIOBUTTON, "&Ignore all warnings",
      8, 88, 176, 10, ID_IGNORE },
    { "BUTTON", BS_AUTOCHECKBOX | WS_GROUP | WS_TABSTOP | WS_DISABLED,
      "&Send Documents Directly to Network", 4, 102, 184, 10, ID_DIRECT },
    { "BUTTON", BS_DEFPUSHBUTTON | WS_GROUP | WS_TABSTOP, "OK",
      196, 6, 40, 14, IDOK },
    { "BUTTON", BS_PUSHBUTTON | WS_GROUP | WS_TABSTOP, "Cancel",
      196, 23, 40, 14, IDCANCEL },
    { "BUTTON", BS_PUSHBUTTON | WS_GROUP | WS_TABSTOP, "&Help",
      196, 40, 40, 14, ID_HELPBT },
};

static BOOL bg_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        CheckRadioButton(dlg, ID_LOW, ID_HIGH, ID_LOW + g_priority);
        CheckRadioButton(dlg, ID_ALWAYS, ID_IGNORE, ID_ALWAYS + g_alertmode);
        return TRUE;
    case WM_COMMAND:
        switch ((int)wp) {
        case ID_LOW: case ID_NORMAL: case ID_HIGH:
            CheckRadioButton(dlg, ID_LOW, ID_HIGH, (int)wp);
            return TRUE;
        case ID_ALWAYS: case ID_FLASH: case ID_IGNORE:
            CheckRadioButton(dlg, ID_ALWAYS, ID_IGNORE, (int)wp);
            return TRUE;
        case IDOK: {
            int i;

            for (i = 0; i < 3; i++) {
                if (IsDlgButtonChecked(dlg, ID_LOW + i)) g_priority = i;
                if (IsDlgButtonChecked(dlg, ID_ALWAYS + i)) g_alertmode = i;
            }
            save_settings();
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        case ID_HELPBT:
            winhelp_request("PRINTMAN.HLP", HELP_KEY, 0, "background printing");
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void background_dialog(void)
{
    HWND dlg = dlg_open("Background Printing", DU(240), DU(116), g_pm,
                        bg_proc);
    unsigned i;

    if (!dlg) return;
    for (i = 0; i < sizeof BG / sizeof BG[0]; i++)
        CreateWindow(BG[i].cls, BG[i].text, BG[i].style | WS_CHILD | WS_VISIBLE,
                     DU(BG[i].x), DU(BG[i].y), DU(BG[i].w), DU(BG[i].h),
                     dlg, (HMENU)(UINT)BG[i].id, 0, NULL);
    dlg_run(dlg, 0);
}

/* ------------------------------------------------------------------ */
/* Menu help                                                           */
/* ------------------------------------------------------------------ */

/* The status line's help for each menu item, in this project's words:
   which items have a line is PRINTMAN.EXE's, 4096 onwards and 12353. */
static const struct { int id; const char *s; } HELP[] = {
    { IDM_PAUSEPR,    "Holds back everything for the selected printer" },
    { IDM_RESUMEPR,   "Lets the selected printer print again" },
    { IDM_DEFAULT,    "Makes the selected printer the one programs use" },
    { IDM_EXIT,       "Ends Print Manager" },
    { IDM_PAUSEDOC,   "Holds back the selected document" },
    { IDM_RESUMEDOC,  "Lets the selected document print again" },
    { IDM_DELETE,     "Takes the selected document out of the queue" },
    { IDM_UP,         "Prints the selected document sooner" },
    { IDM_DOWN,       "Prints the selected document later" },
    { IDM_VTIME,      "Shows the Time column, or hides it" },
    { IDM_VSIZE,      "Shows the Size column, or hides it" },
    { IDM_VSTATUS,    "Shows the Status column, or hides it" },
    { IDM_REFRESH,    "Asks the printers for their queues again" },
    { IDM_OTHERNET,   "Shows the queue of a printer on the network" },
    { IDM_TOOLBAR,    "Shows the toolbar, or hides it" },
    { IDM_STATUSBAR,  "Shows the status bar, or hides it" },
    { IDM_FONT,       "Chooses the font Print Manager lists in" },
    { IDM_COLWIDTHS,  "Makes the columns wider or narrower" },
    { IDM_BACKGROUND, "Chooses how printing shares the computer" },
    { IDM_SEPARATOR,  "Chooses a page to print between documents" },
    { IDM_SETUP,      "Adds printers and sets them up" },
    { IDM_HCONTENTS,  "Opens Print Manager Help" },
    { IDM_HSEARCH,    "Finds a Print Manager Help topic by keyword" },
    { IDM_HHELP,      "Explains how Help works" },
    { IDM_ABOUT,      "Shows the version and copyright" },
};

static const char *const POPHELP[5] = {
    "Printers: hold, release, choose the default",
    "Documents in the queue: hold, release, reorder, delete",
    "What the window shows",
    "Print Manager's settings",
    "Print Manager Help",
};

static void menu_help(WPARAM item, LPARAM lp)
{
    UINT flags = LOWORD(lp);
    const char *was = g_help;
    unsigned i;

    g_help = NULL;
    if (!(flags == 0xFFFF && HIWORD(lp) == 0)) {
        if (flags & MF_POPUP) {
            for (i = 0; i < 5; i++)
                if ((WPARAM)g_pop[i] == item) g_help = POPHELP[i];
        } else {
            for (i = 0; i < sizeof HELP / sizeof HELP[0]; i++)
                if (HELP[i].id == (int)item) g_help = HELP[i].s;
        }
        if (!g_help) g_help = "";
    }
    if (g_help != was) status_update();
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static void set_grey(HMENU bar, UINT id, int on)
{
    menu_set_state(bar, id, (UINT)(on ? MF_ENABLED : MF_GRAYED),
                   MF_GRAYED | MF_DISABLED);
}

static void set_check(HMENU bar, UINT id, int on)
{
    menu_set_state(bar, id, (UINT)(on ? MF_CHECKED : MF_UNCHECKED),
                   MF_CHECKED);
}

static void refresh(void)
{
    rebuild();
    g_seen = ipp_changes();
    changed();
}

static void delete_doc(void)
{
    const struct ipp_job *j = sel_job();
    char t[160];
    int at;

    if (!j) return;
    /* String 3's question, in this project's words. */
    at = put_str(t, 0, "Stop printing and delete ",
                 (int)sizeof t);
    at = put_str(t, at, j->name[0] ? j->name : "(no title)", (int)sizeof t);
    put_str(t, at, "?", (int)sizeof t);
    if (MessageBox(g_pm, t, "Print Manager", MB_OKCANCEL) != IDOK) return;
    ipp_job_delete(j->id);
    refresh();
}

/* Closing with documents waiting cancels them: string 4. 1 to close. */
static int may_close(void)
{
    struct ipp_job js[MAX_JOBS];
    int n = ipp_jobs(js, MAX_JOBS), i;

    if (!n) return 1;
    if (MessageBox(g_pm, "Documents are still waiting to print. Closing "
                   "Print Manager deletes them.", "Print Manager", MB_OKCANCEL) != IDOK)
        return 0;
    for (i = 0; i < n; i++) ipp_job_delete(js[i].id);
    return 1;
}

static void about_box(void)
{
    MessageBox(g_pm,
               "Mullion Print Manager\r\n"
               "The printers in WIN.INI and the documents waiting for "
               "them, sent to a printer on the network by IPP.",
               "About Print Manager", MB_OK);
}

static void command(int id)
{
    const struct ipp_job *j = sel_job();
    int pr = sel_pr();

    switch (id) {
    case IDM_PAUSEPR:
        if (pr >= 0) ipp_printer_pause(g_pr[pr].port, 1);
        break;
    case IDM_RESUMEPR:
        if (pr >= 0) ipp_printer_pause(g_pr[pr].port, 0);
        break;
    case IDM_DEFAULT:
        if (pr >= 0) prdc_set_default(&g_pr[pr]);
        break;
    case IDM_EXIT:
        SendMessage(g_pm, WM_CLOSE, 0, 0);
        return;
    case IDM_PAUSEDOC:
        if (j && can(id)) ipp_job_pause(j->id, 1);
        break;
    case IDM_RESUMEDOC:
        if (j && can(id)) ipp_job_pause(j->id, 0);
        break;
    case IDM_DELETE:
        delete_doc();
        return;
    case IDM_UP:
    case IDM_DOWN:
        if (j && can(id)) {
            ipp_job_move(j->id, id == IDM_UP);
            refresh();
        }
        return;
    case IDM_VTIME:   g_show_time = !g_show_time; break;
    case IDM_VSIZE:   g_show_size = !g_show_size; break;
    case IDM_VSTATUS: g_show_status = !g_show_status; break;
    case IDM_REFRESH: break;
    case IDM_TOOLBAR:
        g_toolbar = !g_toolbar;
        layout();
        break;
    case IDM_STATUSBAR:
        g_statusbar = !g_statusbar;
        layout();
        break;
    case IDM_FONT:
        font_choose();
        break;
    case IDM_COLWIDTHS:
        g_kbd_cols = 1;
        header_update();
        if (g_list) SetFocus(g_list);
        return;
    case IDM_BACKGROUND:
        background_dialog();
        break;
    case IDM_SETUP:
        prdlg_printer_setup(g_pm);
        break;
    case IDM_HCONTENTS:
        winhelp_request("PRINTMAN.HLP", HELP_INDEX, 0, NULL);
        return;
    case IDM_HSEARCH:
        winhelp_request("PRINTMAN.HLP", HELP_PARTIALKEY, 0, "");
        return;
    case IDM_HHELP:
        winhelp_request("PRINTMAN.HLP", HELP_HELPONHELP, 0, NULL);
        return;
    case IDM_ABOUT:
        about_box();
        return;
    }
    refresh();
    header_update();
}

/* Set Column Widths from the keyboard: the arrows move the edge, Tab
   goes to the next one, Enter keeps it and Escape puts it back. */
static int g_kbd_saved[3];

static int column_keys(WPARAM vk)
{
    int c = g_kbd_cols - 1;

    switch (vk) {
    case VK_LEFT:  set_width(c, g_colw[c] - 4); return 1;
    case VK_RIGHT: set_width(c, g_colw[c] + 4); return 1;
    case VK_TAB:
        g_kbd_cols = g_kbd_cols % 3 + 1;
        header_update();
        return 1;
    case VK_RETURN:
        g_kbd_cols = 0;
        header_update();
        save_settings();
        return 1;
    case VK_ESCAPE:
        g_colw[0] = g_kbd_saved[0];
        g_colw[1] = g_kbd_saved[1];
        g_colw[2] = g_kbd_saved[2];
        g_kbd_cols = 0;
        header_update();
        if (g_list) InvalidateRect(g_list, NULL, TRUE);
        return 1;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Alerts                                                              */
/* ------------------------------------------------------------------ */

/*
 * **WHAT THE SPOOLER SAYS IS SAID AS THE BACKGROUND PRINTING DIALOG
 * CHOSE**: at once when Print Manager is active or the choice is to
 * display every warning; by flashing until it is activated when the
 * choice is to flash, which was 3.1's default; and only on the status
 * line when the choice is to ignore them.
 */
static void take_alerts(void)
{
    if (!g_alert_waiting && ipp_take_alert(g_alert, (int)sizeof g_alert)) {
        g_alert_waiting = 1;
        status_update();
    }
    if (!g_alert_waiting) return;
    if (GetActiveWindow() == g_pm || g_alertmode == ALERT_ALWAYS) {
        g_alert_waiting = 0;
        FlashWindow(g_pm, FALSE);
        /* An icon clicked on, or a warning that is always shown: the
           window comes up with it, so that what it is about is there. */
        if (IsIconic(g_pm)) ShowWindow(g_pm, SW_RESTORE);
        MessageBox(g_pm, g_alert, "Print Manager", MB_OK);
        status_update();
    } else if (g_alertmode == ALERT_FLASH) {
        static int phase;

        /* FlashWindow here sets the state it is given rather than
           toggling it, so the alternation is the caller's. */
        phase = !phase;
        FlashWindow(g_pm, phase);
    }
}

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

static void tick(void)
{
    int sending = 0, k;

    for (k = 0; k < g_njob; k++)
        if (g_job[k].state == IPP_JOB_SENDING) sending = 1;
    if (ipp_changes() != g_seen || sending) refresh();
    take_alerts();
    /* Opened by the spooler and still an icon: gone when the queue is. */
    if (g_auto && IsIconic(g_pm) && !ipp_pending() && !g_alert_waiting) {
        kprintf("pm: the queue is empty, Print Manager closes\n");
        DestroyWindow(g_pm);
    }
}

static LRESULT pm_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        read_intl();
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT c;
        HDC hdc = BeginPaint(h, &ps);

        if (!hdc) return 0;
        GetClientRect(h, &c);
        if (g_toolbar) paint_toolbar(hdc, &c);
        paint_header(hdc, &c);
        if (g_statusbar) paint_status(hdc, &c);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFOCUS:
        if (g_list) SetFocus(g_list);
        return 0;
    case WM_ACTIVATE:
        if (wp) {
            g_auto = 0;             /* looked at: it stays */
            if (g_alert_waiting) win_set_timer(h, TIMER_ID, 50, 0);
        }
        break;
    case WM_TIMER:
        if (wp == TIMER_ID) {
            win_set_timer(h, TIMER_ID, TIMER_MS, 0);
            tick();
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if ((HWND)wp == h && LOWORD(lp) == HTCLIENT) {
            POINT p;
            int y;

            GetCursorPos(&p);
            ScreenToClient(h, &p);
            y = header_top();
            if (g_drag_col >= 0 ||
                (p.y >= y && p.y < y + HEADER_H && edge_at(p.x) >= 0)) {
                cursor_set(cursor_predefined(IDC_SIZEWE));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int mx = (int)(int16_t)LOWORD(lp), my = (int)(int16_t)HIWORD(lp);
        int i, y = header_top();

        if (g_toolbar && my < TOOLBAR_H) {
            for (i = 0; i < NBUTTONS; i++)
                if (mx >= tb_x(i) && mx < tb_x(i) + TB_W
                    && my >= TB_Y && my < TB_Y + TB_H && tb_enabled(i)) {
                    g_tb_pressed = i;
                    toolbar_update();
                    UpdateWindow(h);
                    g_tb_pressed = -1;
                    command(TB[i].cmd);
                    toolbar_update();
                    return 0;
                }
            return 0;
        }
        if (my >= y && my < y + HEADER_H && (i = edge_at(mx)) >= 0) {
            g_drag_col = i;
            g_drag_x0 = mx;
            g_drag_w0 = g_colw[i];
            SetCapture(h);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_drag_col >= 0)
            set_width(g_drag_col,
                      g_drag_w0 + (int)(int16_t)LOWORD(lp) - g_drag_x0);
        return 0;
    case WM_LBUTTONUP:
        if (g_drag_col >= 0) {
            g_drag_col = -1;
            ReleaseCapture();
            save_settings();
        }
        return 0;
    case WM_MENUSELECT:
        menu_help(wp, lp);
        return 0;
    case WM_INITMENU: {
        HMENU bar = GetMenu(h);

        if (!bar) return 0;
        set_grey(bar, IDM_PAUSEPR, can(IDM_PAUSEPR));
        set_grey(bar, IDM_RESUMEPR, can(IDM_RESUMEPR));
        set_grey(bar, IDM_DEFAULT, can(IDM_DEFAULT));
        set_grey(bar, IDM_PAUSEDOC, can(IDM_PAUSEDOC));
        set_grey(bar, IDM_RESUMEDOC, can(IDM_RESUMEDOC));
        set_grey(bar, IDM_DELETE, can(IDM_DELETE));
        set_grey(bar, IDM_UP, can(IDM_UP));
        set_grey(bar, IDM_DOWN, can(IDM_DOWN));
        set_check(bar, IDM_VTIME, g_show_time);
        set_check(bar, IDM_VSIZE, g_show_size);
        set_check(bar, IDM_VSTATUS, g_show_status);
        set_check(bar, IDM_TOOLBAR, g_toolbar);
        set_check(bar, IDM_STATUSBAR, g_statusbar);
        return 0;
    }
    case WM_COMMAND:
        command((int)wp);
        return 0;
    case WM_KEYDOWN:
        if (g_kbd_cols) { column_keys(wp); return 0; }
        if (wp == VK_DELETE) { command(IDM_DELETE); return 0; }
        break;
    case WM_CLOSE:
        if (!may_close()) return 0;
        save_settings();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: {
        int i;

        /* The queue was Print Manager's in 3.1 and went with it: what it
           paused or found stalled starts afresh the next time. */
        for (i = 0; i < g_npr; i++) ipp_printer_pause(g_pr[i].port, 0);
        win_kill_timer(h, TIMER_ID);
        if (g_font) { DeleteObject((HGDIOBJ)g_font); g_font = 0; }
        g_pm = g_list = 0;
        g_auto = 0;
        g_alert_waiting = 0;
        g_seen = 0xFFFFFFFFu;
        break;
    }
    }
    return DefWindowProc(h, msg, wp, lp);
}

/*
 * The list child forwards a key Set Column Widths owns to the frame,
 * because the focus is in the list while the edges are being moved.
 */
static LRESULT list_outer(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN && g_kbd_cols) {
        column_keys(wp);
        return 0;
    }
    return list_proc(h, msg, wp, lp);
}

void printman_init(void)
{
    WNDCLASS wc;

    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = pm_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = IDI_PRINTER;
    wc.hCursor       = 0;
    wc.hbrBackground = (HBRUSH)GetStockObject(LTGRAY_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "PrintManager";
    RegisterClass(&wc);

    wc.lpfnWndProc   = list_outer;
    wc.hIcon         = 0;
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = "PrintManagerList";
    RegisterClass(&wc);
}

int printman_is_open(void)
{
    return g_pm != 0;
}

static void open_window(int show)
{
    HMENU bar, prn, doc, view, opt, help;
    RECT r;
    int sh = 1;

    r.left = 40; r.top = 40; r.right = 640; r.bottom = 340;
    load_settings(&r, &sh);
    font_apply();

    bar  = CreateMenu();
    prn  = CreatePopupMenu();
    doc  = CreatePopupMenu();
    view = CreatePopupMenu();
    opt  = CreatePopupMenu();
    help = CreatePopupMenu();
    /* MENU 1, with the network items PRINTMAN.EXE leaves out when there
       is no network: Connect, Disconnect, Share and Stop Sharing. */
    AppendMenu(prn, 0, IDM_PAUSEPR, "&Pause Printer");
    AppendMenu(prn, 0, IDM_RESUMEPR, "&Resume Printer");
    AppendMenu(prn, MF_SEPARATOR, 0, NULL);
    AppendMenu(prn, 0, IDM_DEFAULT, "Set &Default Printer");
    AppendMenu(prn, MF_SEPARATOR, 0, NULL);
    AppendMenu(prn, 0, IDM_EXIT, "E&xit\tAlt+F4");
    AppendMenu(doc, 0, IDM_PAUSEDOC, "P&ause Printing Document");
    AppendMenu(doc, 0, IDM_RESUMEDOC, "R&esume Printing Document");
    AppendMenu(doc, MF_SEPARATOR, 0, NULL);
    AppendMenu(doc, 0, IDM_DELETE, "&Delete Document\tDel");
    AppendMenu(doc, 0, IDM_UP, "Move Document &Up");
    AppendMenu(doc, 0, IDM_DOWN, "Move Document Do&wn");
    AppendMenu(view, 0, IDM_VTIME, "&Time/Date Sent");
    AppendMenu(view, 0, IDM_VSIZE, "&Print File Size");
    AppendMenu(view, 0, IDM_VSTATUS, "&Status Text");
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    /* Greyed in the real one for a local queue, which it watches itself. */
    AppendMenu(view, MF_GRAYED, IDM_REFRESH, "&Refresh \tF5");
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    AppendMenu(view, MF_GRAYED, IDM_OTHERNET, "&Other Network Printer...");
    AppendMenu(opt, 0, IDM_TOOLBAR, "&Toolbar");
    AppendMenu(opt, 0, IDM_STATUSBAR, "&Status Bar");
    AppendMenu(opt, MF_SEPARATOR, 0, NULL);
    AppendMenu(opt, 0, IDM_FONT, "&Font...");
    AppendMenu(opt, 0, IDM_COLWIDTHS, "Set &Column Widths");
    AppendMenu(opt, MF_SEPARATOR, 0, NULL);
    AppendMenu(opt, 0, IDM_BACKGROUND, "&Background Printing...");
    /* A separator page is drawn by the driver before the document, and
       nothing here draws one: greyed as a gap. */
    AppendMenu(opt, MF_GRAYED, IDM_SEPARATOR, "S&eparator Pages...");
    AppendMenu(opt, MF_SEPARATOR, 0, NULL);
    AppendMenu(opt, 0, IDM_SETUP, "&Printer Setup...");
    AppendMenu(help, 0, IDM_HCONTENTS, "&Contents");
    AppendMenu(help, 0, IDM_HSEARCH, "&Search for Help On...");
    AppendMenu(help, 0, IDM_HHELP, "&How to Use Help");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, 0, IDM_ABOUT, "&About Print Manager...");
    AppendMenu(bar, MF_POPUP, (UINT)prn, "&Printer");
    AppendMenu(bar, MF_POPUP, (UINT)doc, "&Document");
    AppendMenu(bar, MF_POPUP, (UINT)view, "&View");
    AppendMenu(bar, MF_POPUP, (UINT)opt, "&Options");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");
    g_pop[0] = prn; g_pop[1] = doc; g_pop[2] = view; g_pop[3] = opt;
    g_pop[4] = help;

    g_pm = CreateWindow("PrintManager", "Print Manager", WS_OVERLAPPEDWINDOW,
                        r.left, r.top, r.right - r.left, r.bottom - r.top,
                        0, bar, 0, NULL);
    if (!g_pm) return;
    g_list = CreateWindow("PrintManagerList", "", WS_CHILD | WS_VISIBLE |
                          WS_VSCROLL, 0, 0, 10, 10, g_pm, (HMENU)1, 0, NULL);
    g_sel = 0;
    g_top = 0;
    layout();
    refresh();
    win_set_timer(g_pm, TIMER_ID, TIMER_MS, 0);
    if (show == SW_SHOWMINNOACTIVE) {
        ShowWindow(g_pm, SW_SHOWMINNOACTIVE);
    } else {
        ShowWindow(g_pm, sh == 3 ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
        SetActiveWindow(g_pm);
        if (g_list) SetFocus(g_list);
    }
    g_kbd_saved[0] = g_colw[0];
    g_kbd_saved[1] = g_colw[1];
    g_kbd_saved[2] = g_colw[2];
}

void printman_open(void)
{
    if (g_pm) {
        if (IsIconic(g_pm)) ShowWindow(g_pm, SW_SHOWNORMAL);
        SetActiveWindow(g_pm);
        return;
    }
    g_auto = 0;
    open_window(SW_SHOWNORMAL);
}

void printman_open_auto(void)
{
    if (g_pm) return;
    kprintf("pm: a document is waiting, Print Manager starts as an icon\n");
    open_window(SW_SHOWMINNOACTIVE);
    g_auto = g_pm != 0;
}
