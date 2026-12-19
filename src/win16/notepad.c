/*
 * notepad.c - Notepad, written here.
 *
 * Milestone 17.2, and the second of the applications decision 9 means
 * this project has to write rather than ship. The method is 17.1's and
 * is worth stating once more because it is what makes this faithful
 * rather than remembered: **everything that could be measured was
 * measured out of the real NOTEPAD.EXE**, a binary this machine's
 * owner lawfully holds, with the tools this project already has.
 *
 * Measured:
 *
 *   - the MENU, item for item, with its ids, letters, separators and
 *     accelerator column (`menuscan.py --dump`). Four popups, 31
 *     items, and the ids below are ITS numbers rather than ours;
 *   - **that the Edit menu's ids ARE the clipboard messages** - 768
 *     to 771 are WM_CUT, WM_COPY, WM_PASTE and WM_CLEAR - so the menu
 *     handler FORWARDS them to the control rather than implementing
 *     anything, which is what the real one does and is why 17.2 put
 *     those four into `edit.c` first;
 *   - the strings it shows, out of its own string table (`nedump
 *     -s`): the title prefix "Notepad - ", "(Untitled)", the save,
 *     overwrite and create prompts, the two file-dialog filters and
 *     their captions, and the "too large" message. `%%` is its own
 *     placeholder for the filename, which is why the text below
 *     carries it rather than %s;
 *   - that Word Wrap ships OFF, which 16.20 measured from the other
 *     side: the real one creates its edit with ES_AUTOHSCROLL, and
 *     that flag IS word wrap switched off.
 *
 * Chosen here, and recorded: the window's default size, and the
 * layout of the Find dialog - the real one's is a COMMDLG FindText
 * dialog, which this system refuses (it is a modeless dialog posting
 * back to its owner, which nobody has written), so this one is a
 * modal dialog of our own with the same three controls.
 *
 * **AND IT PRINTS, AS OF 19.2**, through prt.c and the real one's own
 * two templates: Print asks nothing and uses the default printer,
 * Page Setup is the header, footer and margins, and Print Setup is the
 * common dialog's.
 */

#include <windows.h>
#include <commdlg.h>            /* OPENFILENAME is here, not in windows.h */
#include <dos.h>
#include "prt.h"

/* ---- the real one's own ids, out of its MENU resource ------------- */

#define IDM_SAVE        1
#define IDM_SAVEAS      2
#define IDM_FIND        3
#define IDM_CONTENTS    5
#define IDM_SELECTALL   7
#define IDM_FINDNEXT    8
#define IDM_NEW         9
#define IDM_OPEN        10
#define IDM_ABOUT       11
#define IDM_TIMEDATE    12
#define IDM_PRINT       14
#define IDM_UNDO        25
#define IDM_WORDWRAP    27
#define IDM_EXIT        28
#define IDM_PRINTSETUP  31
#define IDM_PAGESETUP   32
#define IDM_HELPSEARCH  41
#define IDM_HOWTOUSE    40

/* Cut, Copy, Paste and Delete are 768..771, which ARE the messages. */

#define IDC_EDIT        100
#define IDD_FINDTEXT    200
#define IDD_FINDCASE    201

#define MAXFILE  144
#define MAXTEXT  30000          /* the control's own ceiling is 32000 */

static char g_file[MAXFILE];    /* empty means untitled */
static char g_find[80];
static int  g_findcase;
static int  g_wrap;             /* measured: OFF with no INI */
static HWND g_edit;
static HANDLE g_inst;

/* ---- the strings, at the ids the real one uses -------------------- */

static void str(int id, char *buf, int max, const char *fallback)
{
    if (!LoadString(g_inst, id, buf, max)) lstrcpy(buf, (LPSTR)fallback);
}

/*
 * **`%%` IS NOTEPAD'S OWN PLACEHOLDER FOR THE FILENAME**, measured
 * out of its strings - not a printf conversion. Substituted here the
 * way the real one must: find it, and put the name in its place.
 */
static void say(HWND hwnd, int id, const char *name, const char *fallback,
                UINT style, int *answer)
{
    char raw[256], out[320], cap[48];
    int i = 0, o = 0;

    str(id, raw, sizeof raw, fallback);
    str(19, cap, sizeof cap, "Notepad");

    while (raw[i] && o < (int)sizeof out - MAXFILE - 2) {
        if (raw[i] == '%' && raw[i + 1] == '%') {
            const char *p = name;

            while (*p && o < (int)sizeof out - 2) out[o++] = *p++;
            i += 2;
        } else {
            out[o++] = raw[i++];
        }
    }
    out[o] = '\0';
    i = MessageBox(hwnd, out, cap, style);
    if (answer) *answer = i;
}

