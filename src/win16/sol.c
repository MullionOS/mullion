/*
 * sol.c - Solitaire, written here.
 *
 * Milestone 17.5, and the last of the five applications 17.1 names.
 * Decision 9 means this project can never ship Microsoft's SOL.EXE -
 * nor CARDS.DLL, which is where its deck lives - and Games is one of
 * the three groups in the reference capture.
 *
 * **WHAT IS MEASURED.** The menu and the two dialogs out of SOL.EXE's
 * own resources, the card out of CARDS.DLL's, and the TABLE out of a
 * capture this repository already held:
 *
 *   - the MENU, item for item with its ids, out of `menuscan.py
 *     --dump`: Game with Deal, Undo, Deck, Options and Exit, and Help;
 *   - its two DIALOGS control by control, out of `dlgscan.py --dump` -
 *     Select Card Back, which is twelve 26 by 42 buttons in two rows
 *     of six, and Options, which is Draw One or Three, three scoring
 *     modes and four tick boxes;
 *   - its STRINGS, including `Score: `, `Time: `, `Bonus: ` and the
 *     three keys it keeps in its INI file - Back, Options and Bitmap -
 *     plus `iCurrency` and `sCurrency` from `[intl]`, which is the
 *     third application to read that section after File Manager and
 *     the Calculator;
 *   - **A CARD IS 71 BY 96**, out of `icoscan.py --bitmaps` over
 *     CARDS.DLL, where all 74 bitmaps are that size;
 *   - and the TABLE out of `docs/screenshots/16-sol.png`, which is the
 *     real SOL.EXE dealt on this kernel in 16.15. The green is
 *     RGB(0,128,0); the client is 585 by 384; there are **seven
 *     columns at x = 11 + 82i**, with the stock and the waste in the
 *     first two and the four foundations in the last four; the top row
 *     is at y 5 and the tableau at y 107; and a face-down card in a
 *     tableau pile overlaps the one below it by **3**.
 *
 * **WHAT IS CHOSEN**, and recorded in "Fidelity: still unverified"
 * rather than presented as fact: the FACE-UP overlap in a tableau
 * pile, because no pile in that capture has two face-up cards in it,
 * so the one number the picture could not settle is the one a played
 * game shows most. And the artwork, necessarily - see
 * `tools/mkcards.py`, where the court cards are named as a deviation.
 *
 * **AND THE CAPTURE IS A BETTER INSTRUMENT HERE THAN IT WAS FOR THE
 * CLOCK**, which is worth saying because 17.1 recorded the opposite.
 * A capture of the real Clock measures OUR font, because CLOCK lays
 * its digits out from `GetTextMetrics`. Solitaire's table is laid out
 * from the size of a CARD, which is a bitmap in a resource rather than
 * anything this kernel supplies - so the pile positions in that
 * picture are 1993's own numbers.
 */

#include <windows.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* What the real one's resources say it is                             */
/* ------------------------------------------------------------------ */

#define IDM_DEAL        1000
#define IDM_UNDO        1001
#define IDM_DECK        1002
#define IDM_OPTIONS     1003
#define IDM_EXIT        1004
#define IDM_ABOUT       2000
#define IDM_HELPINDEX   0xFFFF
#define IDM_HELPSEARCH  33
#define IDM_HELPUSING   0xFFFC

/* Its own dialog control ids. */
#define IDD_DECK      100
#define IDC_BACK0      54              /* the real one's first back    */
#define IDD_OPTIONS   101
#define IDC_DRAW1     300
#define IDC_DRAW3     301
#define IDC_STANDARD  302
#define IDC_VEGAS     303
#define IDC_NOSCORE   304
#define IDC_TIMED     305
#define IDC_STATUS    306
#define IDC_OUTLINE   307
#define IDC_KEEP      308

/* Its string ids. */
#define S_NAME     100
#define S_SCORE    101
#define S_TIME     102
#define S_ABOUT    108
#define S_HELPFILE 105
#define S_ABOUTT   109
#define S_WON      110

