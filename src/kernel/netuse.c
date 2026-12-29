/*
 * netuse.c - connecting network drives, milestone 42.
 *
 * What a person and a program see of smbfs.c: WfW 3.11's Connect Network
 * Drive and Disconnect Network Drive dialogs, read out of WFWNET.DRV with
 * `dlgscan.py --dump` and built here at their places in dialog units; its
 * Enter Network Password box; the connections kept from one session to
 * the next; and the WNet calls a Win16 program makes, which since 16.26
 * had said this machine has no network.
 *
 * **WfW SENT THE LOGON NAME AND ASKED ONLY FOR A PASSWORD**, because its
 * network was a workgroup of machines that knew each other's users. A
 * Windows or Samba server now wants an account it knows, so the password
 * box asks for a name too: WfW's own "&Logon Name:" label, in the slot
 * the template kept beside "Resource:" for a second line of text. That is
 * the one change to a measured layout here, and it is stated in
 * CLAUDE.md's unverified list rather than hidden.
 *
 * **A SAVED PASSWORD IS ITS NT HASH**, in the password list (pwl.c), as
 * Wi-Fi keeps a network's key rather than its passphrase: NTLMv2 needs
 * nothing else, and the hash opens nothing but the accounts that share
 * the password. Which drives to connect again at startup, and the name
 * used for each share, are in NETUSE.INI in the Windows directory - not
 * WfW's CONNECT.DAT, a file this project cannot read and must not
 * overwrite.
 */

#include "netuse.h"
#include "smbfs.h"
#include "smb2.h"
#include "ntlm.h"
#include "vfs.h"
#include "user.h"
#include "window.h"
#include "control.h"
#include "dialog.h"
#include "profile.h"
#include "pwl.h"
#include "logon.h"
#include "net.h"
#include "timer.h"
#include "winhelp.h"
#include "win16seg.h"
#include "netbrowse.h"
#include "srvsvc.h"
#include "cursor.h"
#include "serial.h"
#include "smbsrv.h"
#include "win16kernel.h"

#define ID_PATH      601
#define ID_DRIVE     603
#define ID_RECONNECT 610
#define ID_HELP      80
#define ID_PW_RES    901
#define ID_PW_USER   902
#define ID_PW_PASS   900
#define ID_PW_SAVE   904
#define ID_DIS_LIST  512

#define MRU_MAX      8

void W16MessageBeep(WORD type);

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static void wipe(void *p, int n)
{
    volatile char *c = p;

    while (n--) *c++ = 0;
}

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static int same_ci(const char *a, const char *b)
{
    while (*a && *b && up(*a) == up(*b)) { a++; b++; }
    return *a == *b;
}

/* `\\SERVER\SHARE` from whatever was typed: slashes either way, leading
   backslashes or none, a trailing one; and in capitals as a key. */
static int canon(const char *in, char *out, int max, int caps)
{
    int n = 0, parts = 0, at = 1;

    while (*in == ' ') in++;
    while (*in == '\\' || *in == '/') in++;
    if (max < 8) return -1;
    out[n++] = '\\'; out[n++] = '\\';
    for (; *in && n < max - 1; in++) {
        char c = *in == '/' ? '\\' : *in;

        if (c == '\\') {
            if (at) continue;
            if (++parts > 1) break;     /* a path inside the share: no */
            at = 1;
        } else {
            at = 0;
        }
        out[n++] = caps ? up(c) : c;
    }
    while (n > 2 && out[n - 1] == '\\') n--;
    out[n] = 0;
    return parts == 1 && !at ? 0 : -1;
}

static void ini_path(char *out, int max)
{
    const char *d = vfs_system_dir();
    int n;

    scopy(out, d ? d : "C:\\MULLION", max);
    n = slen(out);
    scopy(out + n, "\\NETUSE.INI", max - n);
}

/* ---- Saved passwords ------------------------------------------------------ */

static void cred_key(const char *unc, char *key, int max)
{
    char c[96];

    scopy(key, "smb:", max);
    if (canon(unc, c, sizeof c, 1) == 0) scopy(key + 4, c, max - 4);
}

static int cred_load(const char *unc, char *user, int umax, uint8_t h[16])
{
    static const char hx[] = "0123456789abcdef";
    char key[100], v[160];
    int n, i, k;

    if (!pwl_unlocked()) return 0;
    cred_key(unc, key, sizeof key);
    if (!pwl_get(key, v, sizeof v)) return 0;
    n = slen(v);
    if (n < 34 || v[n - 33] != ':') { wipe(v, sizeof v); return 0; }
    for (i = 0; i < 32; i++) {
        int d = -1;

        for (k = 0; k < 16; k++) if (v[n - 32 + i] == hx[k]) d = k;
        if (d < 0) { wipe(v, sizeof v); return 0; }
        if (i & 1) h[i / 2] |= (uint8_t)d;
        else h[i / 2] = (uint8_t)(d << 4);
    }
    v[n - 33] = 0;
    scopy(user, v, umax);
    wipe(v, sizeof v);
    return 1;
}

static int cred_save(HWND owner, const char *unc, const char *user,
                     const char *password)
{
    static const char hx[] = "0123456789abcdef";
    char key[100], v[160];
    uint8_t h[16];
    int n, i, r;

    if (!pwl_unlocked()) {
        if (pwl_exists() ? !logon_unlock(owner)
                         : !logon_create(owner, LOGON_SAVE))
            return -1;
    }
    ntlm_hash(password, h);
    scopy(v, user, 100);
    n = slen(v);
    v[n++] = ':';
    for (i = 0; i < 16; i++) {
        v[n++] = hx[h[i] >> 4];
        v[n++] = hx[h[i] & 15];
    }
    v[n] = 0;
    cred_key(unc, key, sizeof key);
    r = pwl_set(key, v);
    wipe(v, sizeof v);
    wipe(h, sizeof h);
    return r;
}

/* ---- NETUSE.INI ----------------------------------------------------------- */

static void user_of(const char *unc, char *out, int max)
{
    char p[96], k[96];

    ini_path(p, sizeof p);
    canon(unc, k, sizeof k, 1);
    profile_get(p, "Users", k, "", out, max);
    /* none remembered for this computer: the Network applet's Default
       Logon Name, WfW's [network] UserName */
    if (!out[0]) profile_get(w16_system_ini(), "network", "UserName", "",
                             out, max);
}

