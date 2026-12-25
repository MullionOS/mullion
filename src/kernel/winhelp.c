/*
 * winhelp.c - Windows Help, written here. Milestone 17.10.
 *
 * **NATIVE RATHER THAN A WIN16 BINARY, AND THE REASON IS THE SCHEDULER.**
 * "A desktop with nothing on it" decides the form of each application
 * on its own merits, and for this one the deciding fact is that WinExec
 * here does not return until the program it started has exited (16.7).
 * A Win16 viewer started by WinHelp would block the program asking for
 * help until somebody closed it - Notepad frozen behind its own help.
 * A native window is pumped by whichever message loop is running, so
 * this one stays open beside its caller, which is what 3.1 did, and
 * HELP_QUIT closes it the way 3.1's did.
 *
 * **WHAT WAS MEASURED, AND OFF WHAT.** The real WINHELP.EXE runs on this
 * kernel and opens both the media's files and ours (src/help, compiled
 * by tools/mkhlp.py), so its window was photographed and its resources
 * read:
 *
 *   - its window at x = cx/3, y 2, cx - x - 2 wide and cy - 4 tall;
 *   - its menu, MENU 4000, item for item with its ids, and the two items
 *     it inserts into Help at run time, strings 2110 and 2111;
 *   - its four buttons, 64 by 21 at the top of the client area, over a
 *     bar of 0x808080 with a black rule under it, strings 2100 to 2103;
 *   - its topic layout, which is the finding: a paragraph's spacing and
 *     indents are HALF POINTS, two thirds of a pixel at 96 dots an inch,
 *     each value truncated on its own - every line of CALC.HLP's
 *     contents topic lands on that rule - with an eight-pixel margin and
 *     a negative line spacing meaning an exact line height;
 *   - a popup's two-pixel black frame, its text three pixels in from the
 *     frame's outer edge, and its dotted underline in the jump colour;
 *   - the Search dialog, control for control from its own template;
 *   - its strings, the messages here being its own words.
 *
 * What is chosen is said where it is chosen, and recorded in CLAUDE.md
 * under "Fidelity: still unverified".
 */
#include "dosfs.h"
#include "task.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "cursor.h"
#include "scroll.h"
#include "keyboard.h"
#include "vk.h"
#include "vfs.h"
#include "dialog.h"
#include "commdlg.h"
#include "control.h"
#include "kalloc.h"
#include "win16kernel.h"
#include "serial.h"
#include "hlp.h"
#include "dib.h"
#include "metafile.h"
#include "winhelp.h"

/* ---- the measured numbers ------------------------------------------- */

#define BTN_W       64          /* a button on the bar               */
#define BTN_H       21
#define BAR_H       21          /* the bar, its rule the buttons' row 20 */
#define MARGIN      8           /* the topic's left margin            */
#define FLOAT_GAP   10          /* a margin picture to its text       */
#define POP_EDGE    3           /* a popup's text origin, from outside */
#define POP_FRAME   2
#define JUMP_COLOUR 0x00008000ul

/* Half points to pixels at 96 dots an inch, each value truncated. */
#define HP(v)       ((int)(v) * 96 / 144)

/* The menu's ids, MENU 4000's own. */
#define IDM_OPEN    1101
#define IDM_PRINT   1103
#define IDM_PSETUP  1104
#define IDM_EXIT    1105
#define IDM_ANNOT   1202
#define IDM_COPY    1203
#define IDM_BMDEF   1301
#define IDM_HOWTO   1501
#define IDM_ONTOP   1502
#define IDM_ABOUT   1503

#define IDB_CONTENTS 1
#define IDB_SEARCH   2
#define IDB_BACK     3
#define IDB_HISTORY  4
#define IDB_MACRO    5          /* a startup macro's buttons from here */

#define S_TITLE     "Mullion Help"      /* string 2013 */

/* ---- the open file --------------------------------------------------- */

static struct hlp g_h;
static uint8_t   *g_data;
static char       g_path[128];
static int        g_open;
static int        g_topic = -1;
static HFONT      g_font[HLP_MAX_FONTS];
static int        g_asc[HLP_MAX_FONTS], g_lh[HLP_MAX_FONTS];

static HWND    g_frame, g_view, g_nsr, g_popup, g_history;
static HWND    g_btn[IDB_MACRO + HLP_MAX_BUTTONS];
static int     g_nbtn;
static HCURSOR g_hand;
static int     g_ontop;

/* Back, and History: where we have been. */
#define BACK_MAX 40
struct place { char path[128]; uint32_t off; char title[80]; };
static struct place g_back[BACK_MAX];
static int          g_nback;
static struct place g_hist[BACK_MAX];
static int          g_nhist;

static struct hlp_para g_para;

/* ---- small things ---------------------------------------------------- */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i;
    for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static void scat(char *d, const char *s, int max)
{
    int n = slen(d);
    scopy(d + n, s, max - n);
}

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int sieq(const char *a, const char *b)
{
    while (*a && lc((unsigned char)*a) == lc((unsigned char)*b)) { a++; b++; }
    return lc((unsigned char)*a) == lc((unsigned char)*b);
}

/* Does `s` begin with `p`, ignoring case? */
static int iprefix(const char *s, const char *p)
{
    while (*p) {
        if (lc((unsigned char)*s) != lc((unsigned char)*p)) return 0;
        s++;
        p++;
    }
    return 1;
}

static void say(const char *text)
{
    MessageBox(g_frame, text, S_TITLE, MB_OK);
}

/* ---- the cursor ------------------------------------------------------- */

/*
 * **THE HAND IS DRAWN HERE**, on decision 9's terms: WINHELP.EXE's own
 * RT_CURSOR 4 was measured and not read - a 32 by 32 cell inking sixteen
 * by nineteen, its hotspot the fingertip at (6,0) - and this is a
 * pointing hand drawn to that size. 'O' black, 'W' white.
 */
static const char *const HAND[19] = {
    "....OO..........",
    "...OWWO.........",
    "...OWWO.........",
    "...OWWO.........",
    "...OWWO.........",
    "...OWWOOOOOO....",
    "...OWWOWWOWWOOO.",
    "...OWWOWWOWWOWWO",
    "OOOOWWOWWOWWOWWO",
    "OWWOWWWWWWWWWWWO",
    "OWWWWWWWWWWWWWWO",
    "OWWWWWWWWWWWWWWO",
    "OWWWWWWWWWWWWWWO",
    ".OWWWWWWWWWWWWWO",
    ".OWWWWWWWWWWWWO.",
    "..OWWWWWWWWWWWO.",
    "...OWWWWWWWWWWO.",
    "...OWWWWWWWWWWO.",
    "...OOOOOOOOOOOO.",
};

static HCURSOR build_hand(void)
{
    static uint8_t andm[19 * 2], xorm[19 * 2];
    int row, x;

    for (row = 0; row < 19; row++) {
        andm[row * 2] = andm[row * 2 + 1] = 0xFF;
        xorm[row * 2] = xorm[row * 2 + 1] = 0;
        for (x = 0; x < 16; x++) {
            uint8_t bit = (uint8_t)(0x80 >> (x & 7));
            char c = HAND[row][x];
            if (c == 'O' || c == 'W') andm[row * 2 + (x >> 3)] &= (uint8_t)~bit;
            if (c == 'W') xorm[row * 2 + (x >> 3)] |= bit;
        }
    }
    return (HCURSOR)icon_from_planes(16, 19, 4, 0, andm, xorm, 2, 1);
}

/* ---- fonts ------------------------------------------------------------ */

/*
 * A descriptor's face at its size: "Helv" goes to the system font, as
 * 16.48's mapper sends every raster name, and a TrueType name to its
 * Liberation stand-in - which is what the real WINHELP.EXE gets asking
 * the same CreateFont here, so the two draw the same text.
 */
static void make_fonts(HDC hdc)
{
    int i;

    for (i = 0; i < g_h.nfonts; i++) {
        struct hlp_font *f = &g_h.fonts[i];
        LOGFONT16 lf;
        TEXTMETRIC tm;
        HGDIOBJ old;
        char *z = (char *)&lf;
        int k;

        for (k = 0; k < (int)sizeof(lf); k++) z[k] = 0;
        lf.lfHeight    = (int16_t)-HP(f->half);
        lf.lfWeight    = (int16_t)((f->attr & 1) ? 700 : 400);
        lf.lfItalic    = (uint8_t)((f->attr & 2) != 0);
        lf.lfUnderline = (uint8_t)((f->attr & 4) != 0);
        lf.lfStrikeOut = (uint8_t)((f->attr & 8) != 0);
        if (f->face < g_h.nfaces)
            scopy(lf.lfFaceName, g_h.faces[f->face], LF_FACESIZE);
        g_font[i] = CreateFontIndirect(&lf);

        old = SelectObject(hdc, g_font[i]);
        GetTextMetrics(hdc, &tm);
        SelectObject(hdc, old);
        g_asc[i] = tm.tmAscent;
        g_lh[i]  = tm.tmHeight + tm.tmExternalLeading;
    }
}

static void free_fonts(void)
{
    int i;
    for (i = 0; i < HLP_MAX_FONTS; i++)
        if (g_font[i]) { DeleteObject(g_font[i]); g_font[i] = 0; }
}

/* ---- the layout -------------------------------------------------------- */

/*
 * **A TOPIC IS LAID OUT ONCE AND DRAWN FROM THE RESULT**, so the paint,
 * the hit test and the height a scroll bar is sized from read one
 * answer. A run is a stretch of one font on one line; a hotspot owns the
 * runs it covers, which may be on several lines.
 */
#define RUN_MAX   3000
#define HOT_MAX   400
#define ARENA_MAX 65536

struct run {
    int16_t  x, y, w, h;
    uint16_t font;
    int16_t  hot;           /* index into hots, -1 for none */
    uint32_t text;          /* for an area, the picture run it is in */
    uint16_t len;
    uint8_t  flag;          /* RF_ */
    int16_t  pic;           /* index into the layout's pictures */
};

/* What a run is: text, a picture in the line, a picture at a margin,
   or a hotspot's area inside a picture, which is not drawn. */
#define RF_TEXT  0
#define RF_PIC   1
#define RF_FLOAT 2
#define RF_AREA  3

/*
 * A picture, decoded once per layout: a packed DIB or a metafile, and
 * the size it is drawn at on this screen.
 */
#define PIC_MAX 64
struct pic {
    int       w, h;         /* on the screen */
    int       bw, bh;       /* the bitmap's own, or the metafile's extent */
    int       mapmode;
    uint8_t  *dib;
    HMETAFILE mf;
};

struct hot {
    uint8_t  kind, plain;
    uint32_t hash;
    char     target[128];   /* file, or macro */
};

