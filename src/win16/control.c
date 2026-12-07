/*
 * control.c - Control Panel, written here. Milestone 17.6.
 *
 * **THIS FILE IS ALMOST EMPTY, AND THAT IS THE ARCHITECTURE RATHER THAN
 * A GAP.** The real CONTROL.EXE's own MENU resource has nine items, and
 * its Settings popup is a separator and `E&xit`: everything a user
 * thinks of as Control Panel is in the `.CPL` files it finds. Measured
 * off its own binary before a line of this was written - MENU 1001, and
 * the strings 1024 "Control Panel", 1025 "Loading ", and 1027 "Cannot
 * find the Control Panel components (files with .CPL extension)."
 *
 * So the shell scans, loads, asks and draws, and the applets are
 * `wmain.cpl` beside it.
 *
 * ----------------------------------------------------------------------
 * THE INTERFACE WAS MEASURED, NOT TAKEN FROM THE DOCUMENTATION
 * ----------------------------------------------------------------------
 * CONTROL.EXE has seven indirect far calls through one pointer, which is
 * `CPlApplet` as `GetProcAddress` returned it, and the message is the
 * second PASCAL push - an immediate at every site but one. Disassembled
 * the way 16.19 read a hook id and 16.29 an MCI command:
 *
 *     push 0x6e; push $1; 0,0,0,0       CPL_INIT
 *     push 0x6e; push $2; 0,0,0,0       CPL_GETCOUNT
 *     push $3;   push dx:ax; push ss:ax CPL_INQUIRE  (index, &CPLINFO)
 *     push $8;   push dx:ax; push ss:ax CPL_NEWINQUIRE
 *     push $5;   push dx:ax; push ptr   CPL_DBLCLK   (index, lData)
 *     push 0x6e; push $7; 0,0,0,0       CPL_EXIT
 *
 * **IT SENDS BOTH INQUIRY FORMS**, which is the one thing a reading of
 * the documentation would not have settled, and the two sites are
 * adjacent - so an applet answering either is enough. This one answers
 * CPL_INQUIRE, and the shell asks for that, because a CPLINFO is three
 * resource ids where a NEWCPLINFO carries the strings and the icon
 * itself and is the form that wants more of the applet.
 *
 * And the DIRECTORY SCAN is `*.CPL` through INT 21h 4Eh and 4Fh, which
 * 11.7 flagged and 16.19 named as where CONTROL.EXE stops. It did not
 * stop here for want of an applet: it stopped because the search did
 * not exist. 17.6 wrote it.
 */
#include <windows.h>
#include <dos.h>

/* ---- the real one's own ids, out of its MENU 1001 ----------------- */

#define IDM_EXIT        51
#define IDM_HELPSEARCH  33
#define IDM_CONTENTS    40
#define IDM_HOWTOUSE    41
#define IDM_ABOUT       50

/* And the Settings popup is filled in from the applets, starting here.
   The real one numbers them from a base of its own; what matters is
   only that they do not collide with the five above. */
#define IDM_APPLET0     1000

/* ---- how an applet is asked, which is CPL.H's own numbering ------- */

#define CPL_INIT        1
#define CPL_GETCOUNT    2
#define CPL_INQUIRE     3
#define CPL_SELECT      4
#define CPL_DBLCLK      5
#define CPL_STOP        6
#define CPL_EXIT        7
#define CPL_NEWINQUIRE  8

/*
 * **CPLINFO IS THREE RESOURCE IDS AND A LONG, AND THE IDS ARE THE
 * APPLET'S OWN.** So the icon and both strings are loaded against the
 * library's instance rather than ours, which is what makes an applet
 * self-describing - and is why `lData` exists: the applet chooses what
 * it means and gets it back on CPL_DBLCLK, so a library with several
 * applets need not keep a table of its own.
 */
typedef struct {
    int  idIcon;
    int  idName;
    int  idInfo;
    LONG lData;
} CPLINFO;

typedef LONG (FAR PASCAL *CPLAPPLET)(HWND, WORD, LPARAM, LPARAM);