static void remember(char letter, const char *unc, const char *user, int keep)
{
    char p[96], k[96], key[2] = { letter, 0 }, mru[96];
    int i, at = MRU_MAX;

    ini_path(p, sizeof p);
    canon(unc, k, sizeof k, 1);
    if (user && user[0]) profile_write(p, "Users", k, user);
    if (keep >= 0) profile_write(p, "Connections", key, keep ? unc : NULL);

    /* The Path box's list: this one first, the rest after it. */
    for (i = 0; i < MRU_MAX; i++) {
        char n[8] = "Path0";

        n[4] = (char)('1' + i);
        profile_get(p, "Paths", n, "", mru, sizeof mru);
        if (same_ci(mru, unc)) { at = i; break; }
    }
    if (at == MRU_MAX) at = MRU_MAX - 1;
    for (i = at; i > 0; i--) {
        char a[8] = "Path0", b[8] = "Path0";

        a[4] = (char)('1' + i);
        b[4] = (char)('0' + i);
        profile_get(p, "Paths", b, "", mru, sizeof mru);
        profile_write(p, "Paths", a, mru[0] ? mru : NULL);
    }
    profile_write(p, "Paths", "Path1", unc);
}

/* ---- The dialogs ---------------------------------------------------------- */

struct ctl {
    const char *cls;
    DWORD       style;
    const char *text;
    int         x, y, w, h, id;
};

static int du_x(int v) { return v * (int)LOWORD(GetDialogBaseUnits()) / 4; }
static int du_y(int v) { return v * (int)HIWORD(GetDialogBaseUnits()) / 8; }

static HWND build(const char *cap, int cw, int ch, HWND owner, DLGPROC proc,
                  const struct ctl *c, int n)
{
    HWND dlg = dlg_open(cap, du_x(cw), du_y(ch), owner, proc);
    int i;

    if (!dlg) return 0;
    for (i = 0; i < n; i++)
        CreateWindow(c[i].cls, c[i].text, c[i].style | WS_CHILD | WS_VISIBLE,
                     du_x(c[i].x), du_y(c[i].y), du_x(c[i].w), du_y(c[i].h),
                     dlg, (HMENU)(UINT)c[i].id, 0, NULL);
    return dlg;
}

#define LBL  "STATIC", SS_LEFT
#define BTN  "BUTTON", BS_PUSHBUTTON | WS_TABSTOP
#define DEF  "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP

/* -- Enter Network Password -- */

static struct {
    char unc[96];
    char user[64];
    char pass[128];
    int  save;
} g_pw;

static BOOL pw_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, ID_PW_RES, g_pw.unc);
        SetDlgItemText(dlg, ID_PW_USER, g_pw.user);
        SendDlgItemMessage(dlg, ID_PW_SAVE, BM_SETCHECK, 1, 0);
        SetFocus(GetDlgItem(dlg, g_pw.user[0] ? ID_PW_PASS : ID_PW_USER));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, ID_PW_USER, g_pw.user, sizeof g_pw.user);
            GetDlgItemText(dlg, ID_PW_PASS, g_pw.pass, sizeof g_pw.pass);
            g_pw.save = (int)SendDlgItemMessage(dlg, ID_PW_SAVE, BM_GETCHECK,
                                                0, 0);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == ID_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "network drives");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/* WFWNET.DRV's "Enter Network Password", 246 by 94, with the second
   line beside "Resource:" made the logon name. */
static int ask_password(HWND owner)
{
    static const struct ctl c[] = {
        { LBL, "This share wants the name and password of an account on "
               "the server:", 5, 4, 193, 26, 905 },
        { LBL, "&Logon Name:", 5, 35, 60, 10, 903 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
          66, 33, 127, 13, ID_PW_USER },
        { LBL, "Resource:", 5, 50, 56, 10, 906 },
        { "STATIC", SS_LEFT | SS_NOPREFIX, "", 66, 50, 118, 10, ID_PW_RES },
        { LBL, "&Password:", 5, 65, 56, 10, 104 },
        { "EDIT", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, "",
          66, 63, 127, 13, ID_PW_PASS },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP,
          "&Save this Password in Your Password List",
          5, 80, 178, 10, ID_PW_SAVE },
        { DEF, "OK",     200,  6, 40, 14, IDOK },
        { BTN, "Cancel", 200, 23, 40, 14, IDCANCEL },
        { BTN, "&Help",  200, 40, 40, 14, ID_HELP },
    };
    HWND dlg = build("Enter Network Password", 246, 94, owner, pw_proc, c,
                     (int)(sizeof c / sizeof c[0]));

    return dlg && dlg_run(dlg, 0) == IDOK;
}

/* -- Connect Network Drive -- */

#define ID_COMPLBL   605
#define ID_COMPS     606
#define ID_SHARELBL  607
#define ID_SHARES    608
#define ID_MSG       609
#define ID_BROWSE    623
#define ID_ALWAYS    624

#define CON_FULL     239            /* the template's height */
#define CON_SHORT    94             /* to under Browse >> */
#define COMPS_MAX    16
#define SHARES_MAX   32

static char g_con_letter, g_con_path[96];
static int  g_con_keep, g_con_open;
static struct net_computer g_comps[COMPS_MAX];
static int g_ncomps, g_comp_sel = -1;
static struct srvsvc_share g_shares[SHARES_MAX];
static int g_nshares;

/* An account a share listing logged on with, offered first when that
   server is connected to - so the box is not asked twice. */
static struct {
    char    server[64];
    char    user[64];
    uint8_t hash[16];
    int     have;
} g_hint;

static void show_browse(HWND dlg, int open)
{
    static const int ids[] = { ID_COMPLBL, ID_COMPS, ID_SHARELBL, ID_SHARES };
    RECT r;
    int i, grow = du_y(CON_FULL) - du_y(CON_SHORT);

    if (open == g_con_open) return;
    for (i = 0; i < 4; i++) ShowWindow(GetDlgItem(dlg, ids[i]),
                                       open ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(dlg, ID_MSG), SW_HIDE);
    ShowWindow(GetDlgItem(dlg, ID_BROWSE), open ? SW_HIDE : SW_SHOWNA);
    GetWindowRect(dlg, &r);
    MoveWindow(dlg, r.left, r.top, r.right - r.left,
               r.bottom - r.top + (open ? grow : -grow), TRUE);
    g_con_open = open;
}

/* A sentence where the share list is, which is what the template's 609
   is for, or the list back again. */
static void say(HWND dlg, const char *what)
{
    SetDlgItemText(dlg, ID_MSG, what ? what : "");
    ShowWindow(GetDlgItem(dlg, ID_SHARES), what ? SW_HIDE : SW_SHOWNA);
    ShowWindow(GetDlgItem(dlg, ID_MSG), what ? SW_SHOWNA : SW_HIDE);
}