/* ------------------------------------------------------------------ */
/* The measured table                                                  */
/* ------------------------------------------------------------------ */

#define CARD_W   71                     /* measured out of CARDS.DLL   */
#define CARD_H   96
#define COL_X0   11                     /* measured off 16-sol.png     */
#define COL_DX   82
#define TOP_Y     5
#define TAB_Y   107
#define DOWN_DY   3                     /* measured: a 7-card pile is  */
                                        /* 114 tall, so 6*3 + 96       */
/*
 * CHOSEN, and the one number the capture could not settle: no tableau
 * pile in it has two face-up cards. Fifteen is what the real one looks
 * like and is recorded as unverified rather than as a measurement.
 */
#define UP_DY    15

#define CLIENT_W 585
#define CLIENT_H 384
#define STATUS_H  14

#define NPILE 13                        /* 7 tableau, 4 foundation,    */
#define P_TAB 0                         /*   stock and waste           */
#define P_FND 7
#define P_STOCK 11
#define P_WASTE 12

#define MAXCARDS 52

/* A card is suit * 13 + rank, rank 0 being the ace. */
#define SUIT(c) ((c) / 13)
#define RANK(c) ((c) % 13)
#define RED(c)  (SUIT(c) == 1 || SUIT(c) == 2)

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

static HINSTANCE g_inst;
static HWND      g_hwnd;
static HBITMAP   g_faces, g_backs;
static HBRUSH    g_table;
static const char g_class[] = "Win311Sol";

struct pile {
    char n;
    char card[MAXCARDS];
    char up[MAXCARDS];
};

static struct pile g_p[NPILE];
static struct pile g_save[NPILE];       /* one level of undo           */
static long  g_savescore;
static int   g_canundo;

static int  g_draw3, g_scoring, g_timed, g_statusbar, g_outline, g_keep;
static int  g_back;                     /* which card back            */
static long g_score;
static int  g_time, g_running, g_won;
static int  g_passes;                   /* times through the stock    */

/* The drag. */
static int  g_drag = -1;                /* pile being dragged from    */
static int  g_dragat;                   /* first card of the run      */
static int  g_dx, g_dy;                 /* grab offset inside a card  */
static int  g_mx, g_my;                 /* where it is now            */
static int  g_moved;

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
/* Settings, under the real one's own key names                        */
/* ------------------------------------------------------------------ */

static const char INI[] = "sol.ini";
static const char SEC[] = "Solitaire";

static void load_settings(void)
{
    int opt = GetPrivateProfileInt(SEC, "Options", 0, INI);

    g_back      = GetPrivateProfileInt(SEC, "Back", 0, INI);
    if (g_back < 0 || g_back > 5) g_back = 0;

    /*
     * The real one packs its Options into one integer and which bit is
     * which is not in anything on hand, so this packs its own - the
     * key NAME is measured and the layout is ours, which is 16.17's
     * position on the inside of an HDROP.
     */
    g_draw3     = (opt >> 0) & 1;
    g_scoring   = (opt >> 1) & 3;
    g_timed     = (opt >> 3) & 1;
    g_statusbar = (opt >> 4) & 1;
    g_outline   = (opt >> 5) & 1;
    g_keep      = (opt >> 6) & 1;
    if (!opt) { g_statusbar = 1; g_keep = 1; }
    if (g_scoring > 2) g_scoring = 0;
}

static void save_settings(void)
{
    char buf[24];
    int  opt = g_draw3 | (g_scoring << 1) | (g_timed << 3)
             | (g_statusbar << 4) | (g_outline << 5) | (g_keep << 6);

    wsprintf(buf, "%d", opt);
    WritePrivateProfileString(SEC, "Options", buf, INI);
    wsprintf(buf, "%d", g_back);
    WritePrivateProfileString(SEC, "Back", buf, INI);
}

/* ------------------------------------------------------------------ */
/* Where a pile is                                                     */
/* ------------------------------------------------------------------ */