struct lay {
    struct run *runs;
    int         nruns;
    struct hot *hots;
    int         nhots;
    char       *arena;
    uint32_t    used;
    int         height, widest;
    struct pic *pics;
    int         npics;
};

static struct run g_runs[3][RUN_MAX];
static struct hot g_hots[3][HOT_MAX];
static char       g_arena[3][ARENA_MAX];
static struct pic g_pics[3][PIC_MAX];
static struct lay g_lay[3];     /* the topic, its NSR, and a popup */
#define L_TOPIC 0
#define L_NSR   1
#define L_POP   2

static int g_sel = -1;          /* the hotspot Tab has selected */

/* The runs of the line being built, and what they need afterwards:
   the first of them, and how many are text or a picture in the line -
   a picture at a margin or a hotspot's area is a run that is not. */
static int g_line_first, g_line_items;

/*
 * The pictures at the margins: where each one's bottom is, and how much
 * of the line it takes while a line's top is above that - its width and
 * FLOAT_GAP, ten pixels, measured off the real WINHELP.EXE showing the
 * same page on this kernel.
 */
static int g_fl_bot[2], g_fl_w[2];

static int fl_left(int y)  { return y < g_fl_bot[0] ? g_fl_w[0] : 0; }
static int fl_right(int y) { return y < g_fl_bot[1] ? g_fl_w[1] : 0; }

static void line_finish(struct lay *L, int *y, int lines, int font, int *x,
                        int left)
{
    int i, asc = 0, desc = 0, lh, picasc = 0;

    for (i = g_line_first; i < L->nruns; i++) {
        struct run *r = &L->runs[i];
        int f = r->font;
        if (r->flag == RF_PIC) {
            if (r->h > picasc) picasc = r->h;
            continue;
        }
        if (r->flag != RF_TEXT) continue;
        if (g_asc[f] > asc) asc = g_asc[f];
        if (g_lh[f] - g_asc[f] > desc) desc = g_lh[f] - g_asc[f];
    }
    if (!asc && !desc) {                /* an empty line still has a height */
        asc  = g_asc[font];
        desc = g_lh[font] - g_asc[font];
    }
    /* A picture in the line stands on the baseline, as a character
       does; a line it makes taller is as tall as it needs. */
    if (picasc > asc) asc = picasc;
    lh = asc + desc;
    if (lines < 0) lh = HP(-lines);             /* exact */
    else if (lines > 0 && HP(lines) > lh) lh = HP(lines);
    if (picasc && lh < picasc + desc) lh = picasc + desc;

    for (i = g_line_first; i < L->nruns; i++) {
        struct run *r = &L->runs[i];
        if (r->flag == RF_PIC) {
            r->y = (int16_t)(*y + asc - r->h);
        } else if (r->flag == RF_TEXT) {
            r->y = (int16_t)(*y + asc - g_asc[r->font]);
            r->h = (int16_t)g_lh[r->font];
        } else {
            continue;
        }
        if (r->x + r->w > L->widest) L->widest = r->x + r->w;
    }
    *y += lh;
    *x = left + fl_left(*y);
    g_line_first = L->nruns;
    g_line_items = 0;
}

/* Append text to the current line as a run, merging with the last one
   when it continues it. */
static void add_run(struct lay *L, int x, int w, int font, int hot,
                    const char *s, int n)
{
    struct run *last = L->nruns > g_line_first ? &L->runs[L->nruns - 1] : NULL;
    int i;

    if (L->used + (uint32_t)n > ARENA_MAX) return;
    g_line_items++;
    if (last && last->flag == RF_TEXT && last->font == font && last->hot == hot
        && last->x + last->w == x && last->text + last->len == L->used) {
        last->w = (int16_t)(last->w + w);
        last->len = (uint16_t)(last->len + n);
    } else {
        struct run *r;
        if (L->nruns >= RUN_MAX) return;
        r = &L->runs[L->nruns++];
        r->x = (int16_t)x;
        r->w = (int16_t)w;
        r->font = (uint16_t)font;
        r->hot = (int16_t)hot;
        r->text = L->used;
        r->len = (uint16_t)n;
        r->flag = RF_TEXT;
        r->pic = -1;
    }
    for (i = 0; i < n; i++) L->arena[L->used++] = s[i];
}

/* ---- pictures ---------------------------------------------------------- */

static void pics_free(struct lay *L)
{
    int i;
    for (i = 0; i < L->npics; i++) {
        if (L->pics[i].dib) kfree(L->pics[i].dib);
        if (L->pics[i].mf) DeleteMetaFile(L->pics[i].mf);
    }
    L->npics = 0;
}

/* A length in a metafile's units, as pixels at 96 dots an inch. An
   anisotropic or isotropic one is measured in hundredths of a
   millimetre, which is what a metafile picture's extent always was. */
static int mf_px(int mode, int v)
{
    switch (mode) {
    case 1:  return v;                          /* MM_TEXT */
    case 2:  return v * 96 / 254;               /* MM_LOMETRIC */
    case 4:  return v * 96 / 100;               /* MM_LOENGLISH */
    case 5:  return v * 96 / 1000;              /* MM_HIENGLISH */
    case 6:  return v * 96 / 1440;              /* MM_TWIPS */
    default: return (int)((long)v * 96 / 2540); /* MM_HIMETRIC and the rest */
    }
}

/*
 * |bmN, decoded into the layout, its hotspots into `areas`; the index,
 * or -1. Of several resolutions the one made for 96 by 96 is taken,
 * the deepest of those; failing that a metafile, which scales; failing
 * that the first, stretched by its dots per inch to this screen's -
 * which is the choice the author's several resolutions were for.
 */
static int pic_load(struct lay *L, int n, struct hlp_pic *out)
{
    int cnt = hlp_pictures(&g_h, n), i, best = -1, score = -1;
    struct pic *pc;

    out->nhot = 0;
    out->hot = NULL;
    if (cnt <= 0 || L->npics >= PIC_MAX) return -1;
    for (i = 0; i < cnt; i++) {
        struct hlp_pic t;
        int sc;
        if (!hlp_picture(&g_h, n, i, &t)) continue;
        if (t.kind == HLP_PIC_BITMAP && t.xdpi == 96 && t.ydpi == 96)
            sc = 100 + t.bits;
        else if (t.kind == HLP_PIC_METAFILE)
            sc = 50;
        else
            sc = 1;
        hlp_picture_free(&t);
        if (sc > score) { score = sc; best = i; }
    }
    if (best < 0 || !hlp_picture(&g_h, n, best, out)) return -1;

    pc = &L->pics[L->npics];
    pc->dib = NULL;
    pc->mf = 0;
    pc->bw = out->width;
    pc->bh = out->height;
    pc->mapmode = out->mapmode;
    if (out->kind == HLP_PIC_BITMAP) {
        pc->dib = out->dib;
        out->dib = NULL;
        pc->w = out->xdpi ? out->width * 96 / out->xdpi : out->width;
        pc->h = out->ydpi ? out->height * 96 / out->ydpi : out->height;
    } else {
        pc->mf = meta_from_bits(out->mf, out->mf_words);
        pc->w = mf_px(out->mapmode, out->width);
        pc->h = mf_px(out->mapmode, out->height);
        if (!pc->mf) { hlp_picture_free(out); return -1; }
    }
    if (pc->w < 1) pc->w = 1;
    if (pc->h < 1) pc->h = 1;
    return L->npics++;
}

static void draw_pic(HDC hdc, struct pic *pc, int x, int y)
{
    if (pc->dib) {
        StretchDIBits(hdc, x, y, pc->w, pc->h, 0, 0, pc->bw, pc->bh,
                      NULL, pc->dib, DIB_RGB_COLORS, SRCCOPY);
    } else if (pc->mf) {
        int lvl = SaveDC(hdc);
        IntersectClipRect(hdc, x, y, x + pc->w, y + pc->h);
        SetMapMode(hdc, MM_ANISOTROPIC);
        SetWindowOrg(hdc, 0, 0);
        SetWindowExt(hdc, pc->bw, pc->bh);
        SetViewportOrg(hdc, x, y);
        SetViewportExt(hdc, pc->w, pc->h);
        PlayMetaFile(hdc, pc->mf);
        RestoreDC(hdc, lvl);
    }
}

/* A picture run, and a run for each of its hotspots: an area at its
   place in the picture, scaled as the picture is, placed once the
   picture's own place is known. */
static void add_pic(struct lay *L, int x, int y, int flag, int pi,
                    int hot, struct hlp_pic *hp)
{
    struct pic *pc = &L->pics[pi];
    int owner, k;

    if (L->nruns >= RUN_MAX) return;
    owner = L->nruns++;
    L->runs[owner].x = (int16_t)x;
    L->runs[owner].y = (int16_t)y;
    L->runs[owner].w = (int16_t)pc->w;
    L->runs[owner].h = (int16_t)pc->h;
    L->runs[owner].font = 0;
    L->runs[owner].hot = (int16_t)hot;
    L->runs[owner].text = L->used;
    L->runs[owner].len = 0;
    L->runs[owner].flag = (uint8_t)flag;
    L->runs[owner].pic = (int16_t)pi;

    for (k = 0; k < hp->nhot && L->nruns < RUN_MAX && L->nhots < HOT_MAX;
         k++) {
        struct hlp_pichot *s = &hp->hot[k];
        struct hot *ht = &L->hots[L->nhots];
        struct run *r;
        int c = s->cmd;

        if (c == 0xE2 || c == 0xE3 || c == 0xE6 || c == 0xE7) {
            ht->kind = (c & 1) ? HK_JUMP : HK_POPUP;
            ht->target[0] = 0;
        } else if (c == 0xC8 || c == 0xCC) {
            ht->kind = HK_MACRO;
            scopy(ht->target, s->ctx, (int)sizeof(ht->target));
        } else {
            continue;                   /* none on hand is anything else */
        }
        ht->plain = 1;
        ht->hash = s->hash;
        r = &L->runs[L->nruns++];
        r->x = (int16_t)(pc->bw ? s->x * pc->w / pc->bw : s->x);
        r->y = (int16_t)(pc->bh ? s->y * pc->h / pc->bh : s->y);
        r->w = (int16_t)(pc->bw ? s->w * pc->w / pc->bw : s->w);
        r->h = (int16_t)(pc->bh ? s->h * pc->h / pc->bh : s->h);
        r->font = 0;
        r->hot = (int16_t)L->nhots++;
        r->text = (uint32_t)owner;
        r->len = 0;
        r->flag = RF_AREA;
        r->pic = -1;
    }
    hlp_picture_free(hp);
}

static int text_w(HDC hdc, int font, const char *s, int n)
{
    if (n <= 0) return 0;
    SelectObject(hdc, g_font[font]);
    return (int)LOWORD(GetTextExtent(hdc, s, n));
}