static void browse(HWND dlg)
{
    HWND lb = GetDlgItem(dlg, ID_COMPS);
    HCURSOR old = cursor_set(cursor_predefined(IDC_WAIT));
    int i;

    g_ncomps = netbrowse(g_comps, COMPS_MAX, 2500);
    cursor_set(old);
    listbox_reset(lb);
    listbox_reset(GetDlgItem(dlg, ID_SHARES));
    g_comp_sel = -1;
    for (i = 0; i < g_ncomps; i++) listbox_add(lb, g_comps[i].name);
    SetDlgItemText(dlg, ID_SHARELBL, "Sha&red Directories:");
    say(dlg, g_ncomps ? NULL : "No computer on the network answered. Type "
                               "its name in the Path box instead.");
    /* Browse >> has just hidden itself, and the focus must not stay on a
       window nobody can see. */
    SetFocus(g_ncomps ? lb : GetDlgItem(dlg, ID_PATH));
}

/* The shares of the computer chosen, asking who to log on as unless a
   saved password for one of its shares, or the last account used for it
   in this dialog, will do. */
int netuse_list_shares(HWND owner, const char *name, uint32_t ip,
                       struct srvsvc_share *out, int max, uint32_t *status)
{
    struct ntlm a;
    int i, r;
    HCURSOR old;

    *status = 0;
    for (i = 0; i < (int)sizeof a; i++) ((uint8_t *)&a)[i] = 0;
    if (g_hint.have && same_ci(g_hint.server, name)) {
        scopy(a.user, g_hint.user, sizeof a.user);
        for (i = 0; i < 16; i++) a.nt_hash[i] = g_hint.hash[i];
    } else {
        wipe(&g_pw, sizeof g_pw);
        g_pw.unc[0] = '\\'; g_pw.unc[1] = '\\';
        scopy(g_pw.unc + 2, name, sizeof g_pw.unc - 2);
        user_of(g_pw.unc, g_pw.user, sizeof g_pw.user);
        if (!ask_password(owner)) return -2;
        scopy(a.user, g_pw.user, sizeof a.user);
        ntlm_hash(g_pw.pass, a.nt_hash);
        wipe(g_pw.pass, sizeof g_pw.pass);
    }
    a.have_hash = 1;
    {
        /* DOMAIN\user, as smbfs splits it */
        char *bs = NULL;

        for (i = 0; a.user[i]; i++) if (a.user[i] == '\\') bs = a.user + i;
        if (bs) {
            int k = (int)(bs - a.user);

            for (i = 0; i < k && i < 63; i++) a.domain[i] = a.user[i];
            a.domain[i] = 0;
            scopy(a.user, bs + 1, sizeof a.user);
        }
    }
    scopy(g_hint.server, name, sizeof g_hint.server);
    scopy(g_hint.user, g_pw.user[0] ? g_pw.user : a.user,
          sizeof g_hint.user);
    for (i = 0; i < 16; i++) g_hint.hash[i] = a.nt_hash[i];
    g_hint.have = 1;

    old = cursor_set(cursor_predefined(IDC_WAIT));
    r = srvsvc_shares(ip, 445, name, &a, out, max, status);
    cursor_set(old);
    wipe(&a, sizeof a);
    if (r < 0 && *status == NT_LOGON_FAILURE) g_hint.have = 0;
    return r;
}

/* The shares of the computer chosen, asking who to log on as unless a
   saved password for one of its shares, or the last account used for it
   in this dialog, will do. */
static void list_shares(HWND dlg, int idx)
{
    struct net_computer *pc = &g_comps[idx];
    HWND lb = GetDlgItem(dlg, ID_SHARES);
    char lbl[96], line[140], unc[96];
    uint32_t st;
    int i, n = slen(pc->name);

    g_nshares = netuse_list_shares(dlg, pc->name, pc->ip, g_shares,
                                   SHARES_MAX, &st);
    if (g_nshares == -2) return;

    scopy(lbl, "Sha&red Directories on \\\\", sizeof lbl);
    scopy(lbl + 25, pc->name, sizeof lbl - 25);
    scopy(lbl + 25 + n, ":", sizeof lbl - 25 - n);
    SetDlgItemText(dlg, ID_SHARELBL, lbl);
    listbox_reset(lb);
    if (g_nshares < 0) {
        say(dlg, smb_status_text(st));
        return;
    }
    for (i = 0; i < g_nshares; i++) {
        int k;

        scopy(line, g_shares[i].name, 24);
        for (k = slen(line); k < 24; k++) line[k] = ' ';
        scopy(line + 24, g_shares[i].remark, sizeof line - 24);
        listbox_add(lb, line);
    }
    say(dlg, g_nshares ? NULL : "That computer shares no directories.");
    unc[0] = '\\'; unc[1] = '\\';
    scopy(unc + 2, pc->name, sizeof unc - 2);
    combo_set_text(GetDlgItem(dlg, ID_PATH), unc);
}

