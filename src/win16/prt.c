/*
 * prt.c - printing, shared by the applications written here (19.2).
 *
 * See prt.h. The common dialog gives the DC; the rest is what a 1993
 * application wrote for itself, and wrote the same way each time: an
 * abort procedure that pumps messages so the Cancel button can be
 * pressed, a modeless box holding that button, and the document
 * between StartDoc and EndDoc.
 *
 * Chosen rather than measured, and recorded: where the header and
 * footer sit. They are centred in the top and bottom margins. The real
 * Notepad's own output puts them at positions no rule over its margins
 * reproduces, so this is the simple statement rather than a fit.
 */
#include <windows.h>
#include <commdlg.h>
#include <dos.h>
#include "prt.h"

static HANDLE g_dm, g_dn;           /* Print Setup's choice, kept */
static BOOL   g_cancel;
static HWND   g_box;

static void zero(void FAR *p, int n)
{
    char FAR *c = (char FAR *)p;

    while (n-- > 0) *c++ = 0;
}

HDC prt_dc(HWND owner, PRINTDLG FAR *pd)
{
    pd->lStructSize = sizeof(PRINTDLG);
    pd->hwndOwner = owner;
    pd->hDevMode = g_dm;
    pd->hDevNames = g_dn;
    pd->Flags |= PD_RETURNDC;
    if (!PrintDlg(pd)) return 0;
    g_dm = pd->hDevMode;
    g_dn = pd->hDevNames;
    return pd->hDC;
}

/*
 * The printer Print Setup chose, else the default one - made from the
 * DEVNAMES and DEVMODE directly, which is what Notepad does; with
 * nothing chosen yet, PD_RETURNDEFAULT asks the dialog for both.
 */
HDC prt_default_dc(HWND owner)
{
    PRINTDLG pd;
    LPSTR dn;
    void FAR *dm;
    HDC dc;

    if (g_dn) {
        dn = GlobalLock(g_dn);
        dm = g_dm ? GlobalLock(g_dm) : NULL;
        dc = CreateDC(dn + ((WORD FAR *)dn)[0], dn + ((WORD FAR *)dn)[1],
                      dn + ((WORD FAR *)dn)[2], dm);
        if (g_dm) GlobalUnlock(g_dm);
        GlobalUnlock(g_dn);
        return dc;
    }
    zero(&pd, sizeof pd);
    pd.Flags = PD_RETURNDEFAULT;
    return prt_dc(owner, &pd);
}

void prt_setup(HWND owner)
{
    PRINTDLG pd;

    zero(&pd, sizeof pd);
    pd.lStructSize = sizeof pd;
    pd.hwndOwner = owner;
    pd.hDevMode = g_dm;
    pd.hDevNames = g_dn;
    pd.Flags = PD_PRINTSETUP;
    if (PrintDlg(&pd)) {
        g_dm = pd.hDevMode;
        g_dn = pd.hDevNames;
    }
}

/* ---- the abort procedure, and the box that sets what it answers --- */

BOOL FAR PASCAL _export PrtAbortProc(HDC dc, int code)
{
    MSG m;

    (void)dc; (void)code;
    while (!g_cancel && PeekMessage(&m, 0, 0, 0, PM_REMOVE)) {
        if (!g_box || !IsDialogMessage(g_box, &m)) {
            TranslateMessage(&m);
            DispatchMessage(&m);
        }
    }
    return !g_cancel;
}

BOOL FAR PASCAL _export PrtBoxProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_COMMAND && wp == IDCANCEL) {
        g_cancel = TRUE;
        EnableWindow(GetParent(dlg), TRUE);
        DestroyWindow(dlg);
        g_box = 0;
        return TRUE;
    }
    return FALSE;
}

int prt_begin(HDC dc, HWND owner, HANDLE inst, LPCSTR dlg, int textid,
              LPCSTR docname, LPCSTR shown)
{
    DOCINFO di;

    g_cancel = FALSE;
    EnableWindow(owner, FALSE);
    g_box = CreateDialog(inst, dlg, owner,
                         (DLGPROC)MakeProcInstance((FARPROC)PrtBoxProc, inst));
    if (g_box) SetDlgItemText(g_box, textid, shown);
    SetAbortProc(dc, (ABORTPROC)MakeProcInstance((FARPROC)PrtAbortProc,
                                                 inst));
    zero(&di, sizeof di);
    di.cbSize = sizeof di;
    di.lpszDocName = docname;
    if (StartDoc(dc, &di) <= 0) {
        prt_end(dc, owner, 0);
        return 0;
    }
    return 1;
}

