/*
 * terminal.c - Terminal, written here. Milestone 17.9.
 *
 * The sixth of 17.9's long tail and the largest: Windows' communications
 * program, a terminal emulator over a serial port with three emulations,
 * function keys, a phone dialer and five kinds of file transfer, whose
 * settings are a file. This file is the window, the settings and the
 * line; termemu.c is the screen and termxfer.c the transfers.
 *
 * ---------------------------------------------------------------------
 * MEASURED OUT OF THE REAL TERMINAL.EXE, BY THREE INSTRUMENTS
 * ---------------------------------------------------------------------
 * - ITS RESOURCES: the menu, all twenty dialog templates and the
 *   strings, in terminal.rc at the real ids.
 * - ITS OWN SAVES, on this kernel: forty-seven .TRM files, each one
 *   setting changed from the one before, which is where every offset in
 *   term.h came from - and the defaults below are the first of them,
 *   byte for byte.
 * - ITS START-UP, traced: the frame 400 by 280, the function key bar
 *   along the bottom at full width and two buttons tall, five columns of
 *   buttons a fifth of the width each with the last taking what is
 *   left, and DC_Term filling the rest (17.9).
 *
 * ---------------------------------------------------------------------
 * CHOSEN HERE
 * ---------------------------------------------------------------------
 * - The status bar's layout during a transfer: its controls are the
 *   template's and the real one places them at run time in a way the
 *   trace of an idle start-up does not show.
 * - The function key command language - ^A to ^Z for control
 *   characters, ^$Dnn a delay of nn seconds, ^$B a break, ^$C dial,
 *   ^$H hang up, ^$L1 to ^$L4 a key level - is the documented one; its
 *   behaviour at the edges is ours.
 * - A modem's "CONNECT" is what ends the dialing countdown.
 * - Clicking the clock button toggles Timer Mode.
 * - A 198-byte .TRM - Windows 3.0's - is refused, where the real one
 *   converts it: its layout is not measured.
 */
#include <windows.h>
#include <commdlg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dos.h>
#include "term.h"

int FAR PASCAL ShellAbout(HWND, LPSTR, LPSTR, HICON);

/* ---- the real one's menu ids ------------------------------------------ */

#define IDM_NEW         257
#define IDM_OPEN        258
#define IDM_SAVE        273
#define IDM_SAVEAS      274
#define IDM_PRINTSETUP  290
#define IDM_EXIT        511
#define IDM_COPY        546
#define IDM_PASTE       547
#define IDM_SEND        577
#define IDM_SELALL      529
#define IDM_CLEAR       548
#define IDM_PHONE       1025
#define IDM_EMUL        1026
#define IDM_PREFS       1027
#define IDM_FKEYS       1028
#define IDM_TEXTX       1029
#define IDM_BINX        1030
#define IDM_COMM        1031
#define IDM_MODEM       1032
#define IDM_PRNECHO     305
#define IDM_TIMER       306
#define IDM_SHOWFKEYS   2066
#define IDM_DIAL        1281
#define IDM_HANGUP      1282
#define IDM_SENDTEXT    1537
#define IDM_RECVTEXT    1538
#define IDM_VIEWTEXT    1539
#define IDM_SENDBIN     1553
#define IDM_RECVBIN     1554
#define IDM_PAUSE       1569
#define IDM_RESUME      1570
#define IDM_STOP        1571
#define IDM_CONTENTS    0xFFFF
#define IDM_SEARCH      261
#define IDM_HOWTO       0xFFFC
#define IDM_ABOUT       2559

/* ---- dialogs, at the real ids ------------------------------------------ */

#define DLG_FKEYBAR     98
#define DLG_STATUS      24
#define DLG_PHONE       1
#define DLG_EMUL        2
#define DLG_PREFS       3
#define DLG_FKEYS       4
#define DLG_TEXTX       5
#define DLG_BINX        6
#define DLG_COMM        7
#define DLG_MODEM       8
#define DLG_DIALING     94
#define DLG_SENDTEXT    603
#define DLG_SENDBIN     604
#define DLG_SAVE        611
#define DLG_RECVTEXT    613
#define DLG_RECVBIN     614
#define DLG_OPEN        602

/* ---- strings ------------------------------------------------------------- */

#define S_TERMINAL      1
#define S_UNTITLED      3
#define S_ERROR         6
#define S_HELPFILE      37
#define S_DEFTRM        36
#define S_HIDEFKEYS     99
#define S_SHOWFKEYS     100
#define S_PAUSE         103
#define S_RESUME        104
#define S_RETRIES       161
#define S_BYTES         162
#define S_LEVEL         170
#define S_STOPXFER      258
#define S_SAVECHANGES   259
#define S_BADPORT       260
#define S_OVERWRITE     261
#define S_TIMEOUT30     394
#define S_CANTOPEN      484
#define S_BADTRM        486
#define S_STILLON       488
#define S_FILTERTRM     750
#define S_FILTERTXT     751
#define S_FILTERALL     752

BYTE        g_trm[TRM_SIZE];
HINSTANCE   g_inst;
int         g_comm = -1;

static HWND g_main, g_fkbar, g_stbar;
static char g_file[144];            /* "" for (Untitled) */
static BOOL g_dirty;
static BOOL g_timer_mode;
static DWORD g_timer_start;
static BOOL g_show_fkeys = TRUE;
static int  g_level;                /* 0..3 */
static BOOL g_connected;
static int  g_btnh = 19;            /* a bar button's height, from its template */

/* dialing */
static HWND g_dialdlg;
static DWORD g_dial_end;
static int  g_redials;
static char g_match[8];
static int  g_matchat;

/* a function key's command, played out over the timer */
static char g_cmd[FK_CMD_LEN + 1];
static int  g_cmdat = -1;
static DWORD g_cmd_wait;

/* ---- the settings ------------------------------------------------------ */

/* The modem strings: ids 10 to 17 at 32 bytes each from 0x303, then 18
   and 19 after a gap, 20 and 21 before them - which is the order the
   real one's Modem Commands OK reads them in (17.9). */
int term_modem_off(int id)
{
    switch (id) {
    case 18: return 0x443;
    case 19: return 0x463;
    case 20: return 0x403;
    case 21: return 0x423;
    }
    return T_MODEMSTR + (id - 10) * 32;
}

/* The three sets in the string table, twelve slots each in control id
   order - slot k is control 10+k, and a slot with no string is an empty
   command. In RADIO order they are Hayes, MultiTech and TrailBlazer,
   which is NOT string order: the real one's MultiTech button loaded the
   set at 20800 - the &E commands are MultiTech's - and TrailBlazer's is
   the S-register set at 20768 (17.9). */
static const int g_modem_first[] = { 20736, 20800, 20768 };

static void modem_string(int which, int id, char *out)
{
    out[0] = 0;
    if (which < 3) LoadString(g_inst, g_modem_first[which] + id - 10, out, 32);
}

static void modem_set(int which)
{
    int id;

    TB(T_MODEM) = (BYTE)(41 + which);
    for (id = 10; id <= 21; id++) modem_string(which, id, TS(term_modem_off(id)));
}

void term_defaults(void)
{
    _fmemset(g_trm, 0, TRM_SIZE);
    lstrcpy(TS(T_SIG), "DCS 3.30");
    TB(T_EOF) = 0x1A;
    TW(T_LEN) = TRM_SIZE;
    TB(T_PORT) = 1;
    TB(T_X083) = 1;
    TB(T_X085) = 2;
    TW(T_BAUD) = 1200;
    TB(T_DATA) = 25;
    TB(T_PARITY) = 41;
    TB(T_STOP) = 31;
    TB(T_FLOW) = 51;
    TB(T_EMUL) = 14;
    LoadString(g_inst, 73, TS(T_ANSWER), 32);
    TB(T_WRAP) = 1;
    TB(T_SOUND) = 1;
    TB(T_COLS) = 31;
    TB(T_CURSOR) = 41;
    TB(T_BLINK) = 1;
    lstrcpy(TS(T_FONT), "Fixedsys");
    TW(T_FONTSIZE) = 8;
    TB(T_TRANSL) = 1;
    TW(T_BUFLINES) = 100;
    TB(T_WINKEYS) = 1;
    TB(T_BINPROTO) = 13;
    TW(T_X183) = 2000;
    TW(T_X183 + 2) = 2000;
    TB(T_X183 + 4) = 20;
    TB(T_TXFLOW) = 11;
    TB(T_TXCHAROPT) = 21;
    TB(T_TXCHARDELAY) = 1;
    TB(T_TXLINEOPT) = 31;
    TB(T_TXLINEDELAY) = 1;
    LoadString(g_inst, 72, TS(T_TXPROMPT), 24);
    TW(T_TXWRAPCOL) = 79;
    TB(T_TIMEOUT) = 30;
    modem_set(0);
    LoadString(g_inst, 70, TS(term_modem_off(20)), 32);
    TB(T_FKVISIBLE) = 2;
}

/* ---- small helpers ------------------------------------------------------ */

static void str(int id, char *buf, int size)
{
    if (LoadString(g_inst, id, buf, size) <= 0) buf[0] = 0;
}