static BOOL con_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND drv = GetDlgItem(dlg, ID_DRIVE), path = GetDlgItem(dlg, ID_PATH);
    char p[96], mru[96], t[4];
    int i, always;
    char l;

    switch (msg) {
    case WM_INITDIALOG:
        for (l = 'D'; l <= 'Z'; l++) {
            if (vfs_by_letter(l)) continue;
            t[0] = l; t[1] = ':'; t[2] = 0;
            combo_add(drv, t);
        }
        combo_select(drv, 0);
        ini_path(p, sizeof p);
        for (i = 0; i < MRU_MAX; i++) {
            char n[8] = "Path0";

            n[4] = (char)('1' + i);
            profile_get(p, "Paths", n, "", mru, sizeof mru);
            if (mru[0]) combo_add(path, mru);
        }
        SendDlgItemMessage(dlg, ID_RECONNECT, BM_SETCHECK, 1, 0);
        always = profile_get_int(p, "Options", "AlwaysBrowse", 0);
        SendDlgItemMessage(dlg, ID_ALWAYS, BM_SETCHECK, always, 0);
        g_con_open = 1;                 /* built at its full height */
        if (!always) show_browse(dlg, 0);
        SetFocus(path);
        if (always) browse(dlg);
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            char tx[4];

            tx[0] = 0;
            combo_text(drv, tx, sizeof tx);
            g_con_letter = up(tx[0]);
            GetDlgItemText(dlg, ID_PATH, g_con_path, sizeof g_con_path);
            g_con_keep = (int)SendDlgItemMessage(dlg, ID_RECONNECT,
                                                 BM_GETCHECK, 0, 0);
            if (!g_con_path[0]) { W16MessageBeep(0); return TRUE; }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == ID_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "network drives");
            return TRUE;
        }
        if ((int)wp == ID_BROWSE) {
            show_browse(dlg, 1);
            browse(dlg);
            return TRUE;
        }
        if ((int)wp == ID_ALWAYS) {
            ini_path(p, sizeof p);
            profile_write(p, "Options", "AlwaysBrowse",
                          SendDlgItemMessage(dlg, ID_ALWAYS, BM_GETCHECK,
                                             0, 0) ? "1" : "0");
            return TRUE;
        }
        if (LOWORD(wp) == ID_COMPS && (HIWORD(lp) == LBN_SELCHANGE
                                       || HIWORD(lp) == LBN_DBLCLK)) {
            int sel = listbox_cursel(GetDlgItem(dlg, ID_COMPS));

            if (sel >= 0 && sel < g_ncomps && sel != g_comp_sel) {
                g_comp_sel = sel;
                list_shares(dlg, sel);
            }
            return TRUE;
        }
        if (LOWORD(wp) == ID_SHARES && (HIWORD(lp) == LBN_SELCHANGE
                                        || HIWORD(lp) == LBN_DBLCLK)) {
            int sel = listbox_cursel(GetDlgItem(dlg, ID_SHARES));
            char unc[140];

            if (sel >= 0 && sel < g_nshares && g_comp_sel >= 0) {
                unc[0] = '\\'; unc[1] = '\\';
                scopy(unc + 2, g_comps[g_comp_sel].name, 64);
                i = slen(unc);
                unc[i++] = '\\';
                scopy(unc + i, g_shares[sel].name, sizeof unc - i);
                combo_set_text(GetDlgItem(dlg, ID_PATH), unc);
                if (HIWORD(lp) == LBN_DBLCLK)
                    SendMessage(dlg, WM_COMMAND, IDOK, 0);
            }
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/*
 * WFWNET.DRV's Connect Network Drive, 263 by 239, every control at its
 * place: closed to under Browse >> until it is pressed or Always Browse
 * is checked, which is how WfW kept it. The lists are plain where WfW's
 * were owner-drawn with a picture beside each computer and share - the
 * pictures being artwork nobody has drawn - and the button the template
 * keeps at 622, whose label the driver set at run time, is left out.
 */
char netuse_connect_dialog(HWND owner)
{
    static const struct ctl c[] = {
        { LBL, "&Drive:", 7, 8, 54, 9, 602 },
        { "COMBOBOX", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP,
          "", 63, 7, 140, 74, ID_DRIVE },
        { LBL, "&Path:", 7, 30, 52, 9, 600 },
        { "COMBOBOX", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL
          | WS_TABSTOP | WS_GROUP, "", 63, 29, 140, 112, ID_PATH },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP,
          "Reconnec&t at Startup", 63, 48, 109, 10, ID_RECONNECT },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP,
          "&Always Browse", 63, 61, 83, 10, ID_ALWAYS },
        { LBL, "&Show Shared Directories on:", 7, 77, 171, 9, ID_COMPLBL },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          7, 87, 250, 75, ID_COMPS },
        { LBL, "Sha&red Directories:", 7, 165, 171, 9, ID_SHARELBL },
        { "STATIC", SS_LEFT | SS_NOPREFIX | WS_BORDER, "",
          7, 175, 250, 57, ID_MSG },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          7, 175, 250, 61, ID_SHARES },
        { DEF, "OK",        210,  4, 47, 14, IDOK },
        { BTN, "Cancel",    210, 22, 47, 14, IDCANCEL },
        { BTN, "&Help",     210, 58, 47, 14, ID_HELP },
        { BTN, "Browse >>", 210, 76, 47, 14, ID_BROWSE },
    };
    HWND dlg;
    char unc[96], l;

    if (!vfs_free_letter()) {
        MessageBox(owner, "Every drive letter is in use. Disconnect a drive "
                   "you do not need, and try again.", "Connect Network Drive",
                   MB_OK);
        return 0;
    }
    g_ncomps = g_nshares = 0;
    g_comp_sel = -1;
    dlg = build("Connect Network Drive", 263, CON_FULL, owner, con_proc, c,
                (int)(sizeof c / sizeof c[0]));
    if (!dlg || dlg_run(dlg, 0) != IDOK) { wipe(&g_hint, sizeof g_hint); return 0; }
    if (canon(g_con_path, unc, sizeof unc, 0) != 0) {
        wipe(&g_hint, sizeof g_hint);
        MessageBox(owner, "A network path is written \\\\computer\\share.",
                   "Connect Network Drive", MB_OK);
        return 0;
    }
    l = netuse_connect(g_con_letter, unc, owner, g_con_keep) == 0
        ? g_con_letter : 0;
    wipe(&g_hint, sizeof g_hint);
    return l;
}

/* -- Disconnect Network Drive -- */

static char g_dis_letter;

static BOOL dis_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND lb = GetDlgItem(dlg, ID_DIS_LIST);
    char line[120], unc[96];
    char l;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        for (l = 'D'; l <= 'Z'; l++) {
            if (!smb_connection(l, unc, sizeof unc)) continue;
            line[0] = l; line[1] = ':'; line[2] = ' '; line[3] = ' ';
            scopy(line + 4, unc, sizeof line - 4);
            listbox_add(lb, line);
        }
        listbox_select(lb, 0);
        SetFocus(lb);
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK
            || (LOWORD(wp) == ID_DIS_LIST && HIWORD(lp) == LBN_DBLCLK)) {
            int sel = listbox_cursel(lb);

            g_dis_letter = 0;
            if (sel >= 0 && listbox_text(lb, sel, line, sizeof line) > 0)
                g_dis_letter = line[0];
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == 514) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "network drives");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

char netuse_disconnect_dialog(HWND owner)
{
    static const struct ctl c[] = {
        { LBL, "&Drive:", 11, 5, 33, 9, 513 },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          10, 18, 161, 63, ID_DIS_LIST },
        { DEF, "OK",     184,  8, 47, 14, IDOK },
        { BTN, "Cancel", 184, 30, 47, 14, IDCANCEL },
        { BTN, "&Help",  184, 52, 47, 14, 514 },
    };
    HWND dlg;
    char l, unc[8];
    int any = 0, r;

    for (l = 'D'; l <= 'Z'; l++) if (smb_connection(l, unc, sizeof unc)) any = 1;
    if (!any) {
        MessageBox(owner, "No network drive is connected.",
                   "Disconnect Network Drive", MB_OK);
        return 0;
    }
    dlg = build("Disconnect Network Drive", 243, 91, owner, dis_proc, c,
                (int)(sizeof c / sizeof c[0]));
    if (!dlg || dlg_run(dlg, 0) != IDOK || !g_dis_letter) return 0;
    r = netuse_disconnect(g_dis_letter);
    if (r == -2) {
        MessageBox(owner, "A file on that drive is open. Close it and try "
                   "again.", "Disconnect Network Drive", MB_OK);
        return 0;
    }
    return r == 0 ? g_dis_letter : 0;
}

/* ---- Connecting ------------------------------------------------------------ */