/*
 * ----------------------------------------------------------------------
 * THE SCAN GOES THROUGH THE VENDOR'S OWN RUNTIME
 * ----------------------------------------------------------------------
 * `_dos_findfirst` and `_dos_findnext` are Open Watcom's, and `find_t`
 * is the DTA's tail as its own <dos.h> declares it: twenty-one reserved
 * bytes, an attribute, a time, a date, a size and **THIRTEEN BYTES OF
 * NAME** - 8.3 plus a dot plus a terminator.
 *
 * That is the whole argument for the Win16 form made concrete. Nothing
 * here chooses whether the DTA is set, or in what order, or how the
 * carry flag is read: the runtime does, and what this kernel had to
 * answer was whatever that runtime asks for. It asks for 1Ah before
 * each of 4Eh and 4Fh, which is what CONTROL.EXE's own call sites do -
 * so the two independently agree about the sequence, and dosint.c's
 * search record is keyed by the DTA because of it.
 *
 * It is also where the long-name guarantee is kept: thirteen bytes is
 * one of the two places "Storage and filesystems" names, and a long
 * name has no route into a field that size.
 */

#define MAX_LIBS    8
#define MAX_APPLETS 16

struct lib {
    HINSTANCE h;
    CPLAPPLET fn;
    char      file[16];
};

struct applet {
    int     lib;            /* which library it came from */
    LONG    data;           /* its own lData, handed back on DBLCLK */
    int     index;          /* which applet of that library */
    HICON   icon;
    char    name[32];
    char    info[80];
};

static struct lib     g_lib[MAX_LIBS];
static int            g_nlib;
static struct applet  g_app[MAX_APPLETS];
static int            g_napp;
static int            g_sel = -1;
static HINSTANCE      g_inst;
static HWND           g_hwnd;
static char           g_class[] = "CtlPanelClass";

/*
 * The grid. Program Manager's measured 75 by 72 is the one this project
 * has, and the real Control Panel's icons are laid out on something very
 * like it - which is an argument rather than a measurement, so it is
 * recorded as one: no capture of a 3.11 Control Panel is on hand, and
 * what IS measured is that an icon is 32 by 32 and a caption line 13.
 */
#define CELL_W  75
#define CELL_H  72
#define ICON_W  32
#define ICON_H  32
#define DESC_H  26          /* the description line along the bottom */

static int cols(HWND hwnd)
{
    RECT r;
    int n;

    GetClientRect(hwnd, &r);
    n = (r.right - r.left) / CELL_W;
    return n < 1 ? 1 : n;
}

static void cell_of(HWND hwnd, int i, RECT FAR *out)
{
    int n = cols(hwnd);

    out->left   = (i % n) * CELL_W;
    out->top    = (i / n) * CELL_H;
    out->right  = out->left + CELL_W;
    out->bottom = out->top + CELL_H;
}

static int cell_at(HWND hwnd, int x, int y)
{
    int n = cols(hwnd);
    int i = (y / CELL_H) * n + (x / CELL_W);

    if (x / CELL_W >= n) return -1;
    return (i >= 0 && i < g_napp) ? i : -1;
}

/* ---- loading the applets ----------------------------------------- */

static void add_lib(const char FAR *file)
{
    struct lib *l;
    CPLAPPLET fn;
    HINSTANCE h;
    LONG n, i;
    int j;

    if (g_nlib >= MAX_LIBS) return;

    h = LoadLibrary((LPSTR)file);
    if ((WORD)h < 32) return;               /* under 32 is an error code */

    fn = (CPLAPPLET)GetProcAddress(h, "CPlApplet");
    if (!fn) { FreeLibrary(h); return; }

    /*
     * **CPL_INIT IS A QUESTION AND THE ANSWER MAY BE NO.** An applet
     * that cannot run - no device, no permission - says so here, and a
     * shell that ignored it would go on to ask a library that has
     * already declined for a count.
     */
    if (!fn(g_hwnd, CPL_INIT, 0, 0)) { FreeLibrary(h); return; }

    n = fn(g_hwnd, CPL_GETCOUNT, 0, 0);
    if (n <= 0) {
        fn(g_hwnd, CPL_EXIT, 0, 0);
        FreeLibrary(h);
        return;
    }

    l = &g_lib[g_nlib];
    l->h  = h;
    l->fn = fn;
    for (j = 0; j < 15 && file[j]; j++) l->file[j] = file[j];
    l->file[j] = 0;

    for (i = 0; i < n && g_napp < MAX_APPLETS; i++) {
        CPLINFO ci;
        struct applet *a = &g_app[g_napp];

        ci.idIcon = ci.idName = ci.idInfo = 0;
        ci.lData  = 0;
        fn(g_hwnd, CPL_INQUIRE, (LPARAM)i, (LPARAM)(LPSTR)(CPLINFO FAR *)&ci);

        /* Every one of the three is loaded against the APPLET's
           instance, which is what makes it self-describing. */
        a->icon = ci.idIcon ? LoadIcon(h, MAKEINTRESOURCE(ci.idIcon)) : 0;
        a->name[0] = a->info[0] = 0;
        if (ci.idName)
            LoadString(h, (WORD)ci.idName, a->name, sizeof(a->name));
        if (ci.idInfo)
            LoadString(h, (WORD)ci.idInfo, a->info, sizeof(a->info));
        if (!a->name[0]) continue;      /* an applet with no name is none */

        a->lib   = g_nlib;
        a->index = (int)i;
        a->data  = ci.lData;
        g_napp++;
    }
    g_nlib++;
}

