/*
 * calc.c - the Calculator, written here.
 *
 * Milestone 17.3, and the third of the applications "A desktop with
 * nothing on it" argues for, on exactly the Clock's and Notepad's
 * terms: decision 9 means this project can never ship Microsoft's
 * CALC.EXE, and the Accessories group in the reference capture has
 * that icon in it.
 *
 * **WHAT IS MEASURED, AND HOW**, because this one was measured by an
 * instrument the earlier two did not need. CALC.EXE does not PLACE its
 * keys - its DIALOG template holds fifteen controls and not one of
 * them is a key - so there is nothing for `dlgscan.py` to read and no
 * capture of a 3.11 Calculator is on hand. It DRAWS them, which means
 * the keypad is in its RoundRect and TextOut arguments, and this
 * kernel can print those: `g_trace_module` armed on CALC, a probe on
 * the two calls, one boot started from Program Manager.
 *
 * What that gave, every number of it:
 *
 *   - the keypad is four rows of six columns, keys 21 by 23, columns
 *     25 apart from x=8, rows at y 58, 87, 117 and 146;
 *   - a FUNCTION ROW above it of three keys 28 by 23, 32 apart from
 *     x=6, at y=32 - and they read **C, CE, Back from the left**,
 *     which is the opposite order from the Windows 95 calculator and
 *     is confirmed by a second source: the string table numbers them
 *     58, 59, 60 in the same order the draw visits them;
 *   - a corner ellipse of 10 by 20, which is the figure CLAUDE.md has
 *     recorded as CALC's own request since 16.12 - so this run is a
 *     second instrument agreeing with the first;
 *   - the LABELS, which are string resources 20 to 60 of its own
 *     table, so ours carries the same strings at the same ids;
 *   - and the COLOURS, which are a CreatePen per COLUMN and were the
 *     one thing here I would have got wrong from memory: MAGENTA for
 *     the memory column, BLUE for the digits, RED for the operators
 *     and for C, CE, Back and =, and PURPLE for sqrt, % and 1/x.
 *
 * And three things that are not the keypad at all:
 *
 *   - `[SciCalc] layout` in WIN.INI, default 1, is which mode it
 *     opens in - 1 is Standard, which is why a machine with no WIN.INI
 *     gets the small calculator;
 *   - `[intl] sDecimal` is the decimal point, which is the same
 *     section 16.46 made File Manager read `sShortDate` out of;
 *   - and its window sizes itself to 163 by 221 for Standard, which
 *     is a client of 155 by 175 and brackets the measured keypad.
 *
 * **WHAT IS CHOSEN**, and recorded in "Fidelity: still unverified"
 * rather than presented as fact: the DISPLAY FIELD - that it is white,
 * where it sits and how much padding the number has - and the MEMORY
 * INDICATOR, whose position is the template's STATIC 402 converted
 * through OUR dialog base units rather than measured in pixels. And
 * the client is 162 by 177 rather than CALC's 155 by 175, because the
 * measured keys end at x=154 and a one-pixel right margin against an
 * eight-pixel left one is CALC's arithmetic rather than a layout.
 *
 * **AND EVERY PIXEL ABOVE IS CALC MEASURING OUR FONT**, which is the
 * caveat 17.1 recorded for the Clock and which applies here with a
 * name on it: CLAUDE.md lists "the Calculator's button SHAPE" as
 * unverified precisely because CALC lays itself out from
 * GetTextMetrics. So what transfers from the measurement is the
 * STRUCTURE - which key, which column, which colour, which order -
 * and the pixel figures are self-consistent for this system rather
 * than identical to 1993's.
 *
 * The form is a Win16 NE through the thunks, which milestone 17 leaves
 * open per application. The consideration that decides it is the one
 * CLAUDE.md records: a program that goes through the thunks is a test
 * of the runtime as well as a deliverable - and this one is the first
 * thing written here that does FLOATING POINT through them, which is
 * 16.11's x87 exercised by an application rather than by a self-check.
 */