/*
 * What a run of text is laid out by: a paragraph's format, or a table
 * cell's, with its edges already in pixels and where its tab stops are
 * measured from - the margin for a paragraph, the cell's own left for a
 * cell.
 */
struct fmt {
    int lines, below, first;
    int ntabs;
    const int16_t *tabs;
    int left, right, tab0;
};

/*
 * Items [i0, i1) of `p` laid out between f's edges from *y down. The
 * rules are the measured ones: half points, truncated value by value; a
 * line as tall as its tallest font unless the format says exactly.
 */
static void flow(struct lay *L, HDC hdc, const struct hlp_para *p, int i0,
                 int i1, const struct fmt *f, int *py, int *pfont, int *phot)
{
    int y = *py, font = *pfont, hot = *phot, i;
    int left = f->left, right = f->right;
    int x = left + HP(f->first) + fl_left(y);

    g_line_first = L->nruns;
    g_line_items = 0;

    for (i = i0; i < i1; i++) {
        const struct hlp_item *it = &p->items[i];

        switch (it->kind) {
        case HI_FONT:
            if (it->n < g_h.nfonts) font = it->n;
            break;

        case HI_TEXT: {
            const char *s = it->s;
            int n = it->len, k = 0;

            while (k < n) {
                int a = k, wend, w, sw;

                while (k < n && s[k] != ' ') k++;
                wend = k;
                while (k < n && s[k] == ' ') k++;
                w  = text_w(hdc, font, s + a, wend - a);
                sw = text_w(hdc, font, s + wend, k - wend);
                if (x + w + sw > right - fl_right(y) && g_line_items) {
                    line_finish(L, &y, f->lines, font, &x, left);
                    if (wend == a) continue;        /* only spaces */
                }
                add_run(L, x, w + sw, font, hot, s + a, k - a);
                x += w + sw;
            }
            break;
        }

        case HI_NBSP:
            add_run(L, x, text_w(hdc, font, " ", 1), font, hot, " ", 1);
            x += text_w(hdc, font, " ", 1);
            break;

        case HI_NBHYPHEN:
            add_run(L, x, text_w(hdc, font, "-", 1), font, hot, "-", 1);
            x += text_w(hdc, font, "-", 1);
            break;

        /*
         * A tab goes to the next stop past the pen, a stop measured
         * from the margin as the indents are; past the last one, to
         * the next half inch, which is RTF's own default.
         */
        case HI_TAB: {
            int t, stop = 0;
            for (t = 0; t < f->ntabs; t++) {
                int s2 = f->tab0 + HP(f->tabs[t]);
                if (s2 > x) { stop = s2; break; }
            }
            if (!stop) {
                int step = HP(72);
                stop = f->tab0 + ((x - f->tab0) / step + 1) * step;
            }
            x = stop;
            break;
        }

        case HI_BREAK:
            line_finish(L, &y, f->lines, font, &x, left);
            break;

        /*
         * One record may hold several paragraphs - CALC.HLP's
         * contents list is one record and thirteen ends of paragraph
         * - and each starts again at the first-line indent: the
         * real one on this kernel puts every item of that list where
         * it puts the first, and this put all but the first at the
         * hanging indent.
         */
        case HI_PARA:
            line_finish(L, &y, f->lines, font, &x, left);
            y += HP(f->below);
            x = left + HP(f->first) + fl_left(y);
            break;

        case HI_HOT:
            if (L->nhots < HOT_MAX) {
                struct hot *ht = &L->hots[L->nhots];
                ht->kind  = it->hot;
                ht->plain = it->plain;
                ht->hash  = it->hash;
                ht->target[0] = 0;
                if (it->s) {
                    int n = it->len < 127 ? it->len : 127, k;
                    for (k = 0; k < n; k++) ht->target[k] = it->s[k];
                    ht->target[n] = 0;
                }
                hot = L->nhots++;
            }
            break;

        case HI_HOTEND:
            hot = -1;
            break;

        /*
         * A picture: in the line, where it is a character as wide
         * as itself; or at a margin, below any picture already
         * there, with the text beside it until its bottom.
         */
        case HI_PICTURE: {
            struct hlp_pic hp;
            int pi = pic_load(L, it->n, &hp), side, top, pw;
            if (pi < 0) break;
            pw = L->pics[pi].w;
            if (it->hot == HP_INLINE) {
                if (x + pw > right - fl_right(y) && g_line_items)
                    line_finish(L, &y, f->lines, font, &x, left);
                add_pic(L, x, 0, RF_PIC, pi, hot, &hp);
                g_line_items++;
                x += pw;
                break;
            }
            side = it->hot == HP_RIGHT;
            top = y > g_fl_bot[side] ? y : g_fl_bot[side];
            add_pic(L, side ? right - pw : left, top, RF_FLOAT, pi,
                    hot, &hp);
            {
                int edge = side ? right : left + pw;
                if (edge > L->widest) L->widest = edge;
            }
            g_fl_bot[side] = top + L->pics[pi].h;
            g_fl_w[side] = pw + FLOAT_GAP;
            if (!g_line_items && !side) x = left + HP(f->first) + fl_left(y);
            break;
        }

        default:
            break;
        }
    }
    if (g_line_items) line_finish(L, &y, f->lines, font, &x, left);
    *py = y;
    *pfont = font;
    *phot = hot;
}

/*
 * A TABLE's row, laid out as the real WINHELP.EXE lays out
 * `tools/mktabtest.py`'s page on this kernel, every number below
 * measured off that:
 *
 * - The row starts at the margin, not at a paragraph's indent, and each
 *   column's GAP comes before it: cell k starts at the margin plus every
 *   gap up to and including its own plus the widths before it.
 * - Kind 1 is in half points, and kind 0 in shares of 32767 of the
 *   width the topic has - the window less its margin, 516 pixels at a
 *   client of 524 - or of the minimum width when that is more. Each
 *   value is turned into pixels on its own, truncated, as a paragraph's
 *   are: three columns of 100 half points start 66 apart, not 67.
 * - A cell is laid out between its start plus its left indent and its
 *   start plus its width less its right indent - it wraps at its full
 *   width, the next column's gap being that column's.
 * - Every column starts at the row's top, a cell's space above it
 *   included, and the row is as tall as its tallest column.
 * - And its text is drawn a pixel lower than a paragraph's would be,
 *   the row's height not growing by it: rows of one line are thirteen
 *   apart, as lines are, and the first is eighteen below a paragraph
 *   with four pixels below it.
 */
static void table_row(struct lay *L, HDC hdc, const struct hlp_para *p,
                      int width, int *py, int *pfont, int *phot)
{
    int xs[HLP_MAX_COLS], cw[HLP_MAX_COLS], colY[HLP_MAX_COLS];
    int top = *py, bottom = *py, k, i, x = MARGIN, W = width - MARGIN;
    int rel = p->tkind == 0 || p->tkind == 2;
    int fl_bot[2], fl_w[2];

    if (rel && HP(p->minw) > W) W = HP(p->minw);
    for (k = 0; k < p->ncols; k++) {
        int gw = rel ? (int)((long)p->gap[k] * W / 32767) : HP(p->gap[k]);
        cw[k]  = rel ? (int)((long)p->colw[k] * W / 32767) : HP(p->colw[k]);
        x += gw;
        xs[k] = x;
        x += cw[k];
        colY[k] = top;
    }
    if (x > L->widest) L->widest = x;

    /* A picture at a margin is the topic's, not a cell's. */
    for (k = 0; k < 2; k++) {
        fl_bot[k] = g_fl_bot[k]; fl_w[k] = g_fl_w[k];
        g_fl_bot[k] = 0; g_fl_w[k] = 0;
    }

    for (i = 0; i < p->nitems; ) {
        const struct hlp_cell *c;
        struct fmt f;
        int j, y;

        if (p->items[i].kind != HI_CELL) { i++; continue; }
        c = &p->cells[p->items[i].n];
        for (j = i + 1; j < p->nitems && p->items[j].kind != HI_CELL; j++)
            ;
        k = c->col < p->ncols ? c->col : 0;
        f.lines = c->lines;
        f.below = c->below;
        f.first = c->first;
        f.ntabs = c->ntabs;
        f.tabs  = c->tabs;
        f.left  = xs[k] + HP(c->left);
        f.right = xs[k] + cw[k] - HP(c->right);
        if (f.right < f.left + 8) f.right = f.left + 8;
        f.tab0  = xs[k];
        y = colY[k] + HP(c->above);
        flow(L, hdc, p, i + 1, j, &f, &y, pfont, phot);
        colY[k] = y;
        if (y > bottom) bottom = y;
        i = j;
    }

    for (k = 0; k < 2; k++) { g_fl_bot[k] = fl_bot[k]; g_fl_w[k] = fl_w[k]; }
    *py = bottom;
}

/*
 * Lay records [first, end) out at `width`: text eight pixels in, a
 * paragraph's own indents and spacing, and a table's rows as above.
 */
static void layout(struct lay *L, HDC hdc, int first, int end, int width)
{
    int r, y = 0, font = 0, hot = -1;

    L->nruns = L->nhots = 0;
    L->used = 0;
    L->widest = 0;
    pics_free(L);
    g_fl_bot[0] = g_fl_bot[1] = 0;
    g_fl_w[0] = g_fl_w[1] = 0;
    if (!g_h.nfonts) { L->height = 0; return; }

    for (r = first; r < end; r++) {
        const struct hlp_para *p = &g_para;
        struct fmt f;

        if (!hlp_para(&g_h, r, &g_para)) continue;

        if (p->ncols) {
            table_row(L, hdc, p, width, &y, &font, &hot);
            hot = -1;
            continue;
        }

        y += HP(p->above);
        /*
         * Text starts eight pixels in, and ends at the paragraph's own
         * right indent with no margin of its own: measured off the real
         * one showing the same page, where a picture at the right margin
         * ends twelve pixels from the window's edge - CALC.HLP's 18 half
         * points - and a line of text runs as far as that.
         */
        f.lines = p->lines;
        f.below = p->below;
        f.first = p->first;
        f.ntabs = p->ntabs;
        f.tabs  = p->tabs;
        f.left  = MARGIN + HP(p->left);
        f.right = width - HP(p->right);
        if (f.right < f.left + 8) f.right = f.left + 8;
        f.tab0  = MARGIN;
        flow(L, hdc, p, 0, p->nitems, &f, &y, &font, &hot);
        hot = -1;
    }
    if (g_fl_bot[0] > y) y = g_fl_bot[0];
    if (g_fl_bot[1] > y) y = g_fl_bot[1];

    /* A hotspot's area is placed now that its picture's place is. */
    for (r = 0; r < L->nruns; r++)
        if (L->runs[r].flag == RF_AREA) {
            struct run *o = &L->runs[L->runs[r].text];
            L->runs[r].x = (int16_t)(L->runs[r].x + o->x);
            L->runs[r].y = (int16_t)(L->runs[r].y + o->y);
        }
    L->height = y;
}

