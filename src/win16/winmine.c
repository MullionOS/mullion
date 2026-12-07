/*
 * winmine.c - Minesweeper, written here.
 *
 * Milestone 17.4, and the fourth of the applications "A desktop with
 * nothing on it" argues for. Decision 9 means this project can never
 * ship Microsoft's WINMINE.EXE, and Games is one of the three groups
 * in the reference capture.
 *
 * **WHAT IS MEASURED**, and this one has more of it than the three
 * before, because almost everything about Minesweeper is a number:
 *
 *   - the MENU, item for item with its ids, out of its own MENU 500
 *     (`menuscan.py --dump`): Game with New, the three levels, Custom,
 *     Marks, Color, Best Times and Exit, and Help;
 *   - its three DIALOGS, control by control, out of `dlgscan.py
 *     --dump` - Custom Field with Height, Width and Mines, the
 *     type-your-name box, and Fastest Mine Sweepers;
 *   - its STRINGS, out of `nedump -s`, including the two names in its
 *     About box and "%d seconds";
 *   - its ARTWORK SIZES, out of `icoscan.py --bitmaps`: a tile strip
 *     16 by 256, a digit strip 13 by 276 and a face strip 24 by 120,
 *     which is sixteen cells of 16x16, twelve glyphs of 13x23 and five
 *     faces of 24x24;
 *   - the BOARD GEOMETRY, off its own BitBlt arguments with the trace
 *     armed on it: 64 blits in an 8-by-8 grid, cells at x 12, 28, 44
 *     ... and y 55, 71, 87 ..., so the board sits at (12, 55) with a
 *     16-pixel pitch;
 *   - the COUNTER PANEL, off its SetDIBitsToDevice arguments: three
 *     13x23 digits at x 17, 30, 43 and three more at 94, 107, 120, with
 *     the 24x24 face at x 64 - which is exactly centred in the 152-wide
 *     client - and all seven at y 16;
 *   - its WINDOW, 154 by 234 for a beginner board, so the client is
 *     152 by 194 and the rule is `24 + 16w` by `66 + 16h`;
 *   - the three LEVELS, as a table of words in its data segment at
 *     DGROUP offset 0x22 - **10 8 8, 40 16 16, 99 16 30**, which is
 *     (mines, height, width) and whose first entry agrees exactly with
 *     the 64 blits and the 010 on the counter. That agreement is the
 *     control: a table found by searching for three numbers is only
 *     worth something if one of the three was already known;
 *   - and `winmine.ini` with Difficulty, Mines, Height, Width, Xpos,
 *     Ypos, Sound, Mark, Menu, Tick, Color and three Time/Name pairs.
 *
 * **WHAT IS CHOSEN**: the artwork, necessarily - see
 * `tools/mkminebmp.py`, where the tile strip's ORDER is ours and is
 * written down - and the layout of the Custom and Best Times dialogs,
 * which are built from the measured templates through our own dialog
 * base units and therefore come out smaller than 3.11's.
 *
 * **AND Color IS TICKED AND GREYED**, which is the exact statement
 * rather than a convenience: 3.x used it to switch to monochrome
 * artwork on a monochrome display, this system has one palette, so the
 * setting is on and cannot be turned off. Program Manager's Auto
 * Arrange is the same shape and 16.45 is where that was settled.
 */

#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* What the real one's resources say it is                             */
/* ------------------------------------------------------------------ */

#define IDM_NEW          510
#define IDM_BEGINNER     521
#define IDM_INTERMEDIATE 522
#define IDM_EXPERT       523
#define IDM_CUSTOM       524
#define IDM_MARKS        527
#define IDM_BEST         528
#define IDM_COLOR        529
#define IDM_EXIT         512
#define IDM_HELPINDEX    591
#define IDM_HELPSEARCH   593
#define IDM_HELPUSING    594
#define IDM_ABOUT        596

/* Its own dialog control ids, out of dlgscan --dump. */
#define IDD_CUSTOM   100
#define IDC_MINES    143
#define IDC_HEIGHT   141
#define IDC_WIDTH    142
#define IDD_BEST     102
#define IDC_RESET    777
#define IDC_T1       701
#define IDC_N1       702
#define IDC_T2       703
#define IDC_N2       704
#define IDC_T3       705
#define IDC_N3       706
#define IDD_NAME     101
#define IDC_NAME     602
#define IDC_PROMPT   601