#include <windows.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>                     /* atof, which without its
                                         * prototype returns an int and
                                         * loses the whole number */

/* ------------------------------------------------------------------ */
/* What the real one's resources say it is                             */
/* ------------------------------------------------------------------ */

/*
 * The menu ids, out of CALC.EXE's own MENU resource. Help's Contents
 * and How to Use Help carry 65535 and 65532, which are -1 and -4 read
 * as words - the negative ids WinHelp's own commands use.
 */
#define IDM_COPY        300
#define IDM_PASTE       301
#define IDM_ABOUT       303
#define IDM_SCIENTIFIC  305
#define IDM_STANDARD    306
#define IDM_HELPINDEX   0xFFFF
#define IDM_HELPSEARCH  33
#define IDM_HELPUSING   0xFFFC

/*
 * The string ids are the real table's, so that a reader comparing this
 * with `nedump -s CALC.EXE` sees the same numbers. They are NOT
 * consecutive: the table is laid out by keypad COLUMN and the
 * scientific keys fill the gaps.
 */
#define S_MC    20
#define S_MR    21
#define S_MS    22
#define S_MADD  23
#define S_7     25
#define S_4     26
#define S_1     27
#define S_0     28
#define S_8     30
#define S_5     31
#define S_2     32
#define S_SIGN  33
#define S_9     35
#define S_6     36
#define S_3     37
#define S_DOT   38
#define S_DIV   40
#define S_MUL   41
#define S_SUB   42
#define S_ADD   43
#define S_SQRT  48
#define S_PCT   49
#define S_RECIP 50
#define S_EQ    51
#define S_C     58
#define S_CE    59
#define S_BACK  60

/* Ours, for the things the real one keeps elsewhere. */
#define S_TITLE   100
#define S_ERROR   101
#define S_ABOUT   102
#define S_ABOUTT  103
#define S_MEMIND  104

/* ------------------------------------------------------------------ */
/* The measured geometry                                               */
/* ------------------------------------------------------------------ */

#define KEY_W    21              /* measured: RoundRect 8,58 - 29,81   */
#define KEY_H    23
#define KEY_X0    8
#define KEY_DX   25              /* 8, 33, 58, 83, 108, 133            */
#define ELL_W    10              /* the corner ellipse CALC asks for   */
#define ELL_H    20

#define FN_W     28              /* measured: 6,32 - 34,55             */
#define FN_H     23
#define FN_X0     6
#define FN_DX    32
#define FN_Y     32

#define DISP_X    6              /* chosen - see the header            */
#define DISP_Y    6
#define DISP_H   22
#define CLIENT_W 162
#define CLIENT_H 177

#define MEM_X   125              /* chosen: STATIC 402 through our own */
#define MEM_Y    36              /* dialog base units                  */
#define MEM_W    14
#define MEM_H    16

/*
 * The four rows are 58, 87, 117 and 146 and the gaps between them are
 * 29, 30 and 29 - CALC computing a fractional pitch and rounding. They
 * are written out rather than computed for that reason: a loop would
 * have to pick one of the two and would then be neither.
 */
static const int g_row[4] = { 58, 87, 117, 146 };

/* The colours, measured off a CreatePen per column. */
#define C_MEM  RGB(255,   0, 255)
#define C_NUM  RGB(  0,   0, 255)
#define C_OP   RGB(255,   0,   0)
#define C_FN   RGB(128,   0, 128)

/* ------------------------------------------------------------------ */
/* The keys                                                            */
/* ------------------------------------------------------------------ */

enum {
    K_NONE = 0,
    K_DIGIT, K_DOT, K_SIGN,
    K_ADD, K_SUB, K_MUL, K_DIV, K_EQ,
    K_PCT, K_SQRT, K_RECIP,
    K_MC, K_MR, K_MS, K_MADD,
    K_CLR, K_CE, K_BACK
};