static void draw_lay(struct lay *L, HDC hdc, int dx, int dy, int top,
                     int bottom)
{
    int i;

    SetBkMode(hdc, TRANSPARENT);
    for (i = 0; i < L->nruns; i++) {
        struct run *r = &L->runs[i];
        int x = r->x + dx, y = r->y + dy, len = r->len;
        int jump = r->hot >= 0 && !L->hots[r->hot].plain;
        COLORREF c = jump ? JUMP_COLOUR : g_h.fonts[r->font].fg;

        if (y + r->h < top || y > bottom) continue;
        if (r->flag == RF_AREA) continue;
        if (r->flag == RF_PIC || r->flag == RF_FLOAT) {
            draw_pic(hdc, &L->pics[r->pic], x, y);
            continue;
        }
        SelectObject(hdc, g_font[r->font]);
        SetTextColor(hdc, c);
        TextOut(hdc, x, y, L->arena + r->text, len);

        /*
         * The underline: solid under a jump and dotted under a popup,
         * two pixels on and two off from the run's own start - which is
         * the 640 by 1 bitmap the real one blits, measured. Not under
         * the trailing space that ends a hotspot's last word.
         */
        if (jump) {
            int w = r->w, k, uy = y + g_asc[r->font];
            const char *s = L->arena + r->text;
            int n = len;
            while (n > 0 && s[n - 1] == ' ') n--;
            if (n < len) w = text_w(hdc, r->font, s, n);
            for (k = 0; k < w; k++)
                if (L->hots[r->hot].kind != HK_POPUP
                    && L->hots[r->hot].kind != HK_POPUPFILE)
                    SetPixel(hdc, x + k, uy, c);
                else if (!(k & 2))
                    SetPixel(hdc, x + k, uy, c);
        }
    }
}

/* The run under a point, in layout coordinates. */
static int hot_at(struct lay *L, int x, int y)
{
    int i;
    for (i = 0; i < L->nruns; i++) {
        struct run *r = &L->runs[i];
        if (r->hot >= 0 && x >= r->x && x < r->x + r->w
            && y >= r->y && y < r->y + r->h)
            return r->hot;
    }
    return -1;
}

/* ---- opening a file ---------------------------------------------------- */

/*
 * Where a help file named without a path is: beside the one open now,
 * then in the Windows directory, then the current one - which is the
 * order the real one searched, OpenFile's own.
 */
static int find_file(const char *name, char *out, int max)
{
    struct vfs_dirent de;
    char try_[160];
    int i;

    for (i = 0; name[i]; i++)
        if (name[i] == '\\' || name[i] == ':') {
            scopy(out, name, max);
            return vfs_stat(out, &de) == 0;
        }

    if (g_open) {
        int cut = 0;
        scopy(try_, g_path, (int)sizeof(try_));
        for (i = 0; try_[i]; i++) if (try_[i] == '\\') cut = i + 1;
        try_[cut] = 0;
        scat(try_, name, (int)sizeof(try_));
        if (vfs_stat(try_, &de) == 0) { scopy(out, try_, max); return 1; }
    }
    scopy(try_, w16_windows_dir(), (int)sizeof(try_));
    scat(try_, "\\", (int)sizeof(try_));
    scat(try_, name, (int)sizeof(try_));
    if (vfs_stat(try_, &de) == 0) { scopy(out, try_, max); return 1; }

    scopy(try_, w16_system_dir(), (int)sizeof(try_));
    scat(try_, "\\", (int)sizeof(try_));
    scat(try_, name, (int)sizeof(try_));
    if (vfs_stat(try_, &de) == 0) { scopy(out, try_, max); return 1; }

    /* The current directory, which was a fixed C:\ until Office 4.2. */
    {
        const char *r = dos_resolve(name, try_, (int)sizeof(try_));

        if (r && vfs_stat(r, &de) == 0) { scopy(out, r, max); return 1; }
    }

    /*
     * **AND BESIDE THE PROGRAM ASKING**, which is where an application
     * keeps its own help: Office Manager asks for MSOFFWEL.HLP with no
     * path and keeps it next to MSOFFICE.EXE, so started from anywhere
     * but its own directory it put up "The Help file could not be opened." The task
     * rather than the caller's data segment, which inside a library is
     * the library's.
     */
    {
        WORD inst = task_instance(task_cur());
        const char *mp = inst ? w16_module_path(inst) : "";
        int cut = 0;

        if (mp && mp[0]) {
            scopy(try_, mp, (int)sizeof(try_));
            for (i = 0; try_[i]; i++) if (try_[i] == '\\') cut = i + 1;
            if (cut) {
                try_[cut] = 0;
                scat(try_, name, (int)sizeof(try_));
                if (vfs_stat(try_, &de) == 0) { scopy(out, try_, max); return 1; }
            }
        }
    }

    scopy(try_, "C:\\", (int)sizeof(try_));
    scat(try_, name, (int)sizeof(try_));
    if (vfs_stat(try_, &de) == 0) { scopy(out, try_, max); return 1; }
    return 0;
}

static uint8_t *slurp(const char *path, uint32_t *len)
{
    struct vfs_file *f;
    struct vfs_dirent de;
    uint8_t *d;

    if (vfs_stat(path, &de) != 0 || de.size == 0 || de.size > 0x400000)
        return NULL;
    if (vfs_open(path, &f) != 0) return NULL;
    d = (uint8_t *)kalloc(de.size);
    if (d && vfs_read(f, d, de.size) != (int)de.size) { kfree(d); d = NULL; }
    vfs_close(f);
    *len = de.size;
    return d;
}

static void close_file(void)
{
    if (!g_open) return;
    hlp_close(&g_h);
    kfree(g_data);
    g_data = NULL;
    free_fonts();
    g_open = 0;
    g_topic = -1;
}

static void make_buttons(void);

/* Open `name`; non-zero when it is open, whether or not it was before. */
static int open_file(const char *name, int quiet)
{
    char path[128];
    uint8_t *d;
    uint32_t len;
    int r;
    HDC hdc;

    if (!find_file(name, path, (int)sizeof(path))) {
        if (!quiet) say("The Help file could not be opened.");         /* 1001 */
        kprintf("help: \"%s\" not found\n", name);
        return 0;
    }
    if (g_open && sieq(path, g_path)) return 1;

    d = slurp(path, &len);
    if (!d) {
        if (!quiet) say("The Help file could not be opened.");
        return 0;
    }
    close_file();
    r = hlp_open(&g_h, d, len);
    if (r <= 0) {
        kfree(d);
        if (!quiet)
            say(r == HLP_VERSION ? "This Help file is from a version Help cannot read."
                : r == HLP_NOMEM ? "Out of memory."
                : "This file is not a Help file.");    /* 1006 */
        kprintf("help: \"%s\" refused (%d)\n", path, r);
        return 0;
    }
    g_data = d;
    g_open = 1;
    scopy(g_path, path, (int)sizeof(g_path));
    hdc = GetDC(0);
    make_fonts(hdc);
    ReleaseDC(0, hdc);
    kprintf("help: opened %s, \"%s\", %d topics, %d keywords\n", path,
            g_h.title, g_h.ntopics, hlp_keywords(&g_h));
    if (g_frame) {
        SetWindowText(g_frame, g_h.title[0] ? g_h.title : S_TITLE);
        make_buttons();
    }
    return 1;
}

/* ---- showing a topic --------------------------------------------------- */

static void relayout(void);
static void update_buttons(void);
static void history_add(void);

static void place_here(struct place *p)
{
    char t[80];
    scopy(p->path, g_path, (int)sizeof(p->path));
    p->off = g_h.recs[g_h.topics[g_topic]].off;
    scopy(p->title, hlp_topic_title(&g_h, g_topic, t, (int)sizeof(t)),
          (int)sizeof(p->title));
}

/*
 * Show the topic an offset is in. `push` records where we were for
 * Back, which a Back itself does not do.
 */
static int show_offset(uint32_t off, int push)
{
    int rec, t = hlp_find(&g_h, off, &rec);

    if (t < 0) {
        say("There is no such Help topic.");                  /* 1002 */
        return 0;
    }
    if (push && g_topic >= 0) {
        if (g_nback == BACK_MAX) {
            int i;
            for (i = 1; i < BACK_MAX; i++) g_back[i - 1] = g_back[i];
            g_nback--;
        }
        place_here(&g_back[g_nback++]);
    }
    g_topic = t;
    g_sel = -1;
    history_add();
    relayout();
    update_buttons();
    return 1;
}

static int show_hash(uint32_t hash, int push)
{
    uint32_t off = hlp_ctx(&g_h, hash);
    if (off == HLP_NONE) { say("There is no such Help topic."); return 0; }
    return show_offset(off, push);
}

static void show_contents(int push)
{
    show_offset(hlp_find(&g_h, g_h.contents, NULL) >= 0 ? g_h.contents : 0,
                push);
}

/* ---- the frame --------------------------------------------------------- */

