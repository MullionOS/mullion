/*
 * WIRELESS NETWORKS - a settings program for the Wi-Fi stack, written
 * as an ordinary Windows 3.1 application.
 *
 * It is started from Program Manager, it shows one window, and closing
 * the window ends it: the program is a dialog that is its own main
 * window, the shape Character Map has, and everything it knows comes
 * from three places a 1993 program could reach -
 *
 *   - the WLAN module, this project's own (src/kernel/wlan.c), for what
 *     the radio sees and to join or leave a network;
 *   - WIFI.INI in the Windows directory, through the profile API, for
 *     what is remembered: [Network] is the network joined at startup,
 *     the section the boot has read since the stack arrived, and
 *     [Saved Networks] keeps one key per network name: empty for an
 *     open network, and "*" for one whose key is in the password list;
 *   - a timer, so the list and the status follow the radio while the
 *     window is open, as Clock follows the time.
 *
 * Passwords are NOT stored in WIFI.INI any more. Until December 2026
 * they were, in the clear, as a 1993 INI file would; now the WLAN module
 * keeps each network's key in the password list - encrypted, opened by
 * the person's logon password - and the file says "*" for it. A
 * plain-text password left from before is moved into the list by the
 * kernel when the list is opened.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <windows.h>
#include <string.h>
#include "wifi.h"

/* The WLAN module's two structures, packed as wlan.c lays them out. */
#pragma pack(1)
typedef struct {
    BYTE  wState;           /* the state, a byte since the stage arrived */
    BYTE  bStage;           /* how far a join has got, STAGE_ below */
    BYTE  bSignal;
    BYTE  bChannel;
    DWORD dwAddress;
    char  szSSID[33];
    BYTE  bPad[7];
} WLANSTATUS;

typedef struct {
    char  szSSID[33];
    BYTE  bSignal;
    BYTE  bChannel;
    BYTE  bSecurity;
    BYTE  bBSSID[6];
    BYTE  bPad[2];
} WLANNET;
#pragma pack()

#define WLAN_NOCARD     0
#define WLAN_IDLE       1
#define WLAN_JOINING    2
#define WLAN_CONNECTED  3

#define STAGE_NONE      0
#define STAGE_SCANNING  1
#define STAGE_AUTH      2
#define STAGE_ASSOC     3
#define STAGE_KEYS      4
#define STAGE_READY     5

#define SEC_OPEN        0
#define SEC_OTHER       1
#define SEC_WPA2        2

WORD FAR PASCAL WlanGetStatus(WLANSTATUS FAR *st);
WORD FAR PASCAL WlanGetNetworks(WLANNET FAR *nets, WORD max);
BOOL FAR PASCAL WlanConnect(LPCSTR ssid, LPCSTR pass);
BOOL FAR PASCAL WlanConnectOn(LPCSTR ssid, LPCSTR pass, WORD channel);
void FAR PASCAL WlanDisconnect(void);
WORD FAR PASCAL WlanSaveKey(LPCSTR ssid, LPCSTR pass);
BOOL FAR PASCAL WlanConnectSaved(LPCSTR ssid, WORD channel);
void FAR PASCAL WlanForgetKey(LPCSTR ssid);

#define MAX_NETS        32
#define TIMER_ID        1
#define TIMER_MS        1000      /* a join's stages go by in seconds */
#define ROW_H           18
#define SEC_NETWORK     "Network"
#define SEC_SAVED       "Saved Networks"
#define NO_VALUE        "\001"

static HANDLE     g_inst;
static HWND       g_dlg;
static char       g_ini[144];
static WLANNET    g_nets[MAX_NETS];
static int        g_count;
static WLANSTATUS g_st;
static char       g_pw_ssid[33];        /* the password dialog's network */
static char       g_pw_pass[64];
static BOOL       g_pw_save;

/* ------------------------------------------------------------------ */
/* WIFI.INI                                                            */
/* ------------------------------------------------------------------ */