/* ---- the title, which is the prefix and the name ------------------ */

static void retitle(HWND hwnd)
{
    char pre[32], untitled[32], out[MAXFILE + 48];
    const char *name = g_file;
    int i;

    str(12, pre, sizeof pre, "Notepad - ");
    str(11, untitled, sizeof untitled, "(Untitled)");

    /* The NAME rather than the path, which is what the real one shows
       and what makes a long path still leave a readable caption. */
    for (i = 0; g_file[i]; i++)
        if (g_file[i] == '\\' || g_file[i] == ':') name = g_file + i + 1;

    lstrcpy(out, (LPSTR)pre);
    lstrcat(out, (LPSTR)(*name ? name : untitled));
    SetWindowText(hwnd, out);
}

/* ---- the edit control, which IS the client area ------------------- */

static void make_edit(HWND hwnd, const char *keep)
{
    RECT rc;
    DWORD style = WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                  ES_MULTILINE | ES_AUTOVSCROLL;

    /*
     * **ES_AUTOHSCROLL IS WORD WRAP SWITCHED OFF**, which is 16.20's
     * measurement of the real one. So the toggle is not a mode inside
     * the control: it is a different control, and the text moves
     * across - which is also what 3.x did, because the flag cannot be
     * changed after creation.
     */
    if (!g_wrap) style |= ES_AUTOHSCROLL | WS_HSCROLL;

    GetClientRect(hwnd, &rc);
    if (g_edit) DestroyWindow(g_edit);
    g_edit = CreateWindow("EDIT", "", style, 0, 0,
                          rc.right - rc.left, rc.bottom - rc.top,
                          hwnd, (HMENU)IDC_EDIT, g_inst, NULL);
    if (g_edit) {
        SendMessage(g_edit, EM_LIMITTEXT, MAXTEXT, 0);
        if (keep) SetWindowText(g_edit, (LPSTR)keep);
        SetFocus(g_edit);
    }
}

static int dirty(void)
{
    return g_edit && (int)SendMessage(g_edit, EM_GETMODIFY, 0, 0);
}

/* ---- the file ------------------------------------------------------ */

static char g_buf[MAXTEXT + 2];

static int load(HWND hwnd, const char *path)
{
    int h = _lopen((LPSTR)path, 0);
    long len;
    int got;

    if (h < 0) {
        say(hwnd, 1, path, "%% could not be opened.", MB_OK, NULL);
        return 0;
    }
    len = _llseek(h, 0, 2);
    _llseek(h, 0, 0);
    if (len > MAXTEXT) {
        _lclose(h);
        say(hwnd, 18, path, "%% is too big for Notepad.",
            MB_OK, NULL);
        return 0;
    }
    got = _lread(h, (LPSTR)g_buf, (WORD)len);
    _lclose(h);
    if (got < 0) got = 0;
    g_buf[got] = '\0';

    SetWindowText(g_edit, (LPSTR)g_buf);
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    lstrcpy(g_file, (LPSTR)path);
    retitle(hwnd);
    return 1;
}

static int store(HWND hwnd, const char *path)
{
    int h = _lcreat((LPSTR)path, 0);
    int len;

    if (h < 0) {
        say(hwnd, 30, path, "%% could not be created.", MB_OK, NULL);
        return 0;
    }
    GetWindowText(g_edit, (LPSTR)g_buf, MAXTEXT);
    len = lstrlen(g_buf);
    _lwrite(h, (LPSTR)g_buf, (WORD)len);
    _lclose(h);
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    lstrcpy(g_file, (LPSTR)path);
    retitle(hwnd);
    return 1;
}

/* The two common dialogs, with the filters and captions the real one's
   own strings carry. */
static int ask_file(HWND hwnd, int saving, char *out)
{
    OPENFILENAME ofn;
    char filter[80], cap[32], tail[32];
    int n = 0, i;

    str(44, filter, sizeof filter, "Text Files (*.TXT)");
    n = lstrlen(filter) + 1;
    lstrcpy(filter + n, (LPSTR)"*.TXT");
    n += 6;
    str(45, tail, sizeof tail, "All Files (*.*)");
    for (i = 0; tail[i]; i++) filter[n + i] = tail[i];
    n += i + 1;
    lstrcpy(filter + n, (LPSTR)"*.*");
    n += 4;
    filter[n] = '\0';

    str(saving ? 47 : 46, cap, sizeof cap, saving ? "Save As" : "Open");

    for (i = 0; i < (int)sizeof(OPENFILENAME); i++) ((char *)&ofn)[i] = 0;
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = out;
    ofn.nMaxFile = MAXFILE;
    ofn.lpstrTitle = cap;
    ofn.lpstrDefExt = "TXT";

    /* Open asks for a file that is there */
    if (!saving) ofn.Flags |= OFN_FILEMUSTEXIST;
    return saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
}

