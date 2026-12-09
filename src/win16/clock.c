/*
 * clock.c - the Clock, written here.
 *
 * Milestone 17.1, and the first of the applications "A desktop with
 * nothing on it" argues for: decision 9 means this project can never
 * ship Microsoft's CLOCK.EXE, and a Windows 3.11 whose Accessories
 * group is empty is neither usable nor faithful. The group windows in
 * the reference capture are full of exactly these icons.
 *
 * **WHAT IS MEASURED AND WHAT IS CHOSEN**, because the difference is
 * the whole of what "Fidelity" means here and this file is the first
 * place in the project where an APPLICATION has to make it.
 *
 * Measured, out of the real CLOCK.EXE - a binary this machine's owner
 * lawfully holds, read with the tools this project already has, which
 * is the black-box observation decision 8 permits:
 *
 *   - the menu, item for item, with its letters and separators, out of
 *     its MENU resource (`menuscan.py --dump`);
 *   - "Always on &Top" appended to the SYSTEM menu with id 5, which is
 *     string 9 of its string table (`nedump -s`) and which 16.43 had
 *     already found by disassembling the call site - two instruments
 *     agreeing without being asked to;
 *   - that it formats the digital display out of `[intl]` - iTime,
 *     sTime, s1159, s2359, iFormat - and its date out of sShortDate
 *     with "MM/dd/yy" as the default, which is the key 16.46 made File
 *     Manager read;
 *   - that its own settings live in CLOCK.INI under `[Clock]`;
 *   - that it draws with LINES AND RECTANGLES and no Ellipse, Arc, Pie
 *     or Polygon anywhere in its imports, into a memory bitmap;
 *   - **a sine table of sixty steps at six degrees**, built by sixty
 *     MulDiv calls from one site: sin(k*6) * 8020, read off the trace;
 *   - and that with no CLOCK.INI it starts DIGITAL, which is the
 *     opposite of what the name suggests and was measured rather than
 *     remembered.
 *
 * Chosen here, and recorded in "Fidelity: still unverified" rather
 * than presented as fact: the TICK LENGTHS, the HAND lengths and
 * widths, and the face's inset from the client area. No capture of the
 * real Clock's face is on hand - the one in this repository is the
 * real binary running on this kernel, which lays its digits out from
 * GetTextMetrics and therefore measures OUR font rather than 3.11's.
 * What would settle them is the same trace with Clock in analogue
 * mode, where the MoveTo and LineTo arguments ARE the geometry.
 *
 * The form is a Win16 NE through the thunks rather than native C,
 * which milestone 17 leaves open per application. The consideration
 * that decides it is the one CLAUDE.md records: a program that goes
 * through the thunks is a test of the runtime as well as a
 * deliverable, and this one exercises timers, menus, the system menu,
 * the profile API, fonts and the line-drawing half of GDI.
 */

#include <windows.h>
#include <dos.h>

/* ------------------------------------------------------------------ */
/* What the real one's resources say it is                             */
/* ------------------------------------------------------------------ */

#define IDM_ANALOG      1
#define IDM_DIGITAL     2
#define IDM_SETFONT     3
#define IDM_ABOUT       4
#define IDM_ONTOP       5       /* the SYSTEM menu's, not the bar's */
#define IDM_NOTITLE     6
#define IDM_SECONDS     7
#define IDM_DATE        8

#define TIMER_ID        1
#define TIMER_MS        1000

static const char g_class[] = "Clock";
static const char g_title[] = "Clock";
static const char g_ini[]   = "clock.ini";
static const char g_sect[]  = "Clock";

/*
 * **SIXTY STEPS OF SIX DEGREES**, which is the measurement rather than
 * a convenience: the real Clock builds exactly this at startup, in
 * both modes, with sixty MulDiv calls from one call site.
 *
 * A quarter is stored and the rest is derived, because sin is odd
 * about 180 and even about 90 and three quarters of a table is three
 * chances to mistype one. The scale is 32768 so that MulDiv's divisor
 * is a shift in everything that reads it - MulDiv is what the real one
 * uses for exactly this and what this kernel has answered since 16.18.
 */