struct key {
    int  sid;                   /* its label, by string id             */
    int  col;                   /* keypad column, or the slot in the   */
    int  row;                   /*   function row when row is -1       */
    int  what;                  /* which of the above                  */
    int  arg;                   /* the digit, for K_DIGIT              */
    char ch;                    /* the character that presses it       */
};

/*
 * In the order the real one draws them, which is column by column from
 * the left - so this table reads down each column and the string ids
 * run in step with it. That the two agree is what settled the function
 * row's order.
 */
static const struct key g_keys[] = {
    { S_MC,    0, 0, K_MC,    0, 0    },
    { S_MR,    0, 1, K_MR,    0, 0    },
    { S_MS,    0, 2, K_MS,    0, 0    },
    { S_MADD,  0, 3, K_MADD,  0, 0    },

    { S_7,     1, 0, K_DIGIT, 7, '7'  },
    { S_4,     1, 1, K_DIGIT, 4, '4'  },
    { S_1,     1, 2, K_DIGIT, 1, '1'  },
    { S_0,     1, 3, K_DIGIT, 0, '0'  },

    { S_8,     2, 0, K_DIGIT, 8, '8'  },
    { S_5,     2, 1, K_DIGIT, 5, '5'  },
    { S_2,     2, 2, K_DIGIT, 2, '2'  },
    /*
     * No character: the measured pair table maps 'F' to the hex digit
     * F, which is a scientific-mode key, and 3.x reached +/- with F9.
     * That is handled with the other virtual keys rather than given a
     * character here, where it would shadow a digit the moment the
     * scientific keypad exists.
     */
    { S_SIGN,  2, 3, K_SIGN,  0, 0    },

    { S_9,     3, 0, K_DIGIT, 9, '9'  },
    { S_6,     3, 1, K_DIGIT, 6, '6'  },
    { S_3,     3, 2, K_DIGIT, 3, '3'  },
    { S_DOT,   3, 3, K_DOT,   0, '.'  },

    { S_DIV,   4, 0, K_DIV,   0, '/'  },
    { S_MUL,   4, 1, K_MUL,   0, '*'  },
    { S_SUB,   4, 2, K_SUB,   0, '-'  },
    { S_ADD,   4, 3, K_ADD,   0, '+'  },

    { S_SQRT,  5, 0, K_SQRT,  0, '@'  },
    { S_PCT,   5, 1, K_PCT,   0, '%'  },
    { S_RECIP, 5, 2, K_RECIP, 0, 'R'  },
    { S_EQ,    5, 3, K_EQ,    0, '='  },

    { S_C,     0, -1, K_CLR,  0, 0    },
    { S_CE,    1, -1, K_CE,   0, 0    },
    { S_BACK,  2, -1, K_BACK, 0, '\b' }
};

#define NKEYS ((int)(sizeof g_keys / sizeof g_keys[0]))

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

static HINSTANCE g_inst;
static HWND      g_hwnd;
static const char g_class[] = "Win311Calc";

#define DIGITS 13               /* 16.12 measured 1/3 as thirteen 3s   */
#define ENTRY_MAX 24

static char   g_entry[ENTRY_MAX + 1] = "0";
static int    g_typing;                 /* the display is being built  */
static double g_acc;                    /* the left-hand operand       */
static int    g_pend;                   /* the operator waiting on it  */
static double g_mem;
static int    g_memset;
static int    g_error;
static int    g_down = -1;              /* the key under the pointer   */
static char   g_dec[8] = ".";           /* [intl] sDecimal             */

/* ------------------------------------------------------------------ */
/* Strings                                                             */
/* ------------------------------------------------------------------ */

static const char *str(int id)
{
    static char buf[4][80];
    static int  next;
    char *p = buf[next++ & 3];

    p[0] = 0;
    LoadString(g_inst, id, p, 79);
    return p;
}

