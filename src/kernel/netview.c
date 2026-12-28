/*
 * netview.c - Network, the computers on the network and the directories
 * each shares, milestone 46.
 *
 * **3.1 HAD NO SUCH PROGRAM.** Windows for Workgroups browsed its
 * workgroup only inside File Manager's Connect Network Drive, and
 * Network Neighborhood is Windows 95's - so this is not a copy of either,
 * decided in December 2026 by the person whose project this is: a window
 * of 3.1's own parts, two lists and a status line, the way Wireless
 * Networks and the Task List were done.
 *
 * What it shows is what Connect Network Drive's Browse finds, and by
 * the same code: netbrowse.c for the computers (WS-Discovery, mDNS) and
 * netuse_list_shares for what one shares, which logs on as the account
 * last used for that computer or asks. Opening a share connects it to
 * the first free drive letter and opens File Manager there - so a share
 * looked at here is a drive like any other, and Disconnect Network
 * Drive is how it goes again.
 *
 * **THE LOOKING IS DONE ON A THREAD OF ITS OWN**: netbrowse waits a few
 * seconds for answers, and a window that stops painting for that long
 * looks hung. The thread fills a table and counts a generation; the
 * window's timer sees the count move and fills its list. Listing a
 * computer's shares stays on the window's own thread, because it may
 * have to ask for a password.
 */

#include "types.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "control.h"
#include "cursor.h"
#include "wintimer.h"
#include "thread.h"
#include "net.h"
#include "netbrowse.h"
#include "srvsvc.h"
#include "smbfs.h"
#include "netuse.h"
#include "filemgr.h"
#include "vfs.h"
#include "winhelp.h"
#include "dialog.h"
#include "serial.h"
#include "netview.h"

#define IDM_OPEN        101
#define IDM_CONNECT     102
#define IDM_DISCONNECT  103
#define IDM_EXIT        104
#define IDM_REFRESH     201
#define IDM_HELP        301
#define IDM_ABOUT       302

#define IDC_COMPS       1
#define IDC_SHARES      2

#define COMPS_MAX       32
#define SHARES_MAX      48
#define TIMER_ID        1
#define TIMER_MS        250
#define LOOK_MS         2500

#define MARGIN          6
#define LABEL_H         (FONT_HEIGHT + 6)
#define STATUS_H        (FONT_HEIGHT + 6)

static HWND g_frame, g_comps, g_shares;

/* What the thread found: written by it, read by the timer once the
   generation has moved. */
static struct net_computer g_found[COMPS_MAX];
static volatile int g_found_n, g_gen, g_busy;
static int g_shown_gen;

/* The computers in the list, in the list's order, and the one whose
   shares are on the right. */
static struct net_computer g_list[COMPS_MAX];
static int g_nlist, g_open = -1;
static struct srvsvc_share g_sh[SHARES_MAX];
static int g_nsh;

static char g_status[160];

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static int same_name(const char *a, const char *b)
{
    while (*a && *b && up(*a) == up(*b)) { a++; b++; }
    return !*a && !*b;
}

static void cat(char *d, const char *s, int max)
{
    int n = slen(d);

    scopy(d + n, s, max - n);
}

static void cat_num(char *d, int v, int max)
{
    char t[12];
    int k = 0;

    if (v < 0) v = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) {
        char one[2] = { t[--k], 0 };

        cat(d, one, max);
    }
}

static void status(const char *s)
{
    RECT r;

    scopy(g_status, s, sizeof g_status);
    if (!g_frame) return;
    GetClientRect(g_frame, &r);
    r.top = r.bottom - STATUS_H;
    InvalidateRect(g_frame, &r, TRUE);
}

/* ---- looking for computers, on a thread ---------------------------- */

static void look_thread(void *arg)
{
    static struct net_computer tmp[COMPS_MAX];
    int n, i;

    (void)arg;
    n = netbrowse(tmp, COMPS_MAX, LOOK_MS);
    if (n < 0) n = 0;
    for (i = 0; i < n; i++) g_found[i] = tmp[i];
    g_found_n = n;
    g_gen++;
    g_busy = 0;
    thread_exit();
}

static void look(void)
{
    if (g_busy) return;
    if (!net_ip()) {
        status("This computer has no network connection.");
        return;
    }
    g_busy = 1;
    if (!thread_create("netview", look_thread, NULL, 32768)) {
        g_busy = 0;
        status("The network could not be searched just now.");
        return;
    }
    status("Looking for computers on the network...");
}

/* The thread's answer into the list, keeping the computer that was
   chosen if it is still there. */