int netuse_connect(char letter, const char *unc_in, HWND owner, int keep)
{
    char unc[96], user[64];
    uint8_t h[16];
    uint32_t st = NT_MULLION_NO_SERVER;
    int tries;

    letter = up(letter);
    if (canon(unc_in, unc, sizeof unc, 0) != 0) return -1;

    /* A saved password first, which is the whole of it at startup. */
    if (cred_load(unc, user, sizeof user, h)) {
        int r = smb_use_hash(letter, unc, user, h, &st);

        wipe(h, sizeof h);
        if (r == 0) {
            remember(letter, unc, user, keep ? 1 : -1);
            return 0;
        }
        if (st != NT_LOGON_FAILURE && st != NT_ACCOUNT_RESTRICTION) {
            if (owner) MessageBox(owner, smb_status_text(st),
                                  "Connect Network Drive", MB_OK);
            return -1;
        }
    }
    /* The account a share listing in the dialog just logged on with. */
    if (g_hint.have) {
        char srv[64];
        int k;

        for (k = 0; unc[2 + k] && unc[2 + k] != '\\' && k < 63; k++)
            srv[k] = unc[2 + k];
        srv[k] = 0;
        if (same_ci(srv, g_hint.server)
            && smb_use_hash(letter, unc, g_hint.user, g_hint.hash, &st) == 0) {
            remember(letter, unc, g_hint.user, keep ? 1 : -1);
            return 0;
        }
    }
    if (!owner) return -1;

    wipe(&g_pw, sizeof g_pw);
    scopy(g_pw.unc, unc, sizeof g_pw.unc);
    user_of(unc, g_pw.user, sizeof g_pw.user);
    for (tries = 0; tries < 5; tries++) {
        int r;

        if (!ask_password(owner)) break;
        r = smb_use(letter, unc, g_pw.user, g_pw.pass, &st);
        if (r == 0) {
            if (g_pw.save) cred_save(owner, unc, g_pw.user, g_pw.pass);
            remember(letter, unc, g_pw.user, keep ? 1 : -1);
            wipe(&g_pw, sizeof g_pw);
            return 0;
        }
        MessageBox(owner, smb_status_text(st), "Connect Network Drive",
                   MB_OK);
        if (st != NT_LOGON_FAILURE && st != NT_ACCOUNT_RESTRICTION
            && st != NT_ACCESS_DENIED)
            break;
        wipe(g_pw.pass, sizeof g_pw.pass);
    }
    wipe(&g_pw, sizeof g_pw);
    return -1;
}

int netuse_disconnect(char letter)
{
    char unc[96], p[96], key[2] = { up(letter), 0 };
    int r;

    if (!smb_connection(letter, unc, sizeof unc)) return -1;
    r = smb_unuse(letter);
    if (r == 0) {
        ini_path(p, sizeof p);
        profile_write(p, "Connections", key, NULL);
    }
    return r;
}

/* ---- Sharing a directory, milestone 45 ------------------------------------ */

/*
 * **WfW's SHARE DIRECTORY AND STOP SHARING DIRECTORY**, WFWNET.DRV's
 * own templates at their places: a share name, a path, a comment,
 * Re-share at Startup, and an access type - read-only, full, or which
 * of two passwords was given. The server is smbsrv.c.
 *
 * **ONE DEVIATION, FORCED BY THE CLIENTS OF THIS DECADE**: WfW let a
 * share go without a password. Here every share needs one, because the
 * server requires signing and a logon with no password has no key to
 * sign with - and Windows 10 and 11 refuse such a guest logon anyway.
 * And the two password fields stand eleven dialog units further right
 * than WfW's, because our font is narrower than 3.1's system font and
 * its labels at their measured widths were cut off.
 *
 * What is kept for startup is SHARES.INI in the Windows directory - the
 * name, the access and the path, and the comment - and each password in
 * the password list as its NT hash, never in the file.
 */
#define SH_NAME     207
#define SH_PATH     209
#define SH_COMMENT  208
#define SH_KEEP     201
#define SH_RO       202
#define SH_FULL     203
#define SH_DEPENDS  204
#define SH_ROPW     205
#define SH_FULLPW   206
#define SH_STOPLBL  617
#define SH_STOPLIST 618