/* ------------------------------------------------------------------ */
/* Where a key is                                                      */
/* ------------------------------------------------------------------ */

static void key_rect(int i, RECT *r)
{
    const struct key *k = &g_keys[i];

    if (k->row < 0) {
        r->left   = FN_X0 + k->col * FN_DX;
        r->top    = FN_Y;
        r->right  = r->left + FN_W;
        r->bottom = r->top + FN_H;
    } else {
        r->left   = KEY_X0 + k->col * KEY_DX;
        r->top    = g_row[k->row];
        r->right  = r->left + KEY_W;
        r->bottom = r->top + KEY_H;
    }
}

static int key_at(int x, int y)
{
    RECT r;
    int  i;

    for (i = 0; i < NKEYS; i++) {
        key_rect(i, &r);
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom)
            return i;
    }
    return -1;
}

static COLORREF key_colour(int i)
{
    switch (g_keys[i].what) {
    case K_MC: case K_MR: case K_MS: case K_MADD:
        return C_MEM;
    case K_ADD: case K_SUB: case K_MUL: case K_DIV: case K_EQ:
    case K_CLR: case K_CE: case K_BACK:
        return C_OP;
    case K_SQRT: case K_PCT: case K_RECIP:
        return C_FN;
    default:
        return C_NUM;
    }
}

/* ------------------------------------------------------------------ */
/* The number on the display                                           */
/* ------------------------------------------------------------------ */

/*
 * Thirteen significant digits, which 16.12 measured by watching the
 * real CALC divide one by three and answer 0.3333333333333.
 *
 * `%g` is the vendor runtime's, and the one thing it spells
 * differently from 1993 is the exponent: it writes three digits where
 * 3.x wrote as few as it could. The leading zeros are stripped here
 * rather than the whole conversion being written, because the digits
 * are the part that has to be right and they are the part `%g` is for.
 */
static void show(double v)
{
    char *e, *p;
    int   n;

    sprintf(g_entry, "%.*g", DIGITS, v);

    e = strchr(g_entry, 'e');
    if (e) {
        p = e + 2;                      /* past 'e' and the sign       */
        n = 0;
        while (p[n] == '0' && p[n + 1]) n++;
        if (n) memmove(p, p + n, strlen(p + n) + 1);
    }
}

static double value(void)
{
    double v = 0.0, f = 0.0;
    int    i = 0, neg = 0, frac = 0;

    if (g_entry[i] == '-') { neg = 1; i++; }
    for (; g_entry[i]; i++) {
        if (g_entry[i] == '.') { frac = 1; f = 1.0; continue; }
        if (g_entry[i] < '0' || g_entry[i] > '9') break;
        if (frac) { f *= 10.0; v += (g_entry[i] - '0') / f; }
        else      { v = v * 10.0 + (g_entry[i] - '0'); }
    }
    /*
     * Anything `show` wrote in exponent form is read back by the
     * runtime rather than by the loop above, which stops at the 'e'.
     */
    if (g_entry[i] == 'e' || g_entry[i] == 'E')
        return atof(g_entry);
    return neg ? -v : v;
}