/*
 * The scan. `*.CPL` in the system directory, which is where 3.x kept
 * them and where `GetSystemDirectory` points.
 */
static void find_applets(void)
{
    struct find_t f;
    char dir[80], pat[88];
    int n, ok;

    n = GetSystemDirectory(dir, sizeof(dir) - 2);
    if (n <= 0) return;
    if (dir[n - 1] != '\\') { dir[n++] = '\\'; dir[n] = 0; }

    lstrcpy(pat, dir);
    lstrcat(pat, "*.CPL");

    ok = (_dos_findfirst(pat, _A_NORMAL | _A_RDONLY | _A_ARCH, &f) == 0);
    while (ok) {
        char file[96];

        lstrcpy(file, dir);
        lstrcat(file, f.name);
        add_lib(file);

        ok = (_dos_findnext(&f) == 0);
    }
}

/* ---- the Settings menu, which the applets fill in ---------------- */

static void build_menu(HWND hwnd)
{
    HMENU bar = GetMenu(hwnd);
    HMENU set;
    int i;

    if (!bar) return;
    set = GetSubMenu(bar, 0);
    if (!set) return;

    /*
     * The items go in FRONT of what the resource carries, which is a
     * separator and Exit - so the applets are inserted at position
     * zero in turn and the two stay at the bottom. That is the order
     * the real one's Settings menu has.
     */
    for (i = g_napp - 1; i >= 0; i--)
        InsertMenu(set, 0, MF_BYPOSITION | MF_STRING,
                   IDM_APPLET0 + i, g_app[i].name);
    DrawMenuBar(hwnd);
}

static void run_applet(int i)
{
    struct lib *l;

    if (i < 0 || i >= g_napp) return;
    l = &g_lib[g_app[i].lib];
    l->fn(g_hwnd, CPL_DBLCLK, (LPARAM)g_app[i].index, g_app[i].data);

    /* An applet may have changed something the shell shows. */
    InvalidateRect(g_hwnd, NULL, TRUE);
}

/* ---- painting ---------------------------------------------------- */

static void paint(HWND hwnd, HDC dc)
{
    RECT cl, r;
    int i;

    GetClientRect(hwnd, &cl);

    for (i = 0; i < g_napp; i++) {
        RECT c;
        int x;

        cell_of(hwnd, i, &c);
        x = c.left + (CELL_W - ICON_W) / 2;
        if (g_app[i].icon) DrawIcon(dc, x, c.top + 6, g_app[i].icon);

        r = c;
        r.top = c.top + 6 + ICON_H + 2;
        r.bottom = r.top + 13;

        /*
         * **THE HIGHLIGHT IS ON THE CAPTION AND NOT THE ICON**, and it
         * is the measured 15 pixels - the 13-pixel text cell with one
         * above and one below, and a couple of pixels either side of
         * the text. "Fidelity: measured" settles that for a program
         * item and this is the same thing, so it is the same number
         * rather than a new one.
         */
        if (i == g_sel) {
            int w = LOWORD(GetTextExtent(dc, g_app[i].name,
                                         lstrlen(g_app[i].name)));
            HBRUSH br = CreateSolidBrush(GetSysColor(COLOR_HIGHLIGHT));
            RECT h;

            h.left   = c.left + (CELL_W - w) / 2 - 2;
            h.right  = h.left + w + 4;
            h.top    = r.top - 1;
            h.bottom = r.top + 14;
            FillRect(dc, &h, br);
            DeleteObject(br);
            SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
        } else {
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        }
        SetBkMode(dc, TRANSPARENT);
        DrawText(dc, g_app[i].name, -1, &r,
                 DT_CENTER | DT_SINGLELINE | DT_NOCLIP);
        SetBkMode(dc, OPAQUE);
    }

    /*
     * And the description line, which is what `idInfo` is for: the real
     * Control Panel shows the selected applet's own sentence along the
     * bottom. Nothing else in the window explains what an icon does.
     */
    r = cl;
    r.top = cl.bottom - DESC_H;
    SetBkColor(dc, GetSysColor(COLOR_WINDOW));
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    MoveTo(dc, r.left, r.top);
    LineTo(dc, r.right, r.top);
    if (g_sel >= 0) {
        r.left += 6;
        r.top  += 6;
        DrawText(dc, g_app[g_sel].info, -1, &r, DT_LEFT | DT_SINGLELINE);
    }
}