int term_box(int id, UINT flags, const char *arg)
{
    char fmt[400], text[500], cap[40];

    str(id, fmt, sizeof fmt);
    if (arg) sprintf(text, fmt, arg);
    else lstrcpy(text, fmt);
    str((flags & (MB_ICONEXCLAMATION | MB_ICONSTOP)) ? S_ERROR : S_TERMINAL,
        cap, sizeof cap);
    return MessageBox(g_main, text, cap, flags);
}

void term_beep(void)
{
    MessageBeep(0);
}

static void retitle(void)
{
    char t[40], name[40], out[90];
    const char *p = g_file;
    int i;

    str(S_TERMINAL, t, sizeof t);
    for (i = 0; g_file[i]; i++)
        if (g_file[i] == '\\' || g_file[i] == ':') p = g_file + i + 1;
    if (*p) { lstrcpy(name, (LPSTR)p); AnsiUpper(name); }
    else str(S_UNTITLED, name, sizeof name);
    sprintf(out, "%s - %s", t, name);
    SetWindowText(g_main, out);
    if (g_term) SetWindowText(g_term, name);
}

/* ---- the line ------------------------------------------------------------ */

static void com_close(void)
{
    if (g_comm >= 0) CloseComm(g_comm);
    g_comm = -1;
}

/* Open the port the settings name, or the first that will open. */
static void com_open(void)
{
    char spec[40], name[8];
    DCB dcb;
    int port, try;
    char par;

    com_close();
    if (TB(T_PORT) == 0xFF) return;             /* Connector: None */
    port = TB(T_PORT) >= 1 && TB(T_PORT) <= 4 ? TB(T_PORT) : 0;
    for (try = 0; try <= 4 && g_comm < 0; try++) {
        int p = try == 0 ? port : try;

        if (!p) continue;
        sprintf(name, "COM%d", p);
        g_comm = OpenComm(name, 0x400, 0x100);
        if (g_comm < 0) continue;
        par = "noems"[TB(T_PARITY) >= 41 && TB(T_PARITY) <= 45
                      ? TB(T_PARITY) - 41 : 0];
        sprintf(spec, "COM%d:%u,%c,%d,%d", p, TW(T_BAUD), par,
                TB(T_DATA) >= 22 && TB(T_DATA) <= 25 ? TB(T_DATA) - 17 : 8,
                TB(T_STOP) == 33 ? 2 : 1);
        if (BuildCommDCB(spec, &dcb) == 0) {
            dcb.Id = (BYTE)g_comm;
            dcb.fOutX = dcb.fInX = TB(T_FLOW) == 51;
            dcb.fOutxCtsFlow = dcb.fRtsflow = TB(T_FLOW) == 52;
            dcb.fParity = (TB(T_COMMFLAGS) & 1) != 0;
            SetCommState(&dcb);
        }
    }
}

void com_send(const char FAR *p, int n)
{
    if (g_comm >= 0 && n > 0) WriteComm(g_comm, (LPSTR)p, n);
}

/* What the person types: CR -> CR/LF outbound, and the local echo. */
void com_send_typed(const char FAR *p, int n)
{
    char out[256];
    int k = 0;

    while (n-- > 0) {
        char c = *p++;

        out[k++] = c;
        if (c == '\r' && TB(T_CROUT)) out[k++] = '\n';
        if (k > (int)sizeof out - 2) {
            com_send(out, k);
            if (TB(T_ECHO)) emu_local(out, k);
            k = 0;
        }
    }
    if (k) {
        com_send(out, k);
        if (TB(T_ECHO)) emu_local(out, k);
    }
}

static void watch_dialing(const char *p, int n)
{
    static const char want[] = "CONNECT";

    if (!g_dialdlg) return;
    while (n-- > 0) {
        char c = *p++;

        if (c >= 'a' && c <= 'z') c -= 32;
        if (c == want[g_matchat]) {
            if (!want[++g_matchat]) {
                g_connected = TRUE;
                if (TB(T_SIGNAL)) term_beep();
                DestroyWindow(g_dialdlg);
                g_dialdlg = 0;
                return;
            }
        } else {
            g_matchat = c == want[0];
        }
    }
}

/* ---- the printer, milestone 19.2 ------------------------------------------ */

/*
 * **PRINTER SETUP IS TERMINAL'S OWN DIALOG**, not the common one: its
 * template 25 is a list of the installed printers and a Setup button,
 * which calls the chosen printer's DRIVER for its settings - LoadLibrary
 * on the driver WIN.INI names and DeviceMode out of it, the way every
 * 3.0 application reached a driver. Ours is PDF.DRV, which this kernel
 * answers itself.
 */
static char g_prn[3][40];           /* device, driver, port */
static HDC  g_pdc;                  /* Printer Echo's DC, while it is on */
static int  g_plh, g_pleft, g_ptop, g_pbottom, g_pright, g_py, g_pn;
static char g_pline[200];

/* "PDF Printer=PDF,FILE:" into its three parts. */
static void prn_parts(const char *dev, const char *val)
{
    int i = 0, k = 0, f = 1;

    lstrcpyn(g_prn[0], (LPSTR)dev, sizeof g_prn[0]);
    g_prn[1][0] = g_prn[2][0] = 0;
    for (; val[i] && f < 3; i++) {
        if (val[i] == ',') { g_prn[f][k] = 0; f++; k = 0; continue; }
        if (k < (int)sizeof g_prn[0] - 1) g_prn[f][k++] = val[i];
        g_prn[f][k] = 0;
    }
}

static void prn_default(void)
{
    char s[128], *c;

    if (g_prn[0][0]) return;
    GetProfileString("windows", "device", "", s, sizeof s);
    c = strchr(s, ',');
    if (!c) return;
    *c = 0;
    prn_parts(s, c + 1);
}