static void fail(void)
{
    g_error = 1;
    g_typing = 0;
    g_pend = 0;
    strcpy(g_entry, str(S_ERROR));
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

static void paint_display(HDC hdc, const RECT *client)
{
    RECT  r;
    HPEN  pen, old;
    char  buf[ENTRY_MAX + 8];
    char *d;
    int   w, i, j;

    r.left   = DISP_X;
    r.top    = DISP_Y;
    r.right  = client->right - DISP_X;
    r.bottom = DISP_Y + DISP_H;

    /*
     * A flat black frame rather than a bevel, which is the rule
     * "Looking like 1993, not 1995" sets for every surface here: 3.x
     * bevelled its controls and left its frames flat.
     */
    FillRect(hdc, &r, GetStockObject(WHITE_BRUSH));
    pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    old = SelectObject(hdc, pen);
    SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, r.left, r.top, r.right, r.bottom);
    SelectObject(hdc, old);
    DeleteObject(pen);

    /* The decimal point is whatever [intl] says, not a full stop. */
    for (i = 0, j = 0; g_entry[i] && j < ENTRY_MAX; i++) {
        if (g_entry[i] == '.') {
            for (d = g_dec; *d && j < ENTRY_MAX; d++) buf[j++] = *d;
        } else {
            buf[j++] = g_entry[i];
        }
    }
    buf[j] = 0;

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(0, 0, 0));
    w = LOWORD(GetTextExtent(hdc, buf, j));
    TextOut(hdc, r.right - 5 - w, r.top + 4, buf, j);
}

static void paint_key(HDC hdc, int i, int pressed)
{
    const struct key *k = &g_keys[i];
    const char *label = str(k->sid);
    RECT  r;
    HPEN  pen, oldpen;
    HBRUSH oldbr;
    COLORREF c = key_colour(i);
    int   n = lstrlen(label), w, h;

    key_rect(i, &r);

    /*
     * One pen per key where the real one makes one per COLUMN: the
     * colour is the same either way and a cached pen per column would
     * be this program keeping a table to save an allocation it makes
     * twenty-seven times a repaint.
     */
    pen = CreatePen(PS_SOLID, 1, c);
    oldpen = SelectObject(hdc, pen);
    oldbr = SelectObject(hdc, GetStockObject(pressed ? LTGRAY_BRUSH
                                                     : NULL_BRUSH));
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, ELL_W, ELL_H);
    SelectObject(hdc, oldbr);
    SelectObject(hdc, oldpen);
    DeleteObject(pen);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, c);
    w = LOWORD(GetTextExtent(hdc, label, n));
    h = HIWORD(GetTextExtent(hdc, label, n));
    TextOut(hdc, r.left + (r.right - r.left - w) / 2,
            r.top + (r.bottom - r.top - h) / 2, label, n);
}

static void paint_memory(HDC hdc)
{
    RECT r;
    HPEN pen, old;
    const char *m;
    int  n, w;

    r.left = MEM_X; r.top = MEM_Y;
    r.right = MEM_X + MEM_W; r.bottom = MEM_Y + MEM_H;

    FillRect(hdc, &r, GetStockObject(WHITE_BRUSH));
    pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    old = SelectObject(hdc, pen);
    SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, r.left, r.top, r.right, r.bottom);
    SelectObject(hdc, old);
    DeleteObject(pen);

    if (!g_memset) return;
    m = str(S_MEMIND);
    n = lstrlen(m);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(0, 0, 0));
    w = LOWORD(GetTextExtent(hdc, m, n));
    TextOut(hdc, r.left + (MEM_W - w) / 2, r.top + 2, m, n);
}

static void paint(HWND hwnd, HDC hdc)
{
    RECT client;
    int  i;

    GetClientRect(hwnd, &client);
    FillRect(hdc, &client, GetStockObject(LTGRAY_BRUSH));

    paint_display(hdc, &client);
    paint_memory(hdc);
    for (i = 0; i < NKEYS; i++)
        paint_key(hdc, i, i == g_down);
}

static void redraw_key(int i)
{
    RECT r;

    if (i < 0) return;
    key_rect(i, &r);
    InvalidateRect(g_hwnd, &r, TRUE);
}

static void redraw_display(void)
{
    RECT r;

    r.left = DISP_X; r.top = DISP_Y;
    r.right = CLIENT_W - DISP_X; r.bottom = DISP_Y + DISP_H;
    InvalidateRect(g_hwnd, &r, TRUE);
    r.left = MEM_X; r.top = MEM_Y;
    r.right = MEM_X + MEM_W; r.bottom = MEM_Y + MEM_H;
    InvalidateRect(g_hwnd, &r, TRUE);
}