/* Its string ids. */
#define S_NAME      1
#define S_HELPFILE  2
#define S_SECONDS   7
#define S_ANON      8
#define S_FAST1     9
#define S_FAST2    10
#define S_FAST3    11
#define S_ABOUT1   12
#define S_ABOUT2   13
#define S_ABOUT3   14

/* ------------------------------------------------------------------ */
/* The measured geometry                                               */
/* ------------------------------------------------------------------ */

#define CELL      16            /* a tile, and the board's pitch       */
#define BOARD_X   12            /* measured: BLT 12 55 16x16           */
#define BOARD_Y   55
#define LED_W     13            /* measured: DIB 17 16 13x23           */
#define LED_H     23
#define LED_Y     16
#define LEFT_LED  17
#define FACE_W    24            /* measured: DIB 64 16 24x24           */
#define FACE_Y    16
#define RIGHT_LED 58            /* the timer's x, back from the right  */

/* client = 24 + 16w by 66 + 16h, which is the 152 by 194 measured. */
#define CLIENT_W(w) (24 + CELL * (w))
#define CLIENT_H(h) (66 + CELL * (h))

#define MAXW 30
#define MAXH 24
#define MINW  8
#define MINH  8

/* The tile strip's order, which is ours - see tools/mkminebmp.py. */
#define T_BLANK  0
#define T_COVER  9
#define T_FLAG  10
#define T_QUERY 11
#define T_MINE  12
#define T_BLAST 13
#define T_WRONG 14
#define T_QPRESS 15

#define F_SMILE 0
#define F_PRESS 1
#define F_OOH   2
#define F_DEAD  3
#define F_WON   4

/*
 * The three levels, (mines, height, width), out of the real one's data
 * segment. Beginner's entry is what the board measurement independently
 * produced, which is why the whole table can be trusted.
 */
static const struct level {
    int mines, h, w;
} LEVELS[3] = { { 10, 8, 8 }, { 40, 16, 16 }, { 99, 16, 30 } };

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/* What is under a square, and what the player has done to it. */
#define SQ_COVER 0
#define SQ_FLAG  1
#define SQ_QUERY 2
#define SQ_OPEN  3

static HINSTANCE g_inst;
static HWND      g_hwnd;
static HBITMAP   g_tiles, g_leds, g_faces;
static const char g_class[] = "Win311Mine";

static char g_mine[MAXH][MAXW];
static char g_mark[MAXH][MAXW];         /* SQ_*                        */
static int  g_w = 8, g_h = 8, g_mines = 10;
static int  g_level = 0;                /* 0..2, or 3 for custom       */
static int  g_marks = 1;                /* the Marks (?) setting       */
static int  g_left, g_time, g_opened;
static int  g_playing, g_over, g_won;
static int  g_face = F_SMILE;
static int  g_pressx = -1, g_pressy = -1;
static int  g_facedown;
static int  g_best[3] = { 999, 999, 999 };
static char g_bestname[3][32];

/* ------------------------------------------------------------------ */
/* Strings                                                             */
/* ------------------------------------------------------------------ */

static const char *str(int id)
{
    static char buf[4][160];
    static int  next;
    char *p = buf[next++ & 3];

    p[0] = 0;
    LoadString(g_inst, id, p, 159);
    return p;
}

/* ------------------------------------------------------------------ */
/* Settings                                                            */
/* ------------------------------------------------------------------ */

/*
 * winmine.ini, under the key names the real one's data segment carries.
 * Its own section is [Minesweeper]; the keys are Difficulty, Height,
 * Width, Mines, Mark, and three Time/Name pairs.
 */
static const char INI[] = "winmine.ini";
static const char SEC[] = "Minesweeper";

static int get_int(const char *key, int def)
{
    return GetPrivateProfileInt(SEC, key, def, INI);
}

static void put_int(const char *key, int v)
{
    char buf[16];

    wsprintf(buf, "%d", v);
    WritePrivateProfileString(SEC, key, buf, INI);
}