BOOL FAR PASCAL _export PrnSetupProc(HWND d, UINT m, UINT wp, LONG lp)
{
    static char names[512];
    char val[80], line[96], *p;
    HWND lb = GetDlgItem(d, 11);
    int i, sel;

    (void)lp;
    switch (m) {
    case WM_INITDIALOG:
        prn_default();
        GetProfileString("devices", NULL, "", names, sizeof names);
        for (p = names, i = 0; *p; p += strlen(p) + 1, i++) {
            GetProfileString("devices", p, "", val, sizeof val);
            prn_parts(p, val);
            sprintf(line, "%s on %s", p, g_prn[2]);
            SendMessage(lb, LB_ADDSTRING, 0, (LONG)(LPSTR)line);
        }
        prn_default();
        sel = 0;
        for (p = names, i = 0; *p; p += strlen(p) + 1, i++)
            if (!lstrcmpi(p, g_prn[0])) sel = i;
        SendMessage(lb, LB_SETCURSEL, sel, 0L);
        return TRUE;
    case WM_COMMAND:
        if (wp == IDOK || wp == 21) {
            sel = (int)SendMessage(lb, LB_GETCURSEL, 0, 0L);
            for (p = names, i = 0; *p && i < sel; p += strlen(p) + 1) i++;
            if (*p) {
                GetProfileString("devices", p, "", val, sizeof val);
                prn_parts(p, val);
            }
        }
        if (wp == 21 && g_prn[1][0]) {
            char drv[48];
            HANDLE lib;
            void (FAR PASCAL *devmode)(HWND, HANDLE, LPSTR, LPSTR);

            sprintf(drv, "%s.DRV", g_prn[1]);
            lib = LoadLibrary(drv);
            if (lib >= 32) {
                devmode = (void (FAR PASCAL *)(HWND, HANDLE, LPSTR, LPSTR))
                          GetProcAddress(lib, "DEVICEMODE");
                if (devmode) devmode(d, lib, g_prn[0], g_prn[2]);
                FreeLibrary(lib);
            }
            return TRUE;
        }
        if (wp == IDOK || wp == IDCANCEL) {
            EndDialog(d, wp);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* A line out to the page; a new page when this one is full. */
static void echo_line(void)
{
    if (!g_pdc) return;
    if (g_pn) TextOut(g_pdc, g_pleft, g_py, g_pline, g_pn);
    g_pn = 0;
    g_py += g_plh;
    if (g_py + g_plh > g_pbottom) {
        EndPage(g_pdc);
        StartPage(g_pdc);
        g_py = g_ptop;
    }
}

/*
 * **PRINTER ECHO COPIES WHAT ARRIVES TO THE PRINTER, LINE BY LINE**, in
 * the printer's own font, until it is switched off - which ends the page
 * and the document. Chosen rather than measured: the margins, which are
 * Notepad's.
 */
static void echo_start(void)
{
    DOCINFO di;
    TEXTMETRIC tm;
    char title[48];

    prn_default();
    g_pdc = CreateDC(g_prn[1], g_prn[0], g_prn[2], NULL);
    if (!g_pdc) { term_box(491, MB_OK | MB_ICONEXCLAMATION, NULL); return; }
    str(S_TERMINAL, title, sizeof title);
    memset(&di, 0, sizeof di);
    di.cbSize = sizeof di;
    di.lpszDocName = title;
    if (StartDoc(g_pdc, &di) <= 0 || StartPage(g_pdc) <= 0) {
        DeleteDC(g_pdc);
        g_pdc = 0;
        term_box(491, MB_OK | MB_ICONEXCLAMATION, NULL);
        return;
    }
    GetTextMetrics(g_pdc, &tm);
    g_plh = tm.tmHeight + tm.tmExternalLeading;
    g_pleft = GetDeviceCaps(g_pdc, LOGPIXELSX) * 3 / 4;
    g_pright = GetDeviceCaps(g_pdc, HORZRES) - g_pleft;
    g_ptop = GetDeviceCaps(g_pdc, LOGPIXELSY);
    g_pbottom = GetDeviceCaps(g_pdc, VERTRES) - g_ptop;
    g_py = g_ptop;
    g_pn = 0;
}

static void echo_stop(void)
{
    if (!g_pdc) return;
    if (g_pn) echo_line();
    EndPage(g_pdc);
    if (EndDoc(g_pdc) <= 0) term_box(491, MB_OK | MB_ICONEXCLAMATION, NULL);
    DeleteDC(g_pdc);
    g_pdc = 0;
}

static void echo_feed(const char *p, int n)
{
    int i;

    for (i = 0; g_pdc && i < n; i++) {
        BYTE c = (BYTE)p[i];

        if (c == '\n') echo_line();
        else if (c == '\f') { if (g_pn) echo_line(); g_py = g_pbottom; echo_line(); }
        else if (c == '\b') { if (g_pn) g_pn--; }
        else if (c >= ' ' || c == '\t') {
            g_pline[g_pn++] = c == '\t' ? ' ' : (char)c;
            if (g_pn >= (int)sizeof g_pline - 1 ||
                LOWORD(GetTextExtent(g_pdc, g_pline, g_pn)) >
                (UINT)(g_pright - g_pleft))
                echo_line();
        }
    }
}

static void com_poll(void)
{
    char buf[256];
    COMSTAT cs;
    int n, rounds = 8;

    if (g_comm < 0) return;
    while (rounds-- > 0) {
        n = ReadComm(g_comm, buf, sizeof buf);
        if (n < 0) { n = -n; GetCommError(g_comm, &cs); }
        if (n <= 0) break;
        watch_dialing(buf, n);
        if (xfer_rx(buf, n)) continue;
        emu_feed(buf, n);
        echo_feed(buf, n);
        xfer_capture(buf, n);
    }
    GetCommError(g_comm, &cs);
}

/* ---- the function key bar, and the status bar ---------------------------- */

static void fk_labels(void)
{
    char s[40];
    int k;

    if (!g_fkbar) return;
    for (k = 0; k < 8; k++)
        SetDlgItemText(g_fkbar, 10 + k,
                       TS(T_FKNAME + (g_level * 8 + k) * FK_NAME_LEN));
    str(S_LEVEL, s, sizeof s);
    {
        char t[40];

        sprintf(t, s, g_level + 1);
        SetDlgItemText(g_fkbar, 24, t);
    }
}

static void fk_clock(void)
{
    static long last = -1;
    char t[40], s1[4], s2[8], am[8];
    long now;
    int h, m, sec;

    if (!g_fkbar) return;
    if (g_timer_mode) {
        long e = (long)((GetTickCount() - g_timer_start) / 1000L);

        if (e == last) return;
        last = e;
        sprintf(t, "%2.2d:%2.2d:%2.2d", (int)(e / 3600), (int)(e / 60 % 60),
                (int)(e % 60));
    } else {
        struct dostime_t tm;

        _dos_gettime(&tm);
        now = tm.hour * 3600L + tm.minute * 60 + tm.second;
        if (now == last) return;
        last = now;
        h = tm.hour; m = tm.minute; sec = tm.second;
        GetProfileString("intl", "sTime", ":", s1, sizeof s1);
        if (GetProfileInt("intl", "iTime", 0)) {
            sprintf(t, "%02d%s%02d%s%02d", h, s1, m, s1, sec);
        } else {
            GetProfileString("intl", h < 12 ? "s1159" : "s2359",
                             h < 12 ? "AM" : "PM", am, sizeof am);
            h %= 12;
            if (!h) h = 12;
            sprintf(s2, " %s", am);
            sprintf(t, "%02d%s%02d%s%02d%s", h, s1, m, s1, sec, s2);
        }
    }
    SetDlgItemText(g_fkbar, 9, t);
}

static void layout(void)
{
    RECT r;
    int barh = 0, sth = 0, k;

    GetClientRect(g_main, &r);
    if (g_fkbar && g_show_fkeys) {
        int w = r.right / 5;

        barh = g_btnh * 2;
        MoveWindow(g_fkbar, 0, r.bottom - barh, r.right, barh, TRUE);
        for (k = 0; k < 5; k++) {
            int x = k * w, cw = k == 4 ? r.right - 4 * w : w;
            int top = k < 4 ? 10 + k * 2 : 24, bot = k < 4 ? 11 + k * 2 : 9;

            MoveWindow(GetDlgItem(g_fkbar, top), x, 0, cw, g_btnh, TRUE);
            MoveWindow(GetDlgItem(g_fkbar, bot), x, g_btnh, cw, g_btnh, TRUE);
        }
    }
    if (g_stbar && IsWindowVisible(g_stbar)) {
        sth = g_btnh + 2;
        MoveWindow(g_stbar, 0, r.bottom - barh - sth, r.right, sth, TRUE);
    }
    MoveWindow(g_term, 0, 0, r.right, r.bottom - barh - sth, TRUE);
}

/* The status bar's controls, left to right: Stop, Pause, the action and
   the file, the count, and two the real one fills in a way not
   measured. */
static void st_layout(void)
{
    static const int ids[] = { 16384, 8192, 512, 2048, 256, 4096 };
    RECT r;
    int i, x = 0;

    for (i = 0; i < 6; i++) {
        HWND h = GetDlgItem(g_stbar, ids[i]);

        if (!h) continue;
        GetWindowRect(h, &r);
        MoveWindow(h, x, 1, r.right - r.left, g_btnh, TRUE);
        x += r.right - r.left + 4;
    }
}

void term_status(const char *what, const char *name)
{
    char t[160];

    if (!g_stbar) return;
    sprintf(t, "%s%s", what, name);
    SetDlgItemText(g_stbar, 512, t);
    SetDlgItemText(g_stbar, 2048, "");
    {
        char p[20];

        str(S_PAUSE, p, sizeof p);
        SetDlgItemText(g_stbar, 8192, p);
    }
    ShowWindow(g_stbar, SW_SHOWNA);
    st_layout();
    layout();
}

void term_status_bytes(long n)
{
    char f[20], t[40];

    if (!g_stbar) return;
    str(S_BYTES, f, sizeof f);
    sprintf(t, f, n);
    SetDlgItemText(g_stbar, 2048, t);
}

void term_status_retries(int n)
{
    char f[20], t[40];

    if (!g_stbar) return;
    str(S_RETRIES, f, sizeof f);
    sprintf(t, f, n);
    SetDlgItemText(g_stbar, 256, t);
}

void term_status_off(void)
{
    if (!g_stbar) return;
    ShowWindow(g_stbar, SW_HIDE);
    layout();
}

/* ---- function key commands ------------------------------------------------ */

static void dial(void);
static void hangup(void);

static void cmd_step(void)
{
    char out[FK_CMD_LEN + 1];
    int n = 0;

    if (g_cmdat < 0) return;
    if (g_cmd_wait && GetTickCount() < g_cmd_wait) return;
    g_cmd_wait = 0;
    while (g_cmd[g_cmdat]) {
        char c = g_cmd[g_cmdat];

        if (c == '^' && g_cmd[g_cmdat + 1] == '$') {
            char op = g_cmd[g_cmdat + 2];

            if (n) { com_send_typed(out, n); n = 0; }
            g_cmdat += 3;
            if (op == 'D' || op == 'd') {
                int secs = 0;

                while (g_cmd[g_cmdat] >= '0' && g_cmd[g_cmdat] <= '9')
                    secs = secs * 10 + (g_cmd[g_cmdat++] - '0');
                g_cmd_wait = GetTickCount() + secs * 1000L;
                return;
            } else if (op == 'B' || op == 'b') {
                if (g_comm >= 0) {
                    SetCommBreak(g_comm);
                    g_cmd_wait = GetTickCount() + 300;
                    g_cmdat = -2 - g_cmdat;     /* clear the break first */
                    return;
                }
            } else if (op == 'C' || op == 'c') {
                dial();
            } else if (op == 'H' || op == 'h') {
                hangup();
            } else if (op == 'L' || op == 'l') {
                int lv = g_cmd[g_cmdat] - '1';

                if (lv >= 0 && lv < 4) { g_level = lv; g_cmdat++;
                                         fk_labels(); }
            }
            continue;
        }
        if (c == '^' && g_cmd[g_cmdat + 1]) {
            out[n++] = (char)(g_cmd[g_cmdat + 1] & 0x1F);
            g_cmdat += 2;
            continue;
        }
        out[n++] = c;
        g_cmdat++;
    }
    if (n) com_send_typed(out, n);
    g_cmdat = -1;
}

static void cmd_tick(void)
{
    if (g_cmdat <= -2) {                /* a break being held */
        if (GetTickCount() < g_cmd_wait) return;
        if (g_comm >= 0) ClearCommBreak(g_comm);
        g_cmdat = -2 - g_cmdat;
        g_cmd_wait = 0;
    }
    cmd_step();
}

static void run_key(int k)
{
    lstrcpy(g_cmd, TS(T_FKCMD + (g_level * 8 + k) * FK_CMD_LEN));
    g_cmdat = 0;
    g_cmd_wait = 0;
    cmd_step();
}

BOOL FAR PASCAL _export FkBarProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_COMMAND) {
        if (wp >= 10 && wp <= 17) run_key(wp - 10);
        else if (wp == 24) { g_level = (g_level + 1) % 4; fk_labels(); }
        else if (wp == 9) SendMessage(g_main, WM_COMMAND, IDM_TIMER, 0L);
        SetFocus(g_term);
        return TRUE;
    }
    return FALSE;
}

/* The clock is a button whose text the real one draws on a white
   ground, opaque and the width of the text, over the button's own face -
   measured off 16.26's photograph of it running here. So the button
   paints itself and the text is drawn again on top, in the same place. */
static FARPROC g_clock_old;

LONG FAR PASCAL _export ClockProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    LONG r = CallWindowProc(g_clock_old, hwnd, msg, wp, lp);

    if (msg == WM_PAINT) {
        char t[40];
        RECT rc;
        HDC dc = GetDC(hwnd);
        HFONT old;
        DWORD ext;
        int n = GetWindowText(hwnd, t, sizeof t);

        GetClientRect(hwnd, &rc);
        old = SelectObject(dc, (HFONT)SendMessage(hwnd, WM_GETFONT, 0, 0L));
        ext = GetTextExtent(dc, t, n);
        SetBkColor(dc, RGB(255, 255, 255));
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkMode(dc, OPAQUE);
        TextOut(dc, (rc.right - LOWORD(ext)) / 2,
                (rc.bottom - HIWORD(ext)) / 2, t, n);
        if (old) SelectObject(dc, old);
        ReleaseDC(hwnd, dc);
    }
    return r;
}