static void pile_origin(int p, int *x, int *y)
{
    if (p == P_STOCK)      { *x = COL_X0;               *y = TOP_Y; }
    else if (p == P_WASTE) { *x = COL_X0 + COL_DX;      *y = TOP_Y; }
    else if (p >= P_FND)   { *x = COL_X0 + COL_DX * (3 + p - P_FND);
                             *y = TOP_Y; }
    else                   { *x = COL_X0 + COL_DX * p;  *y = TAB_Y; }
}

/*
 * Where card `i` of pile `p` sits, which is the whole of the layout
 * and is asked by the paint, the hit test and the drag alike - the
 * rule `lb_cell` has in listbox.c and `bar_rect` in scroll.c.
 */
static void card_at(int p, int i, int *x, int *y)
{
    int ox, oy, k;

    pile_origin(p, &ox, &oy);

    /*
     * **THE FOUNDATIONS AND THE STOCK SQUARE UP; THE WASTE DOES NOT**,
     * and the first version of this tested `p >= P_FND` - which is
     * true of the waste as well, that being pile 12. So every card in
     * the waste was drawn at the same point, one exactly on top of
     * another, and a turn of three looked like a turn of one. The
     * picture is what said so: five stock clicks and one card.
     */
    if (p >= P_FND && p <= P_STOCK) { *x = ox; *y = oy; return; }

    if (p == P_WASTE) {
        /*
         * The waste fans the last three sideways, so the first of them
         * is `n - 3` - and that is a FLOOR rather than a subtraction:
         * with fewer than three cards there is nothing to fan from and
         * the base is zero. Without the clamp a single card sits two
         * steps along from where the pile is.
         */
        k = g_p[p].n - 3;
        if (k < 0) k = 0;
        k = i - k;
        if (k < 0) k = 0;
        *x = ox + k * (CARD_W / 4);
        *y = oy;
        return;
    }
    oy = TAB_Y;
    for (k = 0; k < i; k++)
        oy += g_p[p].up[k] ? UP_DY : DOWN_DY;
    *x = ox;
    *y = oy;
}

/* ------------------------------------------------------------------ */
/* Dealing                                                             */
/* ------------------------------------------------------------------ */

static void push(int p, int c, int up)
{
    g_p[p].card[(int)g_p[p].n] = (char)c;
    g_p[p].up[(int)g_p[p].n] = (char)up;
    g_p[p].n++;
}

static void deal(void)
{
    int deck[MAXCARDS], i, j, t, p;

    for (i = 0; i < NPILE; i++) g_p[i].n = 0;
    for (i = 0; i < MAXCARDS; i++) deck[i] = i;
    for (i = MAXCARDS - 1; i > 0; i--) {
        j = rand() % (i + 1);
        t = deck[i]; deck[i] = deck[j]; deck[j] = t;
    }

    t = 0;
    for (p = 0; p < 7; p++)
        for (i = 0; i <= p; i++)
            push(P_TAB + p, deck[t++], i == p);
    while (t < MAXCARDS)
        push(P_STOCK, deck[t++], 0);

    g_score = (g_scoring == 1) ? -52 : 0;   /* Vegas buys the deck     */
    g_time = 0;
    g_won = 0;
    g_passes = 0;
    g_canundo = 0;
    g_drag = -1;
    g_running = 0;
    KillTimer(g_hwnd, 1);
    InvalidateRect(g_hwnd, NULL, TRUE);
}

static void remember(void)
{
    int i;

    for (i = 0; i < NPILE; i++) g_save[i] = g_p[i];
    g_savescore = g_score;
    g_canundo = 1;
}

static void score(int n)
{
    if (g_scoring == 2) return;             /* None                    */
    if (g_scoring == 1 && n > 0) n = 5;     /* Vegas pays per card     */
    g_score += n;
    if (g_scoring == 0 && g_score < 0) g_score = 0;
}