/* ------------------------------------------------------------------ */
/* The arithmetic                                                      */
/* ------------------------------------------------------------------ */

static void apply(int op, double rhs)
{
    switch (op) {
    case K_ADD: g_acc += rhs; break;
    case K_SUB: g_acc -= rhs; break;
    case K_MUL: g_acc *= rhs; break;
    case K_DIV:
        if (rhs == 0.0) { fail(); return; }
        g_acc /= rhs;
        break;
    default:    g_acc = rhs; break;
    }
    show(g_acc);
}

static void digit(int d)
{
    int n;

    if (g_error) return;
    if (!g_typing) { g_entry[0] = 0; g_typing = 1; }

    n = lstrlen(g_entry);
    /* A leading zero is replaced rather than appended to. */
    if (n == 1 && g_entry[0] == '0') n = 0;
    if (n >= DIGITS + (g_entry[0] == '-' ? 1 : 0)
                    + (strchr(g_entry, '.') ? 1 : 0))
        return;
    g_entry[n] = (char)('0' + d);
    g_entry[n + 1] = 0;
}

static void press(int i)
{
    const struct key *k = &g_keys[i];
    double v;

    if (g_error && k->what != K_CLR && k->what != K_CE) return;

    switch (k->what) {
    case K_DIGIT:
        digit(k->arg);
        break;

    case K_DOT:
        if (!g_typing) { strcpy(g_entry, "0"); g_typing = 1; }
        if (!strchr(g_entry, '.')) {
            int n = lstrlen(g_entry);
            g_entry[n] = '.';
            g_entry[n + 1] = 0;
        }
        break;

    case K_SIGN:
        if (g_entry[0] == '-')
            memmove(g_entry, g_entry + 1, lstrlen(g_entry));
        else if (g_entry[0] && lstrcmp(g_entry, "0")) {
            memmove(g_entry + 1, g_entry, lstrlen(g_entry) + 1);
            g_entry[0] = '-';
        }
        break;

    case K_ADD: case K_SUB: case K_MUL: case K_DIV:
        v = value();
        if (g_pend) apply(g_pend, v);
        else        g_acc = v;
        if (g_error) break;
        g_pend = k->what;
        g_typing = 0;
        show(g_acc);
        break;

    case K_EQ:
        v = value();
        if (g_pend) apply(g_pend, v);
        else        { g_acc = v; show(g_acc); }
        g_pend = 0;
        g_typing = 0;
        break;

    /*
     * Percent is the accumulator's share rather than the entry's: 200
     * plus 10 percent is 20, and then equals is 220. The same rule
     * serves times and divide, which is why there is one of it.
     */
    case K_PCT:
        v = g_acc * value() / 100.0;
        show(v);
        g_typing = 0;
        break;

    case K_SQRT:
        v = value();
        if (v < 0.0) { fail(); break; }
        show(sqrt(v));
        g_typing = 0;
        break;

    case K_RECIP:
        v = value();
        if (v == 0.0) { fail(); break; }
        show(1.0 / v);
        g_typing = 0;
        break;

    case K_MC:   g_mem = 0.0; g_memset = 0; break;
    case K_MR:   show(g_mem); g_typing = 0; break;
    case K_MS:   g_mem = value(); g_memset = (g_mem != 0.0); break;
    case K_MADD: g_mem += value(); g_memset = (g_mem != 0.0); break;

    case K_CLR:
        g_acc = 0.0; g_pend = 0; g_error = 0; g_typing = 0;
        strcpy(g_entry, "0");
        break;

    case K_CE:
        g_error = 0; g_typing = 0;
        strcpy(g_entry, "0");
        break;

    case K_BACK:
        if (g_typing) {
            int n = lstrlen(g_entry);
            if (n > 1) g_entry[n - 1] = 0;
            else       strcpy(g_entry, "0");
            if (!lstrcmp(g_entry, "-")) strcpy(g_entry, "0");
        }
        break;
    }
    redraw_display();
}