static void load_settings(void)
{
    int i;
    char key[12];

    g_level = get_int("Difficulty", 0);
    if (g_level < 0 || g_level > 3) g_level = 0;
    g_marks = get_int("Mark", 1) ? 1 : 0;

    if (g_level == 3) {
        g_h = get_int("Height", 8);
        g_w = get_int("Width", 8);
        g_mines = get_int("Mines", 10);
    }

    for (i = 0; i < 3; i++) {
        wsprintf(key, "Time%d", i + 1);
        g_best[i] = get_int(key, 999);
        wsprintf(key, "Name%d", i + 1);
        GetPrivateProfileString(SEC, key, str(S_ANON),
                                g_bestname[i], sizeof g_bestname[i] - 1,
                                INI);
    }
}

static void save_settings(void)
{
    put_int("Difficulty", g_level);
    put_int("Mark", g_marks);
    if (g_level == 3) {
        put_int("Height", g_h);
        put_int("Width", g_w);
        put_int("Mines", g_mines);
    }
}

static void save_best(int i)
{
    char key[12];

    wsprintf(key, "Time%d", i + 1);
    put_int(key, g_best[i]);
    wsprintf(key, "Name%d", i + 1);
    WritePrivateProfileString(SEC, key, g_bestname[i], INI);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static void blit(HDC hdc, HBITMAP bm, int dx, int dy, int w, int h,
                 int index)
{
    HDC     mem = CreateCompatibleDC(hdc);
    HBITMAP old;

    if (!mem) return;
    old = SelectObject(mem, bm);
    BitBlt(hdc, dx, dy, w, h, mem, 0, index * h, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
}

/* Which tile a square shows, which is the whole of the display rule. */
static int tile_of(int x, int y)
{
    int n, dx, dy;

    if (g_over && !g_won) {
        /* The board is opened up: every mine shows, a flag that was
           wrong is crossed out, and the one that was stepped on is
           the only red square. */
        if (g_mark[y][x] == SQ_FLAG)
            return g_mine[y][x] ? T_FLAG : T_WRONG;
        if (g_mine[y][x])
            return g_mine[y][x] == 2 ? T_BLAST : T_MINE;
    } else if (g_mine[y][x] && g_won && g_mark[y][x] != SQ_OPEN) {
        return T_FLAG;
    }

    switch (g_mark[y][x]) {
    case SQ_FLAG:  return T_FLAG;
    case SQ_QUERY: return (x == g_pressx && y == g_pressy)
                          ? T_QPRESS : T_QUERY;
    case SQ_COVER:
        if (x == g_pressx && y == g_pressy) return T_BLANK;
        return T_COVER;
    }

    n = 0;
    for (dy = -1; dy <= 1; dy++)
        for (dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if (nx < 0 || ny < 0 || nx >= g_w || ny >= g_h) continue;
            if (g_mine[ny][nx]) n++;
        }
    return n;                           /* T_BLANK is zero, 1..8 follow */
}

static void draw_square(HDC hdc, int x, int y)
{
    blit(hdc, g_tiles, BOARD_X + x * CELL, BOARD_Y + y * CELL,
         CELL, CELL, tile_of(x, y));
}

static void draw_counter(HDC hdc, int ox, int v)
{
    int d[3], i, neg = 0;

    if (v < 0) { neg = 1; v = -v; }
    if (v > 999) v = 999;
    d[0] = v / 100; d[1] = (v / 10) % 10; d[2] = v % 10;
    if (neg) d[0] = 11;                 /* the minus glyph              */

    for (i = 0; i < 3; i++)
        blit(hdc, g_leds, ox + i * LED_W, LED_Y, LED_W, LED_H, d[i]);
}

/*
 * The sunken rules around the panel and the board. 3.x drew the chrome
 * around both as a recessed frame; this is a grey line along the top
 * and left and a white one along the bottom and right, which is the
 * same flat two-colour rule the measured chrome uses everywhere else.
 */
static void sink(HDC hdc, int x0, int y0, int x1, int y1)
{
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(128, 128, 128));
    HPEN old = SelectObject(hdc, pen);

    MoveTo(hdc, x0, y1);
    LineTo(hdc, x0, y0);
    LineTo(hdc, x1, y0);
    SelectObject(hdc, old);
    DeleteObject(pen);

    pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    old = SelectObject(hdc, pen);
    MoveTo(hdc, x1, y0);
    LineTo(hdc, x1, y1);
    LineTo(hdc, x0, y1);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

static void paint(HWND hwnd, HDC hdc)
{
    RECT r;
    int  x, y, cw;

    GetClientRect(hwnd, &r);
    cw = r.right;
    FillRect(hdc, &r, GetStockObject(LTGRAY_BRUSH));

    sink(hdc, 9, 13, cw - 10, LED_Y + LED_H + 2);
    sink(hdc, 9, BOARD_Y - 3, cw - 10, BOARD_Y + g_h * CELL + 2);

    draw_counter(hdc, LEFT_LED, g_left);
    draw_counter(hdc, cw - RIGHT_LED, g_time);
    blit(hdc, g_faces, (cw - FACE_W) / 2, FACE_Y, FACE_W, FACE_W,
         g_facedown ? F_PRESS : g_face);

    for (y = 0; y < g_h; y++)
        for (x = 0; x < g_w; x++)
            draw_square(hdc, x, y);
}

static void refresh_square(int x, int y)
{
    RECT r;

    if (x < 0 || y < 0) return;
    r.left   = BOARD_X + x * CELL;
    r.top    = BOARD_Y + y * CELL;
    r.right  = r.left + CELL;
    r.bottom = r.top + CELL;
    InvalidateRect(g_hwnd, &r, FALSE);
}

static void refresh_panel(void)
{
    RECT r;

    GetClientRect(g_hwnd, &r);
    r.top = LED_Y;
    r.bottom = LED_Y + FACE_W;
    InvalidateRect(g_hwnd, &r, FALSE);
}

/* ------------------------------------------------------------------ */
/* The game                                                            */
/* ------------------------------------------------------------------ */

static void resize(void)
{
    RECT r;

    r.left = 0; r.top = 0;
    r.right = CLIENT_W(g_w); r.bottom = CLIENT_H(g_h);
    AdjustWindowRect(&r, GetWindowLong(g_hwnd, GWL_STYLE), TRUE);
    SetWindowPos(g_hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER);
    InvalidateRect(g_hwnd, NULL, TRUE);
}

static void new_game(void)
{
    int x, y, placed = 0;

    for (y = 0; y < g_h; y++)
        for (x = 0; x < g_w; x++) {
            g_mine[y][x] = 0;
            g_mark[y][x] = SQ_COVER;
        }

    if (g_mines > g_w * g_h - 1) g_mines = g_w * g_h - 1;
    while (placed < g_mines) {
        x = rand() % g_w;
        y = rand() % g_h;
        if (g_mine[y][x]) continue;
        g_mine[y][x] = 1;
        placed++;
    }

    g_left = g_mines;
    g_time = 0;
    g_opened = 0;
    g_playing = 0;
    g_over = g_won = 0;
    g_face = F_SMILE;
    g_pressx = g_pressy = -1;
    KillTimer(g_hwnd, 1);
    InvalidateRect(g_hwnd, NULL, TRUE);
}

static int neighbours(int x, int y)
{
    int n = 0, dx, dy;

    for (dy = -1; dy <= 1; dy++)
        for (dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if (nx < 0 || ny < 0 || nx >= g_w || ny >= g_h) continue;
            if (g_mine[ny][nx]) n++;
        }
    return n;
}

/*
 * Opening an empty square opens its neighbours, and theirs. A QUEUE
 * rather than recursion, for the reason `shape.c`'s flood fill gives:
 * one C frame per square is not available on a 30 by 24 board inside a
 * Win16 task's stack.
 */
static void open_square(int x, int y)
{
    static int qx[MAXW * MAXH], qy[MAXW * MAXH];
    int head = 0, tail = 0;

    if (g_mark[y][x] == SQ_FLAG || g_mark[y][x] == SQ_OPEN) return;

    qx[tail] = x; qy[tail] = y; tail++;
    while (head < tail) {
        int cx = qx[head], cy = qy[head], dx, dy;
        head++;

        if (g_mark[cy][cx] == SQ_OPEN || g_mark[cy][cx] == SQ_FLAG)
            continue;
        g_mark[cy][cx] = SQ_OPEN;
        g_opened++;
        refresh_square(cx, cy);
        if (neighbours(cx, cy)) continue;

        for (dy = -1; dy <= 1; dy++)
            for (dx = -1; dx <= 1; dx++) {
                int nx = cx + dx, ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= g_w || ny >= g_h) continue;
                if (g_mark[ny][nx] != SQ_COVER) continue;
                if (tail < MAXW * MAXH) {
                    qx[tail] = nx; qy[tail] = ny; tail++;
                }
            }
    }
}

BOOL FAR PASCAL _export NameProc(HWND, unsigned, WPARAM, LPARAM);

static void finish(int won)
{
    g_over = 1;
    g_won = won;
    g_playing = 0;
    g_face = won ? F_WON : F_DEAD;
    KillTimer(g_hwnd, 1);
    if (won) g_left = 0;
    InvalidateRect(g_hwnd, NULL, TRUE);

    if (won && g_level < 3 && g_time < g_best[g_level]) {
        g_best[g_level] = g_time;
        lstrcpy(g_bestname[g_level], str(S_ANON));
        DialogBox(g_inst, MAKEINTRESOURCE(IDD_NAME), g_hwnd,
                  NameProc);
        save_best(g_level);
    }
}

static void reveal(int x, int y)
{
    if (g_over) return;
    if (g_mark[y][x] != SQ_COVER && g_mark[y][x] != SQ_QUERY) return;

    if (!g_playing) {
        g_playing = 1;
        SetTimer(g_hwnd, 1, 1000, NULL);
    }

    if (g_mine[y][x]) {
        g_mine[y][x] = 2;               /* the one that was stepped on */
        finish(0);
        return;
    }
    open_square(x, y);
    if (g_opened == g_w * g_h - g_mines) finish(1);
}

static void cycle_mark(int x, int y)
{
    if (g_over) return;

    switch (g_mark[y][x]) {
    case SQ_COVER:
        g_mark[y][x] = SQ_FLAG;
        g_left--;
        break;
    case SQ_FLAG:
        g_mark[y][x] = g_marks ? SQ_QUERY : SQ_COVER;
        g_left++;
        break;
    case SQ_QUERY:
        g_mark[y][x] = SQ_COVER;
        break;
    default:
        return;
    }
    refresh_square(x, y);
    refresh_panel();
}

static int hit(int px, int py, int *x, int *y)
{
    *x = (px - BOARD_X) / CELL;
    *y = (py - BOARD_Y) / CELL;
    if (px < BOARD_X || py < BOARD_Y) return 0;
    return *x >= 0 && *y >= 0 && *x < g_w && *y < g_h;
}

static int on_face(HWND hwnd, int px, int py)
{
    RECT r;

    GetClientRect(hwnd, &r);
    return px >= (r.right - FACE_W) / 2
        && px <  (r.right + FACE_W) / 2
        && py >= FACE_Y && py < FACE_Y + FACE_W;
}

/* ------------------------------------------------------------------ */
/* The dialogs                                                         */
/* ------------------------------------------------------------------ */

BOOL FAR PASCAL _export CustomProc(HWND dlg, unsigned msg,
                                   WPARAM wParam, LPARAM lParam)
{
    int h, w, m;

    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemInt(dlg, IDC_HEIGHT, g_h, FALSE);
        SetDlgItemInt(dlg, IDC_WIDTH, g_w, FALSE);
        SetDlgItemInt(dlg, IDC_MINES, g_mines, FALSE);
        return TRUE;

    case WM_COMMAND:
        if (wParam != IDOK && wParam != IDCANCEL) return FALSE;
        if (wParam == IDOK) {
            h = (int)GetDlgItemInt(dlg, IDC_HEIGHT, NULL, FALSE);
            w = (int)GetDlgItemInt(dlg, IDC_WIDTH, NULL, FALSE);
            m = (int)GetDlgItemInt(dlg, IDC_MINES, NULL, FALSE);
            if (h < MINH) h = MINH;
            if (h > MAXH) h = MAXH;
            if (w < MINW) w = MINW;
            if (w > MAXW) w = MAXW;
            if (m < 1) m = 1;
            if (m > h * w - 1) m = h * w - 1;
            g_h = h; g_w = w; g_mines = m;
            g_level = 3;
        }
        EndDialog(dlg, wParam == IDOK);
        return TRUE;
    }
    return FALSE;
}