static void ini_path(void)
{
    int n = GetWindowsDirectory(g_ini, sizeof g_ini - 12);

    if (n > 0 && g_ini[n - 1] != '\\') g_ini[n++] = '\\';
    lstrcpy(g_ini + n, "WIFI.INI");
}

/* A saved network's password: TRUE and the password (perhaps empty, for
   an open network) when the network is saved, FALSE when it is not. */
static BOOL saved_pass(LPCSTR ssid, char *pass, int max)
{
    GetPrivateProfileString(SEC_SAVED, ssid, NO_VALUE, pass, max, g_ini);
    if (lstrcmp(pass, NO_VALUE) == 0) {
        pass[0] = 0;
        return FALSE;
    }
    return TRUE;
}

/* FALSE when a password was given and the person chose not to make or
   open the password list, so nothing is saved. */
static BOOL save_network(LPCSTR ssid, LPCSTR pass)
{
    if (pass[0]) {
        if (!WlanSaveKey(ssid, pass)) return FALSE;
        WritePrivateProfileString(SEC_SAVED, ssid, "*", g_ini);
    } else {
        WritePrivateProfileString(SEC_SAVED, ssid, "", g_ini);
    }
    return TRUE;
}

static BOOL in_list(LPCSTR value)
{
    return value[0] == '*' && value[1] == 0;
}

/* The network the boot joins: the one connected to last - and its
   channel when the band was chosen, or the boot would join the name on
   whichever band is louder, which is what it did. */
static void set_startup(LPCSTR ssid, int channel)
{
    char ch[8];

    WritePrivateProfileString(SEC_NETWORK, "SSID", ssid, g_ini);
    WritePrivateProfileString(SEC_NETWORK, "Passphrase", NULL, g_ini);
    wsprintf(ch, "%d", channel);
    WritePrivateProfileString(SEC_NETWORK, "Channel",
                              channel ? (LPSTR)ch : NULL, g_ini);
}

/*
 * **THE STARTUP NETWORK IS A SAVED ONE**, and WIFI.INI's [Network] came
 * before this program: a file written by hand, or before there was a
 * [Saved Networks], names a network the list would not show. So it is
 * carried over once, on start, if the list does not have it.
 */
static void adopt_startup(void)
{
    char ssid[40], pass[80];

    GetPrivateProfileString(SEC_NETWORK, "SSID", "", ssid, sizeof ssid,
                            g_ini);
    if (!ssid[0] || saved_pass(ssid, pass, sizeof pass)) return;
    GetPrivateProfileString(SEC_NETWORK, "Passphrase", "", pass,
                            sizeof pass, g_ini);
    /* An open network is saved here; one with a password is left for
       the kernel, which moves it into the password list when the list
       is opened - asking for a list as the program starts would be a
       box nobody asked for. */
    if (!pass[0]) save_network(ssid, pass);
    _fmemset(pass, 0, sizeof pass);
}

static void forget_network(LPCSTR ssid)
{
    char cur[40];

    WritePrivateProfileString(SEC_SAVED, ssid, NULL, g_ini);
    WlanForgetKey(ssid);
    GetPrivateProfileString(SEC_NETWORK, "SSID", "", cur, sizeof cur, g_ini);
    if (lstrcmp(cur, ssid) == 0) {
        WritePrivateProfileString(SEC_NETWORK, "SSID", NULL, g_ini);
        WritePrivateProfileString(SEC_NETWORK, "Passphrase", NULL, g_ini);
    }
}

/* ------------------------------------------------------------------ */
/* The main window                                                     */
/* ------------------------------------------------------------------ */

static int bars_of(int signal)
{
    int b = (signal + 12) / 25;

    return b < 0 ? 0 : b > 4 ? 4 : b;
}