BOOL prt_cancelled(void)
{
    return g_cancel;
}

HWND prt_box(void)
{
    return g_box;
}

/* The printer's name and port for a progress line: "PDF Printer" and
   "FILE:", out of what Print Setup or the default chose. */
void prt_device(LPSTR dev, int dmax, LPSTR port, int pmax)
{
    LPSTR dn;

    dev[0] = port[0] = 0;
    if (!g_dn) {
        char s[96];
        int i, k = 0, f = 0;

        GetProfileString("windows", "device", "", s, sizeof s);
        for (i = 0; s[i]; i++) {
            if (s[i] == ',') { f++; k = i + 1; continue; }
            if (f == 0 && i < dmax - 1) { dev[i] = s[i]; dev[i + 1] = 0; }
            if (f == 2 && i - k < pmax - 1) { port[i - k] = s[i]; port[i - k + 1] = 0; }
        }
        return;
    }
    dn = GlobalLock(g_dn);
    lstrcpyn(dev, dn + ((WORD FAR *)dn)[1], dmax);
    lstrcpyn(port, dn + ((WORD FAR *)dn)[2], pmax);
    GlobalUnlock(g_dn);
}

int prt_end(HDC dc, HWND owner, int ok)
{
    int rc = 0;

    if (ok && !g_cancel) rc = EndDoc(dc);
    else AbortDoc(dc);
    EnableWindow(owner, TRUE);
    if (g_box) {
        DestroyWindow(g_box);
        g_box = 0;
    }
    DeleteDC(dc);
    return rc;
}

/* ---- Page Setup ---------------------------------------------------- */

/*
 * Both real string tables carry the header, the footer and then ".75"
 * twice - the left and right margins. Top and bottom are an inch and
 * are in no string.
 */
void prt_page_defaults(HANDLE inst, int first, struct prt_page *pg)
{
    if (!LoadString(inst, first, pg->head, sizeof pg->head))
        lstrcpy(pg->head, "&f");
    if (!LoadString(inst, first + 1, pg->foot, sizeof pg->foot))
        lstrcpy(pg->foot, "Page &p");
    if (!LoadString(inst, first + 2, pg->margin[0], sizeof pg->margin[0]))
        lstrcpy(pg->margin[0], ".75");
    if (!LoadString(inst, first + 3, pg->margin[1], sizeof pg->margin[1]))
        lstrcpy(pg->margin[1], ".75");
    lstrcpy(pg->margin[2], "1");
    lstrcpy(pg->margin[3], "1");
}

/* Inches as hundredths: digits, an optional point and two more. -1 if
   it is not a number. */
static int hundredths(LPCSTR s)
{
    int v = 0, frac = 0, scale = 0, any = 0;

    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); any = 1; }
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            if (scale < 2) { frac = frac * 10 + (*s - '0'); scale++; }
            s++;
            any = 1;
        }
    }
    while (*s == ' ') s++;
    if (!any || *s || v > 50) return -1;
    while (scale < 2) { frac *= 10; scale++; }
    return v * 100 + frac;
}

static int g_first, g_bad;
static struct prt_page *g_pg;
static LPCSTR g_cap;

BOOL FAR PASCAL _export PrtPageProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    int i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, g_first, g_pg->head);
        SetDlgItemText(dlg, g_first + 1, g_pg->foot);
        for (i = 0; i < 4; i++)
            SetDlgItemText(dlg, g_first + 2 + i, g_pg->margin[i]);
        return TRUE;
    case WM_COMMAND:
        if (wp == IDOK) {
            char m[4][12];

            for (i = 0; i < 4; i++) {
                GetDlgItemText(dlg, g_first + 2 + i, m[i], sizeof m[i]);
                if (hundredths(m[i]) < 0) {
                    char text[256];

                    if (!LoadString(GetWindowWord(dlg, GWW_HINSTANCE),
                                    g_bad, text, sizeof text))
                        lstrcpy(text, "The margins are not usable.");
                    MessageBox(dlg, text, g_cap, MB_OK);
                    SetFocus(GetDlgItem(dlg, g_first + 2 + i));
                    return TRUE;
                }
            }
            GetDlgItemText(dlg, g_first, g_pg->head, sizeof g_pg->head);
            GetDlgItemText(dlg, g_first + 1, g_pg->foot, sizeof g_pg->foot);
            for (i = 0; i < 4; i++) lstrcpy(g_pg->margin[i], m[i]);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

int prt_page_dialog(HWND owner, HANDLE inst, LPCSTR dlg, int firstid,
                    int bad, LPCSTR caption, struct prt_page *pg)
{
    g_first = firstid;
    g_bad = bad;
    g_pg = pg;
    g_cap = caption;
    return DialogBox(inst, dlg, owner,
                     (DLGPROC)MakeProcInstance((FARPROC)PrtPageProc, inst));
}

int prt_margin(HDC dc, const struct prt_page *pg, int which)
{
    int h = hundredths(pg->margin[which]);

    if (h < 0) h = which < 2 ? 75 : 100;
    return (int)((long)h * GetDeviceCaps(dc, which < 2 ? LOGPIXELSX
                                                       : LOGPIXELSY) / 100);
}

/* ---- the header and footer ---------------------------------------- */

static int put(char *out, int o, int max, LPCSTR s)
{
    while (*s && o < max - 1) out[o++] = *s++;
    return o;
}

static int put_num(char *out, int o, int max, int v, int width)
{
    char t[8];
    int n = 0;

    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 7);
    while (n < width && n < 7) t[n++] = '0';
    while (n && o < max - 1) out[o++] = t[--n];
    return o;
}