/*
 * **THE SAVE PROMPT IS THREE BUTTONS AND THAT IS THE POINT.** Yes,
 * No, Cancel - and Cancel means "do not do the thing that prompted
 * me", which a two-button version cannot express. MB_YESNOCANCEL went
 * into this kernel for exactly this caller.
 *
 * Answers TRUE if the caller may proceed.
 */
static int offer_save(HWND hwnd)
{
    char untitled[32];
    int answer;

    if (!dirty()) return 1;
    str(11, untitled, sizeof untitled, "(Untitled)");
    say(hwnd, 10, *g_file ? g_file : untitled,
        "The text in %% has been edited.\n\nDo you want to keep "
        "the edits?", MB_YESNOCANCEL, &answer);

    if (answer == IDCANCEL) return 0;
    if (answer == IDNO) return 1;

    if (!*g_file) {
        char path[MAXFILE];

        path[0] = '\0';
        if (!ask_file(hwnd, 1, path)) return 0;
        return store(hwnd, path);
    }
    return store(hwnd, g_file);
}

/* ---- Search -------------------------------------------------------- */

static int chr_eq(char a, char b)
{
    if (g_findcase) return a == b;
    if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
    if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
    return a == b;
}

static void find_next(HWND hwnd)
{
    DWORD sel;
    int from, i, j, len, n;

    if (!g_find[0] || !g_edit) return;
    GetWindowText(g_edit, (LPSTR)g_buf, MAXTEXT);
    len = lstrlen(g_buf);
    n = lstrlen(g_find);
    sel = SendMessage(g_edit, EM_GETSEL, 0, 0);
    from = HIWORD(sel);

    for (i = from; i + n <= len; i++) {
        for (j = 0; j < n; j++)
            if (!chr_eq(g_buf[i + j], g_find[j])) break;
        if (j == n) {
            SendMessage(g_edit, EM_SETSEL, 0, MAKELONG(i, i + n));
            SetFocus(g_edit);
            return;
        }
    }
    MessageBox(hwnd, "Cannot find the text.", "Notepad", MB_OK);
}