static void started(void)
{
    if (g_running) return;
    g_running = 1;
    SetTimer(g_hwnd, 1, 1000, NULL);
}

/* ------------------------------------------------------------------ */
/* The rules                                                           */
/* ------------------------------------------------------------------ */

static int can_stack(int dst, int c)
{
    struct pile *d = &g_p[dst];
    int top;

    if (dst >= P_FND && dst < P_STOCK) {
        if (!d->n) return RANK(c) == 0;
        top = d->card[d->n - 1];
        return SUIT(top) == SUIT(c) && RANK(c) == RANK(top) + 1;
    }
    if (dst < 7) {
        if (!d->n) return RANK(c) == 12;    /* only a king on a space  */
        top = d->card[d->n - 1];
        if (!d->up[d->n - 1]) return 0;
        return RED(top) != RED(c) && RANK(c) == RANK(top) - 1;
    }
    return 0;
}

/* A run picked up from a tableau has to be a valid sequence already. */
static int run_ok(int p, int at)
{
    int i;

    if (p != P_WASTE && p < 7) {
        for (i = at; i < g_p[p].n; i++) {
            if (!g_p[p].up[i]) return 0;
            if (i > at && !(RED(g_p[p].card[i - 1]) != RED(g_p[p].card[i])
                            && RANK(g_p[p].card[i])
                               == RANK(g_p[p].card[i - 1]) - 1))
                return 0;
        }
        return 1;
    }
    return at == g_p[p].n - 1;              /* one card off the waste  */
}

static void turn_top(int p)
{
    if (p < 7 && g_p[p].n && !g_p[p].up[g_p[p].n - 1]) {
        g_p[p].up[g_p[p].n - 1] = 1;
        score(5);
    }
}

static void move_run(int from, int at, int to)
{
    int i, n = g_p[from].n - at;

    for (i = 0; i < n; i++)
        push(to, g_p[from].card[at + i], 1);
    g_p[from].n = (char)at;

    if (to >= P_FND && to < P_STOCK)       score(from == P_WASTE ? 10 : 10);
    else if (from == P_WASTE)              score(5);
    else if (from >= P_FND && from < P_STOCK) score(-15);

    turn_top(from);
    InvalidateRect(g_hwnd, NULL, TRUE);
}

static int won(void)
{
    int i;

    for (i = P_FND; i < P_FND + 4; i++)
        if (g_p[i].n != 13) return 0;
    return 1;
}

static void check_won(void)
{
    if (!won() || g_won) return;
    g_won = 1;
    g_running = 0;
    KillTimer(g_hwnd, 1);
    InvalidateRect(g_hwnd, NULL, TRUE);
    UpdateWindow(g_hwnd);
    MessageBox(g_hwnd, str(S_WON), str(S_NAME), MB_OK);
}

static void turn_stock(void)
{
    int i, n;

    started();
    remember();
    if (!g_p[P_STOCK].n) {
        /* Round again: the waste goes back face down, in order. */
        n = g_p[P_WASTE].n;
        for (i = n - 1; i >= 0; i--)
            push(P_STOCK, g_p[P_WASTE].card[i], 0);
        g_p[P_WASTE].n = 0;
        g_passes++;
        if (g_scoring == 0 && (!g_draw3 || g_passes > 3))
            score(g_draw3 ? -20 : -100);
        InvalidateRect(g_hwnd, NULL, TRUE);
        return;
    }
    n = g_draw3 ? 3 : 1;
    while (n-- && g_p[P_STOCK].n) {
        i = g_p[P_STOCK].n - 1;
        push(P_WASTE, g_p[P_STOCK].card[i], 1);
        g_p[P_STOCK].n--;
    }
    InvalidateRect(g_hwnd, NULL, TRUE);
}