static int same_str(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static char g_sh_name[16], g_sh_path[VFS_MAX_PATH], g_sh_comment[48];
static char g_sh_ropw[64], g_sh_fullpw[64];
static int  g_sh_access, g_sh_keep;          /* 'R', 'F' or 'D' */

static void shares_path(char *out, int max)
{
    const char *d = vfs_system_dir();
    int n;

    scopy(out, d ? d : "C:\\MULLION", max);
    n = slen(out);
    scopy(out + n, "\\SHARES.INI", max - n);
}

static void hexhash(const char *pw, char *out)
{
    static const char hx[] = "0123456789abcdef";
    uint8_t h[16];
    int i;

    ntlm_hash(pw, h);
    for (i = 0; i < 16; i++) { out[2 * i] = hx[h[i] >> 4]; out[2 * i + 1] = hx[h[i] & 15]; }
    out[32] = 0;
    wipe(h, sizeof h);
}

static int unhex(const char *v, uint8_t h[16])
{
    static const char hx[] = "0123456789abcdef";
    int i, k;

    for (i = 0; i < 32; i++) {
        int d = -1;

        for (k = 0; k < 16; k++) if (v[i] == hx[k]) d = k;
        if (d < 0) return -1;
        if (i & 1) h[i / 2] |= (uint8_t)d; else h[i / 2] = (uint8_t)(d << 4);
    }
    return v[32] ? -1 : 0;
}

static void sh_key(const char *name, const char *kind, char *out, int max)
{
    int n;

    scopy(out, "share:", max);
    n = slen(out);
    scopy(out + n, name, max - n);
    n = slen(out);
    scopy(out + n, kind, max - n);
}

static void sh_enable(HWND dlg)
{
    int a = IsDlgButtonChecked(dlg, SH_FULL) ? 'F'
          : IsDlgButtonChecked(dlg, SH_DEPENDS) ? 'D' : 'R';

    EnableWindow(GetDlgItem(dlg, SH_ROPW), a != 'F');
    EnableWindow(GetDlgItem(dlg, 210), a != 'F');
    EnableWindow(GetDlgItem(dlg, SH_FULLPW), a != 'R');
    EnableWindow(GetDlgItem(dlg, 211), a != 'R');
}

static int valid_share_name(const char *s)
{
    int n = 0;

    for (; *s; s++, n++) {
        char c = *s;

        if (c <= ' ' || c == '\\' || c == '/' || c == ':' || c == '*'
            || c == '?' || c == '"' || c == '<' || c == '>' || c == '|'
            || c == '[' || c == ']' || c == ';' || c == ',' || c == '='
            || c == '+')
            return 0;
    }
    return n > 0 && n <= 12;
}

static BOOL share_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SendMessage(GetDlgItem(dlg, SH_NAME), EM_LIMITTEXT, 12, 0);
        SetDlgItemText(dlg, SH_NAME, g_sh_name);
        SetDlgItemText(dlg, SH_PATH, g_sh_path);
        SetDlgItemText(dlg, SH_COMMENT, "");
        CheckDlgButton(dlg, SH_KEEP, 1);
        CheckRadioButton(dlg, SH_RO, SH_DEPENDS, SH_RO);
        sh_enable(dlg);
        SetFocus(GetDlgItem(dlg, SH_NAME));
        return FALSE;
    case WM_COMMAND:
        switch (wp) {
        case SH_RO: case SH_FULL: case SH_DEPENDS:
            CheckRadioButton(dlg, SH_RO, SH_DEPENDS, (int)wp);
            sh_enable(dlg);
            return TRUE;
        case IDOK: {
            struct vfs_dirent de;
            const char *why = 0;
            char line[96];
            int i;

            GetDlgItemText(dlg, SH_NAME, g_sh_name, sizeof g_sh_name);
            GetDlgItemText(dlg, SH_PATH, g_sh_path, sizeof g_sh_path);
            GetDlgItemText(dlg, SH_COMMENT, g_sh_comment, sizeof g_sh_comment);
            GetDlgItemText(dlg, SH_ROPW, g_sh_ropw, sizeof g_sh_ropw);
            GetDlgItemText(dlg, SH_FULLPW, g_sh_fullpw, sizeof g_sh_fullpw);
            for (i = 0; g_sh_name[i]; i++) g_sh_name[i] = up(g_sh_name[i]);
            for (i = 0; g_sh_path[i]; i++) g_sh_path[i] = up(g_sh_path[i]);
            g_sh_access = IsDlgButtonChecked(dlg, SH_FULL) ? 'F'
                        : IsDlgButtonChecked(dlg, SH_DEPENDS) ? 'D' : 'R';
            g_sh_keep = IsDlgButtonChecked(dlg, SH_KEEP) != 0;
            if (!valid_share_name(g_sh_name))
                why = "A share name is one to twelve letters, digits or "
                      "marks other than spaces and \\ / : * ? \" < > | [ ] ; , = +.";
            else if (g_sh_path[0] < 'A' || g_sh_path[1] != ':'
                     || (slen(g_sh_path) > 3
                         && (vfs_stat(g_sh_path, &de) != 0
                             || !(de.attr & VFS_ATTR_DIRECTORY))))
                why = "That path is not a directory on this computer.";
            else if (smb_connection(g_sh_path[0], line, sizeof line))
                why = "A network drive cannot be shared from here.";
            else if ((g_sh_access != 'F' && !g_sh_ropw[0])
                     || (g_sh_access != 'R' && !g_sh_fullpw[0]))
                why = "Type a password. Mullion shares a directory only "
                      "with one, because the computers that connect to it "
                      "must sign what they send.";
            else if (g_sh_access == 'D' && same_str(g_sh_ropw, g_sh_fullpw))
                why = "The two passwords must differ, or the read-only one "
                      "would give full access.";
            if (why) {
                MessageBox(dlg, why, "Share Directory", MB_OK);
                return TRUE;
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        case 80:
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "sharing directories");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/* Share NAME of PATH with the hashes given, keeping it for startup when
   KEEP: 0, or -1 with the reason said over OWNER. */
static int share_now(HWND owner, const char *name, const char *path,
                     const char *comment, int access, const char *rohex,
                     const char *fullhex, int keep)
{
    uint8_t ro[16], full[16];
    int has_ro = rohex && unhex(rohex, ro) == 0;
    int has_full = fullhex && unhex(fullhex, full) == 0;
    char p[96], v[VFS_MAX_PATH + 4], key[40];

    if (smbsrv_share_add(name, path, comment, has_ro ? ro : 0,
                         has_full ? full : 0) != 0) {
        if (owner) MessageBox(owner, "That share name is already in use, "
                              "or no more directories can be shared.",
                              "Share Directory", MB_OK);
        wipe(ro, 16); wipe(full, 16);
        return -1;
    }
    wipe(ro, 16); wipe(full, 16);
    if (!keep) return 0;
    if (!pwl_unlocked()
        && (pwl_exists() ? !logon_unlock(owner) : !logon_create(owner, LOGON_SAVE))) {
        if (owner) MessageBox(owner, "The directory is shared until Mullion "
                              "is shut down. Its passwords can be kept only "
                              "in the password list, which is not open, so "
                              "it will not be shared again at startup.",
                              "Share Directory", MB_OK);
        return 0;
    }
    sh_key(name, ":ro", key, sizeof key);
    pwl_set(key, has_ro ? rohex : NULL);
    sh_key(name, ":full", key, sizeof key);
    pwl_set(key, has_full ? fullhex : NULL);
    shares_path(p, sizeof p);
    v[0] = (char)access; v[1] = ',';
    scopy(v + 2, path, sizeof v - 2);
    profile_write(p, "Shares", name, v);
    profile_write(p, "Comments", name, comment[0] ? comment : NULL);
    return 0;
}

int netuse_share_dialog(HWND owner, const char *path)
{
    static const struct ctl c[] = {
        { LBL, "&Share Name:", 6, 6, 45, 10, 101 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "", 54, 5, 87, 12, SH_NAME },
        { LBL, "&Path:", 7, 22, 20, 10, 103 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "", 54, 21, 127, 12, SH_PATH },
        { LBL, "&Comment:", 6, 38, 38, 10, 105 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "", 54, 37, 127, 12, SH_COMMENT },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP, "Re-share at Start&up", 54, 53, 115, 10, SH_KEEP },
        { "BUTTON", BS_GROUPBOX, "Access Type:", 3, 64, 178, 48, 1022 },
        { "BUTTON", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, "&Read-Only", 9, 76, 158, 10, SH_RO },
        { "BUTTON", BS_AUTORADIOBUTTON, "&Full", 9, 87, 159, 10, SH_FULL },
        { "BUTTON", BS_AUTORADIOBUTTON, "&Depends on Password", 9, 98, 163, 10, SH_DEPENDS },
        { "BUTTON", BS_GROUPBOX | WS_GROUP, "Passwords:", 3, 113, 178, 44, 3000 },
        { LBL, "R&ead-Only Password:", 8, 126, 86, 10, 210 },
        { "EDIT", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, "", 96, 124, 64, 12, SH_ROPW },
        { LBL, "Fu&ll Access Password:", 8, 141, 87, 10, 211 },
        { "EDIT", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, "", 96, 139, 64, 12, SH_FULLPW },
        { DEF, "OK",     186,  4, 40, 14, IDOK },
        { BTN, "Cancel", 186, 23, 40, 14, IDCANCEL },
        { BTN, "&Help",  186, 42, 40, 14, 80 },
    };
    HWND dlg;
    char ro[33], full[33];
    const char *b;
    int i, r;

    /* the folder's own name, the way WfW proposed one */
    b = path + slen(path);
    while (b > path && b[-1] != '\\') b--;
    if (!*b) b = path;
    for (i = 0; b[i] && b[i] != ':' && b[i] != '.' && i < 12; i++) g_sh_name[i] = up(b[i]);
    g_sh_name[i] = 0;
    scopy(g_sh_path, path, sizeof g_sh_path);
    dlg = build("Share Directory", 231, 162, owner, share_proc, c,
                (int)(sizeof c / sizeof c[0]));
    if (!dlg) return -1;
    r = dlg_run(dlg, 0);
    if (r != IDOK) { wipe(g_sh_ropw, 64); wipe(g_sh_fullpw, 64); return -1; }
    if (g_sh_access != 'F') hexhash(g_sh_ropw, ro);
    if (g_sh_access != 'R') hexhash(g_sh_fullpw, full);
    wipe(g_sh_ropw, 64);
    wipe(g_sh_fullpw, 64);
    r = share_now(owner, g_sh_name, g_sh_path, g_sh_comment, g_sh_access,
                  g_sh_access != 'F' ? ro : 0, g_sh_access != 'R' ? full : 0, g_sh_keep);
    wipe(ro, sizeof ro);
    wipe(full, sizeof full);
    return r;
}

static char g_stop_name[16];

static BOOL stop_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND list = GetDlgItem(dlg, SH_STOPLIST);
    char name[16], path[VFS_MAX_PATH], line[VFS_MAX_PATH + 24];
    int i, k;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG: {
        char lbl[48];

        scopy(lbl, "Shared &Directories on \\\\", sizeof lbl);
        k = slen(lbl);
        scopy(lbl + k, smbsrv_computer_name(), sizeof lbl - k);
        k = slen(lbl);
        scopy(lbl + k, ":", sizeof lbl - k);
        SetDlgItemText(dlg, SH_STOPLBL, lbl);
        for (i = 0; smbsrv_share_get(i, name, sizeof name, path, sizeof path) == 0; i++) {
            scopy(line, name, sizeof line);
            k = slen(line);
            while (k < 14) line[k++] = ' ';
            line[k] = 0;
            scopy(line + k, path, sizeof line - k);
            listbox_add(list, line);
        }
        listbox_select(list, 0);
        return TRUE;
    }
    case WM_COMMAND:
        if (wp == IDOK || (wp == SH_STOPLIST && HIWORD(lp) == LBN_DBLCLK)) {
            int sel = listbox_cursel(list);

            if (sel < 0 || smbsrv_share_get(sel, name, sizeof name, 0, 0) != 0)
                return TRUE;
            scopy(g_stop_name, name, sizeof g_stop_name);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if (wp == 80) { winhelp_request("WINFILE.HLP", HELP_KEY, 0, "sharing directories"); return TRUE; }
        return FALSE;
    }
    return FALSE;
}

int netuse_stop_share_dialog(HWND owner)
{
    static const struct ctl c[] = {
        { LBL, "", 11, 5, 161, 9, SH_STOPLBL },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          10, 18, 161, 60, SH_STOPLIST },
        { DEF, "OK",     184,  8, 40, 14, IDOK },
        { BTN, "Cancel", 184, 26, 40, 14, IDCANCEL },
        { BTN, "&Help",  184, 44, 40, 14, 80 },
    };
    HWND dlg;
    char p[96], key[40];

    if (!smbsrv_share_count()) {
        MessageBox(owner, "No directory is shared.", "Stop Sharing Directory", MB_OK);
        return -1;
    }
    dlg = build("Stop Sharing Directory", 232, 87, owner, stop_proc, c,
                (int)(sizeof c / sizeof c[0]));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return -1;
    smbsrv_share_remove(g_stop_name);
    shares_path(p, sizeof p);
    profile_write(p, "Shares", g_stop_name, NULL);
    profile_write(p, "Comments", g_stop_name, NULL);
    if (pwl_unlocked()) {
        sh_key(g_stop_name, ":ro", key, sizeof key);
        pwl_set(key, NULL);
        sh_key(g_stop_name, ":full", key, sizeof key);
        pwl_set(key, NULL);
    }
    return 0;
}