static void take_found(void)
{
    char keep[64];
    int i, sel = -1;

    keep[0] = 0;
    if (g_open >= 0) scopy(keep, g_list[g_open].name, sizeof keep);
    g_nlist = g_found_n;
    for (i = 0; i < g_nlist; i++) g_list[i] = g_found[i];
    listbox_reset(g_comps);
    for (i = 0; i < g_nlist; i++) {
        listbox_add(g_comps, g_list[i].name);
        if (keep[0] && same_name(g_list[i].name, keep)) sel = i;
    }
    if (sel >= 0) listbox_select(g_comps, sel);
    else if (g_open >= 0) {
        g_open = -1;
        g_nsh = 0;
        listbox_reset(g_shares);
        InvalidateRect(g_frame, NULL, TRUE);
    }
    {
        char s[96] = "";

        if (!g_nlist)
            scopy(s, "No computer on the network answered.", sizeof s);
        else {
            cat_num(s, g_nlist, sizeof s);
            cat(s, g_nlist == 1 ? " computer" : " computers", sizeof s);
            cat(s, " on the network. Open one to see what it shares.",
                sizeof s);
        }
        status(s);
    }
}

/* ---- a computer, and its shares ------------------------------------ */

static void open_computer(int i)
{
    char s[160];
    uint32_t st;
    int k;

    if (i < 0 || i >= g_nlist) return;
    g_open = i;
    g_nsh = 0;
    listbox_reset(g_shares);
    InvalidateRect(g_frame, NULL, TRUE);

    scopy(s, "Asking \\\\", sizeof s);
    cat(s, g_list[i].name, sizeof s);
    cat(s, " what it shares...", sizeof s);
    status(s);
    UpdateWindow(g_frame);

    k = netuse_list_shares(g_frame, g_list[i].name, g_list[i].ip, g_sh,
                           SHARES_MAX, &st);
    if (k == -2) {
        status("");
        return;
    }
    if (k < 0) {
        status(smb_status_text(st));
        return;
    }
    g_nsh = k;
    for (k = 0; k < g_nsh; k++) {
        char line[140];
        int n;

        scopy(line, g_sh[k].name, 20);
        for (n = slen(line); n < 20; n++) line[n] = ' ';
        line[n] = 0;
        cat(line, g_sh[k].remark, sizeof line);
        listbox_add(g_shares, line);
    }
    if (g_nsh) listbox_select(g_shares, 0);
    s[0] = 0;
    if (!g_nsh) scopy(s, "That computer shares no directories.", sizeof s);
    else {
        cat_num(s, g_nsh, sizeof s);
        cat(s, g_nsh == 1 ? " shared directory" : " shared directories",
            sizeof s);
        cat(s, " on \\\\", sizeof s);
        cat(s, g_list[i].name, sizeof s);
        cat(s, ".", sizeof s);
    }
    status(s);
}

/* A share connected to the first free letter and opened in File
   Manager, or the reason it was not said. */
static void open_share(int i)
{
    char unc[140], s[160];
    char l;

    if (g_open < 0 || i < 0 || i >= g_nsh) return;
    scopy(unc, "\\\\", sizeof unc);
    cat(unc, g_list[g_open].name, sizeof unc);
    cat(unc, "\\", sizeof unc);
    cat(unc, g_sh[i].name, sizeof unc);

    for (l = 'D'; l <= 'Z'; l++)
        if (!vfs_by_letter(l)) break;
    if (l > 'Z') {
        status("Every drive letter is in use.");
        return;
    }
    {
        HCURSOR old = cursor_set(cursor_predefined(IDC_WAIT));
        int r = netuse_connect(l, unc, g_frame, 0);

        cursor_set(old);
        if (r != 0) return;
    }
    scopy(s, unc, sizeof s);
    cat(s, " is drive ", sizeof s);
    {
        char d[3] = { l, ':', 0 };

        cat(s, d, sizeof s);
    }
    cat(s, ".", sizeof s);
    status(s);
    kprintf("netview: %s connected as %c:\n", unc, l);
    filemgr_open_drive(l);
}

/* ---- the window ---------------------------------------------------- */

static void layout(void)
{
    RECT r;
    int w, h, lw;

    if (!g_comps) return;
    GetClientRect(g_frame, &r);
    w = r.right - 3 * MARGIN;
    h = r.bottom - LABEL_H - STATUS_H - MARGIN;
    if (w < 40) w = 40;
    if (h < FONT_HEIGHT) h = FONT_HEIGHT;
    lw = w * 2 / 5;
    MoveWindow(g_comps, MARGIN, LABEL_H, lw, h, TRUE);
    MoveWindow(g_shares, 2 * MARGIN + lw, LABEL_H, w - lw, h, TRUE);
}