/* ---- the window -------------------------------------------------- */

static void about(HWND hwnd)
{
    MessageBox(hwnd,
               "Mullion Control Panel\r\n\r\n"
               "The applets are the .CPL files in the system directory.",
               "About Control Panel", MB_OK);
}

long FAR PASCAL _export CtlProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        find_applets();
        build_menu(hwnd);
        if (!g_napp)
            MessageBox(hwnd,
                       "Control Panel found no settings files "
                       "(files whose names end in .CPL).\r\n\r\n"
                       "They belong in the SYSTEM directory "
                       "under the Mullion directory.",
                       "Control Panel", MB_OK);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;

        BeginPaint(hwnd, &ps);
        paint(hwnd, ps.hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int i = cell_at(hwnd, LOWORD(lp), HIWORD(lp));

        if (i != g_sel) {
            g_sel = i;
            InvalidateRect(hwnd, NULL, TRUE);
            UpdateWindow(hwnd);
        }
        if (msg == WM_LBUTTONDBLCLK && i >= 0) run_applet(i);
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_RETURN) { run_applet(g_sel); return 0; }
        if (wp == VK_LEFT  && g_sel > 0) g_sel--;
        else if (wp == VK_RIGHT && g_sel < g_napp - 1) g_sel++;
        else if (wp == VK_UP   && g_sel - cols(hwnd) >= 0)
            g_sel -= cols(hwnd);
        else if (wp == VK_DOWN && g_sel + cols(hwnd) < g_napp)
            g_sel += cols(hwnd);
        else return 0;
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_SIZE:
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_COMMAND:
        if (wp >= IDM_APPLET0 && wp < IDM_APPLET0 + MAX_APPLETS) {
            g_sel = wp - IDM_APPLET0;
            run_applet(g_sel);
            return 0;
        }
        switch (wp) {
        case IDM_EXIT:
            DestroyWindow(hwnd);
            return 0;
        case IDM_ABOUT:
            about(hwnd);
            return 0;
        case IDM_CONTENTS:
        case IDM_HELPSEARCH:
        case IDM_HOWTOUSE:
            WinHelp(hwnd, "CONTROL.HLP", HELP_INDEX, 0L);
            return 0;
        }
        return 0;

    case WM_DESTROY: {
        int i;

        /*
         * **CPL_EXIT IS THE OTHER HALF OF CPL_INIT**, and an applet is
         * entitled to have put something aside between them. Then the
         * library goes, in that order: a FreeLibrary first would be a
         * far call into code that has been unloaded.
         */
        for (i = 0; i < g_nlib; i++) {
            g_lib[i].fn(hwnd, CPL_EXIT, 0, 0);
            FreeLibrary(g_lib[i].h);
        }
        g_nlib = g_napp = 0;
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASS wc;
    MSG msg;
    HWND hwnd;

    (void)cmd;
    g_inst = inst;

    if (!prev) {
        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = CtlProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "CONTROL");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszMenuName  = "CONTROLMENU";
        wc.lpszClassName = g_class;
        if (!RegisterClass(&wc)) return 0;
    }

    hwnd = CreateWindow(g_class, "Control Panel",
                        WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, 0,
                        CELL_W * 4 + 8, CELL_H * 2 + DESC_H + 40,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return (int)msg.wParam;
}