/* The shares kept from the last session, made again - once, from
   Program Manager's timer, after the logon box has opened the list. */
static void reshare(void)
{
    static int done;
    char p[96], names[512], v[VFS_MAX_PATH + 4], com[48], key[40];
    char ro[48], full[48];
    const char *n;

    if (done) return;
    done = 1;
    shares_path(p, sizeof p);
    if (!profile_get(p, "Shares", NULL, "", names, sizeof names) || !names[0]) return;
    for (n = names; *n; n += slen(n) + 1) {
        int a, hr, hf;

        if (!profile_get(p, "Shares", n, "", v, sizeof v) || v[1] != ',') continue;
        a = up(v[0]);
        profile_get(p, "Comments", n, "", com, sizeof com);
        sh_key(n, ":ro", key, sizeof key);
        hr = pwl_unlocked() && pwl_get(key, ro, sizeof ro);
        sh_key(n, ":full", key, sizeof key);
        hf = pwl_unlocked() && pwl_get(key, full, sizeof full);
        if ((a != 'F' && !hr) || (a != 'R' && !hf)) {
            kprintf(pwl_unlocked() ? "netuse: %s is not shared again - its "
                    "passwords are not in the password list\n"
                    : "netuse: %s is not shared again - its passwords are in "
                    "the password list, which is not open\n", n);
            continue;
        }
        if (share_now(0, n, v + 2, com, a, a != 'F' ? ro : 0, a != 'R' ? full : 0, 0) == 0)
            kprintf("netuse: %s shared again\n", n);
        wipe(ro, sizeof ro);
        wipe(full, sizeof full);
    }
}

/* ---- At startup ------------------------------------------------------------- */