static HMENU build_menu(void)
{
    HMENU bar = CreateMenu(), file = CreatePopupMenu(),
          edit = CreatePopupMenu(), mark = CreatePopupMenu(),
          help = CreatePopupMenu();

    AppendMenu(file, MF_STRING, IDM_OPEN, "&Open...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING | MF_GRAYED, IDM_PRINT, "&Print Topic");
    AppendMenu(file, MF_STRING, IDM_PSETUP, "P&rint Setup...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_EXIT, "E&xit");

    AppendMenu(edit, MF_STRING, IDM_COPY, "&Copy...");
    AppendMenu(edit, MF_SEPARATOR, 0, NULL);
    AppendMenu(edit, MF_STRING | MF_GRAYED, IDM_ANNOT, "&Annotate...");

    AppendMenu(mark, MF_STRING | MF_GRAYED, IDM_BMDEF, "&Define...");

    AppendMenu(help, MF_STRING, IDM_HOWTO, "&How to Use Help");
    AppendMenu(help, MF_STRING, IDM_ONTOP, "Always on &Top");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, MF_STRING, IDM_ABOUT, "&About Help...");

    AppendMenu(bar, MF_POPUP, (UINT)file, "&File");
    AppendMenu(bar, MF_POPUP, (UINT)edit, "&Edit");
    AppendMenu(bar, MF_POPUP, (UINT)mark, "Book&mark");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");
    return bar;
}

static void make_buttons(void)
{
    static const char *const label[4] = {
        "&Contents", "&Search", "&Back", "His&tory"     /* 2100..2103 */
    };
    int i;

    for (i = 0; i < g_nbtn; i++) if (g_btn[i]) DestroyWindow(g_btn[i]);
    g_nbtn = 0;
    for (i = 0; i < 4; i++)
        g_btn[g_nbtn++] = CreateWindow("BUTTON", label[i],
                                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       i * BTN_W, 0, BTN_W, BTN_H, g_frame,
                                       (HMENU)(UINT)(IDB_CONTENTS + i), 0,
                                       NULL);
    for (i = 0; g_open && i < g_h.nbuttons; i++)
        g_btn[g_nbtn++] = CreateWindow("BUTTON", g_h.buttons[i].label,
                                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       (4 + i) * BTN_W, 0, BTN_W, BTN_H,
                                       g_frame,
                                       (HMENU)(UINT)(IDB_MACRO + i), 0, NULL);
    update_buttons();
}

static void update_buttons(void)
{
    if (g_nbtn < 4) return;
    EnableWindow(g_btn[0], g_open);
    EnableWindow(g_btn[1], g_open && hlp_keywords(&g_h) > 0);
    EnableWindow(g_btn[2], g_nback > 0);
    EnableWindow(g_btn[3], TRUE);
}

static void frame_layout(void)
{
    RECT rc;
    int nh = 0;

    if (!g_frame) return;
    GetClientRect(g_frame, &rc);
    if (g_nsr && IsWindow(g_nsr)) {
        nh = g_lay[L_NSR].height + 1;
        MoveWindow(g_nsr, 0, BAR_H, rc.right, nh, TRUE);
    }
    if (g_view)
        MoveWindow(g_view, 0, BAR_H + nh, rc.right,
                   rc.bottom - BAR_H - nh > 0 ? rc.bottom - BAR_H - nh : 0,
                   TRUE);
}

/* ---- dialogs, from the real one's templates ----------------------------- */

struct ctl {
    const char *cls;
    DWORD       style;
    const char *text;
    int         x, y, w, h;     /* dialog units */
    int         id;
};

/* A dialog from a template in dialog units, the way a resource is. */
static HWND du_dialog(const char *cap, int w, int h, DLGPROC proc,
                      const struct ctl *c, int n)
{
    DWORD bu = GetDialogBaseUnits();
    int bx = LOWORD(bu), by = HIWORD(bu), i;
    HWND dlg = dlg_open(cap, w * bx / 4, h * by / 8, g_frame, proc);

    if (!dlg) return 0;
    for (i = 0; i < n; i++)
        CreateWindow(c[i].cls, c[i].text, c[i].style | WS_CHILD | WS_VISIBLE,
                     c[i].x * bx / 4, c[i].y * by / 8,
                     c[i].w * bx / 4, c[i].h * by / 8,
                     dlg, (HMENU)(UINT)c[i].id, 0, NULL);
    return dlg;
}

/* ---- Search -------------------------------------------------------------- */

#define IDC_WORD     102
#define IDC_KEYS     117
#define IDC_GOTO     115
#define IDC_SHOW     116
#define IDC_TOPICS   111

#define KW_MAX 1500
static char     g_kw[KW_MAX][48];
static int      g_nkw;
static int      g_kw_shown = -1;        /* keyword whose topics are listed */
static uint32_t g_found;                /* the topic Go To chose */
static char     g_partial[64];

static void kw_load(void)
{
    int n = hlp_keywords(&g_h), i;

    g_nkw = 0;
    for (i = 0; i < n && g_nkw < KW_MAX; i++)
        if (hlp_keyword(&g_h, i, g_kw[g_nkw], 48, NULL)) g_nkw++;
}

static void show_topics(HWND dlg, int k)
{
    HWND lb = GetDlgItem(dlg, IDC_TOPICS);
    int count = 0, i;

    listbox_reset(lb);
    g_kw_shown = k;
    hlp_keyword(&g_h, k, NULL, 0, &count);
    for (i = 0; i < count; i++) {
        char t[80];
        int tp = hlp_find(&g_h, hlp_keyword_topic(&g_h, k, i), NULL);
        listbox_add(lb, tp >= 0 ? hlp_topic_title(&g_h, tp, t, (int)sizeof(t))
                                : ">> Untitled Topic <<");      /* string 5 */
    }
    listbox_select(lb, 0);
    EnableWindow(GetDlgItem(dlg, IDC_GOTO), count > 0);
}

static BOOL search_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        HWND lb = GetDlgItem(dlg, IDC_KEYS);
        int i;

        for (i = 0; i < g_nkw; i++) listbox_add(lb, g_kw[i]);
        EnableWindow(GetDlgItem(dlg, IDC_GOTO), FALSE);
        SetDlgItemText(dlg, IDC_WORD, g_partial);
        SetFocus(GetDlgItem(dlg, IDC_WORD));
        return FALSE;
    }

    case WM_COMMAND: {
        int id = (int)wp, code = (int)HIWORD(lp);

        /* Typing selects the first keyword it begins - VLBClass's job in
           the real one, a list box here. */
        if (id == IDC_WORD && code == EN_CHANGE) {
            char w[64];
            int i;
            GetDlgItemText(dlg, IDC_WORD, w, (int)sizeof(w));
            for (i = 0; i < g_nkw; i++)
                if (iprefix(g_kw[i], w)) {
                    listbox_select(GetDlgItem(dlg, IDC_KEYS), i);
                    break;
                }
            return TRUE;
        }
        if (id == IDC_KEYS && code == LBN_SELCHANGE) {
            int k = listbox_cursel(GetDlgItem(dlg, IDC_KEYS));
            if (k >= 0) SetDlgItemText(dlg, IDC_WORD, g_kw[k]);
            return TRUE;
        }
        if ((id == IDC_KEYS && code == LBN_DBLCLK) || id == IDC_SHOW
            || id == IDOK) {
            int k = listbox_cursel(GetDlgItem(dlg, IDC_KEYS));
            if (id == IDOK && g_kw_shown >= 0
                && GetFocus() == GetDlgItem(dlg, IDC_TOPICS))
                goto go;
            if (k < 0) { say("Invalid keyword."); return TRUE; }  /* 3012 */
            show_topics(dlg, k);
            SetFocus(GetDlgItem(dlg, IDC_TOPICS));
            return TRUE;
        }
        if ((id == IDC_TOPICS && code == LBN_DBLCLK) || id == IDC_GOTO) {
            int t;
        go:
            t = listbox_cursel(GetDlgItem(dlg, IDC_TOPICS));
            if (g_kw_shown < 0 || t < 0) return TRUE;
            g_found = hlp_keyword_topic(&g_h, g_kw_shown, t);
            EndDialog(dlg, IDC_GOTO);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    }
    return FALSE;
}

static void search(const char *partial)
{
    static const struct ctl c[] = {
        { "STATIC", SS_LEFT, "Type a &word, or pick one in the list below.",
          4, 6, 158, 9, 109 },
        { "STATIC", SS_LEFT, "Then choose Show Topics.", 4, 15, 158, 9, -1 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP | WS_GROUP, "",
          4, 28, 148, 14, IDC_WORD },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          14, 42, 204, 50, IDC_KEYS },
        { "BUTTON", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP, "Cancel",
          164, 7, 54, 14, IDCANCEL },
        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP, "&Show Topics",
          164, 24, 54, 14, IDC_SHOW },
        { "BUTTON", BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP, "&Go To",
          164, 103, 54, 14, IDC_GOTO },
        { "STATIC", SS_LEFT, "Pick a &topic, then choose Go To.",
          4, 105, 131, 12, 110 },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          4, 124, 214, 58, IDC_TOPICS },
        { "STATIC", SS_BLACKFRAME, "", 4, 97, 214, 1, 0 },
    };
    HWND dlg;

    if (!g_open) return;
    if (hlp_keywords(&g_h) == 0) {
        say("This Help file has no keywords.");        /* 3011 */
        return;
    }
    kw_load();
    g_kw_shown = -1;
    scopy(g_partial, partial ? partial : "", (int)sizeof(g_partial));
    dlg = du_dialog("Search", 222, 186, search_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (dlg && dlg_run(dlg, 0) == IDC_GOTO) show_offset(g_found, 1);
}

/* ---- Copy and About --------------------------------------------------------- */

#define IDC_CTEXT 102

static char g_copybuf[16384];

/* The topic as text: its runs in order, a line break between lines. */
static void topic_text(void)
{
    struct lay *L = &g_lay[L_TOPIC];
    int i, n = 0, lasty = -1;

    for (i = 0; i < L->nruns && n < (int)sizeof(g_copybuf) - 3; i++) {
        struct run *r = &L->runs[i];
        int k;
        if (lasty >= 0 && r->y > lasty) {
            g_copybuf[n++] = '\r';
            g_copybuf[n++] = '\n';
        }
        lasty = r->y;
        for (k = 0; k < r->len && n < (int)sizeof(g_copybuf) - 3; k++)
            g_copybuf[n++] = L->arena[r->text + k];
    }
    g_copybuf[n] = 0;
}

static BOOL copy_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, IDC_CTEXT, g_copybuf);
        SetFocus(GetDlgItem(dlg, IDC_CTEXT));
        return FALSE;
    case WM_COMMAND:
        /* The selection, or the whole topic when nothing is selected -
           which is what the real one's Copy button did. */
        if ((int)wp == IDOK) {
            HWND e = GetDlgItem(dlg, IDC_CTEXT);
            DWORD sel = (DWORD)SendMessage(e, EM_GETSEL, 0, 0);
            if (LOWORD(sel) == HIWORD(sel))
                SendMessage(e, EM_SETSEL, 0, MAKELONG(0, 0x7FFF));
            SendMessage(e, WM_COPY, 0, 0);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static void copy_dialog(void)
{
    static const struct ctl c[] = {
        { "STATIC", SS_LEFT, "&Select the text to put on the Clipboard.",
          6, 4, 230, 8, 100 },
        { "EDIT", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_BORDER
                  | WS_TABSTOP, "", 6, 18, 214, 100, IDC_CTEXT },
        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP, "&Copy",
          224, 18, 34, 14, IDOK },
        { "BUTTON", BS_PUSHBUTTON | WS_TABSTOP, "Cancel",
          224, 36, 34, 14, IDCANCEL },
    };
    HWND dlg;

    if (g_topic < 0) return;
    topic_text();
    dlg = du_dialog("Copy", 264, 122, copy_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (dlg) dlg_run(dlg, 0);
}

#define IDC_AICON  200
#define IDC_AVER   118
#define IDC_ACOPY  119

static BOOL about_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(dlg, &ps);
        DWORD bu = GetDialogBaseUnits();
        DrawIcon(hdc, 10 * LOWORD(bu) / 4, 3 * HIWORD(bu) / 8, IDI_HELP);
        EndPaint(dlg, &ps);
        return TRUE;
    }
    if (msg == WM_COMMAND && ((int)wp == IDOK || (int)wp == IDCANCEL)) {
        EndDialog(dlg, IDOK);
        return TRUE;
    }
    return FALSE;
}