static void show_status(void)
{
    char line[96], detail[96];
    BYTE FAR *a = (BYTE FAR *)&g_st.dwAddress;
    BOOL card = g_st.wState != WLAN_NOCARD;

    detail[0] = 0;
    switch (g_st.wState) {
    case WLAN_NOCARD:
        lstrcpy(line, "No wireless network adapter was found.");
        break;
    case WLAN_IDLE:
        lstrcpy(line, "Not connected.");
        break;
    case WLAN_JOINING:
        wsprintf(line, "Connecting to \"%s\"...", (LPSTR)g_st.szSSID);
        lstrcpy(detail, g_st.bStage == STAGE_AUTH ? "Authenticating..."
                      : g_st.bStage == STAGE_ASSOC ? "Associating..."
                      : "Looking for the network...");
        break;
    default:
        if (g_st.bStage == STAGE_KEYS) {
            /* Joined, and the 4-way handshake is what proves the
               password - so a wrong one stays here. */
            wsprintf(line, "Connecting to \"%s\"...", (LPSTR)g_st.szSSID);
            wsprintf(detail, "Checking the password, channel %d...",
                     g_st.bChannel);
            break;
        }
        wsprintf(line, "Connected to \"%s\".", (LPSTR)g_st.szSSID);
        if (g_st.dwAddress)
            wsprintf(detail, "Signal %d%%, channel %d, %d.%d.%d.%d",
                     g_st.bSignal, g_st.bChannel, a[3], a[2], a[1], a[0]);
        else
            /* Short enough for the field: "waiting for an address" ran
               off its end. */
            wsprintf(detail, "Signal %d%%, channel %d, no address yet",
                     g_st.bSignal, g_st.bChannel);
        break;
    }
    SetDlgItemText(g_dlg, IDC_STATUS, line);
    SetDlgItemText(g_dlg, IDC_DETAIL, detail);

    EnableWindow(GetDlgItem(g_dlg, IDC_LIST), card);
    EnableWindow(GetDlgItem(g_dlg, IDC_REFRESH), card);
    EnableWindow(GetDlgItem(g_dlg, IDC_DISCONNECT),
                 g_st.wState == WLAN_JOINING || g_st.wState == WLAN_CONNECTED);
    EnableWindow(GetDlgItem(g_dlg, IDC_CONNECT),
                 card && SendDlgItemMessage(g_dlg, IDC_LIST, LB_GETCURSEL,
                                            0, 0L) != LB_ERR);
}

/* Whether another entry has this one's name - a router offering it on
   both bands - which is when the band is worth saying. */
static BOOL name_twice(int i)
{
    int k;

    for (k = 0; k < g_count; k++)
        if (k != i && lstrcmp(g_nets[k].szSSID, g_nets[i].szSSID) == 0)
            return TRUE;
    return FALSE;
}

/* The entry as the list shows it: the name, and the band when the name
   is on both. */
static void label_of(int i, char *out)
{
    lstrcpy(out, g_nets[i].szSSID);
    if (name_twice(i))
        lstrcat(out, g_nets[i].bChannel > 14 ? " (5 GHz)" : " (2.4 GHz)");
}

/* Strongest first, then by name: the order a person looks down. */
static void sort_nets(void)
{
    int i, j;

    for (i = 1; i < g_count; i++) {
        WLANNET t = g_nets[i];

        for (j = i; j > 0; j--) {
            WLANNET *p = &g_nets[j - 1];

            if (p->bSignal > t.bSignal) break;
            if (p->bSignal == t.bSignal && lstrcmpi(p->szSSID, t.szSSID) <= 0)
                break;
            g_nets[j] = *p;
        }
        g_nets[j] = t;
    }
}

/*
 * **THE LIST IS REBUILT ONLY WHEN THE NAMES CHANGE.** A signal moves on
 * every pass, and rebuilding for that would make the list flicker and
 * lose its scroll position three times a minute; a repaint is enough.
 * The selection is kept by NAME, because the order is by strength and a
 * network that grew stronger has moved.
 */