BOOL FAR PASCAL _export BestProc(HWND dlg, unsigned msg,
                                 WPARAM wParam, LPARAM lParam)
{
    static const int tid[3] = { IDC_T1, IDC_T2, IDC_T3 };
    static const int nid[3] = { IDC_N1, IDC_N2, IDC_N3 };
    char buf[48];
    int  i;

    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
    show:
        for (i = 0; i < 3; i++) {
            wsprintf(buf, str(S_SECONDS), g_best[i]);
            SetDlgItemText(dlg, tid[i], buf);
            SetDlgItemText(dlg, nid[i], g_bestname[i]);
        }
        return TRUE;

    case WM_COMMAND:
        if (wParam == IDC_RESET) {
            for (i = 0; i < 3; i++) {
                g_best[i] = 999;
                lstrcpy(g_bestname[i], str(S_ANON));
                save_best(i);
            }
            goto show;
        }
        if (wParam == IDOK || wParam == IDCANCEL) {
            EndDialog(dlg, 0);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

BOOL FAR PASCAL _export NameProc(HWND dlg, unsigned msg,
                                 WPARAM wParam, LPARAM lParam)
{
    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, IDC_PROMPT,
                       str(S_FAST1 + (g_level < 3 ? g_level : 0)));
        SetDlgItemText(dlg, IDC_NAME, g_bestname[g_level]);
        return TRUE;

    case WM_COMMAND:
        if (wParam != IDOK && wParam != IDCANCEL) return FALSE;
        GetDlgItemText(dlg, IDC_NAME, g_bestname[g_level],
                       sizeof g_bestname[0] - 1);
        if (!g_bestname[g_level][0])
            lstrcpy(g_bestname[g_level], str(S_ANON));
        EndDialog(dlg, 0);
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

static void set_level(int n)
{
    g_level = n;
    g_h = LEVELS[n].h;
    g_w = LEVELS[n].w;
    g_mines = LEVELS[n].mines;
    resize();
    new_game();
}

long FAR PASCAL _export MineWndProc(HWND hwnd, unsigned msg,
                                    WPARAM wParam, LPARAM lParam)
{
    PAINTSTRUCT ps;
    HDC  hdc;
    HMENU m;
    int  x, y, px, py;

    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        return 0;

    case WM_PAINT:
        hdc = BeginPaint(hwnd, &ps);
        paint(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;

    case WM_TIMER:
        if (g_playing && g_time < 999) {
            g_time++;
            refresh_panel();
        }
        return 0;

    case WM_LBUTTONDOWN:
        px = LOWORD(lParam); py = HIWORD(lParam);
        SetCapture(hwnd);
        if (on_face(hwnd, px, py)) {
            g_facedown = 1;
            refresh_panel();
            return 0;
        }
        if (!g_over && hit(px, py, &x, &y)) {
            g_pressx = x; g_pressy = y;
            g_face = F_OOH;
            refresh_square(x, y);
            refresh_panel();
        }
        return 0;

    case WM_MOUSEMOVE:
        if (GetCapture() != hwnd || g_facedown || g_over) return 0;
        if (g_pressx < 0) return 0;
        px = LOWORD(lParam); py = HIWORD(lParam);
        if (!hit(px, py, &x, &y) || x != g_pressx || y != g_pressy) {
            int ox = g_pressx, oy = g_pressy;
            g_pressx = g_pressy = -1;
            refresh_square(ox, oy);
        }
        return 0;

    case WM_LBUTTONUP:
        px = LOWORD(lParam); py = HIWORD(lParam);
        ReleaseCapture();
        if (g_facedown) {
            g_facedown = 0;
            if (on_face(hwnd, px, py)) new_game();
            else refresh_panel();
            return 0;
        }
        x = g_pressx; y = g_pressy;
        g_pressx = g_pressy = -1;
        if (!g_over) {
            g_face = F_SMILE;
            refresh_panel();
        }
        if (x >= 0 && hit(px, py, &px, &py) && px == x && py == y)
            reveal(x, y);
        return 0;

    case WM_RBUTTONDOWN:
        if (hit(LOWORD(lParam), HIWORD(lParam), &x, &y))
            cycle_mark(x, y);
        return 0;

    case WM_INITMENU:
        m = (HMENU)wParam;
        CheckMenuItem(m, IDM_BEGINNER, MF_BYCOMMAND
                      | (g_level == 0 ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(m, IDM_INTERMEDIATE, MF_BYCOMMAND
                      | (g_level == 1 ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(m, IDM_EXPERT, MF_BYCOMMAND
                      | (g_level == 2 ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(m, IDM_CUSTOM, MF_BYCOMMAND
                      | (g_level == 3 ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(m, IDM_MARKS, MF_BYCOMMAND
                      | (g_marks ? MF_CHECKED : MF_UNCHECKED));
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDM_NEW:          new_game(); break;
        case IDM_BEGINNER:     set_level(0); break;
        case IDM_INTERMEDIATE: set_level(1); break;
        case IDM_EXPERT:       set_level(2); break;
        case IDM_CUSTOM:
            if (DialogBox(g_inst, MAKEINTRESOURCE(IDD_CUSTOM), hwnd,
                          CustomProc)) {
                resize();
                new_game();
            }
            break;
        case IDM_MARKS:
            g_marks = !g_marks;
            break;
        case IDM_BEST:
            DialogBox(g_inst, MAKEINTRESOURCE(IDD_BEST), hwnd,
                      BestProc);
            break;
        case IDM_ABOUT: {
            char buf[200];

            wsprintf(buf, "%s\r\n%s", (LPSTR)str(S_ABOUT1),
                     (LPSTR)str(S_ABOUT2));
            MessageBox(hwnd, buf, str(S_ABOUT3), MB_OK);
            break;
        }
        case IDM_HELPINDEX:
        case IDM_HELPSEARCH:
        case IDM_HELPUSING:
            WinHelp(hwnd, str(S_HELPFILE), HELP_INDEX, 0L);
            break;
        case IDM_EXIT:
            DestroyWindow(hwnd);
            break;
        }
        return 0;

    case WM_DESTROY:
        save_settings();
        WinHelp(hwnd, str(S_HELPFILE), HELP_QUIT, 0L);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show_)
{
    WNDCLASS wc;
    HWND     hwnd;
    MSG      msg;
    HACCEL   accel;
    RECT     r;

    (void)cmdline;
    g_inst = inst;
    srand((unsigned)GetTickCount());

    if (!prev) {
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = MineWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, MAKEINTRESOURCE(1));
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(LTGRAY_BRUSH);
        wc.lpszMenuName  = MAKEINTRESOURCE(500);
        wc.lpszClassName = g_class;
        if (!RegisterClass(&wc)) return 0;
    }

    load_settings();
    if (g_level < 3) {
        g_h = LEVELS[g_level].h;
        g_w = LEVELS[g_level].w;
        g_mines = LEVELS[g_level].mines;
    }

    r.left = 0; r.top = 0;
    r.right = CLIENT_W(g_w); r.bottom = CLIENT_H(g_h);
    AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU
                         | WS_MINIMIZEBOX, TRUE);

    hwnd = CreateWindow(g_class, str(S_NAME),
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU
                        | WS_MINIMIZEBOX,
                        CW_USEDEFAULT, 0,
                        r.right - r.left, r.bottom - r.top,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;

    g_tiles = LoadBitmap(inst, MAKEINTRESOURCE(410));
    g_leds  = LoadBitmap(inst, MAKEINTRESOURCE(420));
    g_faces = LoadBitmap(inst, MAKEINTRESOURCE(430));

    new_game();
    ShowWindow(hwnd, show_);
    UpdateWindow(hwnd);

    accel = LoadAccelerators(inst, MAKEINTRESOURCE(501));
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(hwnd, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    if (g_tiles) DeleteObject(g_tiles);
    if (g_leds)  DeleteObject(g_leds);
    if (g_faces) DeleteObject(g_faces);
    return msg.wParam;
}