BOOL FAR PASCAL _export FindProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, IDD_FINDTEXT, (LPSTR)g_find);
        CheckDlgButton(dlg, IDD_FINDCASE, g_findcase);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK) {
            GetDlgItemText(dlg, IDD_FINDTEXT, (LPSTR)g_find,
                           sizeof g_find);
            g_findcase = IsDlgButtonChecked(dlg, IDD_FINDCASE);
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

/* ---- Print, milestone 19.2 ---------------------------------------- */

static struct prt_page g_page;

/*
 * **ONE LINE OF THE FILE, AS FAR AS IT FITS.** Tabs are expanded to
 * the next eighth column, which is TabbedTextOut's default stop and
 * what the screen shows; a line wider than the margins breaks at its
 * last space, or where it runs out if it has none. `*at` moves to
 * where the next printed line begins.
 */
static int next_line(HDC dc, int width, int *at, char *out, int max)
{
    int i = *at, n = 0, brk = -1, brk_at = 0;

    while (g_buf[i] && g_buf[i] != '\r' && g_buf[i] != '\n' && n < max - 1) {
        int col = n;

        if (g_buf[i] == '\t') {
            do out[n++] = ' '; while ((n & 7) && n < max - 1);
        } else {
            out[n++] = g_buf[i];
        }
        if (LOWORD(GetTextExtent(dc, out, n)) > (UINT)width && col > 0) {
            if (brk > 0) { n = brk; i = brk_at; }
            else { n = col; }
            while (g_buf[i] == ' ') i++;
            *at = i;
            return n;
        }
        if (g_buf[i] == ' ') { brk = col; brk_at = i + 1; }
        i++;
    }
    if (g_buf[i] == '\r') i++;
    if (g_buf[i] == '\n') i++;
    *at = i;
    return n;
}

/*
 * Notepad's Print asks nothing: the default printer, or what Print
 * Setup chose, in the printer's own default font - which is fixed
 * pitch on every driver of the era and is what the header's centring
 * assumes. The "Now Printing" box stands until the last page.
 */
static void print_text(HWND hwnd)
{
    char untitled[32], doc[MAXFILE + 32], line[256];
    const char *name;
    TEXTMETRIC tm;
    HDC dc;
    int lh, left, right, top, bottom, ph, y, page = 1, at = 0, ok = 1, n;

    str(11, untitled, sizeof untitled, "(Untitled)");
    name = *g_file ? g_file : untitled;
    GetWindowText(g_edit, (LPSTR)g_buf, MAXTEXT);

    dc = prt_default_dc(hwnd);
    if (!dc) {
        say(hwnd, 25, name, "Cannot print %%.", MB_OK, NULL);
        return;
    }
    str(12, doc, sizeof doc, "Notepad - ");
    lstrcat(doc, (LPSTR)name);
    if (!prt_begin(dc, hwnd, g_inst, "PRINTING", 20, doc, name)) {
        say(hwnd, 25, name, "Cannot print %%.", MB_OK, NULL);
        return;
    }

    GetTextMetrics(dc, &tm);
    lh = tm.tmHeight + tm.tmExternalLeading;
    ph = GetDeviceCaps(dc, VERTRES);
    left = prt_margin(dc, &g_page, 0);
    right = GetDeviceCaps(dc, HORZRES) - prt_margin(dc, &g_page, 1);
    top = prt_margin(dc, &g_page, 2);
    bottom = ph - prt_margin(dc, &g_page, 3);
    if (right - left < tm.tmMaxCharWidth * 2 || bottom - top < lh) {
        prt_end(dc, hwnd, 0);
        say(hwnd, 35, name, "The margins are not usable.", MB_OK,
            NULL);
        return;
    }

    for (;;) {
        if (StartPage(dc) <= 0) { ok = 0; break; }
        if (g_page.head[0])
            prt_line(dc, g_page.head, name, page, left, right,
                     (top - lh) / 2);
        for (y = top; y + lh <= bottom && g_buf[at]; y += lh) {
            n = next_line(dc, right - left, &at, line, sizeof line);
            if (n) TextOut(dc, left, y, line, n);
        }
        if (g_page.foot[0])
            prt_line(dc, g_page.foot, name, page, left, right,
                     bottom + (ph - bottom - lh) / 2);
        if (EndPage(dc) <= 0 || prt_cancelled()) { ok = 0; break; }
        if (!g_buf[at]) break;
        page++;
    }
    if (prt_end(dc, hwnd, ok) <= 0 && ok)
        say(hwnd, 25, name, "Cannot print %%.", MB_OK, NULL);
}

/* ---- the window ---------------------------------------------------- */

static void insert_timedate(void)
{
    struct dostime_t t;
    struct dosdate_t d;
    char out[48];

    _dos_gettime(&t);
    _dos_getdate(&d);
    wsprintf(out, "%d:%02d %d/%d/%02d", t.hour, t.minute,
             d.day, d.month, d.year % 100);
    SendMessage(g_edit, EM_REPLACESEL, 0, (LONG)(LPSTR)out);
}

long FAR PASCAL _export NotepadWndProc(HWND hwnd, UINT msg, UINT wParam,
                                       LONG lParam)
{
    switch (msg) {
    case WM_CREATE:
        g_inst = ((CREATESTRUCT FAR *)lParam)->hInstance;
        prt_page_defaults(g_inst, 36, &g_page);
        make_edit(hwnd, NULL);
        retitle(hwnd);
        return 0;

    case WM_SIZE:
        if (g_edit)
            MoveWindow(g_edit, 0, 0, LOWORD(lParam), HIWORD(lParam), TRUE);
        return 0;

    case WM_SETFOCUS:
        if (g_edit) SetFocus(g_edit);
        return 0;

    case WM_INITMENU:
        /*
         * **WHAT CANNOT BE DONE JUST NOW IS GREYED HERE**, where what
         * cannot be done at all is greyed in the resource - 16.45's
         * split, which this is the first application written here to
         * need both halves of.
         */
        EnableMenuItem((HMENU)wParam, IDM_UNDO, MF_BYCOMMAND |
                       (SendMessage(g_edit, EM_CANUNDO, 0, 0)
                        ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem((HMENU)wParam, IDM_FINDNEXT, MF_BYCOMMAND |
                       (g_find[0] ? MF_ENABLED : MF_GRAYED));
        CheckMenuItem((HMENU)wParam, IDM_WORDWRAP, MF_BYCOMMAND |
                      (g_wrap ? MF_CHECKED : MF_UNCHECKED));
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDM_NEW:
            if (!offer_save(hwnd)) return 0;
            SetWindowText(g_edit, (LPSTR)"");
            SendMessage(g_edit, EM_SETMODIFY, 0, 0);
            g_file[0] = '\0';
            retitle(hwnd);
            return 0;

        case IDM_OPEN: {
            char path[MAXFILE];

            if (!offer_save(hwnd)) return 0;
            path[0] = '\0';
            if (ask_file(hwnd, 0, path)) load(hwnd, path);
            return 0;
        }

        case IDM_SAVE:
            if (*g_file) store(hwnd, g_file);
            else goto saveas;
            return 0;

        case IDM_SAVEAS:
        saveas: {
            char path[MAXFILE];

            path[0] = '\0';
            if (ask_file(hwnd, 1, path)) store(hwnd, path);
            return 0;
        }

        case IDM_EXIT:
            SendMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case IDM_PRINT:
            print_text(hwnd);
            return 0;

        case IDM_PAGESETUP: {
            char cap[16];

            str(19, cap, sizeof cap, "Notepad");
            prt_page_dialog(hwnd, g_inst, "PAGESETUP", 30, 35, cap, &g_page);
            return 0;
        }

        case IDM_PRINTSETUP:
            prt_setup(hwnd);
            return 0;

        /*
         * **FORWARDED RATHER THAN IMPLEMENTED**, because the id IS the
         * message: 768 to 771 are WM_CUT, WM_COPY, WM_PASTE and
         * WM_CLEAR. That is what the real one does and it is why those
         * four went into the EDIT control before this was written.
         */
        case WM_CUT:
        case WM_COPY:
        case WM_PASTE:
        case WM_CLEAR:
            SendMessage(g_edit, wParam, 0, 0);
            return 0;

        case IDM_UNDO:
            SendMessage(g_edit, EM_UNDO, 0, 0);
            return 0;

        case IDM_SELECTALL:
            SendMessage(g_edit, EM_SETSEL, 0, MAKELONG(0, -1));
            return 0;

        case IDM_TIMEDATE:
            insert_timedate();
            return 0;

        case IDM_WORDWRAP: {
            GetWindowText(g_edit, (LPSTR)g_buf, MAXTEXT);
            g_wrap = !g_wrap;
            make_edit(hwnd, g_buf);
            return 0;
        }

        case IDM_FIND:
            if (DialogBox(g_inst, "FINDDLG", hwnd, FindProc))
                find_next(hwnd);
            return 0;

        case IDM_FINDNEXT:
            find_next(hwnd);
            return 0;

        case IDM_CONTENTS:
        case IDM_HELPSEARCH:
        case IDM_HOWTOUSE: {
            char hlp[32];

            str(34, hlp, sizeof hlp, "notepad.hlp");
            WinHelp(hwnd, (LPSTR)hlp, HELP_INDEX, 0L);
            return 0;
        }

        case IDM_ABOUT:
            MessageBox(hwnd,
                       "Notepad\n\nMullion - a clean-room desktop",
                       "About Notepad", MB_OK);
            return 0;
        }
        return DefWindowProc(hwnd, msg, wParam, lParam);

    case WM_CLOSE:
        if (!offer_save(hwnd)) return 0;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        WinHelp(hwnd, (LPSTR)"notepad.hlp", HELP_QUIT, 0L);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    HWND hwnd;
    MSG msg;
    HANDLE accel;

    g_inst = inst;

    if (!prev) {
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = NotepadWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "NOTEPAD");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName  = "NOTEPAD";
        wc.lpszClassName = "Notepad";
        if (!RegisterClass(&wc)) return 0;
    }

    hwnd = CreateWindow("Notepad", "Notepad", WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, 0, 480, 320,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    /*
     * A file named on the command line, which is how File Manager and
     * ShellExecute start an editor - 16.20 made WinExec carry one.
     *
     * **COPIED INTO A NEAR BUFFER FIRST.** `cmdline` is an LPSTR and
     * everything here is the small model, so passing it straight to
     * `load` truncates the pointer - which the compiler says and
     * which would otherwise read whatever is at that offset in DS.
     */
    if (cmdline && *cmdline) {
        char path[MAXFILE];
        int i = 0;

        while (*cmdline == ' ') cmdline++;
        while (cmdline[i] && i < MAXFILE - 1) { path[i] = cmdline[i]; i++; }
        path[i] = '\0';
        if (path[0]) load(hwnd, path);
    }

    accel = LoadAccelerators(inst, "NOTEPAD");
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(hwnd, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return msg.wParam;
}