#define SIN_ONE  32768

static const int g_sin[16] = {
        0,  3425,  6813, 10126, 13328, 16384, 19261, 21926,
    24351, 26510, 28378, 29935, 31164, 32052, 32588, 32768
};

/* sin(k * 6 degrees) * SIN_ONE, for k over a whole minute. */
static int sin60(int k)
{
    k %= 60;
    if (k < 0) k += 60;
    if (k <= 15) return  g_sin[k];
    if (k <= 30) return  g_sin[30 - k];
    if (k <= 45) return -g_sin[k - 30];
    return               -g_sin[60 - k];
}

static int cos60(int k) { return sin60(k + 15); }

/* ------------------------------------------------------------------ */
/* The settings, which live in CLOCK.INI as the real one's do          */
/* ------------------------------------------------------------------ */

static int g_analog;            /* measured: DIGITAL with no INI */
static int g_seconds = 1;
static int g_showdate;
static int g_notitle;
static int g_ontop;

static void settings_load(void)
{
    g_analog   = GetPrivateProfileInt(g_sect, "Analog",  0, g_ini);
    g_seconds  = GetPrivateProfileInt(g_sect, "Seconds", 1, g_ini);
    g_showdate = GetPrivateProfileInt(g_sect, "Date",    0, g_ini);
    g_notitle  = GetPrivateProfileInt(g_sect, "NoTitle", 0, g_ini);
    g_ontop    = GetPrivateProfileInt(g_sect, "OnTop",   0, g_ini);
}

static void settings_put(const char *key, int v)
{
    char buf[8];

    wsprintf(buf, "%d", v);
    WritePrivateProfileString(g_sect, key, buf, g_ini);
}

/*
 * Written through on every change rather than at exit, which is the
 * decision 16.52 recorded for Program Manager and for the same reason:
 * there is no way out of this system yet, so a setting saved only on
 * the way out is a setting that is never saved.
 */
static void settings_save(void)
{
    settings_put("Analog",  g_analog);
    settings_put("Seconds", g_seconds);
    settings_put("Date",    g_showdate);
    settings_put("NoTitle", g_notitle);
    settings_put("OnTop",   g_ontop);
}

/* ------------------------------------------------------------------ */
/* What [intl] says a time and a date look like                        */
/* ------------------------------------------------------------------ */

/*
 * The five keys the real Clock reads, by name, out of its own string
 * table. Reading them rather than hardcoding a format is not a
 * refinement: 16.46 found that a hardcoded month-first date had this
 * project's own WIN.INI and its own File Manager disagreeing about
 * what day it is, and `mkdisk.sh` writes dd/MM/yy with iCountry=44.
 */
static void intl_str(const char *key, const char *def, char *out, int max)
{
    GetProfileString("intl", key, def, out, max);
}

static int intl_int(const char *key, int def)
{
    return GetProfileInt("intl", key, def);
}

/* The time, as [intl] asks for it. */
static void format_time(char *out, int h, int m, int s)
{
    char sep[8], am[8], pm[8];
    int  h12 = intl_int("iTime", 0) == 0;       /* 0 means 12-hour */
    int  lead = intl_int("iTLZero", 0);
    int  hh = h;
    const char *suffix = "";

    intl_str("sTime", ":", sep, sizeof sep);
    intl_str("s1159", "AM", am, sizeof am);
    intl_str("s2359", "PM", pm, sizeof pm);

    if (h12) {
        suffix = (h < 12) ? am : pm;
        hh = h % 12;
        if (hh == 0) hh = 12;
    }

    if (g_seconds)
        wsprintf(out, (lead || !h12) ? "%02d%s%02d%s%02d %s"
                                     : "%d%s%02d%s%02d %s",
                 hh, (LPSTR)sep, m, (LPSTR)sep, s, (LPSTR)suffix);
    else
        wsprintf(out, (lead || !h12) ? "%02d%s%02d %s" : "%d%s%02d %s",
                 hh, (LPSTR)sep, m, (LPSTR)suffix);
}