/*
 * The real one's About template, with OUR words where its say "Microsoft
 * Help" and carry Microsoft's copyright - which this project does not put
 * on a screen it draws. The icon is IDI_HELP, drawn here.
 */
static void about_dialog(void)
{
    static const struct ctl c[] = {
        { "STATIC", SS_LEFT, "Mullion Help", 45, 5, 127, 10, -1 },
        { "STATIC", SS_LEFT, "Version 3.10", 45, 15, 100, 10, IDC_AVER },
        { "STATIC", SS_LEFT, "Mullion - a clean-room desktop",
          45, 25, 160, 10, -1 },
        { "STATIC", SS_LEFT, "", 45, 35, 210, 10, IDC_ACOPY },
        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP, "OK", 177, 5, 40, 14, IDOK },
    };
    HWND dlg = du_dialog("About Help", 220, 50, about_proc, c,
                         (int)(sizeof(c) / sizeof(c[0])));
    if (dlg) dlg_run(dlg, 0);
}

/* ---- History ----------------------------------------------------------------- */

#define IDC_HLIST 1

static void history_fill(void)
{
    HWND lb;
    int i;

    if (!g_history) return;
    lb = GetDlgItem(g_history, IDC_HLIST);
    if (!lb) return;
    listbox_reset(lb);
    for (i = g_nhist - 1; i >= 0; i--) listbox_add(lb, g_hist[i].title);
    listbox_select(lb, 0);
}

static void history_add(void)
{
    struct place p;

    place_here(&p);
    if (g_nhist && g_hist[g_nhist - 1].off == p.off
        && sieq(g_hist[g_nhist - 1].path, p.path))
        return;
    if (g_nhist == BACK_MAX) {
        int i;
        for (i = 1; i < BACK_MAX; i++) g_hist[i - 1] = g_hist[i];
        g_nhist--;
    }
    g_hist[g_nhist++] = p;
    history_fill();
}

static void go_place(const struct place *p, int push)
{
    if (!open_file(p->path, 0)) return;
    show_offset(p->off, push);
}

/*
 * **THE HISTORY WINDOW IS A WINDOW, NOT A DIALOG**, "Windows Help
 * History" in the real one's string 2022: it stays beside the help
 * window and follows it. Its size and place are chosen.
 */
static LRESULT history_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        MoveWindow(GetDlgItem(hwnd, IDC_HLIST), 0, 0, LOWORD(lp), HIWORD(lp),
                   TRUE);
        return 0;
    case WM_COMMAND:
        if ((int)wp == IDC_HLIST && HIWORD(lp) == LBN_DBLCLK) {
            int i = listbox_cursel(GetDlgItem(hwnd, IDC_HLIST));
            if (i >= 0 && i < g_nhist) {
                struct place p = g_hist[g_nhist - 1 - i];
                go_place(&p, 1);
            }
        }
        return 0;
    case WM_DESTROY:
        g_history = 0;
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

static void history_open(void)
{
    if (g_history) { BringWindowToTop(g_history); return; }
    g_history = CreateWindow("WHHistory", "Mullion Help History",
                             WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             20, 300, 240, 200, 0, 0, 0, NULL);
    if (!g_history) return;
    CreateWindow("LISTBOX", "", WS_CHILD | WS_VISIBLE | LBS_NOTIFY
                 | WS_VSCROLL, 0, 0, 10, 10, g_history,
                 (HMENU)(UINT)IDC_HLIST, 0, NULL);
    {
        RECT rc;
        GetClientRect(g_history, &rc);
        MoveWindow(GetDlgItem(g_history, IDC_HLIST), 0, 0, rc.right,
                   rc.bottom, TRUE);
    }
    history_fill();
}

/* ---- macros -------------------------------------------------------------- */

static void popup_hash(const char *file, uint32_t hash, POINT at, int below);

/* A popup named by offset rather than by hash, which HELP_CONTEXTPOPUP
   is: popup_hash takes it from here once and puts HLP_NONE back. */
static uint32_t g_pop_off = HLP_NONE;

/*
 * The macros a hotspot or a button may run: the jumps and popups by
 * context string, and the navigation the buttons are. Twenty-eight of
 * twenty-eight startup macros on the media are one CreateButton whose
 * macro is JI, so that is what has to work.
 */
static void macro_arg(const char **sp, char *out, int max)
{
    const char *s = *sp;
    int n = 0;
    char close = 0;

    while (*s == ' ' || *s == ',' || *s == '(') s++;
    if (*s == '"') { close = '"'; s++; }
    else if (*s == '`') { close = '\''; s++; }
    while (*s && (close ? *s != close : (*s != ',' && *s != ')'))) {
        if (n < max - 1) out[n++] = *s;
        s++;
    }
    if (close && *s) s++;
    out[n] = 0;
    *sp = s;
}

static void run_macro(const char *m)
{
    char name[24], a[96], b[96];
    const char *s = m;
    int n = 0;

    while (*s == ' ') s++;
    while (*s && *s != '(' && n < (int)sizeof(name) - 1) name[n++] = *s++;
    name[n] = 0;
    a[0] = b[0] = 0;
    if (*s == '(') {
        macro_arg(&s, a, (int)sizeof(a));
        macro_arg(&s, b, (int)sizeof(b));
    }

    if (sieq(name, "JI") || sieq(name, "JumpId")
        || sieq(name, "PI") || sieq(name, "PopupId")) {
        char file[96];
        int i, popup = lc(name[0]) == 'p';
        scopy(file, a, (int)sizeof(file));
        for (i = 0; file[i]; i++) if (file[i] == '>') { file[i] = 0; break; }
        if (popup) {
            POINT pt;
            GetCursorPos(&pt);
            popup_hash(file[0] ? file : NULL, hlp_hash(b), pt, 0);
            return;
        }
        if (file[0] && !open_file(file, 0)) return;
        show_hash(hlp_hash(b), 1);
    } else if (sieq(name, "JumpContents") || sieq(name, "Contents")) {
        if (a[0] && !open_file(a, 0)) return;
        show_contents(1);
    } else if (sieq(name, "Back")) {
        SendMessage(g_frame, WM_COMMAND, IDB_BACK, 0);
    } else if (sieq(name, "Search")) {
        search(NULL);
    } else if (sieq(name, "History")) {
        history_open();
    } else if (sieq(name, "Exit")) {
        DestroyWindow(g_frame);
    } else if (sieq(name, "HelpOn") || sieq(name, "JumpHelpOn")) {
        if (open_file("WINHELP.HLP", 0)) show_contents(1);
    } else {
        kprintf("help: macro \"%s\" is not one this viewer runs\n", m);
    }
}

/* ---- hotspots -------------------------------------------------------------- */

static void activate(struct lay *L, int hot, POINT at)
{
    struct hot *ht = &L->hots[hot];
    char file[128];
    int i;

    scopy(file, ht->target, (int)sizeof(file));
    for (i = 0; file[i]; i++) if (file[i] == '>') { file[i] = 0; break; }

    switch (ht->kind) {
    case HK_JUMP:
        show_hash(ht->hash, 1);
        break;
    case HK_POPUP:
        popup_hash(NULL, ht->hash, at, 1);
        break;
    case HK_MACRO:
        run_macro(ht->target);
        break;
    case HK_JUMPFILE:
        if (file[0] && !open_file(file, 0)) break;
        show_hash(ht->hash, 1);
        break;
    case HK_POPUPFILE:
        popup_hash(file[0] ? file : NULL, ht->hash, at, 1);
        break;
    }
}

/* ---- the topic window ----------------------------------------------------- */

static int g_scroll, g_hscroll;

static void set_scroll(void)
{
    RECT rc;
    int max, hmax;

    GetClientRect(g_view, &rc);
    max = g_lay[L_TOPIC].height - rc.bottom;
    if (max < 0) max = 0;
    if (g_scroll > max) g_scroll = max;
    if (g_scroll < 0) g_scroll = 0;
    SetScrollRange(g_view, SB_VERT, 0, max, FALSE);
    SetScrollPos(g_view, SB_VERT, g_scroll, TRUE);
    hmax = g_lay[L_TOPIC].widest - rc.right;
    if (hmax < 0) hmax = 0;
    if (g_hscroll > hmax) g_hscroll = hmax;
    if (g_hscroll < 0) g_hscroll = 0;
    SetScrollRange(g_view, SB_HORZ, 0, hmax, FALSE);
    SetScrollPos(g_view, SB_HORZ, g_hscroll, TRUE);
}

/*
 * Lay the topic out at the window's width - twice when the first answer
 * is taller than the window, because the scroll bar that then appears
 * takes sixteen pixels of the width it was laid out at. And a horizontal
 * bar when the topic is wider than the window, which a table with a
 * minimum width can be: the real one shows one for tools/mktabtest.py's
 * page, whose last kind 0 row asks for 600 pixels at a client of 524.
 */
static void relayout(void)
{
    static int busy;
    RECT rc;
    HDC hdc;
    int first, end, nf, ne, has_nsr;

    if (!g_view || g_topic < 0) return;

    /*
     * **NOT AGAIN FROM INSIDE ITSELF.** Showing or hiding the scroll bar
     * below sends the view a WM_SIZE, which lays it out again - and a
     * topic too tall for the window takes the bar away and puts it back
     * on every level, each holding a DC, until GetDC runs out and the
     * kernel stack after it. The outer call measures the window again
     * after each change, which is all the inner one would have done.
     */
    if (busy) return;
    busy = 1;
    hlp_topic_recs(&g_h, g_topic, &first, &end);
    has_nsr = hlp_topic_nsr(&g_h, g_topic, &nf, &ne);

    hdc = GetDC(g_view);
    GetClientRect(g_frame, &rc);

    if (has_nsr) {
        layout(&g_lay[L_NSR], hdc, nf, ne, rc.right);
        if (!g_nsr)
            g_nsr = CreateWindow("WHNsr", "", WS_CHILD | WS_VISIBLE, 0, BAR_H,
                                 rc.right, g_lay[L_NSR].height + 1, g_frame,
                                 0, 0, NULL);
        first = ne;
    } else if (g_nsr) {
        DestroyWindow(g_nsr);
        g_nsr = 0;
    }
    frame_layout();

    GetClientRect(g_view, &rc);
    SetScrollRange(g_view, SB_VERT, 0, 0, FALSE);
    SetScrollRange(g_view, SB_HORZ, 0, 0, FALSE);
    GetClientRect(g_view, &rc);
    layout(&g_lay[L_TOPIC], hdc, first, end, rc.right);
    if (g_lay[L_TOPIC].height > rc.bottom) {
        SetScrollRange(g_view, SB_VERT, 0, 1, FALSE);
        GetClientRect(g_view, &rc);
        layout(&g_lay[L_TOPIC], hdc, first, end, rc.right);
    }
    if (g_lay[L_TOPIC].widest > rc.right) {
        int tall = g_lay[L_TOPIC].height > rc.bottom;
        SetScrollRange(g_view, SB_HORZ, 0, 1, FALSE);
        GetClientRect(g_view, &rc);
        if (!tall && g_lay[L_TOPIC].height > rc.bottom) {
            SetScrollRange(g_view, SB_VERT, 0, 1, FALSE);
            GetClientRect(g_view, &rc);
            layout(&g_lay[L_TOPIC], hdc, first, end, rc.right);
        }
    }
    ReleaseDC(g_view, hdc);
    busy = 0;

    g_scroll = 0;
    g_hscroll = 0;
    set_scroll();
    InvalidateRect(g_view, NULL, TRUE);
    if (g_nsr) InvalidateRect(g_nsr, NULL, TRUE);
}