/* Double click: away to a foundation if it will go. */
static int to_foundation(int p)
{
    int c, f;

    if (!g_p[p].n || !g_p[p].up[g_p[p].n - 1]) return 0;
    c = g_p[p].card[g_p[p].n - 1];
    for (f = P_FND; f < P_FND + 4; f++) {
        if (can_stack(f, c)) {
            started();
            remember();
            move_run(p, g_p[p].n - 1, f);
            check_won();
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static void card_blit(HDC hdc, HDC mem, int x, int y, int index)
{
    BitBlt(hdc, x, y, CARD_W, CARD_H, mem, 0, index * CARD_H, SRCCOPY);
}

static void outline(HDC hdc, int x, int y)
{
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    HPEN old = SelectObject(hdc, pen);
    HBRUSH ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    Rectangle(hdc, x, y, x + CARD_W, y + CARD_H);
    SelectObject(hdc, ob);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

static void paint(HWND hwnd, HDC hdc)
{
    HDC   fmem = CreateCompatibleDC(hdc);
    HDC   bmem = CreateCompatibleDC(hdc);
    HBITMAP of = NULL, ob = NULL;
    RECT  r, s;
    char  buf[80];
    int   p, i, x, y, n;

    GetClientRect(hwnd, &r);
    s = r;
    s.bottom = r.bottom - (g_statusbar ? STATUS_H : 0);
    FillRect(hdc, &s, g_table);

    if (fmem) of = SelectObject(fmem, g_faces);
    if (bmem) ob = SelectObject(bmem, g_backs);

    for (p = 0; p < NPILE; p++) {
        n = g_p[p].n;
        if (p == P_STOCK) {
            pile_origin(p, &x, &y);
            if (n) card_blit(hdc, bmem, x, y, g_back);
            else   outline(hdc, x, y);
            continue;
        }
        if (p >= P_FND && p < P_STOCK && !n) {
            pile_origin(p, &x, &y);
            outline(hdc, x, y);
            continue;
        }
        for (i = 0; i < n; i++) {
            if (g_drag == p && i >= g_dragat) break;
            card_at(p, i, &x, &y);
            if (g_p[p].up[i]) card_blit(hdc, fmem, x, y, g_p[p].card[i]);
            else              card_blit(hdc, bmem, x, y, g_back);
        }
    }

    /* The cards in hand, last so that they are on top of everything. */
    if (g_drag >= 0) {
        for (i = g_dragat; i < g_p[g_drag].n; i++) {
            x = g_mx - g_dx;
            y = g_my - g_dy + (i - g_dragat) * UP_DY;
            if (g_outline) outline(hdc, x, y);
            else card_blit(hdc, fmem, x, y, g_p[g_drag].card[i]);
        }
    }

    if (of) SelectObject(fmem, of);
    if (ob) SelectObject(bmem, ob);
    if (fmem) DeleteDC(fmem);
    if (bmem) DeleteDC(bmem);

    if (g_statusbar) {
        s = r;
        s.top = r.bottom - STATUS_H;
        FillRect(hdc, &s, GetStockObject(LTGRAY_BRUSH));
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(0, 0, 0));
        if (g_scoring == 2)
            wsprintf(buf, "%s%d", (LPSTR)str(S_TIME), g_time);
        else
            wsprintf(buf, "%s%ld    %s%d", (LPSTR)str(S_SCORE), g_score,
                     (LPSTR)str(S_TIME), g_time);
        TextOut(hdc, r.right - 200, r.bottom - STATUS_H + 1,
                buf, lstrlen(buf));
    }
}

/* ------------------------------------------------------------------ */
/* The hit test                                                        */
/* ------------------------------------------------------------------ */

/* Which pile and which card a point is on, topmost first. */
static int hit(int px, int py, int *index)
{
    int p, i, x, y;

    for (p = NPILE - 1; p >= 0; p--) {
        for (i = g_p[p].n - 1; i >= 0; i--) {
            card_at(p, i, &x, &y);
            if (px >= x && px < x + CARD_W
                && py >= y && py < y + CARD_H) {
                *index = i;
                return p;
            }
        }
        if (!g_p[p].n) {
            pile_origin(p, &x, &y);
            if (px >= x && px < x + CARD_W
                && py >= y && py < y + CARD_H) {
                *index = -1;
                return p;
            }
        }
    }
    return -1;
}

static void drop(int px, int py)
{
    int p, i, x, y, best = -1;

    /* Where the dragged card's own top left ended up. */
    x = px - g_dx;
    y = py - g_dy;

    for (p = 0; p < P_STOCK; p++) {
        int ox, oy, i2;

        if (g_p[p].n) {
            card_at(p, g_p[p].n - 1, &ox, &oy);
        } else {
            pile_origin(p, &ox, &oy);
        }
        /* Overlapping by any part is enough, which is what a person
           means by dropping a card on a pile. */
        if (x + CARD_W > ox && x < ox + CARD_W
            && y + CARD_H > oy && y < oy + CARD_H) {
            i2 = g_p[g_drag].card[g_dragat];
            if (p != g_drag && can_stack(p, i2)) { best = p; break; }
        }
    }

    if (best >= 0) {
        move_run(g_drag, g_dragat, best);
        g_drag = -1;
        check_won();
        return;
    }
    i = g_drag;
    g_drag = -1;
    (void)i;
    InvalidateRect(g_hwnd, NULL, TRUE);
}

/* ------------------------------------------------------------------ */
/* The dialogs                                                         */
/* ------------------------------------------------------------------ */

BOOL FAR PASCAL _export DeckProc(HWND dlg, unsigned msg,
                                 WPARAM wParam, LPARAM lParam)
{
    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
        CheckRadioButton(dlg, IDC_BACK0, IDC_BACK0 + 5,
                         IDC_BACK0 + g_back);
        return TRUE;

    case WM_COMMAND:
        if (wParam >= IDC_BACK0 && wParam <= IDC_BACK0 + 5) {
            CheckRadioButton(dlg, IDC_BACK0, IDC_BACK0 + 5, (int)wParam);
            return TRUE;
        }
        if (wParam == IDOK) {
            int i;
            for (i = 0; i < 6; i++)
                if (IsDlgButtonChecked(dlg, IDC_BACK0 + i)) g_back = i;
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        return FALSE;
    }
    return FALSE;
}

BOOL FAR PASCAL _export OptionsProc(HWND dlg, unsigned msg,
                                    WPARAM wParam, LPARAM lParam)
{
    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
        CheckRadioButton(dlg, IDC_DRAW1, IDC_DRAW3,
                         g_draw3 ? IDC_DRAW3 : IDC_DRAW1);
        CheckRadioButton(dlg, IDC_STANDARD, IDC_NOSCORE,
                         IDC_STANDARD + g_scoring);
        CheckDlgButton(dlg, IDC_TIMED, g_timed);
        CheckDlgButton(dlg, IDC_STATUS, g_statusbar);
        CheckDlgButton(dlg, IDC_OUTLINE, g_outline);
        CheckDlgButton(dlg, IDC_KEEP, g_keep);
        return TRUE;

    case WM_COMMAND:
        if (wParam == IDOK) {
            g_draw3 = IsDlgButtonChecked(dlg, IDC_DRAW3) ? 1 : 0;
            g_scoring = IsDlgButtonChecked(dlg, IDC_VEGAS) ? 1
                      : IsDlgButtonChecked(dlg, IDC_NOSCORE) ? 2 : 0;
            g_timed = IsDlgButtonChecked(dlg, IDC_TIMED) ? 1 : 0;
            g_statusbar = IsDlgButtonChecked(dlg, IDC_STATUS) ? 1 : 0;
            g_outline = IsDlgButtonChecked(dlg, IDC_OUTLINE) ? 1 : 0;
            g_keep = IsDlgButtonChecked(dlg, IDC_KEEP) ? 1 : 0;
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        return FALSE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

long FAR PASCAL _export SolWndProc(HWND hwnd, unsigned msg,
                                   WPARAM wParam, LPARAM lParam)
{
    PAINTSTRUCT ps;
    HDC hdc;
    int p, i, x, y;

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
        if (g_running && g_time < 32000) {
            g_time++;
            if (g_timed && g_scoring == 0 && (g_time % 10) == 0)
                score(-2);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (g_won) return 0;
        x = LOWORD(lParam); y = HIWORD(lParam);
        p = hit(x, y, &i);
        if (p == P_STOCK) { turn_stock(); return 0; }
        if (p < 0 || i < 0) return 0;
        if (!g_p[p].up[i]) return 0;
        if (!run_ok(p, i)) return 0;
        if (p >= P_FND && p < P_STOCK && i != g_p[p].n - 1) return 0;

        g_drag = p;
        g_dragat = i;
        card_at(p, i, &g_dx, &g_dy);
        g_dx = x - g_dx;
        g_dy = y - g_dy;
        g_mx = x; g_my = y;
        g_moved = 0;
        SetCapture(hwnd);
        return 0;

    case WM_MOUSEMOVE:
        if (g_drag < 0 || GetCapture() != hwnd) return 0;
        g_mx = LOWORD(lParam); g_my = HIWORD(lParam);
        g_moved = 1;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_LBUTTONUP:
        if (g_drag < 0) return 0;
        ReleaseCapture();
        started();
        if (!g_moved) {
            p = g_drag;
            g_drag = -1;
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        remember();
        drop(LOWORD(lParam), HIWORD(lParam));
        return 0;

    case WM_LBUTTONDBLCLK:
        if (g_won) return 0;
        p = hit(LOWORD(lParam), HIWORD(lParam), &i);
        if (p >= 0 && p != P_STOCK && i == g_p[p].n - 1)
            to_foundation(p);
        return 0;

    case WM_INITMENU:
        EnableMenuItem((HMENU)wParam, IDM_UNDO, MF_BYCOMMAND
                       | (g_canundo ? MF_ENABLED : MF_GRAYED));
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDM_DEAL: deal(); break;
        case IDM_UNDO:
            if (g_canundo) {
                for (i = 0; i < NPILE; i++) g_p[i] = g_save[i];
                g_score = g_savescore;
                g_canundo = 0;
                InvalidateRect(hwnd, NULL, TRUE);
            }
            break;
        case IDM_DECK:
            if (DialogBox(g_inst, MAKEINTRESOURCE(IDD_DECK), hwnd,
                          DeckProc))
                InvalidateRect(hwnd, NULL, TRUE);
            break;
        case IDM_OPTIONS:
            if (DialogBox(g_inst, MAKEINTRESOURCE(IDD_OPTIONS), hwnd,
                          OptionsProc))
                InvalidateRect(hwnd, NULL, TRUE);
            break;
        case IDM_ABOUT:
            MessageBox(hwnd, str(S_ABOUT), str(S_ABOUTT), MB_OK);
            break;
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

    g_table = CreateSolidBrush(RGB(0, 128, 0));   /* measured */

    if (!prev) {
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = SolWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, MAKEINTRESOURCE(1));
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = g_table;
        wc.lpszMenuName  = MAKEINTRESOURCE(1);
        wc.lpszClassName = g_class;
        if (!RegisterClass(&wc)) return 0;
    }

    load_settings();

    r.left = 0; r.top = 0;
    r.right = CLIENT_W; r.bottom = CLIENT_H;
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);

    hwnd = CreateWindow(g_class, str(S_NAME), WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, 0,
                        r.right - r.left, r.bottom - r.top,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;

    g_faces = LoadBitmap(inst, MAKEINTRESOURCE(600));
    g_backs = LoadBitmap(inst, MAKEINTRESOURCE(601));

    deal();
    ShowWindow(hwnd, show_);
    UpdateWindow(hwnd);

    accel = LoadAccelerators(inst, MAKEINTRESOURCE(1));
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(hwnd, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    if (g_faces) DeleteObject(g_faces);
    if (g_backs) DeleteObject(g_backs);
    if (g_table) DeleteObject(g_table);
    return msg.wParam;
}