/*
 * The date, in the ORDER sShortDate gives, which is 16.46's rule: the
 * fields come out in the order the format names them, because yy/MM/dd
 * is the one order that exists to be different and a version that
 * collected the year separately gets it wrong while looking right for
 * the other two.
 */
static void format_date(char *out, int y, int mo, int d)
{
    char fmt[32];
    int  i = 0, o = 0;

    intl_str("sShortDate", "MM/dd/yy", fmt, sizeof fmt);

    while (fmt[i] && o < 30) {
        char c = fmt[i];
        int  n = 0;

        if (c == 'd' || c == 'M' || c == 'y') {
            while (fmt[i] == c) { i++; n++; }
            if (c == 'd')
                o += wsprintf(out + o, n >= 2 ? "%02d" : "%d", d);
            else if (c == 'M')
                o += wsprintf(out + o, n >= 2 ? "%02d" : "%d", mo);
            else
                o += wsprintf(out + o, n >= 2 ? "%02d" : "%d",
                              n >= 4 ? y : y % 100);
        } else {
            out[o++] = c;
            i++;
        }
    }
    out[o] = '\0';
}

/* ------------------------------------------------------------------ */
/* The face                                                            */
/* ------------------------------------------------------------------ */

/*
 * **EVERY PROPORTION BELOW IS CHOSEN RATHER THAN MEASURED**, and is
 * listed in "Fidelity: still unverified" with the method that would
 * settle it. What IS measured is that these are lines and rectangles
 * rather than arcs, and that the positions come off a sixty-step table
 * at six degrees.
 */
#define FACE_INSET   4          /* chosen */
#define TICK_MINUTE  2          /* chosen: the short tick, in pixels */
#define TICK_HOUR    5          /* chosen */
#define HAND_HOUR    55         /* chosen: per cent of the radius */
#define HAND_MINUTE  80         /* chosen */
#define HAND_SECOND  88         /* chosen */

/* A point on the dial, k minutes round, at `pct` per cent of r. */
static void dial(int cx, int cy, int r, int k, int pct, POINT *p)
{
    int len = MulDiv(r, pct, 100);

    p->x = cx + MulDiv(len, sin60(k), SIN_ONE);
    p->y = cy - MulDiv(len, cos60(k), SIN_ONE);
}