static void refresh(void)
{
    HWND list = GetDlgItem(g_dlg, IDC_LIST);
    char sel[48], have[48], want[48];
    int i, n, cur, top;
    BOOL same;

    WlanGetStatus(&g_st);
    g_count = g_st.wState == WLAN_NOCARD ? 0 : WlanGetNetworks(g_nets, MAX_NETS);
    sort_nets();

    n = (int)SendMessage(list, LB_GETCOUNT, 0, 0L);
    same = n == g_count;
    for (i = 0; same && i < n; i++) {
        SendMessage(list, LB_GETTEXT, i, (LONG)(LPSTR)have);
        label_of(i, want);
        same = lstrcmp(have, want) == 0;
    }

    if (same) {
        InvalidateRect(list, NULL, FALSE);
    } else {
        sel[0] = 0;
        cur = (int)SendMessage(list, LB_GETCURSEL, 0, 0L);
        if (cur != LB_ERR) SendMessage(list, LB_GETTEXT, cur, (LONG)(LPSTR)sel);
        top = (int)SendMessage(list, LB_GETTOPINDEX, 0, 0L);
        SendMessage(list, LB_RESETCONTENT, 0, 0L);
        for (i = 0; i < g_count; i++) {
            label_of(i, want);
            SendMessage(list, LB_ADDSTRING, 0, (LONG)(LPSTR)want);
        }
        if (top > 0 && top < g_count)
            SendMessage(list, LB_SETTOPINDEX, top, 0L);
        for (i = 0; sel[0] && i < g_count; i++) {
            label_of(i, want);
            if (lstrcmp(sel, want) == 0) {
                SendMessage(list, LB_SETCURSEL, i, 0L);
                break;
            }
        }
    }
    show_status();
}

/* One row: the name, how it is secured, and four bars of signal. */
static void draw_row(const DRAWITEMSTRUCT FAR *di)
{
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    BOOL sel = (di->itemState & ODS_SELECTED) != 0;
    COLORREF fg = GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT);
    COLORREF bg = GetSysColor(sel ? COLOR_HIGHLIGHT : COLOR_WINDOW);
    HBRUSH fill = CreateSolidBrush(bg), ink, grey;
    char text[64];
    const char *sec;
    WLANNET *n;
    int i, x, h, lit, w;

    FillRect(dc, &r, fill);
    DeleteObject(fill);
    if ((int)di->itemID < 0 || (int)di->itemID >= g_count) {
        if (di->itemState & ODS_FOCUS) DrawFocusRect(dc, &r);
        return;
    }
    n = &g_nets[di->itemID];

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    label_of(di->itemID, text);
    /* The name stops short of the security column, and what gives way
       is the NAME rather than "(connected)": the saved network on both
       bands - a twelve-character name, then "(5 GHz) (connected)" - was 174 pixels against
       169, and cutting the end of the line took the one word that said
       which network this is. A long name is cut and ends in "...". */
    w = r.right - r.left;
    {
        static const char mark[] = " (connected)";
        int room = w - 86 - 4 - 8, len = lstrlen(text), extra = 0;

        if (g_st.wState == WLAN_CONNECTED &&
            lstrcmp(n->szSSID, g_st.szSSID) == 0 &&
            (n->bChannel > 14) == (g_st.bChannel > 14))
            extra = (int)LOWORD(GetTextExtent(dc, mark, sizeof mark - 1));
        if ((int)LOWORD(GetTextExtent(dc, text, len)) + extra > room) {
            int dots = (int)LOWORD(GetTextExtent(dc, "...", 3));

            while (len > 0 && (int)LOWORD(GetTextExtent(dc, text, len)) +
                              dots + extra > room)
                len--;
            lstrcpy(text + len, "...");
            len += 3;
        }
        if (extra) {
            lstrcpy(text + len, mark);
            len += sizeof mark - 1;
        }
        TextOut(dc, r.left + 4, r.top + 3, text, len);
    }

    sec = n->bSecurity == SEC_WPA2 ? "Secured"
        : n->bSecurity == SEC_OPEN ? "Open" : "WEP";
    TextOut(dc, r.left + w - 86, r.top + 3, sec, lstrlen(sec));

    /* Bars three wide with a gap of one, rising from the row's floor,
       solid for the signal there is and outlined for the rest. */
    lit = bars_of(n->bSignal);
    ink = CreateSolidBrush(fg);
    grey = CreateSolidBrush(sel ? fg : GetSysColor(COLOR_GRAYTEXT));
    x = r.right - 22;
    for (i = 0; i < 4; i++) {
        RECT b;

        h = 4 + 3 * i;
        b.left = x + 4 * i;
        b.right = b.left + 3;
        b.bottom = r.bottom - 3;
        b.top = b.bottom - h;
        if (i < lit) FillRect(dc, &b, ink);
        else FrameRect(dc, &b, grey);
    }
    DeleteObject(ink);
    DeleteObject(grey);

    if (di->itemState & ODS_FOCUS) DrawFocusRect(dc, &r);
}