BOOL FAR PASCAL _export StatusProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp; (void)dlg;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_COMMAND) {
        if (wp == 16384) SendMessage(g_main, WM_COMMAND, IDM_STOP, 0L);
        else if (wp == 8192)
            SendMessage(g_main, WM_COMMAND,
                        g_xfer_paused ? IDM_RESUME : IDM_PAUSE, 0L);
        SetFocus(g_term);
        return TRUE;
    }
    return FALSE;
}

/* ---- the phone --------------------------------------------------------- */

static void dial_tick(void)
{
    char t[16];
    long left;

    if (!g_dialdlg) return;
    left = (long)(g_dial_end - GetTickCount()) / 1000L;
    if ((long)(g_dial_end - GetTickCount()) <= 0) {
        if (TB(T_REDIAL)) {
            char f[30], s[40];

            g_redials++;
            str(388, f, sizeof f);
            sprintf(s, f, g_redials);
            SetDlgItemText(g_dialdlg, 13, s);
            dial();
            return;
        }
        DestroyWindow(g_dialdlg);
        g_dialdlg = 0;
        return;
    }
    sprintf(t, "%ld", left);
    SetDlgItemText(g_dialdlg, 12, t);
}

BOOL FAR PASCAL _export DialingProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_COMMAND && wp == IDCANCEL) {
        DestroyWindow(dlg);
        g_dialdlg = 0;
        return TRUE;
    }
    return FALSE;
}

static void dial(void)
{
    static const char keypad[] = "2223334445556667-77888999-";
    char out[120], num[40];
    const char *p;
    int n = 0;

    if (!TS(T_PHONE)[0]) {
        SendMessage(g_main, WM_COMMAND, IDM_PHONE, 0L);
        if (!TS(T_PHONE)[0]) return;
    }
    for (p = TS(T_PHONE); *p && n < 38; p++) {
        char c = *p;

        if (c >= 'a' && c <= 'z') c -= 32;
        if (c >= 'A' && c <= 'Z') c = keypad[c - 'A'];
        num[n++] = c;
    }
    num[n] = 0;
    sprintf(out, "%s%s%s\r", TS(term_modem_off(10)), (LPSTR)num,
            TS(term_modem_off(11)));
    com_send(out, lstrlen(out));
    if (!g_dialdlg) {
        FARPROC f = MakeProcInstance((FARPROC)DialingProc, g_inst);

        g_redials = 0;
        g_dialdlg = CreateDialog(g_inst, MAKEINTRESOURCE(DLG_DIALING),
                                 g_main, (DLGPROC)f);
        if (g_dialdlg) ShowWindow(g_dialdlg, SW_SHOW);
    }
    if (g_dialdlg) SetDlgItemText(g_dialdlg, 11, TS(T_PHONE));
    g_dial_end = GetTickCount() + TB(T_TIMEOUT) * 1000L;
    g_matchat = 0;
}

static void hangup(void)
{
    char out[40];
    DWORD until;
    MSG m;

    lstrcpy(out, TS(term_modem_off(12)));
    com_send(out, lstrlen(out));
    /* the modem's guard time either side of the escape */
    until = GetTickCount() + 1500;
    while (GetTickCount() < until)
        if (PeekMessage(&m, NULL, 0, 0, PM_NOREMOVE)) break;
    sprintf(out, "%s\r", TS(term_modem_off(13)));
    com_send(out, lstrlen(out));
    g_connected = FALSE;
}

/* ---- the settings dialogs ------------------------------------------------ */

static void check(HWND d, int id, BOOL on) { CheckDlgButton(d, id, on ? 1 : 0); }
static BOOL checked(HWND d, int id) { return IsDlgButtonChecked(d, id) != 0; }

static int radio_of(HWND d, int first, int last)
{
    int id;

    for (id = first; id <= last; id++) if (checked(d, id)) return id;
    return first;
}

/* A plain radio button is the program's to check, which is what these
   are in every one of the real one's templates. */
static BOOL radio_click(HWND d, int id, int first, int last)
{
    if (id < first || id > last || !GetDlgItem(d, id)) return FALSE;
    CheckRadioButton(d, first, last, id);
    return TRUE;
}