/* The date as [intl] sShortDate spells it: d, dd, M, MM, yy, yyyy. */
static int put_date(char *out, int o, int max)
{
    char f[16];
    struct dosdate_t d;
    int i = 0;

    _dos_getdate(&d);
    GetProfileString("intl", "sShortDate", "M/d/yy", f, sizeof f);
    while (f[i] && o < max - 1) {
        char c = f[i];
        int n = 0;

        while (f[i] == c) { i++; n++; }
        if (c == 'd') o = put_num(out, o, max, d.day, n >= 2 ? 2 : 1);
        else if (c == 'M') o = put_num(out, o, max, d.month, n >= 2 ? 2 : 1);
        else if (c == 'y') o = put_num(out, o, max,
                                       n >= 4 ? d.year : d.year % 100, 2);
        else while (n-- && o < max - 1) out[o++] = c;
    }
    return o;
}

/* The time as [intl] iTime, sTime, s1159 and s2359 spell it. */
static int put_time(char *out, int o, int max)
{
    struct dostime_t t;
    char sep[4], ampm[8];
    int h;

    _dos_gettime(&t);
    GetProfileString("intl", "sTime", ":", sep, sizeof sep);
    h = t.hour;
    if (GetProfileInt("intl", "iTime", 0)) {
        o = put_num(out, o, max, h, 2);
        o = put(out, o, max, sep);
        return put_num(out, o, max, t.minute, 2);
    }
    GetProfileString("intl", h < 12 ? "s1159" : "s2359",
                     h < 12 ? "AM" : "PM", ampm, sizeof ampm);
    h %= 12;
    if (!h) h = 12;
    o = put_num(out, o, max, h, 1);
    o = put(out, o, max, sep);
    o = put_num(out, o, max, t.minute, 2);
    if (ampm[0] && o < max - 1) out[o++] = ' ';
    return put(out, o, max, ampm);
}

void prt_line(HDC dc, LPCSTR fmt, LPCSTR file, int page,
              int left, int right, int y)
{
    char part[3][128];
    int len[3] = { 0, 0, 0 }, where = 1, k;
    LPCSTR name = file;

    for (k = 0; file[k]; k++)
        if (file[k] == '\\' || file[k] == ':') name = file + k + 1;

    while (*fmt) {
        char *out = part[where];
        int max = sizeof part[0];

        if (*fmt == '&' && fmt[1]) {
            char c = fmt[1];

            fmt += 2;
            switch (c) {
            case 'l': case 'L': where = 0; continue;
            case 'c': case 'C': where = 1; continue;
            case 'r': case 'R': where = 2; continue;
            case 'f': case 'F': len[where] = put(out, len[where], max, name); continue;
            case 'p': case 'P': len[where] = put_num(out, len[where], max, page, 1); continue;
            case 'd': case 'D': len[where] = put_date(out, len[where], max); continue;
            case 't': case 'T': len[where] = put_time(out, len[where], max); continue;
            default:
                if (len[where] < max - 1) out[len[where]++] = c;
                continue;
            }
        }
        if (len[where] < max - 1) out[len[where]++] = *fmt;
        fmt++;
    }

    for (k = 0; k < 3; k++) {
        DWORD ext;
        int w, x;

        if (!len[k]) continue;
        part[k][len[k]] = 0;
        ext = GetTextExtent(dc, part[k], len[k]);
        w = LOWORD(ext);
        x = k == 0 ? left : k == 2 ? right - w : left + (right - left - w) / 2;
        TextOut(dc, x, y, part[k], len[k]);
    }
}