BOOL FAR PASCAL _export PasswordProc(HWND dlg, UINT msg, UINT wParam,
                                     LONG lParam)
{
    char pass[80];
    int n;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, IDC_PWNAME, g_pw_ssid);
        SendDlgItemMessage(dlg, IDC_PWEDIT, EM_LIMITTEXT, 63, 0L);
        CheckDlgButton(dlg, IDC_PWSAVE, 1);
        return TRUE;

    case WM_COMMAND:
        if (wParam == IDOK) {
            n = GetDlgItemText(dlg, IDC_PWEDIT, pass, sizeof pass);
            if (n < 8 || n > 63) {
                MessageBox(dlg, "A password is 8 to 63 characters long.",
                           "Connect to Network", MB_OK | MB_ICONEXCLAMATION);
                SetFocus(GetDlgItem(dlg, IDC_PWEDIT));
                return TRUE;
            }
            lstrcpy(g_pw_pass, pass);
            g_pw_save = IsDlgButtonChecked(dlg, IDC_PWSAVE);
            EndDialog(dlg, TRUE);
            return TRUE;
        }
        if (wParam == IDCANCEL) {
            EndDialog(dlg, FALSE);
            return TRUE;
        }
        break;
    }
    (void)lParam;
    return FALSE;
}

static void connect(void)
{
    int cur = (int)SendDlgItemMessage(g_dlg, IDC_LIST, LB_GETCURSEL, 0, 0L);
    char pass[80], msg[128];
    WLANNET *n;
    BOOL save;
    int chan;

    if (cur == LB_ERR || cur >= g_count) return;
    n = &g_nets[cur];

    if (n->bSecurity == SEC_OTHER) {
        wsprintf(msg, "\"%s\" uses WEP or WPA security, which Wireless "
                 "Networks cannot use.", (LPSTR)n->szSSID);
        MessageBox(g_dlg, msg, "Wireless Networks", MB_OK | MB_ICONEXCLAMATION);
        return;
    }

    /* A name on both bands joins the band chosen; any other joins on
       whichever channel its network is found. */
    chan = name_twice(cur) ? n->bChannel : 0;

    if (n->bSecurity == SEC_OPEN) {
        pass[0] = 0;
        save = TRUE;
    } else if (saved_pass(n->szSSID, pass, sizeof pass) && in_list(pass)
               && WlanConnectSaved(n->szSSID, chan)) {
        /* the key from the password list; asked for again below only
           when the list stayed shut */
        set_startup(n->szSSID, chan);
        refresh();
        return;
    } else if (pass[0] && !in_list(pass)) {
        save = TRUE;
    } else {
        lstrcpy(g_pw_ssid, n->szSSID);
        g_pw_pass[0] = 0;
        if (!DialogBox(g_inst, "PASSWORD", g_dlg, PasswordProc)) return;
        lstrcpy(pass, g_pw_pass);
        save = g_pw_save;
    }

    if (!WlanConnectOn(n->szSSID, pass, chan)) {
        wsprintf(msg, "Wireless Networks could not connect to \"%s\".",
                 (LPSTR)n->szSSID);
        MessageBox(g_dlg, msg, "Wireless Networks", MB_OK | MB_ICONEXCLAMATION);
    } else if (save && save_network(n->szSSID, pass)) {
        set_startup(n->szSSID, chan);
    }
    _fmemset(g_pw_pass, 0, sizeof g_pw_pass);
    _fmemset(pass, 0, sizeof pass);
    refresh();
}