BOOL FAR PASCAL _export PhoneProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(d, 11, TS(T_PHONE));
        SendDlgItemMessage(d, 11, EM_LIMITTEXT, 31, 0L);
        SetDlgItemInt(d, 13, TB(T_TIMEOUT), FALSE);
        check(d, 12, TB(T_REDIAL));
        check(d, 14, TB(T_SIGNAL));
        return TRUE;
    case WM_COMMAND:
        if (wp == 12 || wp == 14) { check(d, wp, !checked(d, wp)); return TRUE; }
        if (wp == IDOK) {
            BOOL ok;
            UINT t = GetDlgItemInt(d, 13, &ok, FALSE);

            if (!ok || t < 30) {
                term_box(S_TIMEOUT30, MB_OK | MB_ICONEXCLAMATION, NULL);
                SetFocus(GetDlgItem(d, 13));
                return TRUE;
            }
            GetDlgItemText(d, 11, TS(T_PHONE), 32);
            TB(T_TIMEOUT) = (BYTE)(t > 255 ? 255 : t);
            TB(T_REDIAL) = (BYTE)checked(d, 12);
            TB(T_SIGNAL) = (BYTE)checked(d, 14);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export EmulProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        CheckRadioButton(d, 11, 14, TB(T_EMUL));
        return TRUE;
    case WM_COMMAND:
        if (radio_click(d, wp, 11, 14)) return TRUE;
        if (wp == IDOK) {
            TB(T_EMUL) = (BYTE)radio_of(d, 11, 14);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

/* The fonts: every fixed-pitch face EnumFonts offers. */
static HWND g_fontlist;

int FAR PASCAL _export FontEnum(LPLOGFONT lf, LPTEXTMETRIC tm, int type,
                                LPSTR data)
{
    (void)tm; (void)type; (void)data;
    if ((lf->lfPitchAndFamily & 3) == FIXED_PITCH
        && SendMessage(g_fontlist, LB_FINDSTRINGEXACT, (WPARAM)-1,
                       (LONG)(LPSTR)lf->lfFaceName) < 0)
        SendMessage(g_fontlist, LB_ADDSTRING, 0, (LONG)(LPSTR)lf->lfFaceName);
    return 1;
}

static void prefs_sizes(HWND d)
{
    static const int sizes[] = { 6, 8, 9, 10, 12, 14, 16, 18 };
    char t[8];
    int i;

    SendDlgItemMessage(d, 52, LB_RESETCONTENT, 0, 0L);
    for (i = 0; i < 8; i++) {
        sprintf(t, "%d", sizes[i]);
        SendDlgItemMessage(d, 52, LB_ADDSTRING, 0, (LONG)(LPSTR)t);
        if (sizes[i] == (int)TW(T_FONTSIZE))
            SendDlgItemMessage(d, 52, LB_SETCURSEL, i, 0L);
    }
}

BOOL FAR PASCAL _export PrefsProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    char t[40];
    int i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG: {
        FARPROC f;
        HDC dc;
        int sel;

        check(d, 11, TB(T_WRAP));
        check(d, 12, TB(T_ECHO));
        check(d, 13, TB(T_SOUND));
        check(d, 21, TB(T_CRIN));
        check(d, 22, TB(T_CROUT));
        CheckRadioButton(d, 31, 32, TB(T_COLS));
        CheckRadioButton(d, 41, 42, TB(T_CURSOR));
        check(d, 48, TB(T_BLINK));
        check(d, 94, TB(T_IBM));
        check(d, 93, !(TB(T_SCROLLS) & 0xC0));
        check(d, 95, TB(T_WINKEYS));
        {
            /* The cap is shown here and stored by the NEXT OK: 250 lines
               asked for at 132 columns is saved as 250, and 244 only once
               the dialog has been opened and closed again - measured off
               the real one's own files (17.9). */
            UINT lines = TW(T_BUFLINES);
            int cols = TB(T_COLS) == 32 ? 132 : 80;

            if (lines < ROWS) lines = ROWS;
            if (lines > (UINT)(32767 / (cols + 2)))
                lines = 32767 / (cols + 2);
            SetDlgItemInt(d, 92, lines, FALSE);
        }

        g_fontlist = GetDlgItem(d, 51);
        dc = GetDC(d);
        f = MakeProcInstance((FARPROC)FontEnum, g_inst);
        EnumFonts(dc, NULL, (FONTENUMPROC)f, NULL);
        FreeProcInstance(f);
        ReleaseDC(d, dc);
        sel = (int)SendDlgItemMessage(d, 51, LB_FINDSTRINGEXACT, (WPARAM)-1,
                                      (LONG)(LPSTR)TS(T_FONT));
        SendDlgItemMessage(d, 51, LB_SETCURSEL, sel < 0 ? 0 : sel, 0L);
        prefs_sizes(d);

        for (i = 0; i < 11; i++) {
            str(20480 + i, t, sizeof t);
            SendDlgItemMessage(d, 91, LB_ADDSTRING, 0, (LONG)(LPSTR)t);
        }
        SendDlgItemMessage(d, 91, LB_SETCURSEL, TB(T_TRANSL) - 1, 0L);
        return TRUE;
    }
    case WM_COMMAND:
        if (wp == 11 || wp == 12 || wp == 13 || wp == 21 || wp == 22
            || wp == 48 || wp == 93 || wp == 94 || wp == 95) {
            check(d, wp, !checked(d, wp));
            return TRUE;
        }
        if (radio_click(d, wp, 31, 32) || radio_click(d, wp, 41, 42))
            return TRUE;
        if (wp == IDOK) {
            BOOL ok;
            UINT lines = GetDlgItemInt(d, 92, &ok, FALSE);
            int sel;

            TB(T_WRAP) = (BYTE)checked(d, 11);
            TB(T_ECHO) = (BYTE)checked(d, 12);
            TB(T_SOUND) = (BYTE)checked(d, 13);
            TB(T_CRIN) = (BYTE)checked(d, 21);
            TB(T_CROUT) = (BYTE)checked(d, 22);
            TB(T_COLS) = (BYTE)radio_of(d, 31, 32);
            TB(T_CURSOR) = (BYTE)radio_of(d, 41, 42);
            TB(T_BLINK) = (BYTE)checked(d, 48);
            TB(T_IBM) = (BYTE)checked(d, 94);
            TB(T_SCROLLS) = (BYTE)(checked(d, 93) ? 0 : 0xC0);
            TB(T_WINKEYS) = (BYTE)checked(d, 95);
            sel = (int)SendDlgItemMessage(d, 51, LB_GETCURSEL, 0, 0L);
            if (sel >= 0)
                SendDlgItemMessage(d, 51, LB_GETTEXT, sel,
                                   (LONG)(LPSTR)TS(T_FONT));
            sel = (int)SendDlgItemMessage(d, 52, LB_GETCURSEL, 0, 0L);
            if (sel >= 0) {
                SendDlgItemMessage(d, 52, LB_GETTEXT, sel, (LONG)(LPSTR)t);
                TW(T_FONTSIZE) = (WORD)atoi(t);
            }
            sel = (int)SendDlgItemMessage(d, 91, LB_GETCURSEL, 0, 0L);
            if (sel >= 0) TB(T_TRANSL) = (BYTE)(sel + 1);
            /* Stored as typed; the cap is applied where the buffer is
               made and where the dialog next shows it. */
            if (ok) TW(T_BUFLINES) = (WORD)lines;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static int g_fklevel;

static void fkeys_show(HWND d)
{
    int k;

    for (k = 0; k < 8; k++) {
        SetDlgItemText(d, 11 + k,
                       TS(T_FKNAME + (g_fklevel * 8 + k) * FK_NAME_LEN));
        SetDlgItemText(d, 21 + k,
                       TS(T_FKCMD + (g_fklevel * 8 + k) * FK_CMD_LEN));
    }
}

static void fkeys_take(HWND d)
{
    int k;

    for (k = 0; k < 8; k++) {
        GetDlgItemText(d, 11 + k,
                       TS(T_FKNAME + (g_fklevel * 8 + k) * FK_NAME_LEN),
                       FK_NAME_LEN);
        GetDlgItemText(d, 21 + k,
                       TS(T_FKCMD + (g_fklevel * 8 + k) * FK_CMD_LEN),
                       FK_CMD_LEN);
    }
}

BOOL FAR PASCAL _export FkeysProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    static BYTE save[(FK_NAME_LEN + FK_CMD_LEN) * 32];
    int k;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        _fmemcpy(save, TS(T_FKNAME), FK_NAME_LEN * 32);
        _fmemcpy(save + FK_NAME_LEN * 32, TS(T_FKCMD), FK_CMD_LEN * 32);
        g_fklevel = g_level;
        for (k = 0; k < 8; k++) {
            SendDlgItemMessage(d, 11 + k, EM_LIMITTEXT, FK_NAME_LEN - 1, 0L);
            SendDlgItemMessage(d, 21 + k, EM_LIMITTEXT, FK_CMD_LEN - 1, 0L);
        }
        fkeys_show(d);
        CheckRadioButton(d, 31, 34, 31 + g_fklevel);
        check(d, 91, TB(T_FKVISIBLE) == 1);
        return TRUE;
    case WM_COMMAND:
        if (wp >= 31 && wp <= 34) {
            fkeys_take(d);
            g_fklevel = wp - 31;
            CheckRadioButton(d, 31, 34, wp);
            fkeys_show(d);
            return TRUE;
        }
        if (wp == 91) { check(d, 91, !checked(d, 91)); return TRUE; }
        if (wp == IDOK) {
            fkeys_take(d);
            TB(T_FKVISIBLE) = (BYTE)checked(d, 91);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) {
            _fmemcpy(TS(T_FKNAME), save, FK_NAME_LEN * 32);
            _fmemcpy(TS(T_FKCMD), save + FK_NAME_LEN * 32, FK_CMD_LEN * 32);
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* Text Transfers keeps three groups in one place and shows the one the
   chosen method needs. */
static void textx_show(HWND d, int method)
{
    static const int std[] = { 16, 17, 18, 19, 0 };
    static const int chr[] = { 20, 21, 22, 23, 24, 0 };
    static const int lin[] = { 30, 31, 32, 33, 34, 35, 0 };
    int i;

    for (i = 0; std[i]; i++) ShowWindow(GetDlgItem(d, std[i]), SW_HIDE);
    for (i = 0; chr[i]; i++)
        ShowWindow(GetDlgItem(d, chr[i]), method == 12 ? SW_SHOW : SW_HIDE);
    for (i = 0; lin[i]; i++)
        ShowWindow(GetDlgItem(d, lin[i]), method == 13 ? SW_SHOW : SW_HIDE);
    if (method == 11) {
        ShowWindow(GetDlgItem(d, 16), SW_SHOW);
        ShowWindow(GetDlgItem(d, TB(T_FLOW) == 52 ? 18
                                 : TB(T_FLOW) == 53 ? 19 : 17), SW_SHOW);
    }
}

/* A field is greyed unless its option is the chosen one - photographed
   off the real one: in Line at a Time with the prompt chosen, the delay
   is grey and the prompt is not (17.9). */
static void textx_enable(HWND d)
{
    EnableWindow(GetDlgItem(d, 23), checked(d, 21));
    EnableWindow(GetDlgItem(d, 33), checked(d, 31));
    EnableWindow(GetDlgItem(d, 35), checked(d, 32));
}

BOOL FAR PASCAL _export TextxProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        CheckRadioButton(d, 11, 13, TB(T_TXFLOW));
        CheckRadioButton(d, 21, 22, TB(T_TXCHAROPT));
        CheckRadioButton(d, 31, 32, TB(T_TXLINEOPT));
        SetDlgItemInt(d, 23, TB(T_TXCHARDELAY), FALSE);
        SetDlgItemInt(d, 33, TB(T_TXLINEDELAY), FALSE);
        SetDlgItemText(d, 35, TS(T_TXPROMPT));
        check(d, 41, TB(T_TXWRAP));
        SetDlgItemInt(d, 42, TW(T_TXWRAPCOL), FALSE);
        /* The column follows Word Wrap as the dialog OPENS and not as
           the box is ticked: the real one saved the old column after
           Word Wrap was ticked and a new one typed after it, because
           Tab passed over the field still grey (17.9). */
        EnableWindow(GetDlgItem(d, 42), TB(T_TXWRAP) != 0);
        textx_show(d, TB(T_TXFLOW));
        textx_enable(d);
        return TRUE;
    case WM_COMMAND:
        if (radio_click(d, wp, 11, 13)) { textx_show(d, wp); return TRUE; }
        if (radio_click(d, wp, 21, 22) || radio_click(d, wp, 31, 32)) {
            textx_enable(d);
            return TRUE;
        }
        if (wp == 41) { check(d, 41, !checked(d, 41)); return TRUE; }
        if (wp == IDOK) {
            BOOL ok;
            UINT v;

            TB(T_TXFLOW) = (BYTE)radio_of(d, 11, 13);
            TB(T_TXCHAROPT) = (BYTE)radio_of(d, 21, 22);
            TB(T_TXLINEOPT) = (BYTE)radio_of(d, 31, 32);
            v = GetDlgItemInt(d, 23, &ok, FALSE);
            if (ok) TB(T_TXCHARDELAY) = (BYTE)v;
            v = GetDlgItemInt(d, 33, &ok, FALSE);
            if (ok) TB(T_TXLINEDELAY) = (BYTE)v;
            GetDlgItemText(d, 35, TS(T_TXPROMPT), 24);
            TB(T_TXWRAP) = (BYTE)checked(d, 41);
            v = GetDlgItemInt(d, 42, &ok, FALSE);
            if (ok) TW(T_TXWRAPCOL) = (WORD)v;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export BinxProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        CheckRadioButton(d, 12, 13, TB(T_BINPROTO));
        return TRUE;
    case WM_COMMAND:
        if (radio_click(d, wp, 12, 13)) return TRUE;
        if (wp == IDOK) {
            TB(T_BINPROTO) = (BYTE)radio_of(d, 12, 13);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static const WORD g_bauds[] = { 110, 300, 600, 1200, 2400, 4800, 9600,
                                19200 };

/* Five data bits is grey in the real one with one stop bit, which is
   photographed (17.9); that it comes back with 1.5 is chosen, 1.5 being
   the stop length a UART gives five-bit characters. */
static void comm_enable(HWND d)
{
    EnableWindow(GetDlgItem(d, 22), checked(d, 32));
}

BOOL FAR PASCAL _export CommProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    char t[12], none[16], fmt[12], name[8];
    int i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        for (i = 0; i < 8; i++)
            if (g_bauds[i] == TW(T_BAUD)) CheckRadioButton(d, 11, 18, 11 + i);
        CheckRadioButton(d, 22, 25, TB(T_DATA));
        CheckRadioButton(d, 31, 33, TB(T_STOP));
        comm_enable(d);
        CheckRadioButton(d, 41, 45, TB(T_PARITY));
        CheckRadioButton(d, 51, 53, TB(T_FLOW));
        check(d, 91, TB(T_COMMFLAGS) & 1);
        check(d, 92, TB(T_COMMFLAGS) & 2);
        /* "None" and the ports that will open NOW, named from the real
           one's own strings - so not COM1, which is this kernel's log,
           and not the port this program already holds: the real one's
           list was "None" alone, photographed. A port that is not there
           selects None, which is what it then saved (17.9). */
        str(20608, none, sizeof none);
        str(20610, fmt, sizeof fmt);
        SendDlgItemMessage(d, 61, LB_ADDSTRING, 0, (LONG)(LPSTR)none);
        for (i = 1; i <= 4; i++) {
            int id;

            sprintf(t, fmt, i);
            sprintf(name, "COM%d", i);
            id = OpenComm(name, 16, 16);
            if (id >= 0) {
                CloseComm(id);
                SendDlgItemMessage(d, 61, LB_ADDSTRING, 0, (LONG)(LPSTR)t);
            }
        }
        sprintf(t, fmt, TB(T_PORT));
        if (SendDlgItemMessage(d, 61, LB_SELECTSTRING, (WPARAM)-1,
                               (LONG)(LPSTR)t) < 0)
            SendDlgItemMessage(d, 61, LB_SELECTSTRING, (WPARAM)-1,
                               (LONG)(LPSTR)none);
        EnableWindow(GetDlgItem(d, 3), FALSE);
        return TRUE;
    case WM_COMMAND:
        if (radio_click(d, wp, 11, 18) || radio_click(d, wp, 22, 25)
            || radio_click(d, wp, 51, 53))
            return TRUE;
        if (radio_click(d, wp, 31, 33)) {
            if (wp != 32 && checked(d, 22)) CheckRadioButton(d, 22, 25, 23);
            comm_enable(d);
            return TRUE;
        }
        if (radio_click(d, wp, 41, 45)) {
            /* parity takes a data bit, which the real one's file shows
               happening when Even was chosen (17.9) */
            if (wp != 41 && radio_of(d, 22, 25) == 25)
                CheckRadioButton(d, 22, 25, 24);
            return TRUE;
        }
        if (wp == 91 || wp == 92) { check(d, wp, !checked(d, wp));
                                    return TRUE; }
        if (wp == IDOK) {
            int sel;

            TW(T_BAUD) = g_bauds[radio_of(d, 11, 18) - 11];
            TB(T_DATA) = (BYTE)radio_of(d, 22, 25);
            TB(T_STOP) = (BYTE)radio_of(d, 31, 33);
            TB(T_PARITY) = (BYTE)radio_of(d, 41, 45);
            TB(T_FLOW) = (BYTE)radio_of(d, 51, 53);
            TB(T_COMMFLAGS) = (BYTE)((checked(d, 91) ? 1 : 0)
                                     | (checked(d, 92) ? 2 : 0));
            sel = (int)SendDlgItemMessage(d, 61, LB_GETCURSEL, 0, 0L);
            TB(T_PORT) = 0xFF;
            if (sel >= 0) {
                SendDlgItemMessage(d, 61, LB_GETTEXT, sel, (LONG)(LPSTR)t);
                if (t[3] >= '1' && t[3] <= '4' && !_fstrnicmp(t, "COM", 3))
                    TB(T_PORT) = (BYTE)(t[3] - '0');
            }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export ModemProc(HWND d, UINT msg, UINT wp, LONG lp)
{
    int id;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        for (id = 10; id <= 21; id++)
            if (GetDlgItem(d, id)) {
                SendDlgItemMessage(d, id, EM_LIMITTEXT, 31, 0L);
                SetDlgItemText(d, id, TS(term_modem_off(id)));
            }
        CheckRadioButton(d, 41, 44, TB(T_MODEM));
        return TRUE;
    case WM_COMMAND:
        if (radio_click(d, wp, 41, 44)) {
            /* into the fields only: the settings change at OK, and the
               commands no field shows keep what they had */
            char t[32];

            for (id = 10; id <= 21; id++)
                if (GetDlgItem(d, id)) {
                    modem_string(wp - 41, id, t);
                    SetDlgItemText(d, id, t);
                }
            return TRUE;
        }
        if (wp == IDOK) {
            for (id = 10; id <= 21; id++)
                if (GetDlgItem(d, id))
                    GetDlgItemText(d, id, TS(term_modem_off(id)), 32);
            TB(T_MODEM) = (BYTE)radio_of(d, 41, 44);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static int dialog(int id, FARPROC proc)
{
    BYTE before[TRM_SIZE];
    FARPROC f = MakeProcInstance(proc, g_inst);
    int r;

    _fmemcpy(before, g_trm, TRM_SIZE);
    r = DialogBox(g_inst, MAKEINTRESOURCE(id), g_main, (DLGPROC)f);
    FreeProcInstance(f);
    if (r == IDOK && _fmemcmp(before, g_trm, TRM_SIZE)) g_dirty = TRUE;
    return r;
}

/* ---- the file dialogs, with the real one's own templates ---------------- */

static BOOL g_ck[3];                /* the template's extra check boxes */
static char g_extra[64];            /* its extra field */
static int  g_ckids[3];
static int  g_extraid;

BOOL FAR PASCAL _export FileHook(HWND d, UINT msg, UINT wp, LONG lp)
{
    int i;

    (void)lp;
    if (msg == WM_INITDIALOG) {
        for (i = 0; i < 3; i++)
            if (g_ckids[i]) CheckDlgButton(d, g_ckids[i], g_ck[i]);
        if (g_extraid) SetDlgItemText(d, g_extraid, g_extra);
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        for (i = 0; i < 3; i++)
            if (g_ckids[i] && wp == (UINT)g_ckids[i]) {
                CheckDlgButton(d, wp, !IsDlgButtonChecked(d, wp));
                return TRUE;
            }
        if (wp == IDOK) {
            for (i = 0; i < 3; i++)
                if (g_ckids[i]) g_ck[i] = IsDlgButtonChecked(d, g_ckids[i]);
            if (g_extraid)
                GetDlgItemText(d, g_extraid, g_extra, sizeof g_extra);
        }
    }
    return FALSE;
}

static BOOL ask_file(BOOL saving, int tmpl, int filter, int title,
                     char *out)
{
    OPENFILENAME ofn;
    char flt[120], cap[40];
    FARPROC hook = 0;
    BOOL r;
    int i, n;

    str(filter, flt, sizeof flt);
    n = lstrlen(flt);
    str(S_FILTERALL, flt + n, sizeof flt - n);
    for (i = 0; flt[i]; i++) if (flt[i] == '#') flt[i] = 0;
    cap[0] = 0;
    if (title) str(title, cap, sizeof cap);

    _fmemset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner = g_main;
    ofn.hInstance = g_inst;
    ofn.lpstrFilter = flt;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = out;
    ofn.nMaxFile = 144;
    ofn.lpstrTitle = cap[0] ? cap : NULL;
    ofn.Flags = OFN_HIDEREADONLY | (saving ? OFN_OVERWRITEPROMPT
                                           : OFN_FILEMUSTEXIST);
    if (tmpl) {
        hook = MakeProcInstance((FARPROC)FileHook, g_inst);
        ofn.Flags |= OFN_ENABLETEMPLATE | OFN_ENABLEHOOK;
        ofn.lpTemplateName = MAKEINTRESOURCE(tmpl);
        ofn.lpfnHook = (UINT (CALLBACK *)(HWND, UINT, WPARAM, LPARAM))hook;
    }
    r = saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
    if (hook) FreeProcInstance(hook);
    return r;
}

/* ---- the settings file ---------------------------------------------------- */

static BOOL load(const char *path, BOOL quiet)
{
    OFSTRUCT of;
    HFILE f;
    BYTE buf[TRM_SIZE];
    long size;

    f = OpenFile((LPSTR)path, &of, OF_READ);
    if (f == HFILE_ERROR) {
        if (!quiet) term_box(S_CANTOPEN, MB_OK | MB_ICONEXCLAMATION, NULL);
        return FALSE;
    }
    size = _llseek(f, 0L, 2);
    _llseek(f, 0L, 0);
    if (size != TRM_SIZE || _lread(f, buf, TRM_SIZE) != TRM_SIZE
        || _fmemcmp(buf, "DCS ", 4)) {
        _lclose(f);
        if (!quiet) term_box(S_BADTRM, MB_OK | MB_ICONEXCLAMATION, NULL);
        return FALSE;
    }
    _lclose(f);
    _fmemcpy(g_trm, buf, TRM_SIZE);
    return TRUE;
}

static BOOL save_to(const char *path)
{
    OFSTRUCT of;
    HFILE f = OpenFile((LPSTR)path, &of, OF_CREATE);
    BOOL ok;

    if (f == HFILE_ERROR) {
        term_box(481, MB_OK | MB_ICONEXCLAMATION, NULL);
        return FALSE;
    }
    ok = _lwrite(f, g_trm, TRM_SIZE) == TRM_SIZE;
    _lclose(f);
    if (!ok) term_box(481, MB_OK | MB_ICONEXCLAMATION, NULL);
    return ok;
}

static void apply(void)
{
    if (!emu_fits()) emu_init();
    emu_font();
    ShowScrollBar(g_term, SB_BOTH, !(TB(T_SCROLLS) & 0xC0));
    emu_layout();
    fk_labels();
    InvalidateRect(g_term, NULL, TRUE);
}

static BOOL save_as(void)
{
    char path[144];

    lstrcpy(path, g_file);
    if (!ask_file(TRUE, DLG_SAVE, S_FILTERTRM, 130, path)) return FALSE;
    if (!save_to(path)) return FALSE;
    lstrcpy(g_file, path);
    g_dirty = FALSE;
    retitle();
    return TRUE;
}

static BOOL save(void)
{
    if (!g_file[0]) return save_as();
    if (!save_to(g_file)) return FALSE;
    g_dirty = FALSE;
    return TRUE;
}

/* TRUE when it is all right to throw the settings away. */
static BOOL may_discard(void)
{
    int r;

    if (!g_dirty) return TRUE;
    r = term_box(S_SAVECHANGES, MB_YESNOCANCEL | MB_ICONQUESTION, NULL);
    if (r == IDCANCEL) return FALSE;
    if (r == IDYES) return save();
    return TRUE;
}

static void open_path(const char *path)
{
    if (!load(path, FALSE)) return;
    lstrcpy(g_file, (LPSTR)path);
    g_dirty = FALSE;
    com_open();
    apply();
    retitle();
}

/* ---- the menu ---------------------------------------------------------------- */

static void init_menu(HMENU m)
{
    BOOL x = g_xfer != XF_NONE;

    EnableMenuItem(m, IDM_COPY, emu_has_selection() ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, IDM_SEND, emu_has_selection() ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, IDM_PASTE, IsClipboardFormatAvailable(CF_TEXT)
                                 ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, IDM_HANGUP, g_connected ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, IDM_SENDTEXT, x ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(m, IDM_RECVTEXT, x ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(m, IDM_VIEWTEXT, x ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(m, IDM_SENDBIN, x ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(m, IDM_RECVBIN, x ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(m, IDM_PAUSE, x && !g_xfer_paused ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, IDM_RESUME, x && g_xfer_paused ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, IDM_STOP, x ? MF_ENABLED : MF_GRAYED);
    CheckMenuItem(m, IDM_TIMER, g_timer_mode ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, IDM_PRNECHO, g_pdc ? MF_CHECKED : MF_UNCHECKED);
}

static void show_fkeys(BOOL on)
{
    char t[40];

    g_show_fkeys = on;
    ShowWindow(g_fkbar, on ? SW_SHOWNA : SW_HIDE);
    str(on ? S_HIDEFKEYS : S_SHOWFKEYS, t, sizeof t);
    ModifyMenu(GetMenu(g_main), IDM_SHOWFKEYS, MF_BYCOMMAND | MF_STRING,
               IDM_SHOWFKEYS, t);
    layout();
}

static void text_transfer(int which)
{
    char path[144];
    int title = which == IDM_SENDTEXT ? 134 : which == IDM_VIEWTEXT ? 135
              : 0;
    int tmpl = which == IDM_SENDTEXT ? DLG_SENDTEXT
             : which == IDM_RECVTEXT ? DLG_RECVTEXT : DLG_OPEN;

    path[0] = 0;
    g_ckids[0] = g_ckids[1] = g_ckids[2] = 0;
    g_extraid = 0;
    if (which == IDM_SENDTEXT) {
        g_ckids[0] = 694; g_ckids[1] = 695;
        g_ck[0] = g_ck[1] = FALSE;
    } else if (which == IDM_RECVTEXT) {
        g_ckids[0] = 691; g_ckids[1] = 692; g_ckids[2] = 693;
        g_ck[0] = g_ck[1] = g_ck[2] = FALSE;
    }
    if (!ask_file(which == IDM_RECVTEXT, tmpl, S_FILTERTXT, title, path))
        return;
    if (which == IDM_SENDTEXT) xfer_send_text(path, g_ck[0], g_ck[1]);
    else if (which == IDM_RECVTEXT) xfer_recv_text(path, g_ck[0], g_ck[1],
                                                   g_ck[2]);
    else xfer_view(path);
}

static void bin_transfer(BOOL sending)
{
    char path[144];

    path[0] = 0;
    g_ckids[0] = g_ckids[1] = g_ckids[2] = 0;
    g_extraid = 634;
    g_extra[0] = 0;
    if (!ask_file(!sending, sending ? DLG_SENDBIN : DLG_RECVBIN,
                  S_FILTERALL, 0, path))
        return;
    xfer_host_name(g_extra);
    if (sending) xfer_send_bin(path);
    else xfer_recv_bin(path);
}

static void command(WPARAM id)
{
    char path[144];
    HGLOBAL h;

    switch (id) {
    case IDM_NEW:
        if (!may_discard()) return;
        term_defaults();
        g_file[0] = 0;
        g_dirty = FALSE;
        com_open();
        apply();
        retitle();
        break;
    case IDM_OPEN:
        if (!may_discard()) return;
        path[0] = 0;
        if (ask_file(FALSE, 0, S_FILTERTRM, 0, path)) open_path(path);
        break;
    case IDM_SAVE:   save(); break;
    case IDM_SAVEAS: save_as(); break;
    case IDM_EXIT:   SendMessage(g_main, WM_CLOSE, 0, 0L); break;

    case IDM_COPY:
        h = emu_selection();
        if (h && OpenClipboard(g_main)) {
            EmptyClipboard();
            SetClipboardData(CF_TEXT, h);
            CloseClipboard();
        } else if (h) {
            GlobalFree(h);
        }
        break;
    case IDM_PASTE:
        if (OpenClipboard(g_main)) {
            HGLOBAL c = GetClipboardData(CF_TEXT);

            if (c) {
                char FAR *p = (char FAR *)GlobalLock(c);

                com_send_typed(p, lstrlen(p));
                GlobalUnlock(c);
            }
            CloseClipboard();
        }
        break;
    case IDM_SEND:
        h = emu_selection();
        if (h) {
            char FAR *p = (char FAR *)GlobalLock(h);

            com_send_typed(p, lstrlen(p));
            GlobalUnlock(h);
            GlobalFree(h);
        }
        break;
    case IDM_SELALL: emu_select_all(); break;
    case IDM_CLEAR:  emu_clear_buffer(); break;

    case IDM_PHONE: dialog(DLG_PHONE, (FARPROC)PhoneProc); break;
    case IDM_EMUL:
        if (dialog(DLG_EMUL, (FARPROC)EmulProc) == IDOK) emu_reset();
        break;
    case IDM_PREFS:
        if (dialog(DLG_PREFS, (FARPROC)PrefsProc) == IDOK) apply();
        break;
    case IDM_FKEYS:
        if (dialog(DLG_FKEYS, (FARPROC)FkeysProc) == IDOK) fk_labels();
        break;
    case IDM_TEXTX: dialog(DLG_TEXTX, (FARPROC)TextxProc); break;
    case IDM_BINX:  dialog(DLG_BINX, (FARPROC)BinxProc); break;
    case IDM_COMM:
        if (dialog(DLG_COMM, (FARPROC)CommProc) == IDOK) com_open();
        break;
    case IDM_MODEM: dialog(DLG_MODEM, (FARPROC)ModemProc); break;
    case IDM_PRNECHO:
        if (g_pdc) echo_stop();
        else echo_start();
        break;
    case IDM_PRINTSETUP: {
        FARPROC f = MakeProcInstance((FARPROC)PrnSetupProc, g_inst);

        DialogBox(g_inst, MAKEINTRESOURCE(25), g_main, (DLGPROC)f);
        FreeProcInstance(f);
        break;
    }
    case IDM_TIMER:
        g_timer_mode = !g_timer_mode;
        g_timer_start = GetTickCount();
        fk_clock();
        break;
    case IDM_SHOWFKEYS: show_fkeys(!g_show_fkeys); break;

    case IDM_DIAL:
        if (g_connected) { term_box(387, MB_OK | MB_ICONEXCLAMATION, NULL);
                           break; }
        dial();
        break;
    case IDM_HANGUP: hangup(); break;

    case IDM_SENDTEXT:
    case IDM_RECVTEXT:
    case IDM_VIEWTEXT: text_transfer(id); break;
    case IDM_SENDBIN:  bin_transfer(TRUE); break;
    case IDM_RECVBIN:  bin_transfer(FALSE); break;
    case IDM_PAUSE:
    case IDM_RESUME: {
        char t[20];

        g_xfer_paused = id == IDM_PAUSE;
        str(g_xfer_paused ? S_RESUME : S_PAUSE, t, sizeof t);
        if (g_stbar) SetDlgItemText(g_stbar, 8192, t);
        break;
    }
    case IDM_STOP: xfer_stop(FALSE); break;

    case IDM_CONTENTS:
    case IDM_SEARCH:
    case IDM_HOWTO: {
        char help[20];

        str(S_HELPFILE, help, sizeof help);
        WinHelp(g_main, help, id == IDM_HOWTO ? HELP_HELPONHELP
                            : id == IDM_SEARCH ? HELP_PARTIALKEY
                            : HELP_INDEX, (DWORD)(LPSTR)"");
        break;
    }
    case IDM_ABOUT: {
        char t[30];

        str(S_TERMINAL, t, sizeof t);
        ShellAbout(g_main, t, "", LoadIcon(g_inst, "TERM_ICON"));
        break;
    }
    }
}

/* ---- the main window ------------------------------------------------------ */

static void tick(void)
{
    static DWORD blink;

    com_poll();
    xfer_tick();
    cmd_tick();
    dial_tick();
    fk_clock();
    if (GetTickCount() - blink >= 500) {
        blink = GetTickCount();
        emu_blink();
    }
}

LONG FAR PASCAL _export TermWndProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    switch (msg) {
    case WM_CREATE: {
        FARPROC f;
        RECT r;

        g_main = hwnd;
        f = MakeProcInstance((FARPROC)FkBarProc, g_inst);
        g_fkbar = CreateDialog(g_inst, MAKEINTRESOURCE(DLG_FKEYBAR), hwnd,
                               (DLGPROC)f);
        if (g_fkbar) {
            HWND clk = GetDlgItem(g_fkbar, 9);

            GetWindowRect(GetDlgItem(g_fkbar, 10), &r);
            g_btnh = r.bottom - r.top;
            g_clock_old = (FARPROC)GetWindowLong(clk, GWL_WNDPROC);
            SetWindowLong(clk, GWL_WNDPROC, (LONG)MakeProcInstance(
                          (FARPROC)ClockProc, g_inst));
            /* Its template is not WS_VISIBLE, so CreateDialog left it
               hidden, as 3.1's did. */
            if (g_show_fkeys) ShowWindow(g_fkbar, SW_SHOWNA);
        }
        g_term = CreateWindow("DC_Term", "", WS_CHILD | WS_VISIBLE
                              | WS_VSCROLL | WS_HSCROLL, 0, 0, 0, 0, hwnd,
                              (HMENU)1, g_inst, NULL);
        f = MakeProcInstance((FARPROC)StatusProc, g_inst);
        g_stbar = CreateDialog(g_inst, MAKEINTRESOURCE(DLG_STATUS), hwnd,
                               (DLGPROC)f);
        if (g_stbar) ShowWindow(g_stbar, SW_HIDE);
        SetTimer(hwnd, 1, 55, NULL);
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) layout();
        return 0;
    case WM_SETFOCUS:
        if (g_term) SetFocus(g_term);
        return 0;
    case WM_TIMER:
        tick();
        return 0;
    case WM_INITMENU:
        init_menu((HMENU)wp);
        return 0;
    case WM_COMMAND:
        command(wp);
        return 0;
    case WM_CLOSE:
        if (g_xfer != XF_NONE
            && term_box(S_STOPXFER, MB_YESNO | MB_ICONQUESTION, NULL) != IDYES)
            return 0;
        if (g_connected
            && term_box(S_STILLON, MB_YESNO | MB_ICONQUESTION, NULL) == IDYES)
            hangup();
        if (!may_discard()) return 0;
        DestroyWindow(hwnd);
        return 0;
    case WM_QUERYENDSESSION:
        return may_discard();
    case WM_DESTROY: {
        char help[20];

        KillTimer(hwnd, 1);
        if (g_xfer != XF_NONE) xfer_stop(TRUE);
        echo_stop();
        com_close();
        emu_free();
        str(S_HELPFILE, help, sizeof help);
        WinHelp(hwnd, help, HELP_QUIT, 0L);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

/* Keys, before a dialog or the menu sees them. */
static BOOL key_filter(MSG *m)
{
    BOOL ctrl = GetKeyState(VK_CONTROL) < 0;
    BOOL shift = GetKeyState(VK_SHIFT) < 0;

    if (m->hwnd != g_term) return FALSE;
    if (m->message == WM_KEYDOWN) {
        if (TB(T_WINKEYS)) {
            if (ctrl && m->wParam == 'C') { command(IDM_COPY); return TRUE; }
            if (ctrl && m->wParam == 'V') { command(IDM_PASTE); return TRUE; }
            if (ctrl && shift && m->wParam == VK_INSERT) {
                command(IDM_SEND); return TRUE;
            }
            return FALSE;
        }
        return emu_key(m->wParam);
    }
    if (m->message == WM_CHAR) {
        char c = (char)m->wParam;

        if (TB(T_WINKEYS) && ctrl && (c == 3 || c == 22)) return TRUE;
        com_send_typed(&c, 1);
        return TRUE;
    }
    return FALSE;
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    MSG m;
    char title[40], def[20];

    g_inst = inst;
    term_defaults();

    if (!prev) {
        wc.style         = 0;
        wc.lpfnWndProc   = TermWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "TERM_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_APPWORKSPACE + 1);
        wc.lpszMenuName  = "TERMINAL";
        wc.lpszClassName = "Terminal";
        if (!RegisterClass(&wc)) return 0;

        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = TermProc;
        wc.hIcon         = 0;
        wc.hCursor       = LoadCursor(NULL, IDC_IBEAM);
        wc.hbrBackground = 0;
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "DC_Term";
        if (!RegisterClass(&wc)) return 0;
    }

    /* TERMINAL.TRM, the real one's default settings, if there is one */
    str(S_DEFTRM, def, sizeof def);
    if (!(cmdline && *cmdline)) load(def, TRUE);

    str(S_TERMINAL, title, sizeof title);
    g_main = CreateWindow("Terminal", title, WS_OVERLAPPEDWINDOW,
                          CW_USEDEFAULT, 0, CW_USEDEFAULT, 0,
                          NULL, NULL, inst, NULL);
    if (!g_main) return 0;
    if (!emu_init()) return 0;
    com_open();
    apply();
    retitle();
    layout();
    ShowWindow(g_main, show);
    UpdateWindow(g_main);
    SetFocus(g_term);
    if (cmdline && *cmdline) {
        char path[144];

        /* a command line is far and the small model's strings are near */
        lstrcpyn(path, cmdline, sizeof path);
        open_path(path);
    }

    while (GetMessage(&m, NULL, 0, 0)) {
        if (key_filter(&m)) continue;
        TranslateMessage(&m);
        DispatchMessage(&m);
    }
    return m.wParam;
}