static void paint(HWND hw)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hw, &ps);
    RECT r;
    char lbl[96];
    int lw = 0;

    GetClientRect(hw, &r);
    SetBkMode(dc, TRANSPARENT);
    if (g_comps) {
        RECT c;

        GetWindowRect(g_comps, &c);
        lw = c.right - c.left;
    }
    TextOut(dc, MARGIN, 3, "Computers:", 10);
    scopy(lbl, "Shared Directories", sizeof lbl);
    if (g_open >= 0) {
        cat(lbl, " on \\\\", sizeof lbl);
        cat(lbl, g_list[g_open].name, sizeof lbl);
    }
    cat(lbl, ":", sizeof lbl);
    TextOut(dc, 2 * MARGIN + lw, 3, lbl, slen(lbl));

    /* the status line, under a rule as File Manager's is */
    MoveTo(dc, 0, r.bottom - STATUS_H);
    LineTo(dc, r.right, r.bottom - STATUS_H);
    TextOut(dc, MARGIN, r.bottom - STATUS_H + 3, g_status, slen(g_status));
    EndPaint(hw, &ps);
}

static HWND focused_list(void)
{
    HWND f = GetFocus();

    return f == g_shares ? g_shares : g_comps;
}

static void open_selected(HWND lb)
{
    int i = listbox_cursel(lb);

    if (lb == g_comps) open_computer(i);
    else open_share(i);
}

static LRESULT frame_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        layout();
        InvalidateRect(h, NULL, TRUE);
        break;
    case WM_PAINT:
        paint(h);
        return 0;
    case WM_SETFOCUS:
        if (g_comps) SetFocus(g_comps);
        return 0;
    case WM_TIMER:
        if (g_gen != g_shown_gen) {
            g_shown_gen = g_gen;
            take_found();
        }
        return 0;
    case WM_INITMENU:
        menu_set_state((HMENU)wp, IDM_REFRESH,
                       (UINT)(g_busy ? MF_GRAYED : MF_ENABLED), MF_GRAYED);
        return 0;
    case WM_COMMAND:
        switch (wp) {
        case IDC_COMPS:
            if (HIWORD(lp) == LBN_DBLCLK) open_selected(g_comps);
            return 0;
        case IDC_SHARES:
            if (HIWORD(lp) == LBN_DBLCLK) open_selected(g_shares);
            return 0;
        case IDM_OPEN:
            open_selected(focused_list());
            return 0;
        case IDM_CONNECT:
            netuse_connect_dialog(h);
            return 0;
        case IDM_DISCONNECT:
            netuse_disconnect_dialog(h);
            return 0;
        case IDM_EXIT:
            DestroyWindow(h);
            return 0;
        case IDM_REFRESH:
            look();
            return 0;
        case IDM_HELP:
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "Network program");
            return 0;
        case IDM_ABOUT:
            MessageBox(h, "Network\n\nThe computers on the network and the "
                       "directories each one shares. Open a shared "
                       "directory to use it as a drive in File Manager.",
                       "About Network", MB_OK);
            return 0;
        }
        break;
    case WM_DESTROY:
        win_kill_timer(h, TIMER_ID);
        g_frame = g_comps = g_shares = 0;
        break;
    }
    return DefWindowProc(h, msg, wp, lp);
}

void netview_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = frame_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = IDI_NETWORK;
    wc.hCursor       = 0;
    /* White, as a 3.1 window's client is - see "Looking like 1993". */
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "NetView";
    RegisterClass(&wc);
}

void netview_open(void)
{
    HMENU bar, file, view, help;

    if (g_frame) {
        SetActiveWindow(g_frame);
        return;
    }
    g_nlist = g_nsh = 0;
    g_open = -1;
    g_status[0] = 0;

    bar  = CreateMenu();
    file = CreatePopupMenu();
    view = CreatePopupMenu();
    help = CreatePopupMenu();
    AppendMenu(file, 0, IDM_OPEN, "&Open");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, 0, IDM_CONNECT, "&Connect Network Drive...");
    AppendMenu(file, 0, IDM_DISCONNECT, "&Disconnect Network Drive...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, 0, IDM_EXIT, "E&xit");
    AppendMenu(view, 0, IDM_REFRESH, "&Refresh");
    AppendMenu(help, 0, IDM_HELP, "&Contents");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, 0, IDM_ABOUT, "&About Network...");
    AppendMenu(bar, MF_POPUP, (UINT)file, "&File");
    AppendMenu(bar, MF_POPUP, (UINT)view, "&View");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");

    g_frame = CreateWindow("NetView", "Network", WS_OVERLAPPEDWINDOW,
                           60, 70, 520, 300, 0, bar, 0, NULL);
    if (!g_frame) return;
    g_comps = CreateWindow("LISTBOX", "", WS_CHILD | WS_VISIBLE | WS_BORDER
                           | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                           0, 0, 10, 10, g_frame, (HMENU)IDC_COMPS, 0, NULL);
    g_shares = CreateWindow("LISTBOX", "", WS_CHILD | WS_VISIBLE | WS_BORDER
                            | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                            0, 0, 10, 10, g_frame, (HMENU)IDC_SHARES, 0, NULL);
    layout();
    win_set_timer(g_frame, TIMER_ID, TIMER_MS, 0);
    ShowWindow(g_frame, SW_SHOWNORMAL);
    SetActiveWindow(g_frame);
    SetFocus(g_comps);
    look();
}