/* ------------------------------------------------------------------ */
/* Saved Networks                                                      */
/* ------------------------------------------------------------------ */

BOOL FAR PASCAL _export AddProc(HWND dlg, UINT msg, UINT wParam, LONG lParam)
{
    char name[40], pass[80];
    int n, p;

    switch (msg) {
    case WM_INITDIALOG:
        SendDlgItemMessage(dlg, IDC_ADNAME, EM_LIMITTEXT, 32, 0L);
        SendDlgItemMessage(dlg, IDC_ADPASS, EM_LIMITTEXT, 63, 0L);
        return TRUE;

    case WM_COMMAND:
        if (wParam == IDOK) {
            n = GetDlgItemText(dlg, IDC_ADNAME, name, sizeof name);
            p = GetDlgItemText(dlg, IDC_ADPASS, pass, sizeof pass);
            if (n < 1) {
                MessageBox(dlg, "Type the name of the network.",
                           "Add Network", MB_OK | MB_ICONEXCLAMATION);
                SetFocus(GetDlgItem(dlg, IDC_ADNAME));
                return TRUE;
            }
            if (p && (p < 8 || p > 63)) {
                MessageBox(dlg, "A password is 8 to 63 characters long.",
                           "Add Network", MB_OK | MB_ICONEXCLAMATION);
                SetFocus(GetDlgItem(dlg, IDC_ADPASS));
                return TRUE;
            }
            n = save_network(name, pass);
            _fmemset(pass, 0, sizeof pass);
            EndDialog(dlg, n);
            return TRUE;
        }
        if (wParam == IDCANCEL) {
            EndDialog(dlg, FALSE);
            return TRUE;
        }
        break;
    }
    (void)lParam;
    return FALSE;
}

static void saved_fill(HWND dlg)
{
    static char keys[1024];
    HWND list = GetDlgItem(dlg, IDC_SVLIST);
    char *k;

    SendMessage(list, LB_RESETCONTENT, 0, 0L);
    keys[0] = keys[1] = 0;
    GetPrivateProfileString(SEC_SAVED, NULL, "", keys, sizeof keys, g_ini);
    for (k = keys; *k; k += lstrlen(k) + 1)
        SendMessage(list, LB_ADDSTRING, 0, (LONG)(LPSTR)k);
    if (SendMessage(list, LB_GETCOUNT, 0, 0L) > 0)
        SendMessage(list, LB_SETCURSEL, 0, 0L);
    EnableWindow(GetDlgItem(dlg, IDC_SVDELETE),
                 SendMessage(list, LB_GETCURSEL, 0, 0L) != LB_ERR);
}