/*
 * The character that presses a key, for the keyboard. The set is the
 * real one's - its data segment carries a table of (character, key)
 * pairs at offset 0x260 - and the memory keys are the documented
 * Ctrl+L, Ctrl+R, Ctrl+M and Ctrl+P rather than anything read out of
 * it, because what that table maps to is CALC's own key numbering and
 * decoding it would be reading an implementation rather than an
 * interface.
 */
static int key_for_char(int ch, int ctrl)
{
    int i;

    if (ctrl) {
        switch (ch) {
        case 'L': case 'l': case 12: return K_MC;
        case 'R': case 'r': case 18: return K_MR;
        case 'M': case 'm': case 13: return K_MS;
        case 'P': case 'p': case 16: return K_MADD;
        }
        return -1;
    }
    if (ch == '\r') ch = '=';
    if (ch == 27)   return K_CLR;
    for (i = 0; i < NKEYS; i++) {
        if (!g_keys[i].ch) continue;
        if (g_keys[i].ch == ch) return i;
        if (g_keys[i].ch >= 'A' && g_keys[i].ch <= 'Z'
            && ch == g_keys[i].ch + 32) return i;
    }
    return -1;
}

static void press_char(int ch, int ctrl)
{
    int i;

    if (ctrl) {
        int what = key_for_char(ch, 1);
        if (what < 0) return;
        for (i = 0; i < NKEYS; i++)
            if (g_keys[i].what == what) { press(i); return; }
        return;
    }
    if (ch == 27) {
        for (i = 0; i < NKEYS; i++)
            if (g_keys[i].what == K_CLR) { press(i); return; }
        return;
    }
    i = key_for_char(ch, 0);
    if (i >= 0) press(i);
}

/* ------------------------------------------------------------------ */
/* The clipboard, which is the Edit menu                               */
/* ------------------------------------------------------------------ */

static void copy_display(HWND hwnd)
{
    HANDLE h;
    char  *p;
    int    n = lstrlen(g_entry);

    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    h = GlobalAlloc(GMEM_MOVEABLE, (DWORD)(n + 1));
    if (h) {
        p = (char *)GlobalLock(h);
        if (p) {
            lstrcpy(p, g_entry);
            GlobalUnlock(h);
            SetClipboardData(CF_TEXT, h);
        }
    }
    CloseClipboard();
}

static void paste_display(HWND hwnd)
{
    HANDLE h;
    char  *p;
    int    i;

    if (!OpenClipboard(hwnd)) return;
    h = GetClipboardData(CF_TEXT);
    if (h && (p = (char *)GlobalLock(h)) != 0) {
        /*
         * Pasting is TYPING, which is what the real one does: each
         * character goes through the same route a keystroke takes, so
         * a pasted "12+3=" calculates.
         */
        for (i = 0; p[i] && i < 64; i++)
            press_char((unsigned char)p[i], 0);
        GlobalUnlock(h);
    }
    CloseClipboard();
}

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