static void hand(HDC hdc, int cx, int cy, int r, int k, int pct, int wide)
{
    POINT tip;
    HPEN  pen, old;

    dial(cx, cy, r, k, pct, &tip);
    pen = CreatePen(PS_SOLID, wide, GetSysColor(COLOR_WINDOWTEXT));
    old = SelectObject(hdc, pen);
    MoveTo(hdc, cx, cy);
    LineTo(hdc, tip.x, tip.y);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

static void paint_analog(HDC hdc, RECT *rc, int h, int m, int s)
{
    int cx = (rc->left + rc->right) / 2;
    int cy = (rc->top + rc->bottom) / 2;
    int w  = rc->right - rc->left;
    int ht = rc->bottom - rc->top;
    int r  = ((w < ht) ? w : ht) / 2 - FACE_INSET;
    int k;
    HBRUSH ink, old;

    if (r < 8) return;

    ink = CreateSolidBrush(GetSysColor(COLOR_WINDOWTEXT));
    old = SelectObject(hdc, ink);

    /* Sixty ticks, twelve of them longer - a rectangle each, because
       that is what the real one's imports allow it to be. */
    for (k = 0; k < 60; k++) {
        int big = (k % 5) == 0;
        int len = big ? TICK_HOUR : TICK_MINUTE;
        POINT p;

        dial(cx, cy, r, k, 100, &p);
        Rectangle(hdc, p.x - len / 2, p.y - len / 2,
                       p.x + len - len / 2, p.y + len - len / 2);
    }
    SelectObject(hdc, old);
    DeleteObject(ink);

    /* The hour hand moves between the hour positions, which is what
       makes it a clock rather than a stepper: five minute-positions
       per hour plus the minutes elapsed within it. */
    hand(hdc, cx, cy, r, (h % 12) * 5 + m / 12, HAND_HOUR, 3);
    hand(hdc, cx, cy, r, m, HAND_MINUTE, 2);
    if (g_seconds)
        hand(hdc, cx, cy, r, s, HAND_SECOND, 1);
}

static void paint_digital(HDC hdc, RECT *rc, int y, int mo, int d,
                          int h, int m, int s)
{
    char time[48], date[48];
    int  cx = (rc->left + rc->right) / 2;
    int  cy = (rc->top + rc->bottom) / 2;
    DWORD ext;
    int  tw, th;

    format_time(time, h, m, s);
    ext = GetTextExtent(hdc, time, lstrlen(time));
    tw = LOWORD(ext);
    th = HIWORD(ext);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
    TextOut(hdc, cx - tw / 2, cy - th / 2 - (g_showdate ? th / 2 : 0),
            time, lstrlen(time));

    if (g_showdate) {
        format_date(date, y, mo, d);
        ext = GetTextExtent(hdc, date, lstrlen(date));
        TextOut(hdc, cx - LOWORD(ext) / 2, cy + th / 2 - th / 2 + th / 2,
                date, lstrlen(date));
    }
}

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

static void now(int *y, int *mo, int *d, int *h, int *m, int *s)
{
    struct dostime_t t;
    struct dosdate_t dt;

    _dos_gettime(&t);
    _dos_getdate(&dt);
    *h = t.hour; *m = t.minute; *s = t.second;
    *y = dt.year; *mo = dt.month; *d = dt.day;
}

#ifndef HWND_TOPMOST
#define HWND_TOPMOST    ((HWND)-1)
#define HWND_NOTOPMOST  ((HWND)-2)
#endif

/* The menu bar, kept while No Title has taken it off the window. */
static HMENU g_menu;

/*
 * **NO TITLE TAKES THE CAPTION AND THE MENU BAR AWAY**, and the sizing
 * border stays, so the face fills what is left. Getting them back is a
 * double click anywhere on the clock, and while they are gone the face
 * is what the window is dragged by - see WM_LBUTTONDOWN. Until December
 * 2026 the item only flipped a tick and wrote the setting.
 */
static void title_apply(HWND hwnd)
{
    DWORD style = (DWORD)GetWindowLong(hwnd, GWL_STYLE);
    DWORD bits = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;

    if (!g_menu) g_menu = GetMenu(hwnd);
    if (g_notitle) {
        SetWindowLong(hwnd, GWL_STYLE, (LONG)(style & ~bits));
        SetMenu(hwnd, NULL);
    } else {
        SetWindowLong(hwnd, GWL_STYLE, (LONG)(style | bits));
        SetMenu(hwnd, g_menu);
    }
}

/* Always on Top, which until December 2026 was a tick and nothing else. */
static void ontop_apply(HWND hwnd)
{
    SetWindowPos(hwnd, g_ontop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void menu_sync(HWND hwnd)
{
    HMENU bar = g_menu ? g_menu : GetMenu(hwnd);
    HMENU sys = GetSystemMenu(hwnd, FALSE);

    CheckMenuItem(bar, IDM_ANALOG,
                  MF_BYCOMMAND | (g_analog ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(bar, IDM_DIGITAL,
                  MF_BYCOMMAND | (g_analog ? MF_UNCHECKED : MF_CHECKED));
    CheckMenuItem(bar, IDM_SECONDS,
                  MF_BYCOMMAND | (g_seconds ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(bar, IDM_DATE,
                  MF_BYCOMMAND | (g_showdate ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(bar, IDM_NOTITLE,
                  MF_BYCOMMAND | (g_notitle ? MF_CHECKED : MF_UNCHECKED));
    if (sys)
        CheckMenuItem(sys, IDM_ONTOP,
                      MF_BYCOMMAND | (g_ontop ? MF_CHECKED : MF_UNCHECKED));
}

long FAR PASCAL _export ClockWndProc(HWND hwnd, UINT msg, UINT wParam,
                                     LONG lParam)
{
    switch (msg) {
    case WM_CREATE: {
        HMENU sys = GetSystemMenu(hwnd, FALSE);

        /*
         * The one item the real Clock adds to its SYSTEM menu, with
         * the id and the text its own resources carry. 16.43 found
         * both; this is the other end of that measurement.
         */
        if (sys) {
            char top[32];

            if (!LoadString(GetWindowWord(hwnd, GWW_HINSTANCE), 9,
                            top, sizeof top))
                lstrcpy(top, "Always on &Top");
            AppendMenu(sys, MF_SEPARATOR, 0, NULL);
            AppendMenu(sys, MF_STRING, IDM_ONTOP, top);
        }
        if (!SetTimer(hwnd, TIMER_ID, TIMER_MS, NULL)) {
            char msgbuf[128];

            if (!LoadString(GetWindowWord(hwnd, GWW_HINSTANCE), 6,
                            msgbuf, sizeof msgbuf))
                lstrcpy(msgbuf, "Clock cannot get a timer.");
            MessageBox(hwnd, msgbuf, g_title, MB_OK);
            return -1;
        }
        menu_sync(hwnd);
        return 0;
    }

    case WM_TIMER:
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc;
        RECT rc;
        int y, mo, d, h, m, s;

        hdc = BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &rc);
        now(&y, &mo, &d, &h, &m, &s);
        if (g_analog) paint_analog(hdc, &rc, h, m, s);
        else          paint_digital(hdc, &rc, y, mo, d, h, m, s);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_COMMAND:
        switch (wParam) {
        case IDM_ANALOG:  g_analog = 1;  break;
        case IDM_DIGITAL: g_analog = 0;  break;
        case IDM_SECONDS: g_seconds = !g_seconds; break;
        case IDM_DATE:    g_showdate = !g_showdate; break;
        case IDM_NOTITLE: g_notitle = !g_notitle; title_apply(hwnd); break;
        case IDM_ABOUT:
            MessageBox(hwnd,
                       "Clock\n\nMullion - a clean-room desktop",
                       "About Clock", MB_OK);
            return 0;
        default:
            return DefWindowProc(hwnd, msg, wParam, lParam);
        }
        settings_save();
        menu_sync(hwnd);
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == IDM_ONTOP) {
            g_ontop = !g_ontop;
            ontop_apply(hwnd);
            settings_save();
            menu_sync(hwnd);
            return 0;
        }
        return DefWindowProc(hwnd, msg, wParam, lParam);

    case WM_LBUTTONDOWN:
        /* With no caption, the face is the caption: SC_MOVE with the
           caption's hit code is a drag from where the press was. */
        if (g_notitle) {
            POINT pt;

            pt.x = LOWORD(lParam);
            pt.y = HIWORD(lParam);
            ClientToScreen(hwnd, &pt);
            SendMessage(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION,
                        MAKELONG(pt.x, pt.y));
        }
        return 0;

    case WM_LBUTTONDBLCLK:
        /* a double click on the face brings the title back, and takes it
           away again, as 3.1's did */
        g_notitle = !g_notitle;
        title_apply(hwnd);
        settings_save();
        menu_sync(hwnd);
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ID);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    HWND     hwnd;
    MSG      msg;

    settings_load();

    if (!prev) {
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = ClockWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "CLOCK");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(LTGRAY_BRUSH);
        wc.lpszMenuName  = "CLOCK";
        wc.lpszClassName = g_class;
        if (!RegisterClass(&wc)) return 0;
    }

    hwnd = CreateWindow(g_class, g_title, WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, 0, 200, 200,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;
    if (g_notitle) title_apply(hwnd);
    if (g_ontop) ontop_apply(hwnd);

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return msg.wParam;
}