BOOL FAR PASCAL _export SavedProc(HWND dlg, UINT msg, UINT wParam,
                                  LONG lParam)
{
    char name[40], text[128];
    int cur;

    switch (msg) {
    case WM_INITDIALOG:
        saved_fill(dlg);
        return TRUE;

    case WM_COMMAND:
        switch (wParam) {
        case IDOK:
        case IDCANCEL:
            EndDialog(dlg, TRUE);
            return TRUE;
        case IDC_SVADD:
            if (DialogBox(g_inst, "ADDNET", dlg, AddProc)) saved_fill(dlg);
            return TRUE;
        case IDC_SVDELETE:
            cur = (int)SendDlgItemMessage(dlg, IDC_SVLIST, LB_GETCURSEL, 0, 0L);
            if (cur == LB_ERR) return TRUE;
            SendDlgItemMessage(dlg, IDC_SVLIST, LB_GETTEXT, cur,
                               (LONG)(LPSTR)name);
            wsprintf(text, "Forget the network \"%s\" and its password?",
                     (LPSTR)name);
            if (MessageBox(dlg, text, "Saved Networks",
                           MB_YESNO | MB_ICONQUESTION) == IDYES) {
                forget_network(name);
                saved_fill(dlg);
                /* The last one gone greys Delete, which has the focus. */
                if (!IsWindowEnabled(GetDlgItem(dlg, IDC_SVDELETE)))
                    SetFocus(GetDlgItem(dlg, IDOK));
            }
            return TRUE;
        case IDC_SVLIST:
            if (HIWORD(lParam) == LBN_SELCHANGE)
                EnableWindow(GetDlgItem(dlg, IDC_SVDELETE), TRUE);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export AboutProc(HWND dlg, UINT msg, UINT wParam,
                                  LONG lParam)
{
    (void)lParam;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_COMMAND && (wParam == IDOK || wParam == IDCANCEL)) {
        EndDialog(dlg, TRUE);
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* The window procedure and WinMain                                    */
/* ------------------------------------------------------------------ */

long FAR PASCAL _export WifiProc(HWND hwnd, UINT msg, UINT wParam,
                                 LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        g_dlg = hwnd;
        refresh();
        SetTimer(hwnd, TIMER_ID, TIMER_MS, NULL);
        SetFocus(GetDlgItem(hwnd, IDC_LIST));
        return FALSE;

    case WM_MEASUREITEM:
        ((MEASUREITEMSTRUCT FAR *)lParam)->itemHeight = ROW_H;
        return TRUE;

    case WM_DRAWITEM:
        draw_row((const DRAWITEMSTRUCT FAR *)lParam);
        return TRUE;

    case WM_TIMER:
        refresh();
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDC_LIST:
            if (HIWORD(lParam) == LBN_SELCHANGE) show_status();
            else if (HIWORD(lParam) == LBN_DBLCLK) connect();
            return 0;
        case IDC_CONNECT:
            connect();
            return 0;
        case IDC_DISCONNECT:
            WlanDisconnect();
            refresh();
            return 0;
        case IDC_REFRESH:
            refresh();
            return 0;
        case IDC_SAVED:
            DialogBox(g_inst, "SAVED", hwnd, SavedProc);
            return 0;
        case IDC_ABOUT:
            DialogBox(g_inst, "ABOUT", hwnd, AboutProc);
            return 0;
        case IDC_CLOSE:
        case IDCANCEL:
            DestroyWindow(hwnd);
            return 0;
        }
        break;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ID);
        PostQuitMessage(0);
        return 0;
    }
    return DefDlgProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    MSG msg;

    (void)cmdline;
    g_inst = inst;
    ini_path();
    adopt_startup();

    if (!prev) {
        wc.style         = 0;
        wc.lpfnWndProc   = WifiProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = DLGWINDOWEXTRA;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "WIFI_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "WifiDlgClass";
        if (!RegisterClass(&wc)) return 0;
    }

    g_dlg = CreateDialog(inst, "WIFI", NULL, NULL);
    if (!g_dlg) return 0;
    ShowWindow(g_dlg, show);
    UpdateWindow(g_dlg);

    while (GetMessage(&msg, NULL, 0, 0)) {
        if (!IsDialogMessage(g_dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    return msg.wParam;
}