int netuse_poll(HWND owner)
{
    static int done;
    static uint32_t first;
    char p[96], unc[96], key[2] = { 0, 0 }, text[200];
    char l;

    /* a saved password needs the list, which the startup box opens */
    if (logon_pending()) return 0;
    reshare();
    if (done) return 0;
    if (!first) first = timer_ms() | 1;
    if (!net_ip()) {
        if (timer_ms() - first > 30000) {
            done = 1;
            kprintf("netuse: no network, so no drives connected again\n");
        }
        return 0;
    }
    done = 1;
    ini_path(p, sizeof p);
    for (l = 'D'; l <= 'Z'; l++) {
        key[0] = l;
        if (!profile_get(p, "Connections", key, "", unc, sizeof unc)
            || !unc[0])
            continue;
        if (vfs_by_letter(l)) {
            kprintf("netuse: %c: is taken, so %s is not connected again\n",
                    l, unc);
            continue;
        }
        if (netuse_connect(l, unc, owner, 1) == 0) {
            kprintf("netuse: %c: connected again to %s\n", l, unc);
        } else {
            int n;

            text[0] = l; text[1] = ':'; text[2] = 0;
            scopy(text + 2, " could not be connected to ", sizeof text - 2);
            n = slen(text);
            scopy(text + n, unc, sizeof text - n);
            n = slen(text);
            scopy(text + n, " again. It will be tried at the next startup.",
                  sizeof text - n);
            MessageBox(owner, text, "Network", MB_OK);
            return 1;
        }
    }
    return 0;
}

/* ---- WNet, for a Win16 program ------------------------------------------------ */

/*
 * **WHAT THIS NETWORK CAN DO, IN THE INDICES THE MEDIA'S OWN PROGRAMS
 * ASK**: read off their call sites rather than out of a header, which
 * the vendor's does not carry. Index 6 is connections - MAIN.CPL tests
 * bits 1, 2 and 4 together, add, cancel and list - and index 8 dialogs,
 * where WINFILE.EXE tests 4 for Connect and 8 for Disconnect and clears
 * 0x100 and 0x200, sharing, which this machine does not do. 0xFFFF asks
 * for the network driver's module handle, which CLIPBRD.EXE takes to
 * GetProcAddress a browse dialog out of; there is no such module, so
 * nought. The spec version is 3.10; the network type LAN Manager's,
 * which is SMB.
 */
#define WN_SUCCESS           0x0000
#define WN_NOT_SUPPORTED     0x0001
#define WN_NET_ERROR         0x0002
#define WN_MORE_DATA         0x0003
#define WN_BAD_POINTER       0x0004
#define WN_BAD_PASSWORD      0x0006
#define WN_ACCESS_DENIED     0x0007
#define WN_CANCEL            0x000C
#define WN_NOT_CONNECTED     0x0030
#define WN_OPEN_FILES        0x0031
#define WN_BAD_NETNAME       0x0032
#define WN_BAD_LOCALNAME     0x0033
#define WN_ALREADY_CONNECTED 0x0034

WORD W16WNetGetCaps(WORD index)
{
    switch (index) {
    case 1:  return 0x030A;             /* spec version 3.10 */
    case 2:  return 0x0200;             /* LAN Manager */
    case 3:  return 0x0100;             /* driver version */
    case 6:  return 0x0007;             /* add, cancel, get connection */
    case 8:  return 0x000C;             /* connect, disconnect dialogs */
    default: return 0;
    }
}

/* "N:" or "n" as a letter, or 0. */
static char local_letter(const char *s)
{
    if (!s || !s[0]) return 0;
    if (s[1] && !(s[1] == ':' && !s[2])) return 0;
    return up(s[0]) >= 'A' && up(s[0]) <= 'Z' ? up(s[0]) : 0;
}

WORD W16WNetGetConnection(DWORD local, DWORD remote, DWORD lpcb)
{
    const char *l = w16_ptr(local);
    char *r = w16_ptr(remote), unc[96];
    WORD *cb = w16_ptr(lpcb);
    char letter = local_letter(l);
    int n;

    if (!l || !cb) return WN_BAD_POINTER;
    if (!letter) return WN_BAD_LOCALNAME;
    if (!smb_connection(letter, unc, sizeof unc)) return WN_NOT_CONNECTED;
    n = slen(unc) + 1;
    if (!r || *cb < n) { *cb = (WORD)n; return WN_MORE_DATA; }
    scopy(r, unc, n);
    *cb = (WORD)n;
    return WN_SUCCESS;
}

/*
 * A program names the share and gives a password and no name, which is
 * WfW's network; the name is the one last used for that share, from
 * NETUSE.INI, and a saved password is used when the program gave none.
 */
WORD W16WNetAddConnection(DWORD net, DWORD password, DWORD local)
{
    const char *n = w16_ptr(net), *pw = w16_ptr(password), *l = w16_ptr(local);
    char letter = local_letter(l), unc[96], user[64];
    uint8_t h[16];
    uint32_t st = NT_MULLION_NO_SERVER;
    int r;

    if (!n || !l) return WN_BAD_POINTER;
    if (!letter) return WN_BAD_LOCALNAME;
    if (vfs_by_letter(letter)) return WN_ALREADY_CONNECTED;
    if (canon(n, unc, sizeof unc, 0) != 0) return WN_BAD_NETNAME;
    if ((!pw || !pw[0]) && cred_load(unc, user, sizeof user, h)) {
        r = smb_use_hash(letter, unc, user, h, &st);
        wipe(h, sizeof h);
    } else {
        user_of(unc, user, sizeof user);
        if (!user[0]) return WN_BAD_PASSWORD;
        r = smb_use(letter, unc, user, pw ? pw : "", &st);
    }
    if (r == 0) { remember(letter, unc, NULL, -1); return WN_SUCCESS; }
    switch (st) {
    case NT_LOGON_FAILURE:
    case NT_ACCOUNT_RESTRICTION: return WN_BAD_PASSWORD;
    case NT_ACCESS_DENIED:       return WN_ACCESS_DENIED;
    case NT_BAD_NETWORK_NAME:    return WN_BAD_NETNAME;
    default:                     return WN_NET_ERROR;
    }
}

WORD W16WNetCancelConnection(DWORD name, BOOL force)
{
    const char *n = w16_ptr(name);
    char letter = local_letter(n), unc[8];
    int r;

    (void)force;
    if (!n) return WN_BAD_POINTER;
    if (!letter || !smb_connection(letter, unc, sizeof unc))
        return WN_NOT_CONNECTED;
    r = smb_unuse(letter);
    return r == 0 ? WN_SUCCESS : r == -2 ? WN_OPEN_FILES : WN_NET_ERROR;
}

/* WNTYPE_DRIVE is 1; printers are WfW's own and are refused. */
WORD W16WNetConnectDialog(WORD hwnd, WORD type)
{
    if (type != 1) return WN_NOT_SUPPORTED;
    return netuse_connect_dialog((HWND)hwnd) ? WN_SUCCESS : WN_CANCEL;
}

WORD W16WNetDisconnectDialog(WORD hwnd, WORD type)
{
    if (type != 1) return WN_NOT_SUPPORTED;
    return netuse_disconnect_dialog((HWND)hwnd) ? WN_SUCCESS : WN_CANCEL;
}