long FAR PASCAL _export CalcWndProc(HWND hwnd, unsigned msg,
                                    WPARAM wParam, LPARAM lParam)
{
    PAINTSTRUCT ps;
    HDC  hdc;
    int  i;

    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        return 0;

    case WM_PAINT:
        hdc = BeginPaint(hwnd, &ps);
        paint(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;

    case WM_LBUTTONDOWN:
        i = key_at(LOWORD(lParam), HIWORD(lParam));
        if (i >= 0) {
            g_down = i;
            SetCapture(hwnd);
            redraw_key(i);
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_down >= 0) {
            i = g_down;
            g_down = -1;
            ReleaseCapture();
            redraw_key(i);
            if (key_at(LOWORD(lParam), HIWORD(lParam)) == i)
                press(i);
        }
        return 0;

    case WM_CHAR:
        press_char((int)wParam, 0);
        return 0;

    case WM_KEYDOWN:
        if (GetKeyState(VK_CONTROL) < 0)
            press_char((int)wParam, 1);
        else if (wParam == VK_DELETE) {
            for (i = 0; i < NKEYS; i++)
                if (g_keys[i].what == K_CE) { press(i); break; }
        } else if (wParam == VK_BACK) {
            for (i = 0; i < NKEYS; i++)
                if (g_keys[i].what == K_BACK) { press(i); break; }
        } else if (wParam == VK_ESCAPE) {
            press_char(27, 0);
        } else if (wParam == VK_F9) {
            for (i = 0; i < NKEYS; i++)
                if (g_keys[i].what == K_SIGN) { press(i); break; }
        }
        return 0;

    case WM_INITMENU:
        /*
         * Scientific is greyed because this one has only the Standard
         * keypad, and that is 16.45's "cannot be done at all" rather
         * than "not just now" - so it would belong in the resource if
         * the item were not also the one that says which mode is
         * current. Standard is ticked for the same reason.
         */
        CheckMenuItem((HMENU)wParam, IDM_STANDARD,
                      MF_BYCOMMAND | MF_CHECKED);
        EnableMenuItem((HMENU)wParam, IDM_SCIENTIFIC,
                       MF_BYCOMMAND | MF_GRAYED);
        EnableMenuItem((HMENU)wParam, IDM_PASTE, MF_BYCOMMAND
                       | (IsClipboardFormatAvailable(CF_TEXT)
                          ? MF_ENABLED : MF_GRAYED));
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDM_COPY:  copy_display(hwnd); break;
        case IDM_PASTE: paste_display(hwnd); break;
        case IDM_ABOUT:
            MessageBox(hwnd, str(S_ABOUT), str(S_ABOUTT), MB_OK);
            break;
        case IDM_HELPINDEX:
        case IDM_HELPSEARCH:
        case IDM_HELPUSING:
            WinHelp(hwnd, "CALC.HLP", HELP_INDEX, 0L);
            break;
        }
        return 0;

    case WM_DESTROY:
        WinHelp(hwnd, "CALC.HLP", HELP_QUIT, 0L);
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

    /*
     * The decimal point out of [intl], which is where 3.x kept it and
     * which 16.46 made File Manager read sShortDate from. A machine
     * with no WIN.INI gets a full stop, which is the documented
     * default rather than a fallback invented here.
     */
    GetProfileString("intl", "sDecimal", ".", g_dec, sizeof g_dec - 1);
    if (!g_dec[0]) lstrcpy(g_dec, ".");

    if (!prev) {
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = CalcWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, MAKEINTRESOURCE(1));
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(LTGRAY_BRUSH);
        wc.lpszMenuName  = MAKEINTRESOURCE(1);
        wc.lpszClassName = g_class;
        if (!RegisterClass(&wc)) return 0;
    }

    /*
     * The window is sized from the CLIENT it has to hold, the way the
     * real one sizes itself to its keypad - AdjustWindowRect is what
     * turns the measured 162 by 177 into a frame, so a chrome metric
     * changing underneath does not push the bottom row off the edge.
     */
    r.left = 0; r.top = 0; r.right = CLIENT_W; r.bottom = CLIENT_H;
    AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU
                         | WS_MINIMIZEBOX, TRUE);

    hwnd = CreateWindow(g_class, str(S_TITLE),
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU
                        | WS_MINIMIZEBOX,
                        CW_USEDEFAULT, 0,
                        r.right - r.left, r.bottom - r.top,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;

    ShowWindow(hwnd, show_);
    UpdateWindow(hwnd);

    accel = LoadAccelerators(inst, MAKEINTRESOURCE(1));
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(hwnd, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return msg.wParam;
}