static void scroll_to(int pos)
{
    g_scroll = pos;
    set_scroll();
    InvalidateRect(g_view, NULL, TRUE);
}

static void hscroll_to(int pos)
{
    g_hscroll = pos;
    set_scroll();
    InvalidateRect(g_view, NULL, TRUE);
}

/* Tab and Shift+Tab walk the hotspots, the way the real one's did, and
   Enter follows the one selected. The selection is drawn inverted. */
static void select_hot(int dir)
{
    struct lay *L = &g_lay[L_TOPIC];
    if (!L->nhots) return;
    if (g_sel < 0) g_sel = dir > 0 ? 0 : L->nhots - 1;
    else g_sel = (g_sel + dir + L->nhots) % L->nhots;
    InvalidateRect(g_view, NULL, TRUE);
}

static LRESULT view_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct lay *L = &g_lay[L_TOPIC];

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        if (g_topic >= 0) {
            int i;
            draw_lay(L, hdc, -g_hscroll, -g_scroll, 0, rc.bottom);
            for (i = 0; g_sel >= 0 && i < L->nruns; i++)
                if (L->runs[i].hot == g_sel) {
                    RECT r;
                    r.left = L->runs[i].x - g_hscroll;
                    r.top = L->runs[i].y - g_scroll;
                    r.right = r.left + L->runs[i].w;
                    r.bottom = r.top + L->runs[i].h;
                    InvertRect(hdc, &r);
                }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SIZE:
        if (g_topic >= 0) {
            int keep = g_scroll;
            relayout();
            scroll_to(keep);
        }
        return 0;

    case WM_VSCROLL: {
        RECT rc;
        int page;
        GetClientRect(hwnd, &rc);
        page = rc.bottom - FONT_HEIGHT;
        if (page < FONT_HEIGHT) page = FONT_HEIGHT;
        switch (wp) {
        case SB_LINEUP:   scroll_to(g_scroll - FONT_HEIGHT); break;
        case SB_LINEDOWN: scroll_to(g_scroll + FONT_HEIGHT); break;
        case SB_PAGEUP:   scroll_to(g_scroll - page); break;
        case SB_PAGEDOWN: scroll_to(g_scroll + page); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: scroll_to((int)(int16_t)LOWORD(lp)); break;
        case SB_TOP:      scroll_to(0); break;
        case SB_BOTTOM:   scroll_to(0x7FFF); break;
        }
        return 0;
    }

    /* Sideways by a line's height at a time, chosen; by the window less
       a line a page, as down. */
    case WM_HSCROLL: {
        RECT rc;
        int page;
        GetClientRect(hwnd, &rc);
        page = rc.right - FONT_HEIGHT;
        if (page < FONT_HEIGHT) page = FONT_HEIGHT;
        switch (wp) {
        case SB_LINEUP:   hscroll_to(g_hscroll - FONT_HEIGHT); break;
        case SB_LINEDOWN: hscroll_to(g_hscroll + FONT_HEIGHT); break;
        case SB_PAGEUP:   hscroll_to(g_hscroll - page); break;
        case SB_PAGEDOWN: hscroll_to(g_hscroll + page); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: hscroll_to((int)(int16_t)LOWORD(lp)); break;
        case SB_TOP:      hscroll_to(0); break;
        case SB_BOTTOM:   hscroll_to(0x7FFF); break;
        }
        return 0;
    }

    case WM_KEYDOWN:
        switch (wp) {
        case VK_UP:    SendMessage(hwnd, WM_VSCROLL, SB_LINEUP, 0); return 0;
        case VK_DOWN:  SendMessage(hwnd, WM_VSCROLL, SB_LINEDOWN, 0); return 0;
        case VK_PRIOR: SendMessage(hwnd, WM_VSCROLL, SB_PAGEUP, 0); return 0;
        case VK_NEXT:  SendMessage(hwnd, WM_VSCROLL, SB_PAGEDOWN, 0); return 0;
        case VK_LEFT:  SendMessage(hwnd, WM_HSCROLL, SB_LINEUP, 0); return 0;
        case VK_RIGHT: SendMessage(hwnd, WM_HSCROLL, SB_LINEDOWN, 0); return 0;
        case VK_HOME:  scroll_to(0); return 0;
        case VK_END:   scroll_to(0x7FFF); return 0;
        case VK_TAB:   select_hot(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0;
        case VK_RETURN:
            if (g_sel >= 0) {
                POINT pt;
                int i;
                pt.x = pt.y = 0;
                for (i = 0; i < L->nruns; i++)
                    if (L->runs[i].hot == g_sel) {
                        pt.x = L->runs[i].x + L->runs[i].w / 2 - g_hscroll;
                        pt.y = L->runs[i].y + L->runs[i].h - g_scroll;
                        break;
                    }
                ClientToScreen(hwnd, &pt);
                activate(L, g_sel, pt);
            }
            return 0;
        case VK_F1:
            SendMessage(g_frame, WM_COMMAND, IDM_HOWTO, 0);
            return 0;
        }
        break;

    case WM_SYSKEYDOWN:
        return SendMessage(g_frame, msg, wp, lp);

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            cursor_set(hot_at(L, pt.x + g_hscroll, pt.y + g_scroll) >= 0 && g_hand
                       ? g_hand : cursor_arrow());
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN: {
        int x = (int)(int16_t)LOWORD(lp), y = (int)(int16_t)HIWORD(lp);
        int h = hot_at(L, x + g_hscroll, y + g_scroll);
        SetFocus(hwnd);
        if (h >= 0) {
            POINT pt;
            int i;
            pt.x = x;
            pt.y = y;
            /* below the hotspot's own line, as the real one placed it */
            for (i = 0; i < L->nruns; i++)
                if (L->runs[i].hot == h && x + g_hscroll >= L->runs[i].x
                    && x + g_hscroll < L->runs[i].x + L->runs[i].w
                    && y + g_scroll >= L->runs[i].y
                    && y + g_scroll < L->runs[i].y + L->runs[i].h)
                    pt.y = L->runs[i].y + L->runs[i].h - g_scroll;
            ClientToScreen(hwnd, &pt);
            activate(L, h, pt);
        }
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

/*
 * The non-scrolling region, which three files on the media use and none
 * written here does: its paragraphs over the scrolling ones, a rule
 * under them. The rule is black, chosen.
 */
static LRESULT nsr_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        draw_lay(&g_lay[L_NSR], hdc, 0, 0, 0, rc.bottom);
        rc.top = rc.bottom - 1;
        FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(hwnd, &ps);
        return 0;
    }

    /*
     * Its hotspots answer as the topic's do. Nothing written here puts
     * one in a non-scrolling region, so it had none to answer until a
     * picture brought them: Mail Help's Expand and Collapse are a
     * metafile up there, with a hotspot each.
     */
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        cursor_set(hot_at(&g_lay[L_NSR], pt.x, pt.y) >= 0 && g_hand
                   ? g_hand : cursor_arrow());
        return TRUE;
    }
    if (msg == WM_LBUTTONDOWN) {
        int x = (int)(int16_t)LOWORD(lp), y = (int)(int16_t)HIWORD(lp);
        int h = hot_at(&g_lay[L_NSR], x, y);
        if (h >= 0) {
            POINT pt;
            pt.x = x;
            pt.y = y;
            ClientToScreen(hwnd, &pt);
            activate(&g_lay[L_NSR], h, pt);
        }
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ---- popups ---------------------------------------------------------------- */

/*
 * A popup is laid out first and sized afterwards, which is what one on
 * the real one shows: its first line runs to within ten pixels of its
 * frame, so the width came from the text. The width it wraps to is
 * five eighths of the screen - chosen, to land the one measured popup's
 * line break where the real one put it. That was fitted while a line
 * ended eight pixels short of its right indent, so the popup is laid out
 * eight narrower now that it does not, and breaks where it did.
 */
static struct hlp g_ph;          /* a popup from another file */
static uint8_t   *g_pdata;

static void popup_close(void)
{
    if (g_popup) {
        HWND p = g_popup;
        g_popup = 0;
        ReleaseCapture();
        DestroyWindow(p);
    }
}

static LRESULT popup_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)wp; (void)lp;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc, e;
        HBRUSH k = (HBRUSH)GetStockObject(BLACK_BRUSH);
        GetClientRect(hwnd, &rc);
        e = rc; e.bottom = POP_FRAME; FillRect(hdc, &e, k);
        e = rc; e.top = rc.bottom - POP_FRAME; FillRect(hdc, &e, k);
        e = rc; e.right = POP_FRAME; FillRect(hdc, &e, k);
        e = rc; e.left = rc.right - POP_FRAME; FillRect(hdc, &e, k);
        draw_lay(&g_lay[L_POP], hdc, POP_EDGE, POP_EDGE, 0, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        popup_close();
        return 0;
    case WM_KILLFOCUS:
        popup_close();
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

static void popup_hash(const char *file, uint32_t hash, POINT at, int below)
{
    struct hlp saved = g_h;
    HFONT savedf[HLP_MAX_FONTS];
    int savedasc[HLP_MAX_FONTS], savedlh[HLP_MAX_FONTS];
    int other = 0, t, first, end, i, w, hh, x, y;
    uint32_t off;
    HDC hdc;

    popup_close();

    /*
     * A popup from another file is that file's, read for the moment and
     * drawn with its own fonts; the open file is put back afterwards.
     */
    if (file && !(g_open && sieq(file, g_path))) {
        char path[128];
        uint32_t len;
        if (!find_file(file, path, (int)sizeof(path))) {
            say("The Help file could not be opened.");
            return;
        }
        if (g_pdata) { hlp_close(&g_ph); kfree(g_pdata); g_pdata = NULL; }
        g_pdata = slurp(path, &len);
        if (!g_pdata || hlp_open(&g_ph, g_pdata, len) <= 0) {
            if (g_pdata) kfree(g_pdata);
            g_pdata = NULL;
            say("The Help file could not be opened.");
            return;
        }
        other = 1;
        for (i = 0; i < HLP_MAX_FONTS; i++) {
            savedf[i] = g_font[i];
            savedasc[i] = g_asc[i];
            savedlh[i] = g_lh[i];
            g_font[i] = 0;
        }
        g_h = g_ph;
        hdc = GetDC(0);
        make_fonts(hdc);
        ReleaseDC(0, hdc);
    }

    off = g_pop_off != HLP_NONE ? g_pop_off : hlp_ctx(&g_h, hash);
    g_pop_off = HLP_NONE;
    t = off == HLP_NONE ? -1 : hlp_find(&g_h, off, NULL);
    if (t < 0) {
        if (other) goto restore;
        say("There is no such Help topic.");
        return;
    }
    hlp_topic_recs(&g_h, t, &first, &end);

    hdc = GetDC(0);
    layout(&g_lay[L_POP], hdc, first, end,
           wm_metric(SM_CXSCREEN) * 5 / 8 - 2 * POP_EDGE - MARGIN);
    ReleaseDC(0, hdc);

    w  = g_lay[L_POP].widest + 10 + 2 * POP_EDGE;
    hh = g_lay[L_POP].height + 4 + 2 * POP_EDGE;
    x  = at.x - w / 2;
    y  = below ? at.y : at.y - hh / 2;
    if (x + w > wm_metric(SM_CXSCREEN)) x = wm_metric(SM_CXSCREEN) - w;
    if (y + hh > wm_metric(SM_CYSCREEN)) y = wm_metric(SM_CYSCREEN) - hh;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    g_popup = CreateWindow("WHPopup", "", WS_POPUP | WS_VISIBLE, x, y, w, hh,
                           0, 0, 0, NULL);
    if (g_popup) {
        SetFocus(g_popup);
        SetCapture(g_popup);
        UpdateWindow(g_popup);
    }

restore:
    if (other) {
        /* The popup keeps its layout; its fonts are given back after it
           has been painted, which UpdateWindow above has done. */
        free_fonts();
        for (i = 0; i < HLP_MAX_FONTS; i++) {
            g_font[i] = savedf[i];
            g_asc[i] = savedasc[i];
            g_lh[i] = savedlh[i];
        }
        g_h = saved;
    }
}

/* ---- the frame's procedure ------------------------------------------------------ */

static void frame_command(int id)
{
    switch (id) {
    case IDB_CONTENTS:
        if (g_open) show_contents(1);
        break;
    case IDB_SEARCH:
        search(NULL);
        break;
    case IDB_BACK:
        if (g_nback > 0) {
            struct place p = g_back[--g_nback];
            go_place(&p, 0);
            update_buttons();
        }
        break;
    case IDB_HISTORY:
        history_open();
        break;

    case IDM_OPEN: {
        char path[128];
        path[0] = 0;
        if (file_dialog(g_frame, "Open", "Help Files (*.HLP)\0*.HLP\0",
                        path, (int)sizeof(path), 0)
            && open_file(path, 0))
            show_contents(1);
        break;
    }
    case IDM_PSETUP:
        say("No printer is set up;\radd one in Control Panel.");
        break;
    case IDM_EXIT:
        DestroyWindow(g_frame);
        break;
    case IDM_COPY:
        copy_dialog();
        break;
    case IDM_HOWTO:
        if (open_file("WINHELP.HLP", 0)) show_contents(1);
        break;
    case IDM_ONTOP:
        /* Ticked and remembered, and no more: this kernel has no topmost
           z order, which is the Clock's gap of 17.1 too. */
        g_ontop = !g_ontop;
        menu_set_state(GetMenu(g_frame), IDM_ONTOP,
                       (UINT)(g_ontop ? MF_CHECKED : MF_UNCHECKED),
                       MF_CHECKED);
        break;
    case IDM_ABOUT:
        about_dialog();
        break;
    default:
        if (id >= IDB_MACRO && id < IDB_MACRO + g_h.nbuttons)
            run_macro(g_h.buttons[id - IDB_MACRO].macro);
        break;
    }
}

static LRESULT frame_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        /* The bar: 0x808080 behind the buttons, a black rule under it. */
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc, r;
        HBRUSH b = CreateSolidBrush(0x00808080ul);
        GetClientRect(hwnd, &rc);
        r = rc; r.bottom = BAR_H - 1;
        FillRect(hdc, &r, b);
        r.top = BAR_H - 1; r.bottom = BAR_H;
        FillRect(hdc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        DeleteObject(b);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        frame_layout();
        return 0;
    case WM_SETFOCUS:
        if (g_view) SetFocus(g_view);
        return 0;
    case WM_COMMAND:
        frame_command((int)wp);
        return 0;

    /*
     * The buttons' letters, Alt with C, S, B and T: the bar has none of
     * them, so the menu does not take them and they arrive here.
     */
    case WM_SYSKEYDOWN: {
        int i;
        for (i = 0; i < g_nbtn; i++) {
            char t[40];
            int k;
            GetWindowText(g_btn[i], t, (int)sizeof(t));
            for (k = 0; t[k]; k++)
                if (t[k] == '&' && lc((unsigned char)t[k + 1]) == lc((int)wp)) {
                    if (IsWindowEnabled(g_btn[i]))
                        frame_command(GetDlgCtrlID(g_btn[i]));
                    return 0;
                }
        }
        break;
    }

    case WM_DESTROY:
        popup_close();
        if (g_history) DestroyWindow(g_history);
        g_frame = g_view = g_nsr = 0;
        g_nbtn = 0;
        close_file();
        g_nback = g_nhist = 0;
        kprintf("help: closed\n");
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ---- the entry points --------------------------------------------------- */

static void register_one(const char *name, WNDPROC proc, HCURSOR cur,
                         HBRUSH bg, HICON icon)
{
    WNDCLASS wc;
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = icon;
    wc.hCursor       = cur;
    wc.hbrBackground = bg;
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = name;
    RegisterClass(&wc);
}

/*
 * At boot, because a class or a cursor made while a Win16 task is
 * running would be that task's, and swept when it ended - and WinHelp
 * is called from inside one.
 */
void winhelp_init(void)
{
    HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);
    int i;

    for (i = 0; i < 3; i++) {
        g_lay[i].runs  = g_runs[i];
        g_lay[i].hots  = g_hots[i];
        g_lay[i].arena = g_arena[i];
        g_lay[i].pics  = g_pics[i];
    }
    g_hand = build_hand();
    register_one("WHFrame", frame_proc, 0, white, IDI_HELP);
    register_one("WHTopic", view_proc, 0, white, 0);
    register_one("WHNsr", nsr_proc, 0, white, 0);
    register_one("WHPopup", popup_proc, 0, white, 0);
    register_one("WHHistory", history_proc, 0, white, 0);
}

static int ensure_window(void)
{
    int sx, sy, x;

    if (g_frame) {
        if (IsIconic(g_frame)) ShowWindow(g_frame, SW_RESTORE);
        BringWindowToTop(g_frame);
        SetActiveWindow(g_frame);
        return 1;
    }
    sx = wm_metric(SM_CXSCREEN);
    sy = wm_metric(SM_CYSCREEN);
    x  = sx / 3;
    g_frame = CreateWindow("WHFrame", g_open && g_h.title[0] ? g_h.title
                           : S_TITLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           x, 2, sx - x - 2, sy - 4, 0, build_menu(), 0, NULL);
    if (!g_frame) return 0;
    g_view = CreateWindow("WHTopic", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL
                          | WS_HSCROLL,
                          0, BAR_H, 10, 10, g_frame, 0, 0, NULL);
    make_buttons();
    frame_layout();
    SetActiveWindow(g_frame);
    SetFocus(g_view);
    return 1;
}

/*
 * WinHelp. TRUE when the help is shown, or when there was nothing to
 * show it in and nothing was asked - HELP_QUIT, which 16.44 recorded is
 * on the way out of twenty-one of the twenty-four.
 */
int winhelp_request(const char *file, UINT cmd, DWORD data,
                    const char *key)
{
    kprintf("help: WinHelp(\"%s\", 0x%x)\n", file ? file : "", (uint32_t)cmd);

    switch (cmd) {
    case HELP_QUIT:
        if (g_frame) DestroyWindow(g_frame);
        return 1;
    case HELP_SETWINPOS:
    case HELP_MULTIKEY:
        return 1;
    case HELP_HELPONHELP:
        file = "WINHELP.HLP";
        break;
    }

    if (!file || !file[0]) {
        if (!g_open) return 0;
    } else if (!open_file(file, 0)) {
        return 0;
    }
    /* A context popup stands on its own, with no help window behind it. */
    if (cmd == HELP_CONTEXTPOPUP) {
        POINT pt;
        g_pop_off = hlp_map(&g_h, data);
        if (g_pop_off == HLP_NONE) return 0;
        GetCursorPos(&pt);
        popup_hash(NULL, 0, pt, 0);
        return 1;
    }
    if (!ensure_window()) return 0;
    if (g_frame) {
        SetWindowText(g_frame, g_h.title[0] ? g_h.title : S_TITLE);
        make_buttons();
    }

    switch (cmd) {
    case HELP_CONTEXT: {
        uint32_t off = hlp_map(&g_h, data);
        if (off == HLP_NONE) { say("There is no such Help topic."); return 0; }
        return show_offset(off, 1);
    }
    case HELP_KEY:
    case HELP_PARTIALKEY: {
        int n = hlp_keywords(&g_h), k, count = 0;
        char kw[64];
        if (cmd == HELP_KEY && key && key[0]) {
            for (k = 0; k < n; k++)
                if (hlp_keyword(&g_h, k, kw, (int)sizeof(kw), &count)
                    && sieq(kw, key) && count == 1)
                    return show_offset(hlp_keyword_topic(&g_h, k, 0), 1);
        }
        if (g_topic < 0) show_contents(0);
        search(key);
        return 1;
    }
    case HELP_COMMAND:
        if (key) run_macro(key);
        if (g_topic < 0) show_contents(0);
        return 1;
    default:                    /* HELP_INDEX, HELP_FORCEFILE, HELP_HELPONHELP */
        show_contents(g_topic >= 0);
        return 1;
    }
}

int winhelp_show(const char *file)
{
    return winhelp_request(file, HELP_INDEX, 0, NULL);
}
