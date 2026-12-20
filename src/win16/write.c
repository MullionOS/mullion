/*
 * write.c - Write, written here.
 *
 * Milestone 17.8, the last of 17.7's line and the one the measurement
 * put behind a decision: Write's Character menu needs GDI to have more
 * than one face, and October 2026 gave it three - Liberation Sans,
 * Serif and Mono behind CreateFont, and ChooseFont as COMMDLG's own
 * dialog. This is what they were for.
 *
 * The method is 17.1's: **everything that could be measured was
 * measured out of the real WRITE.EXE**, a binary this machine's owner
 * lawfully holds, and out of three .WRI files on the same media.
 *
 * Measured:
 *
 *   - the MENU, 72 items in seven popups, with the real ids
 *     (`menuscan.py --dump`), and its ACCELERATORS - F3 to F8 and the
 *     Control letters;
 *   - every DIALOG template this uses, control for control
 *     (`dlgscan.py --dump`);
 *   - the strings it shows, at their real ids (`nedump -s`): "Write -
 *     " and "(Untitled)", the save prompt, "Text not found.", the
 *     file filters, the measurement units;
 *   - **the .WRI FORMAT**, checked against README.WRI, WININI.WRI and
 *     PRINTERS.WRI rather than remembered: a 128-byte header, the text
 *     from byte 128, then 128-byte pages of character runs, paragraph
 *     runs, the section, and the font table. What every field of the
 *     samples says is written down where it is read and written below;
 *   - the window's own furniture, off 16.38's picture of the real one
 *     running here (`docs/screenshots/16-write.png`): an eighteen
 *     pixel selection bar to the left of the text, and a black "Page
 *     1" box 120 pixels wide where the horizontal scroll bar begins.
 *
 * Chosen here, and each is recorded under "Fidelity: still unverified":
 * a new document's font, Arial 10 point; superscript and subscript as
 * a raise of three points with no change of size, which is what the one
 * superscript in the samples carries; the end mark's pixels; and the
 * window's default size.
 *
 * NOT HERE, and each is a gap rather than a pretence: headers and
 * footers, the ruler, pictures, OLE objects, decimal tabs aligned on
 * the point, and the Word for DOS formats. A .WRI that carries a
 * header, a footer or a picture is opened without it, and the log says
 * so. Printing arrived in 19.2 - see print_doc.
 */

#include <windows.h>
#include <commdlg.h>
#include <string.h>
#include "prt.h"

/* ---- the real one's own ids, out of its MENU resource ------------- */

#define IDM_NEW         4097
#define IDM_OPEN        4098
#define IDM_SAVE        4099
#define IDM_SAVEAS      4100
#define IDM_REPAGINATE  4103
#define IDM_EXIT        4104
#define IDM_UNDO        4112
#define IDM_CUT         4113
#define IDM_COPY        4114
#define IDM_PASTE       4115
#define IDM_FIND        4128
#define IDM_FINDNEXT    4129
#define IDM_REPLACE     4130
#define IDM_GOTO        4131
#define IDM_REGULAR     4160
#define IDM_BOLD        4161
#define IDM_ITALIC      4162
#define IDM_ULINE       4163
#define IDM_SUPER       4164
#define IDM_SUB         4165
#define IDM_REDUCE      4166
#define IDM_ENLARGE     4167
#define IDM_FONTS       4168
#define IDM_NORMAL      4224
#define IDM_LEFT        4225
#define IDM_CENTER      4226
#define IDM_RIGHT       4227
#define IDM_JUSTIFY     4228
#define IDM_SINGLE      4229
#define IDM_ONEHALF     4230
#define IDM_DOUBLE      4231
#define IDM_INDENTS     4232
#define IDM_TABS        4355
#define IDM_PAGELAYOUT  4356
#define IDM_CONTENTS    4608
#define IDM_HELPSEARCH  4609
#define IDM_HOWTOUSE    4610
#define IDM_ABOUT       4611

/* ---- limits --------------------------------------------------------- */

/*
 * **A GLOBAL BLOCK IS AT MOST 64K HERE**, which 17.7 measured for the
 * clipboard, so the text is one block of 65,000 characters. README.WRI,
 * the largest .WRI on the media, is 60,322 characters once the CR of each
 * CRLF is gone - which a first cap of sixty thousand refused, measured
 * by opening it. Each character carries two
 * bytes beside it in blocks of the same length: an index into the
 * character formats and, at a paragraph mark, one into the paragraph
 * formats.
 */
#define MAXCP       65000u
#define MAXLINES    4000
#define UNDOMAX     16000u
#define CLIPMAX     16000u
#define NCHP        255
#define NPAP        64
#define NFFN        32
#define NTAB        12
#define NFC         10

#define SELBAR      18          /* measured: the text's left edge */
#define PAGEINFO_W  120         /* measured: the "Page 1" box */
#define DEFTAB      720         /* twips: a tab stop every half inch */

typedef struct {
    BYTE ftc;                   /* index into the document's fonts */
    BYTE hps;                   /* size in half points */
    BYTE flags;
    signed char pos;            /* raise in half points; negative lowers */
} CHP;

#define CHP_BOLD    1
#define CHP_ITALIC  2
#define CHP_ULINE   4

typedef struct {
    BYTE jc;                    /* 0 left, 1 centred, 2 right, 3 justified */
    BYTE spc;                   /* line spacing in half lines: 2, 3 or 4 */
    BYTE ntab;
    int  left, right, first;    /* twips; first is relative to left */
    int  tab[NTAB];             /* twips from the left margin */
    WORD dec;                   /* bit n: tab n is a decimal tab */
} PAP;

typedef struct {
    char name[32];
    BYTE ff;                    /* FF_ family bits, as the file stores them */
} FFN;

typedef struct {
    WORD cp;                    /* the first character on the line */
    BYTE h;                     /* height including the spacing */
    BYTE asc;                   /* baseline below the top */
    BYTE th;                    /* the text's own height, for the caret */
    BYTE flags;
    int  x;                     /* left edge of the text, from the margin */
    int  extra;                 /* justification, spread over nsp spaces */
    WORD nsp;
    WORD page;
} LINE;

#define LF_PARA     1           /* the line ends its paragraph */
#define LF_PAGE     2           /* the line begins a page */

typedef struct {
    int    used;
    BYTE   chp;
    HFONT  font;
    int    asc, h, off;         /* off: how far the run is raised, px */
    int    w[256];
} FONTC;

/* ---- the state ------------------------------------------------------ */

static HANDLE g_inst;
static HWND   g_frame, g_doc, g_vs, g_hs, g_pg;
static HDC    g_mdc;            /* measures; never draws */

static char __far *T;           /* the text; always ends in a '\n' */
static BYTE __far *CF;          /* a character format per character */
static BYTE __far *PF;          /* a paragraph format, read at each '\n' */
static WORD   g_len;
static LINE __far *L;
static int    g_nl;

static CHP    g_chp[NCHP];
static int    g_nchp;
static PAP    g_pap[NPAP];
static int    g_npap;
static FFN    g_ffn[NFFN];
static int    g_nffn;

static FONTC  g_fc[NFC];
static int    g_fcnext;

/* The section: one per document here, as Write's own UI offers. */
static long   g_yamac = 15840, g_xamac = 12240;
static int    g_mleft = 1800, g_mright = 1800, g_mtop = 1440, g_mbottom = 1440;
static int    g_pgn = 1;
static int    g_cm;             /* measurements in centimetres */

static WORD   g_anchor, g_caret;
static BYTE   g_ins;            /* the format typing will use */
static int    g_goalx = -1;
static int    g_top, g_xoff;
static int    g_dirty, g_astext, g_shpages;
static char   g_file[144];

static int    g_dragging;

/* One level of undo, in two sets of buffers that swap places. */
static char __far *UT[2];
static BYTE __far *UC[2];
static BYTE __far *UP[2];
static int    g_ub;
static struct { int valid, kind; WORD at, oldn, newn; } g_u;
#define UK_TYPING   4
#define UK_EDITING  2
#define UK_FORMAT   3

/* The last copy, kept formatted so a paste back into Write keeps it. */
static char __far *KT;
static BYTE __far *KC;
static BYTE __far *KP;
static WORD   g_kn;
static HANDLE g_kh;

static char   g_find[256], g_repl[256];
static int    g_fword, g_fcase;

/* ---- small things --------------------------------------------------- */

/* Twips to pixels at the 96 dots to the inch this kernel reports. */
static int TW(long t)
{
    return (int)((t * 96L + (t >= 0 ? 720L : -720L)) / 1440L);
}

static void str(int id, char *buf, int max, const char *fallback)
{
    if (!LoadString(g_inst, id, buf, max)) lstrcpy(buf, (LPSTR)fallback);
}

static void say(int id, const char *fallback, const char *arg, UINT style,
                int *answer)
{
    char fmt[256], out[400], cap[32];
    int r;

    str(id, fmt, sizeof fmt, fallback);
    str(28676, cap, sizeof cap, "Write");
    if (arg) wsprintf(out, fmt, (LPSTR)arg);
    else lstrcpy(out, fmt);
    r = MessageBox(g_frame, out, cap, style);
    if (answer) *answer = r;
}

static WORD selmin(void) { return g_anchor < g_caret ? g_anchor : g_caret; }
static WORD selmax(void) { return g_anchor > g_caret ? g_anchor : g_caret; }

static BYTE fold(BYTE c)
{
    if (c >= 'a' && c <= 'z') return (BYTE)(c - 32);
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return (BYTE)(c - 32);
    return c;
}

static int wordch(BYTE c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') || c >= 0xC0;
}

static char __far *falloc(WORD bytes)
{
    HANDLE h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (DWORD)bytes);

    return h ? (char __far *)GlobalLock(h) : NULL;
}

/* ---- the format tables ---------------------------------------------- */

static BYTE chp_index(const CHP *c, BYTE fallback)
{
    int i;

    for (i = 0; i < g_nchp; i++)
        if (g_chp[i].ftc == c->ftc && g_chp[i].hps == c->hps &&
            g_chp[i].flags == c->flags && g_chp[i].pos == c->pos)
            return (BYTE)i;
    if (g_nchp >= NCHP) return fallback;
    g_chp[g_nchp] = *c;
    return (BYTE)g_nchp++;
}

static int pap_same(const PAP *a, const PAP *b)
{
    int i;

    if (a->jc != b->jc || a->spc != b->spc || a->ntab != b->ntab ||
        a->left != b->left || a->right != b->right ||
        a->first != b->first || a->dec != b->dec)
        return 0;
    for (i = 0; i < a->ntab; i++)
        if (a->tab[i] != b->tab[i]) return 0;
    return 1;
}

static BYTE pap_index(const PAP *p, BYTE fallback)
{
    int i;

    for (i = 0; i < g_npap; i++)
        if (pap_same(&g_pap[i], p)) return (BYTE)i;
    if (g_npap >= NPAP) return fallback;
    g_pap[g_npap] = *p;
    return (BYTE)g_npap++;
}

static void pap_default(PAP *p)
{
    memset(p, 0, sizeof *p);
    p->spc = 2;
}

/* A face by name, added if the document has not used it before. */
static BYTE font_index(const char __far *name, BYTE ff)
{
    int i, n;

    for (i = 0; i < g_nffn; i++)
        if (!lstrcmpi(g_ffn[i].name, (LPSTR)name)) return (BYTE)i;
    if (g_nffn >= NFFN) return 0;
    for (n = 0; name[n] && n < 31; n++) g_ffn[g_nffn].name[n] = name[n];
    g_ffn[g_nffn].name[n] = '\0';
    g_ffn[g_nffn].ff = ff;
    return (BYTE)g_nffn++;
}

/* ---- fonts, measured once per format -------------------------------- */

static int hps_px(int hps)
{
    return (int)(((long)hps * 96L + 72L) / 144L);
}

static void font_flush(void)
{
    int i;

    SelectObject(g_mdc, GetStockObject(SYSTEM_FONT));
    for (i = 0; i < NFC; i++) {
        if (g_fc[i].used) DeleteObject(g_fc[i].font);
        g_fc[i].used = 0;
    }
}

static FONTC *font_for(BYTE k)
{
    static FONTC *last;
    FONTC *f;
    LOGFONT lf;
    TEXTMETRIC tm;
    const CHP *c = &g_chp[k];
    int i;

    if (last && last->used && last->chp == k) return last;
    for (i = 0; i < NFC; i++)
        if (g_fc[i].used && g_fc[i].chp == k) return last = &g_fc[i];

    f = &g_fc[g_fcnext];
    g_fcnext = (g_fcnext + 1) % NFC;
    SelectObject(g_mdc, GetStockObject(SYSTEM_FONT));
    if (f->used) DeleteObject(f->font);

    memset(&lf, 0, sizeof lf);
    lf.lfHeight = -hps_px(c->hps);
    lf.lfWeight = (c->flags & CHP_BOLD) ? 700 : 400;
    lf.lfItalic = (BYTE)((c->flags & CHP_ITALIC) ? 1 : 0);
    lf.lfUnderline = (BYTE)((c->flags & CHP_ULINE) ? 1 : 0);
    lf.lfPitchAndFamily = g_ffn[c->ftc].ff;
    lstrcpy(lf.lfFaceName, g_ffn[c->ftc].name);

    f->font = CreateFontIndirect(&lf);
    f->chp = k;
    f->used = 1;
    SelectObject(g_mdc, f->font);
    GetTextMetrics(g_mdc, &tm);
    f->asc = tm.tmAscent;
    f->h = tm.tmHeight;
    f->off = hps_px(c->pos);
    GetCharWidth(g_mdc, 0, 255, (int FAR *)f->w);
    SelectObject(g_mdc, GetStockObject(SYSTEM_FONT));
    return last = f;
}

static int cw(BYTE k, BYTE c)
{
    return font_for(k)->w[c];
}

/* ---- the document --------------------------------------------------- */

static WORD para_end(WORD cp)
{
    while (cp < g_len - 1 && T[cp] != '\n') cp++;
    return cp;
}

static WORD para_start(WORD cp)
{
    while (cp > 0 && T[cp - 1] != '\n') cp--;
    return cp;
}

static int textw(void)
{
    return TW(g_xamac - g_mleft - g_mright);
}

static int next_tab(int x, const PAP *p)
{
    int i, t;

    for (i = 0; i < p->ntab; i++) {
        t = TW(p->tab[i]);
        if (t > x) return t;
    }
    t = TW(DEFTAB);
    return (x / t + 1) * t;
}

/*
 * **THE LINES ARE COMPUTED, NOT KEPT ACROSS AN EDIT**, which is 16.20's
 * decision for the EDIT control one application along: a table that is
 * patched can disagree with the text, and one rebuilt from it cannot.
 * Sixty thousand characters is a few milliseconds of arithmetic, because
 * a width is a table lookup in the font cache rather than a call.
 *
 * Write wraps at the PAGE's text width and not the window's - a document
 * is laid out for the paper, and a narrow window scrolls sideways.
 */
static void layout(void)
{
    WORD cp = 0;
    int n = 0, y = 0, pageh, avail0, force = 0;
    WORD page = (WORD)g_pgn;

    pageh = TW(g_yamac - g_mtop - g_mbottom);
    avail0 = textw();

    while (cp < g_len && n < MAXLINES) {
        WORD pe = para_end(cp);
        const PAP *p = &g_pap[PF[pe]];
        WORD s = cp;
        int first = 1;

        for (;;) {
            LINE __far *ln = &L[n];
            int org = TW(p->left) + (first ? TW(p->first) : 0);
            int avail = avail0 - TW(p->right) - org;
            int x = 0, w, maxh = 0, maxasc = 0, width;
            WORD i, end, brk = 0, v, j;
            int para = 0, pagebreak = 0;

            if (avail < 16) avail = 16;
            for (i = s; i < pe; i++) {
                BYTE c = (BYTE)T[i];

                if (c == 0x0C) { i++; pagebreak = 1; break; }
                if (c == '\t') w = next_tab(org + x, p) - (org + x);
                else w = cw(CF[i], c);
                if (c != ' ' && x + w > avail && i > s) break;
                x += w;
                if (c == ' ' || c == '-' || c == '\t') brk = i + 1;
            }
            if (pagebreak) end = i;
            else if (i >= pe) { end = pe + 1; para = 1; }
            else end = brk > s ? brk : i;

            /* the visible end, without the spaces a wrap leaves behind */
            v = para ? pe : end;
            if (pagebreak) v = end;
            while (v > s && T[v - 1] == ' ') v--;

            width = 0;
            for (j = s; j < v; j++) {
                BYTE c = (BYTE)T[j];

                if (c == '\t') width = next_tab(org + width, p) - org;
                else if (c != 0x0C) width += cw(CF[j], c);
            }
            for (j = s; j < end; j++) {
                FONTC *f = font_for(CF[j]);

                if (f->h + f->off > maxh) maxh = f->h + f->off;
                if (f->asc + f->off > maxasc) maxasc = f->asc + f->off;
            }
            if (!maxh) {
                FONTC *f = font_for(CF[pe]);

                maxh = f->h;
                maxasc = f->asc;
            }

            ln->cp = s;
            ln->th = (BYTE)(maxh > 255 ? 255 : maxh);
            ln->h = (BYTE)((maxh * p->spc / 2) > 255 ? 255 : maxh * p->spc / 2);
            ln->asc = (BYTE)(maxasc > 255 ? 255 : maxasc);
            ln->flags = (BYTE)(para ? LF_PARA : 0);
            ln->x = org;
            ln->extra = 0;
            ln->nsp = 0;
            if (p->jc == 1) ln->x = org + (avail - width) / 2;
            else if (p->jc == 2) ln->x = org + avail - width;
            else if (p->jc == 3 && !para && !pagebreak && avail > width) {
                for (j = s; j < v; j++) if (T[j] == ' ') ln->nsp++;
                if (ln->nsp) ln->extra = avail - width;
            }
            if (n == 0 || force || (y + ln->h > pageh && y > 0)) {
                if (n) page++;
                ln->flags |= LF_PAGE;
                y = 0;
                force = 0;
            }
            ln->page = page;
            y += ln->h;
            if (pagebreak) force = 1;
            n++;

            s = end;
            first = 0;
            if (s > pe || n >= MAXLINES) break;
        }
        cp = pe + 1;
    }
    if (n >= MAXLINES && cp < g_len)
        OutputDebugString("write: more lines than the table holds\r\n");
    g_nl = n;
}

static WORD line_end(int li)
{
    return li + 1 < g_nl ? L[li + 1].cp : g_len;
}

static int line_of(WORD cp)
{
    int lo = 0, hi = g_nl - 1, mid;

    while (lo < hi) {
        mid = (lo + hi + 1) / 2;
        if (L[mid].cp <= cp) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

/*
 * The advance of the character at i on line li, given the x it starts
 * at. One function for the paint, the caret and the hit test, so that
 * where a character is drawn and where a click lands cannot disagree -
 * which is 16.36's justification rule arriving in an application.
 */
static int advance(int li, WORD i, int x, WORD *spaces)
{
    LINE __far *ln = &L[li];
    BYTE c = (BYTE)T[i];
    const PAP *p = &g_pap[PF[para_end(ln->cp)]];
    int w;

    if (c == '\t') return next_tab(x, p) - x;
    if (c == '\n' || c == 0x0C) return 0;
    w = cw(CF[i], c);
    if (c == ' ' && ln->nsp && *spaces < ln->nsp) {
        w += ln->extra / ln->nsp + ((int)*spaces < ln->extra % ln->nsp);
        (*spaces)++;
    }
    return w;
}

static int x_of(int li, WORD cp)
{
    LINE __far *ln = &L[li];
    int x = ln->x;
    WORD i, end = line_end(li), sp = 0;

    for (i = ln->cp; i < cp && i < end; i++) x += advance(li, i, x, &sp);
    return x;
}

/* Where the caret may stand on a line: before its mark, or at its end. */
static WORD line_last(int li)
{
    WORD end = line_end(li);

    if (L[li].flags & LF_PARA) return end - 1;
    if (end > L[li].cp && T[end - 1] == ' ' && li + 1 < g_nl) return end - 1;
    if (li + 1 >= g_nl) return g_len - 1;
    return end;
}

static WORD cp_at(int li, int px)
{
    WORD i, last = line_last(li), sp = 0;
    int x = L[li].x, w;

    for (i = L[li].cp; i < last; i++) {
        w = advance(li, i, x, &sp);
        if (px < x + w / 2) return i;
        x += w;
    }
    return last;
}

/* ---- the view ------------------------------------------------------- */

static int doc_height(void)
{
    RECT r;

    GetClientRect(g_doc, &r);
    return r.bottom;
}

static int doc_width(void)
{
    RECT r;

    GetClientRect(g_doc, &r);
    return r.right;
}

static int y_of_line(int li)
{
    int y = 0, i;

    if (li < g_top) {
        for (i = li; i < g_top; i++) y -= L[i].h;
        return y;
    }
    for (i = g_top; i < li; i++) y += L[i].h;
    return y;
}

static void update_page_box(void)
{
    if (g_pg) InvalidateRect(g_pg, NULL, TRUE);
}

static void update_scroll(void)
{
    int range = SELBAR + textw() + 24 - doc_width();

    SetScrollRange(g_vs, SB_CTL, 0, g_nl > 1 ? g_nl - 1 : 1, FALSE);
    SetScrollPos(g_vs, SB_CTL, g_top, TRUE);
    if (range < 0) range = 0;
    if (g_xoff > range) g_xoff = range;
    SetScrollRange(g_hs, SB_CTL, 0, range ? range : 1, FALSE);
    SetScrollPos(g_hs, SB_CTL, g_xoff, TRUE);
}

static void place_caret(void)
{
    int li, y, x;

    if (GetFocus() != g_doc) return;
    li = line_of(g_caret);
    y = y_of_line(li);
    x = SELBAR + x_of(li, g_caret) - g_xoff;
    DestroyCaret();
    CreateCaret(g_doc, NULL, 1, L[li].th ? L[li].th : 13);
    SetCaretPos(x, y);
    /* the caret shows only when nothing is selected, as Write's did */
    if (g_anchor == g_caret) ShowCaret(g_doc);
}

static void ensure_visible(void)
{
    int li = line_of(g_caret), h = doc_height(), w = doc_width(), x;

    if (li < g_top) g_top = li;
    while (g_top < li && y_of_line(li) + L[li].h > h) g_top++;

    x = SELBAR + x_of(li, g_caret);
    if (x - g_xoff < SELBAR) g_xoff = x - SELBAR - 40;
    if (x - g_xoff > w - 4) g_xoff = x - w + 40;
    if (g_xoff < 0) g_xoff = 0;
}

static void refresh(int relayout)
{
    if (relayout) layout();
    if (g_caret >= g_len) g_caret = g_len - 1;
    if (g_anchor >= g_len) g_anchor = g_len - 1;
    ensure_visible();
    update_scroll();
    InvalidateRect(g_doc, NULL, TRUE);
    update_page_box();
    place_caret();
}

/* The format typing takes: the character before the caret, or for an
   empty paragraph its mark's. */
static void pick_ins(void)
{
    WORD c = selmin();

    if (c > 0 && T[c - 1] != '\n') g_ins = CF[c - 1];
    else g_ins = CF[c];
}

static void set_sel(WORD anchor, WORD caret)
{
    if (anchor >= g_len) anchor = g_len - 1;
    if (caret >= g_len) caret = g_len - 1;
    g_anchor = anchor;
    g_caret = caret;
    pick_ins();
}

/* ---- painting ------------------------------------------------------- */

/*
 * **THE END MARK IS DRAWN HERE IN PIXELS.** WRITE.EXE draws it as a
 * character the system font has and ours does not - 16.38's picture of
 * it shows the question mark FONT_MISSING gives - and what is believed
 * to be there is the currency sign, a small square with a tick at each
 * corner. So it is that shape, seven pixels on a side, and recorded as
 * artwork chosen rather than measured.
 */
static void end_mark(HDC dc, int x, int base)
{
    static const char *art[7] = {
        "X.....X", ".XXXXX.", ".X...X.", ".X...X.", ".X...X.", ".XXXXX.",
        "X.....X"
    };
    int r, c;

    for (r = 0; r < 7; r++)
        for (c = 0; c < 7; c++)
            if (art[r][c] == 'X') SetPixel(dc, x + c, base - 7 + r, RGB(0, 0, 0));
}

/*
 * **PRINTING DRAWS THE SAME LINES**, at the page's left margin rather
 * than past the selection bar, and without the three things that are
 * the screen's: the end mark, the page chevrons and the selection.
 * `g_print` is that margin in screen pixels, or nought on the screen.
 */
static int g_print;

static void draw_line(HDC dc, int li, int y)
{
    LINE __far *ln = &L[li];
    WORD i, end = line_end(li), a = selmin(), b = selmax(), sp = 0, run = 0;
    int x = ln->x, sx = 0, base = y + ln->asc, w;
    int SELBAR_ = g_print ? g_print + g_xoff : SELBAR;
    BYTE k = 0;
    char buf[160];
    FONTC *f;

    for (i = ln->cp; i <= end; i++) {
        BYTE c = i < end ? (BYTE)T[i] : 0;
        int flush = i == end || run >= sizeof buf || CF[i] != k ||
                    c == '\t' || c == '\n' || c == 0x0C;

        if (run && flush) {
            SelectObject(dc, GetStockObject(SYSTEM_FONT));
            f = font_for(k);
            SelectObject(dc, f->font);
            TextOut(dc, SELBAR_ - g_xoff + sx, base - f->asc - f->off, buf, run);
            run = 0;
        }
        if (i == end) break;
        w = advance(li, i, x, &sp);
        if (c >= ' ') {
            if (!run) { sx = x; k = CF[i]; }
            buf[run++] = (char)c;
            if (c == ' ' && ln->nsp) {
                SelectObject(dc, GetStockObject(SYSTEM_FONT));
                f = font_for(k);
                SelectObject(dc, f->font);
                TextOut(dc, SELBAR_ - g_xoff + sx, base - f->asc - f->off, buf, run);
                run = 0;
            }
        }
        x += w;
    }
    SelectObject(dc, GetStockObject(SYSTEM_FONT));
    if (g_print) return;

    if (end == g_len) end_mark(dc, SELBAR - g_xoff + x_of(li, g_len - 1), base);

    /*
     * **A PAGE BREAK IS SHOWN ONLY AFTER REPAGINATE**, which is how
     * Write behaved: the chevrons in the selection bar are the record
     * of the last pagination rather than a live view. Ours are two
     * greater-than signs, because the system font has no guillemet.
     */
    if (g_shpages && (ln->flags & LF_PAGE) && li > 0)
        TextOut(dc, 2 - g_xoff, y, ">>", 2);

    if (a < b && a < end && b > ln->cp) {
        RECT r;
        WORD last = (ln->flags & LF_PARA) ? end - 1 : end;
        int x1;

        r.left = SELBAR - g_xoff + (a <= ln->cp ? ln->x : x_of(li, a));
        x1 = x_of(li, b < last ? b : last);
        if (b > last) x1 += 6;
        r.right = SELBAR - g_xoff + x1;
        r.top = y;
        r.bottom = y + ln->h;
        if (r.right > r.left) InvertRect(dc, &r);
    }
}

static void paint_doc(HDC dc, const RECT *rc)
{
    int y = 0, li;

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0, 0, 0));
    for (li = g_top; li < g_nl && y < rc->bottom; li++) {
        if (y + L[li].h > rc->top) draw_line(dc, li, y);
        y += L[li].h;
    }
}

/* ---- Print, milestone 19.2 ------------------------------------------ */

#define IDM_PRINT       4101
#define IDM_PRINTSETUP  4102

/*
 * **THE PRINTED PAGE IS THE SCREEN'S LAYOUT, SCALED.** The lines and
 * the page breaks are the ones Write already computed for the paper -
 * it wraps at the page's text width, not the window's - so each page's
 * lines are drawn through a mapping of ninety-six to the inch onto the
 * printer's own resolution, and the fonts are realized there at their
 * point sizes. What that is not is the real Write's arithmetic, which
 * laid out against the PRINTER's metrics; a line may break a word
 * differently on a printer whose font is wider than the screen's.
 */
static void print_doc(void)
{
    PRINTDLG pd;
    char name[64], doc[96];
    const char *base = g_file;
    HDC dc;
    WORD pages, first, last, p;
    int li, y, cp, ok = 1, i;

    layout();
    pages = g_nl ? L[g_nl - 1].page : (WORD)g_pgn;
    for (i = 0; g_file[i]; i++)
        if (g_file[i] == '\\' || g_file[i] == ':') base = g_file + i + 1;
    if (g_file[0]) lstrcpyn(name, (LPSTR)base, sizeof name);
    else str(28677, name, sizeof name, "(Untitled)");

    memset(&pd, 0, sizeof pd);
    pd.Flags = PD_NOSELECTION;
    pd.nFromPage = (WORD)g_pgn;
    pd.nToPage = pages;
    pd.nMinPage = (WORD)g_pgn;
    pd.nMaxPage = pages;
    pd.nCopies = 1;
    dc = prt_dc(g_frame, &pd);
    if (!dc) return;
    first = (pd.Flags & PD_PAGENUMS) ? pd.nFromPage : (WORD)g_pgn;
    last = (pd.Flags & PD_PAGENUMS) ? pd.nToPage : pages;

    str(28676, doc, sizeof doc, "Write");
    lstrcat(doc, " - ");
    lstrcat(doc, name);
    if (!prt_begin(dc, g_frame, g_inst, "PRINTING", 100, doc, name)) {
        say(8226, "Cannot print.", NULL, MB_OK, NULL);
        return;
    }

    g_print = TW(g_mleft);
    for (cp = 0; cp < (int)pd.nCopies && ok; cp++)
        for (p = first; p <= last && ok; p++) {
            if (StartPage(dc) <= 0) { ok = 0; break; }
            SetMapMode(dc, MM_ANISOTROPIC);
            SetWindowExt(dc, 96, 96);
            SetViewportExt(dc, GetDeviceCaps(dc, LOGPIXELSX),
                           GetDeviceCaps(dc, LOGPIXELSY));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(0, 0, 0));
            y = TW(g_mtop);
            for (li = 0; li < g_nl; li++) {
                if (L[li].page != p) continue;
                draw_line(dc, li, y);
                y += L[li].h;
            }
            if (EndPage(dc) <= 0 || prt_cancelled()) ok = 0;
        }
    g_print = 0;
    if (prt_end(dc, g_frame, ok) <= 0 && ok)
        say(8226, "Cannot print.", NULL, MB_OK, NULL);
}

/* ---- editing, and the one level of undo ----------------------------- */

static void undo_save(WORD at, WORD del, WORD newn, int kind)
{
    WORD i;

    if (kind == UK_TYPING && g_u.valid && g_u.kind == UK_TYPING &&
        del == 0 && at == g_u.at + g_u.newn) {
        g_u.newn += newn;
        return;
    }
    if (kind == UK_TYPING && g_u.valid && g_u.kind == UK_TYPING &&
        del == 1 && newn == 0 && g_u.newn > 0 &&
        at + 1 == g_u.at + g_u.newn) {
        g_u.newn--;
        return;
    }
    g_u.kind = kind;
    g_u.at = at;
    g_u.oldn = del;
    g_u.newn = newn;
    g_u.valid = del <= UNDOMAX;
    if (!g_u.valid) return;
    for (i = 0; i < del; i++) {
        UT[g_ub][i] = T[at + i];
        UC[g_ub][i] = CF[at + i];
        UP[g_ub][i] = PF[at + i];
    }
}

/*
 * Replace [at, at + del) by n characters. A new paragraph mark takes the
 * format of the paragraph it is typed into, which is what splitting a
 * paragraph in two means; the sentinel at the end is never deleted.
 */
static int replace(WORD at, WORD del, const char __far *src,
                   const BYTE __far *scf, const BYTE __far *spf, WORD n,
                   BYTE cf)
{
    WORD i;
    BYTE pf;

    if (at + del > g_len - 1) del = g_len - 1 - at;
    if ((long)g_len - del + n > (long)MAXCP) {
        say(8219, "Write has run out of memory for that.",
            NULL, MB_OK, NULL);
        return 0;
    }
    pf = PF[para_end(at + del)];
    _fmemmove(T + at + n, T + at + del, g_len - at - del);
    _fmemmove(CF + at + n, CF + at + del, g_len - at - del);
    _fmemmove(PF + at + n, PF + at + del, g_len - at - del);
    for (i = 0; i < n; i++) {
        T[at + i] = src[i];
        CF[at + i] = scf ? scf[i] : cf;
        PF[at + i] = spf ? spf[i] : (BYTE)(src[i] == '\n' ? pf : 0);
    }
    g_len = g_len - del + n;
    g_dirty = 1;
    return 1;
}

static int edit(WORD at, WORD del, const char __far *src, const BYTE __far *scf,
                const BYTE __far *spf, WORD n, BYTE cf, int kind)
{
    if (at + del > g_len - 1) del = g_len - 1 - at;
    if (!del && !n) return 1;
    undo_save(at, del, n, kind);
    if (!replace(at, del, src, scf, spf, n, cf)) {
        g_u.valid = 0;
        return 0;
    }
    return 1;
}

/* Formatting changes nothing but the format bytes, so it is an edit of
   a range by itself: the record holds the range as it was. */
static void format_begin(WORD a, WORD b)
{
    g_u.valid = 0;
    undo_save(a, b - a, b - a, UK_FORMAT);
    g_dirty = 1;
}

static void do_undo(void)
{
    WORD at = g_u.at, oldn = g_u.oldn, newn = g_u.newn, i;
    int other = 1 - g_ub, ok = newn <= UNDOMAX;

    if (!g_u.valid) return;
    for (i = 0; ok && i < newn; i++) {
        UT[other][i] = T[at + i];
        UC[other][i] = CF[at + i];
        UP[other][i] = PF[at + i];
    }
    replace(at, newn, UT[g_ub], UC[g_ub], UP[g_ub], oldn, 0);
    g_ub = other;
    g_u.oldn = newn;
    g_u.newn = oldn;
    g_u.valid = ok;
    if (g_u.kind == UK_TYPING) g_u.kind = UK_EDITING;
    set_sel(at, at + oldn);
    g_goalx = -1;
    refresh(1);
}

static void type_chars(const char *s, WORD n)
{
    WORD a = selmin(), b = selmax();

    if (!edit(a, b - a, (const char __far *)s, NULL, NULL, n, g_ins,
              UK_TYPING))
        return;
    set_sel(a + n, a + n);
    g_goalx = -1;
    refresh(1);
}

static void delete_range(WORD a, WORD b)
{
    BYTE keep = g_ins;

    if (b <= a) return;
    if (!edit(a, b - a, NULL, NULL, NULL, 0, 0, UK_EDITING)) return;
    set_sel(a, a);
    g_ins = keep;
    g_goalx = -1;
    refresh(1);
}

/* ---- the clipboard -------------------------------------------------- */

static void copy_sel(void)
{
    WORD a = selmin(), b = selmax(), i, n = 0, crs = 0;
    HANDLE h;
    char __far *p;

    if (a >= b) return;
    for (i = a; i < b; i++) if (T[i] == '\n') crs++;
    h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, (DWORD)(b - a) + crs + 1);
    if (!h) return;
    p = (char __far *)GlobalLock(h);
    for (i = a; i < b; i++) {
        if (T[i] == '\n') p[n++] = '\r';
        p[n++] = T[i];
    }
    p[n] = '\0';
    GlobalUnlock(h);

    if (!OpenClipboard(g_frame)) { GlobalFree(h); return; }
    EmptyClipboard();
    SetClipboardData(CF_TEXT, h);
    CloseClipboard();

    /*
     * **THE FORMATTED COPY IS KEPT BESIDE IT**, and used only while the
     * clipboard still holds exactly the handle put there - Write had a
     * private format for this, "WRITE Formatted Text", and the private
     * copy is the same promise without a second format to register.
     */
    g_kh = h;
    g_kn = 0;
    if (b - a <= CLIPMAX) {
        for (i = a; i < b; i++) {
            KT[i - a] = T[i];
            KC[i - a] = CF[i];
            KP[i - a] = PF[i];
        }
        g_kn = b - a;
    }
}

static void paste(void)
{
    HANDLE h;
    char __far *p;
    char __far *buf;
    WORD n = 0, i, a = selmin(), b = selmax();

    if (!OpenClipboard(g_frame)) return;
    h = GetClipboardData(CF_TEXT);
    if (h && h == g_kh && g_kn) {
        CloseClipboard();
        if (edit(a, b - a, KT, KC, KP, g_kn, 0, UK_EDITING)) {
            set_sel(a + g_kn, a + g_kn);
            refresh(1);
        }
        return;
    }
    if (!h) { CloseClipboard(); return; }
    p = (char __far *)GlobalLock(h);
    buf = UT[1 - g_ub];         /* the spare undo buffer is free here */
    for (i = 0; p[i] && n < UNDOMAX; i++) {
        BYTE c = (BYTE)p[i];

        if (c == '\r') continue;
        if (c < ' ' && c != '\n' && c != '\t') continue;
        buf[n++] = (char)c;
    }
    GlobalUnlock(h);
    CloseClipboard();
    if (edit(a, b - a, buf, NULL, NULL, n, g_ins, UK_EDITING)) {
        set_sel(a + n, a + n);
        refresh(1);
    }
}

/* ---- character formatting ------------------------------------------- */

static const BYTE g_sizes[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24,
                                 26, 28, 36, 48, 72 };

enum { CO_REGULAR, CO_BOLD, CO_ITALIC, CO_ULINE, CO_SUPER, CO_SUB,
       CO_REDUCE, CO_ENLARGE, CO_FONT };

static BYTE chp_apply(BYTE k, int op, int set, const CHP *font)
{
    CHP c = g_chp[k];
    int i, pt = c.hps / 2;

    switch (op) {
    case CO_REGULAR: c.flags = 0; c.pos = 0; break;
    case CO_BOLD:   c.flags = (BYTE)(set ? c.flags | CHP_BOLD : c.flags & ~CHP_BOLD); break;
    case CO_ITALIC: c.flags = (BYTE)(set ? c.flags | CHP_ITALIC : c.flags & ~CHP_ITALIC); break;
    case CO_ULINE:  c.flags = (BYTE)(set ? c.flags | CHP_ULINE : c.flags & ~CHP_ULINE); break;
    case CO_SUPER:  c.pos = (signed char)(set ? 6 : 0); break;
    case CO_SUB:    c.pos = (signed char)(set ? -6 : 0); break;
    case CO_REDUCE:
        for (i = sizeof g_sizes - 1; i >= 0; i--)
            if (g_sizes[i] < pt) { c.hps = (BYTE)(g_sizes[i] * 2); break; }
        break;
    case CO_ENLARGE:
        for (i = 0; i < (int)sizeof g_sizes; i++)
            if (g_sizes[i] > pt) { c.hps = (BYTE)(g_sizes[i] * 2); break; }
        break;
    case CO_FONT:
        c.ftc = font->ftc;
        c.hps = font->hps;
        c.flags = (BYTE)((c.flags & CHP_ULINE) | font->flags);
        break;
    }
    return chp_index(&c, k);
}

/*
 * A toggle takes its sense from the first character of the selection,
 * which is what Write did: Bold on a half-bold selection makes all of
 * it bold.
 */
static int op_is_set(BYTE k, int op)
{
    const CHP *c = &g_chp[k];

    switch (op) {
    case CO_BOLD:   return (c->flags & CHP_BOLD) != 0;
    case CO_ITALIC: return (c->flags & CHP_ITALIC) != 0;
    case CO_ULINE:  return (c->flags & CHP_ULINE) != 0;
    case CO_SUPER:  return c->pos > 0;
    case CO_SUB:    return c->pos < 0;
    }
    return 0;
}

static void char_format(int op, const CHP *font)
{
    WORD a = selmin(), b = selmax(), i;
    BYTE first = a < b ? CF[a] : g_ins;
    int set = !op_is_set(first, op);

    if (a == b) {
        g_ins = chp_apply(g_ins, op, set, font);
        return;
    }
    format_begin(a, b);
    for (i = a; i < b; i++) CF[i] = chp_apply(CF[i], op, set, font);
    g_ins = CF[a];
    font_flush();
    refresh(1);
}

static void choose_font(void)
{
    CHOOSEFONT cf;
    LOGFONT lf;
    WORD a = selmin();
    const CHP *c = &g_chp[a < selmax() ? CF[a] : g_ins];
    CHP pick;

    memset(&lf, 0, sizeof lf);
    lf.lfHeight = -hps_px(c->hps);
    lf.lfWeight = (c->flags & CHP_BOLD) ? 700 : 400;
    lf.lfItalic = (BYTE)((c->flags & CHP_ITALIC) ? 1 : 0);
    lf.lfPitchAndFamily = g_ffn[c->ftc].ff;
    lstrcpy(lf.lfFaceName, g_ffn[c->ftc].name);

    memset(&cf, 0, sizeof cf);
    cf.lStructSize = sizeof cf;
    cf.hwndOwner = g_frame;
    cf.lpLogFont = &lf;
    cf.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT;
    if (!ChooseFont(&cf)) return;

    /*
     * **THE FILE NAMES THE FACE A 3.1 WRITE WOULD LOOK FOR.** The chooser
     * offers Liberation by its own name, and a .WRI that said "Liberation
     * Sans" would be opened on a real 3.1 machine in whatever its mapper
     * substituted - so each is stored as the TrueType face it is the
     * metric twin of, which this system maps straight back.
     */
    if (!lstrcmpi(lf.lfFaceName, "Liberation Sans"))
        lstrcpy(lf.lfFaceName, "Arial");
    else if (!lstrcmpi(lf.lfFaceName, "Liberation Serif"))
        lstrcpy(lf.lfFaceName, "Times New Roman");
    else if (!lstrcmpi(lf.lfFaceName, "Liberation Mono"))
        lstrcpy(lf.lfFaceName, "Courier New");
    pick.ftc = font_index(lf.lfFaceName, (BYTE)(lf.lfPitchAndFamily & 0xF0));
    pick.hps = (BYTE)(cf.iPointSize >= 40 ? cf.iPointSize / 5 : c->hps);
    if (pick.hps < 8) pick.hps = 8;
    if (pick.hps > 254) pick.hps = 254;
    pick.flags = (BYTE)((lf.lfWeight >= 600 ? CHP_BOLD : 0) |
                        (lf.lfItalic ? CHP_ITALIC : 0));
    pick.pos = 0;
    char_format(CO_FONT, &pick);
}

/* ---- paragraph formatting ------------------------------------------- */

enum { PO_NORMAL, PO_JC, PO_SPC, PO_INDENTS, PO_TABS };

static void para_format(int op, int arg, const PAP *src)
{
    WORD a = selmin(), b = selmax(), ps, pe, i;

    ps = para_start(a);
    pe = para_end(b > a ? b - 1 : b);
    format_begin(ps, pe + 1);
    for (i = ps; i <= pe; i++) {
        PAP p;

        if (T[i] != '\n') continue;
        p = g_pap[PF[i]];
        switch (op) {
        case PO_NORMAL:
            p.jc = 0; p.spc = 2; p.left = p.right = p.first = 0;
            break;
        case PO_JC:  p.jc = (BYTE)arg; break;
        case PO_SPC: p.spc = (BYTE)arg; break;
        case PO_INDENTS:
            p.left = src->left; p.right = src->right; p.first = src->first;
            break;
        }
        PF[i] = pap_index(&p, PF[i]);
    }
    refresh(1);
}

/* ---- measurements --------------------------------------------------- */

static void fmt_twips(int t, char *out)
{
    long unit = g_cm ? 567L : 1440L;
    long v = ((long)(t < 0 ? -t : t) * 100L + unit / 2) / unit;
    char suf[8];
    int whole = (int)(v / 100), frac = (int)(v % 100);

    str(g_cm ? 28687 : 28686, suf, sizeof suf, g_cm ? " cm" : "\"");
    if (!frac) wsprintf(out, "%s%d%s", (LPSTR)(t < 0 ? "-" : ""), whole, (LPSTR)suf);
    else if (frac % 10 == 0)
        wsprintf(out, "%s%d.%d%s", (LPSTR)(t < 0 ? "-" : ""), whole, frac / 10, (LPSTR)suf);
    else
        wsprintf(out, "%s%d.%02d%s", (LPSTR)(t < 0 ? "-" : ""), whole, frac, (LPSTR)suf);
}

/* A number with an optional unit: ", in, cm, pt, p10, p12 or li. The
   unit Write would assume is the one the dialog is set to. Answers 0
   for something that is not a measurement. */
static int parse_twips(const char *s, int *out)
{
    long whole = 0, frac = 0, div = 1, unit = g_cm ? 567L : 1440L;
    int neg = 0, any = 0;

    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { whole = whole * 10 + (*s++ - '0'); any = 1; }
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            if (div < 1000) { frac = frac * 10 + (*s - '0'); div *= 10; }
            s++;
            any = 1;
        }
    }
    if (!any) return 0;
    while (*s == ' ') s++;
    if (*s == '"' || (fold(s[0]) == 'I' && fold(s[1]) == 'N')) unit = 1440L;
    else if (fold(s[0]) == 'C' && fold(s[1]) == 'M') unit = 567L;
    else if (fold(s[0]) == 'P' && fold(s[1]) == 'T') unit = 20L;
    else if (fold(s[0]) == 'P' && s[1] == '1' && s[2] == '0') unit = 144L;
    else if (fold(s[0]) == 'P' && s[1] == '1' && s[2] == '2') unit = 120L;
    else if (fold(s[0]) == 'L' && fold(s[1]) == 'I') unit = 240L;
    else if (*s) return 0;
    whole = whole * unit + (frac * unit + div / 2) / div;
    if (whole > 31680L) return 0;
    *out = (int)(neg ? -whole : whole);
    return 1;
}

static int read_twips(HWND dlg, int id, int *out, int allow_neg)
{
    char buf[40];

    GetDlgItemText(dlg, id, buf, sizeof buf);
    if (!parse_twips(buf, out) || (!allow_neg && *out < 0)) {
        say(8203, "That measurement is out of range.", NULL, MB_OK, NULL);
        SetFocus(GetDlgItem(dlg, id));
        return 0;
    }
    return 1;
}

static void set_twips(HWND dlg, int id, int t)
{
    char buf[40];

    fmt_twips(t, buf);
    SetDlgItemText(dlg, id, buf);
}

/* ---- the dialogs ---------------------------------------------------- */

static PAP g_dlgpap;

BOOL FAR PASCAL _export IndentsProc(HWND dlg, UINT msg, UINT wParam,
                                    LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        set_twips(dlg, 3, g_dlgpap.left);
        set_twips(dlg, 4, g_dlgpap.first);
        set_twips(dlg, 5, g_dlgpap.right);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK) {
            if (!read_twips(dlg, 3, &g_dlgpap.left, 0) ||
                !read_twips(dlg, 4, &g_dlgpap.first, 1) ||
                !read_twips(dlg, 5, &g_dlgpap.right, 0))
                return TRUE;
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export TabsProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    int i, n;

    switch (msg) {
    case WM_INITDIALOG:
        for (i = 0; i < g_dlgpap.ntab; i++) {
            set_twips(dlg, 4 + i, g_dlgpap.tab[i]);
            CheckDlgButton(dlg, 16 + i, (g_dlgpap.dec >> i) & 1);
        }
        return TRUE;
    case WM_COMMAND:
        if (wParam == 3) {
            for (i = 0; i < NTAB; i++) {
                SetDlgItemText(dlg, 4 + i, "");
                CheckDlgButton(dlg, 16 + i, 0);
            }
            return TRUE;
        }
        if (wParam == IDOK) {
            PAP p;

            p = g_dlgpap;
            p.ntab = 0;
            p.dec = 0;
            for (i = 0; i < NTAB; i++) {
                char buf[40];
                int t, j;

                GetDlgItemText(dlg, 4 + i, buf, sizeof buf);
                for (j = 0; buf[j] == ' '; j++) ;
                if (!buf[j]) continue;
                if (!read_twips(dlg, 4 + i, &t, 0) || t == 0) return TRUE;
                /* kept in order, which is how a tab stop is found */
                for (n = p.ntab; n > 0 && p.tab[n - 1] > t; n--) {
                    p.tab[n] = p.tab[n - 1];
                    if (p.dec & (1 << (n - 1))) p.dec |= 1 << n;
                    else p.dec &= ~(1 << n);
                }
                p.tab[n] = t;
                if (IsDlgButtonChecked(dlg, 16 + i)) p.dec |= 1 << n;
                else p.dec &= ~(1 << n);
                p.ntab++;
            }
            g_dlgpap = p;
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

static int g_dlgleft, g_dlgright, g_dlgtop, g_dlgbottom;

static void layout_fields(HWND dlg)
{
    set_twips(dlg, 4, g_dlgleft);
    set_twips(dlg, 5, g_dlgright);
    set_twips(dlg, 6, g_dlgtop);
    set_twips(dlg, 7, g_dlgbottom);
}

BOOL FAR PASCAL _export PageLayoutProc(HWND dlg, UINT msg, UINT wParam,
                                       LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemInt(dlg, 3, g_pgn, FALSE);
        g_dlgleft = g_mleft; g_dlgright = g_mright;
        g_dlgtop = g_mtop; g_dlgbottom = g_mbottom;
        layout_fields(dlg);
        CheckRadioButton(dlg, 8, 9, g_cm ? 9 : 8);
        return TRUE;
    case WM_COMMAND:
        if (wParam == 8 || wParam == 9) {
            /* the fields are re-read in the old unit, then shown in the new */
            int l, r, t, b;

            if (!read_twips(dlg, 4, &l, 0) || !read_twips(dlg, 5, &r, 0) ||
                !read_twips(dlg, 6, &t, 0) || !read_twips(dlg, 7, &b, 0))
                return TRUE;
            g_dlgleft = l; g_dlgright = r; g_dlgtop = t; g_dlgbottom = b;
            g_cm = wParam == 9;
            CheckRadioButton(dlg, 8, 9, g_cm ? 9 : 8);
            layout_fields(dlg);
            return TRUE;
        }
        if (wParam == IDOK) {
            BOOL ok;
            UINT pg = GetDlgItemInt(dlg, 3, &ok, FALSE);
            int l, r, t, b;

            if (!ok || pg < 1 || pg > 32767) {
                say(8202, "Type a whole number from 1 to 32767.",
                    NULL, MB_OK, NULL);
                return TRUE;
            }
            if (!read_twips(dlg, 4, &l, 0) || !read_twips(dlg, 5, &r, 0) ||
                !read_twips(dlg, 6, &t, 0) || !read_twips(dlg, 7, &b, 0))
                return TRUE;
            if ((long)l + r > g_xamac - 720 || (long)t + b > g_yamac - 720) {
                say(8205, "The margins are too wide to leave any room on the page.", NULL, MB_OK,
                    NULL);
                return TRUE;
            }
            g_pgn = (int)pg;
            g_mleft = l; g_mright = r; g_mtop = t; g_mbottom = b;
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export RepaginateProc(HWND dlg, UINT msg, UINT wParam,
                                       LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK || wParam == IDCANCEL) {
            EndDialog(dlg, wParam == IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static int g_gotopage;

BOOL FAR PASCAL _export GotoProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK) {
            BOOL ok;
            UINT n = GetDlgItemInt(dlg, 3, &ok, FALSE);

            if (!ok) {
                say(8200, "That is not a number.", NULL, MB_OK, NULL);
                return TRUE;
            }
            g_gotopage = (int)n;
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

static char g_convmsg[200];

/* The template is the real one's, sized in dialog units for the 8x16
   system font - and our base units are narrower, so a question that
   fitted on two lines then wraps onto three and the last is clipped.
   Grow the label, and everything below it, by what the text needs:
   the layout stays the template's and nothing is cut off. */
static void fit_text(HWND dlg, int id)
{
    HWND s = GetDlgItem(dlg, id), c;
    RECT r, need, w;
    POINT p;
    HDC dc;
    char buf[160];
    int extra;

    GetClientRect(s, &r);
    GetWindowText(s, buf, sizeof buf);
    need = r;
    dc = GetDC(s);
    DrawText(dc, buf, -1, &need, DT_CALCRECT | DT_WORDBREAK | DT_CENTER);
    ReleaseDC(s, dc);
    extra = need.bottom - r.bottom;
    if (extra <= 0) return;
    for (c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        GetWindowRect(c, &w);
        p.x = w.left;
        p.y = w.top;
        ScreenToClient(dlg, &p);
        if (c == s)
            MoveWindow(c, p.x, p.y, w.right - w.left,
                       w.bottom - w.top + extra, FALSE);
        else
            MoveWindow(c, p.x, p.y + extra, w.right - w.left,
                       w.bottom - w.top, FALSE);
    }
    GetWindowRect(dlg, &w);
    MoveWindow(dlg, w.left, w.top, w.right - w.left,
               w.bottom - w.top + extra, FALSE);
}

BOOL FAR PASCAL _export ConvertProc(HWND dlg, UINT msg, UINT wParam,
                                    LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 99, g_convmsg);
        fit_text(dlg, 99);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK || wParam == 7 || wParam == IDCANCEL) {
            EndDialog(dlg, wParam);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ---- finding -------------------------------------------------------- */

static int match_at(WORD i, const char *s, int n)
{
    int j;

    if (i + n > g_len - 1) return 0;
    for (j = 0; j < n; j++) {
        BYTE a = (BYTE)T[i + j], b = (BYTE)s[j];

        if (g_fcase ? a != b : fold(a) != fold(b)) return 0;
    }
    if (g_fword) {
        if (i > 0 && wordch((BYTE)T[i - 1])) return 0;
        if (wordch((BYTE)T[i + n])) return 0;
    }
    return 1;
}

/* Forward from the selection, then round from the top, as Write's own
   search continued to the end and then from the beginning. */
static int find_next(void)
{
    int n = lstrlen(g_find);
    WORD from = selmax(), i;

    if (!n) return 0;
    for (i = from; i + n <= g_len - 1; i++)
        if (match_at(i, g_find, n)) goto found;
    for (i = 0; i < from && i + n <= g_len - 1; i++)
        if (match_at(i, g_find, n)) goto found;
    return 0;
found:
    set_sel(i, i + n);
    g_goalx = -1;
    refresh(0);
    return 1;
}

static void not_found(HWND owner)
{
    char m[64], cap[32];

    str(4097, m, sizeof m, "Text not found.");
    str(28676, cap, sizeof cap, "Write");
    MessageBox(owner, m, cap, MB_OK);
}

static void read_find(HWND dlg)
{
    GetDlgItemText(dlg, 7, g_find, sizeof g_find);
    g_fword = IsDlgButtonChecked(dlg, 5);
    g_fcase = IsDlgButtonChecked(dlg, 6);
}

static void init_find(HWND dlg)
{
    SetDlgItemText(dlg, 7, g_find);
    CheckDlgButton(dlg, 5, g_fword);
    CheckDlgButton(dlg, 6, g_fcase);
}

/*
 * **MODAL, WHERE WRITE'S WAS MODELESS**, on the terms Notepad set in
 * 17.2: the dialog stays up across Find Next because the button does
 * the search inside the dialog procedure, and the document repaints
 * behind it because a modal loop pumps every window's messages.
 */
BOOL FAR PASCAL _export FindProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        init_find(dlg);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK) {
            read_find(dlg);
            if (!find_next()) not_found(dlg);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

static int sel_matches(void)
{
    WORD a = selmin(), b = selmax();
    int n = lstrlen(g_find);

    return n && b - a == (WORD)n && match_at(a, g_find, n);
}

static void replace_sel(void)
{
    WORD a = selmin(), b = selmax();
    WORD n = (WORD)lstrlen(g_repl);
    BYTE k = CF[a];

    if (edit(a, b - a, (const char __far *)g_repl, NULL, NULL, n, k,
             UK_EDITING))
        set_sel(a + n, a + n);
}

BOOL FAR PASCAL _export ReplaceProc(HWND dlg, UINT msg, UINT wParam,
                                    LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        init_find(dlg);
        SetDlgItemText(dlg, 8, g_repl);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK || wParam == 9 || wParam == 4) {
            read_find(dlg);
            GetDlgItemText(dlg, 8, g_repl, sizeof g_repl);
            if (!g_find[0]) return TRUE;
            if (wParam == 9 && sel_matches()) {
                replace_sel();
                refresh(1);
            }
            if (wParam == 4) {
                /*
                 * Replace All runs from the top and is not undone in one
                 * step: the one level of undo holds the last replacement
                 * only, so it is cleared rather than left half-true.
                 */
                int count = 0, n = lstrlen(g_find);
                WORD i = 0;

                while (i + n <= g_len - 1) {
                    if (match_at(i, g_find, n)) {
                        set_sel(i, i + n);
                        replace_sel();
                        i = g_caret;
                        count++;
                        if (!n) break;
                    } else {
                        i++;
                    }
                }
                g_u.valid = 0;
                refresh(1);
                if (!count) {
                    char m[64], cap[32];

                    str(4098, m, sizeof m, "Nothing was replaced.");
                    str(28676, cap, sizeof cap, "Write");
                    MessageBox(dlg, m, cap, MB_OK);
                }
                return TRUE;
            }
            if (!find_next()) not_found(dlg);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

/* ---- files ---------------------------------------------------------- */

static void new_doc(void)
{
    CHP c;
    PAP p;

    font_flush();
    g_nffn = 0;
    g_nchp = 0;
    g_npap = 0;
    /*
     * **ARIAL 10 POINT, AND IT IS BELIEVED RATHER THAN MEASURED.** It is
     * what a new 3.1 Write document typed in, as remembered; no capture
     * on hand settles it. Arial is the name the file records, because a
     * .WRI written here has to name what a 3.1 Write would look for - and
     * the font mapper is what turns it into Liberation Sans.
     */
    font_index((const char __far *)"Arial", FF_SWISS);
    c.ftc = 0; c.hps = 20; c.flags = 0; c.pos = 0;
    chp_index(&c, 0);
    pap_default(&p);
    pap_index(&p, 0);
    T[0] = '\n';
    CF[0] = 0;
    PF[0] = 0;
    g_len = 1;
    g_anchor = g_caret = 0;
    g_ins = 0;
    g_yamac = 15840; g_xamac = 12240;
    g_mleft = g_mright = 1800;
    g_mtop = g_mbottom = 1440;
    g_pgn = 1;
    g_u.valid = 0;
    g_kn = 0;
    g_top = g_xoff = 0;
    g_dirty = 0;
    g_astext = 0;
    g_shpages = 0;
    g_file[0] = '\0';
}

static void retitle(void)
{
    char pre[32], untitled[32], out[200];
    const char *name = g_file;
    int i;

    str(28676, pre, sizeof pre, "Write");
    str(28677, untitled, sizeof untitled, "(Untitled)");
    for (i = 0; g_file[i]; i++)
        if (g_file[i] == '\\' || g_file[i] == ':') name = g_file + i + 1;
    wsprintf(out, "%s - %s", (LPSTR)pre, (LPSTR)(*name ? name : untitled));
    /* a file's name in a 3.1 caption is in capitals, however it was typed */
    if (*name) AnsiUpper(out + lstrlen(pre) + 3);
    SetWindowText(g_frame, out);
}

static WORD rd16(const BYTE *b, int o) { return (WORD)(b[o] | (b[o + 1] << 8)); }
static DWORD rd32(const BYTE *b, int o)
{
    return (DWORD)rd16(b, o) | ((DWORD)rd16(b, o + 2) << 16);
}
static void wr16(BYTE *b, int o, WORD v) { b[o] = (BYTE)v; b[o + 1] = (BYTE)(v >> 8); }
static void wr32(BYTE *b, int o, DWORD v)
{
    wr16(b, o, (WORD)v);
    wr16(b, o + 2, (WORD)(v >> 16));
}

static int read_at(int h, DWORD at, BYTE *buf, WORD n)
{
    if (_llseek(h, (LONG)at, 0) != (LONG)at) return 0;
    return _lread(h, (LPSTR)buf, n) == n;
}

/*
 * A run of the file's text with one format: where it ends, and the
 * format's index here. `skip` marks a paragraph this Write does not
 * carry - a header, a footer, or a picture.
 */
typedef struct { DWORD lim; BYTE idx; BYTE skip; } RUN;

#define MAXRUNS 6000

static int read_runs(int h, WORD pn, WORD pnend, RUN __far *r, int is_pap,
                     const BYTE *ftcmap)
{
    BYTE pg[128];
    int n = 0, i;

    for (; pn < pnend; pn++) {
        if (!read_at(h, (DWORD)pn * 128, pg, 128)) return -1;
        for (i = 0; i < pg[127] && 4 + 6 * i + 6 <= 127; i++) {
            DWORD lim = rd32(pg, 4 + 6 * i);
            WORD bf = rd16(pg, 8 + 6 * i);
            BYTE d[80];
            int cch = 0, j;

            if (n >= MAXRUNS) return -1;
            memset(d, 0, sizeof d);
            if (is_pap) {
                d[0] = 61; d[2] = 30; d[10] = 240;
            } else {
                d[2] = 24;
            }
            if (bf != 0xFFFF && 4 + bf < 127) {
                cch = pg[4 + bf];
                for (j = 0; j < cch && j < (int)sizeof d && 5 + bf + j < 127; j++)
                    d[j] = pg[5 + bf + j];
            }
            r[n].lim = lim;
            r[n].skip = 0;
            if (is_pap) {
                /*
                 * byte 1 the alignment; words at 4, 6, 8 and 10 the right,
                 * left and first-line indents and the line spacing; byte
                 * 16 the header and footer bits, with the picture bit
                 * beside them; tab stops from byte 22, four bytes each.
                 */
                PAP p;
                int dya = (int)rd16(d, 10), t;

                pap_default(&p);
                p.jc = (BYTE)(d[1] & 3);
                p.right = (int)rd16(d, 4);
                p.left = (int)rd16(d, 6);
                p.first = (int)rd16(d, 8);
                p.spc = (BYTE)(dya <= 270 ? 2 : dya <= 420 ? 3 : 4);
                for (t = 0; t < NTAB && 25 + 4 * t < (int)sizeof d; t++) {
                    int x = (int)rd16(d, 22 + 4 * t);

                    if (x <= 0) break;
                    p.tab[t] = x;
                    if ((d[24 + 4 * t] & 3) == 3) p.dec |= 1 << t;
                    p.ntab++;
                }
                if (d[16] & 0x16) r[n].skip = 1;
                r[n].idx = pap_index(&p, 0);
            } else {
                /*
                 * byte 1 is bold, italic and the font's low six bits;
                 * byte 2 the size in half points; byte 3 underline, the
                 * font's high bits and the special-character bit; byte 5
                 * the raise. Measured on 1,191 runs of three files.
                 */
                CHP c;
                int ftc = (d[1] >> 2) | ((d[3] & 0x38) << 3);

                c.ftc = ftcmap[ftc & 63];
                c.hps = d[2] ? d[2] : 24;
                c.flags = (BYTE)(((d[1] & 1) ? CHP_BOLD : 0) |
                                 ((d[1] & 2) ? CHP_ITALIC : 0) |
                                 ((d[3] & 1) ? CHP_ULINE : 0));
                c.pos = (signed char)d[5];
                if (d[3] & 0x40) r[n].skip = 1;
                r[n].idx = chp_index(&c, 0);
            }
            n++;
        }
    }
    return n;
}

static int load_wri(int h, const BYTE *hdr)
{
    DWORD fcmac = rd32(hdr, 14), fc;
    WORD pnchar, pnpara = rd16(hdr, 18), pnfntb = rd16(hdr, 20);
    WORD pnsep = rd16(hdr, 22), pnsetb = rd16(hdr, 24);
    WORD pnffntb = rd16(hdr, 28), pnmac = rd16(hdr, 96);
    BYTE ftcmap[64], buf[512];
    RUN __far *rc, __far *rp;
    HANDLE hc, hp;
    int nc, np, ic = 0, ip = 0, i, skipped = 0;
    WORD n = 0;

    if (fcmac < 128) return 0;
    pnchar = (WORD)((fcmac + 127) / 128);
    if (pnpara < pnchar || pnfntb < pnpara) return 0;

    /* the fonts first, because the character runs name them by index */
    memset(ftcmap, 0, sizeof ftcmap);
    if (pnffntb && pnffntb < pnmac) {
        WORD pn = pnffntb, nf, k = 0;
        int o;

        if (!read_at(h, (DWORD)pn * 128, buf, 128)) return 0;
        nf = rd16(buf, 0);
        o = 2;
        while (k < nf && k < 64) {
            WORD cb = rd16(buf, o);

            if (cb == 0) break;
            if (cb == 0xFFFF || o + 2 + cb > 128) {
                if (++pn >= pnmac) break;
                if (!read_at(h, (DWORD)pn * 128, buf, 128)) break;
                o = 0;
                continue;
            }
            ftcmap[k++] = font_index((const char __far *)(buf + o + 3),
                                     (BYTE)(buf[o + 2] & 0xF0));
            o += 2 + cb;
            if (o + 2 > 128) {
                if (++pn >= pnmac) break;
                if (!read_at(h, (DWORD)pn * 128, buf, 128)) break;
                o = 0;
            }
        }
    }

    /*
     * The section, through the section table: one entry per section, the
     * first naming where its properties are. Words at 3, 5, 7, 9, 11, 13
     * and 15 of the property are the page height and width, the first
     * page number, the top margin, the text's height, the left margin and
     * the text's width - which is what every sample's carries.
     */
    if (pnsep < pnsetb && read_at(h, (DWORD)pnsetb * 128, buf, 128)) {
        DWORD at = rd32(buf, 10);
        BYTE s[128];

        if (at != 0xFFFFFFFFUL && read_at(h, at, s, 128)) {
            int cch = s[0];

            if (cch >= 4) g_yamac = rd16(s, 3);
            if (cch >= 6) g_xamac = rd16(s, 5);
            if (cch >= 8) g_pgn = rd16(s, 7) == 0xFFFF ? 1 : (int)rd16(s, 7);
            if (cch >= 16) {
                int top = (int)rd16(s, 9), dya = (int)rd16(s, 11);
                int left = (int)rd16(s, 13), dxa = (int)rd16(s, 15);

                g_mtop = top;
                g_mbottom = (int)(g_yamac - top - dya);
                g_mleft = left;
                g_mright = (int)(g_xamac - left - dxa);
                if (g_mbottom < 0) g_mbottom = 1440;
                if (g_mright < 0) g_mright = 1800;
            }
        }
    }

    hc = GlobalAlloc(GMEM_MOVEABLE, (DWORD)MAXRUNS * sizeof(RUN));
    hp = GlobalAlloc(GMEM_MOVEABLE, (DWORD)MAXRUNS * sizeof(RUN));
    if (!hc || !hp) {
        if (hc) GlobalFree(hc);
        if (hp) GlobalFree(hp);
        return 0;
    }
    rc = (RUN __far *)GlobalLock(hc);
    rp = (RUN __far *)GlobalLock(hp);
    nc = read_runs(h, pnchar, pnpara, rc, 0, ftcmap);
    np = read_runs(h, pnpara, pnfntb, rp, 1, ftcmap);

    if (nc >= 0 && np >= 0) {
        for (fc = 128; fc < fcmac; fc++) {
            BYTE c;

            if (((fc - 128) & 511) == 0) {
                WORD want = (WORD)(fcmac - fc > 512 ? 512 : fcmac - fc);

                if (!read_at(h, fc, buf, want)) { nc = -1; break; }
            }
            c = buf[(fc - 128) & 511];
            while (ic < nc - 1 && fc >= rc[ic].lim) ic++;
            while (ip < np - 1 && fc >= rp[ip].lim) ip++;
            if (np && rp[ip].skip) { skipped = 1; continue; }
            if (nc && rc[ic].skip) continue;
            /* **A LONE LF IS A PARAGRAPH MARK**, measured rather than
               assumed: README.WRI has 28 LFs with no CR in front, and
               every one of them ends a paragraph run, as all 894 of its
               CRLFs do. So the CR is what is dropped and the LF is the
               mark either way, and a save writes CRLF for each: a
               re-saved README carries 28 more CRs and its text is
               otherwise the same, less the header it cannot show. */
            if (c == '\r' || c == 0x1F) continue;
            if (c < ' ' && c != '\n' && c != '\t' && c != 0x0C) continue;
            if (n >= MAXCP - 1) { nc = -2; break; }
            T[n] = (char)c;
            CF[n] = nc ? rc[ic].idx : 0;
            PF[n] = (BYTE)(c == '\n' && np ? rp[ip].idx : 0);
            n++;
        }
    }
    if (nc >= 0) {
        /* the sentinel: the last paragraph's own mark, which the file
           leaves out when its text does not end in CRLF */
        if (!n || T[n - 1] != '\n') {
            T[n] = '\n';
            CF[n] = n ? CF[n - 1] : 0;
            PF[n] = np ? rp[np - 1].idx : 0;
            n++;
        }
        g_len = n;
    }
    GlobalUnlock(hc); GlobalFree(hc);
    GlobalUnlock(hp); GlobalFree(hp);

    if (nc == -2) return -2;     /* said by the caller, once it is clean */
    if (nc < 0) return 0;
    if (skipped)
        OutputDebugString("write: a header, footer or picture was left out\r\n");
    return 1;
}

static int load_text(int h, const char *path)
{
    BYTE buf[512];
    long size = _llseek(h, 0, 2);
    int got, i, r;
    long at = 0;
    WORD n = 0;

    str(12290, (char *)buf, sizeof buf,
        "%s\nThis is not a Write document. Convert it?");
    wsprintf(g_convmsg, (LPSTR)buf, (LPSTR)path);
    r = DialogBox(g_inst, "CONVERT", g_frame, ConvertProc);
    if (r == IDCANCEL) return -1;
    if (size > (long)MAXCP - 1) {
        say(8219, "Write has run out of memory for that.",
            NULL, MB_OK, NULL);
        return -1;
    }
    _llseek(h, 0, 0);
    while (at < size) {
        got = _lread(h, (LPSTR)buf, sizeof buf - 1);
        if (got <= 0) break;
        buf[got] = 0;
        /* Convert means the text is the OEM character set, as a DOS file's
           was; No Conversion takes the bytes as they are. */
        if (r == IDOK) OemToAnsi((LPSTR)buf, (LPSTR)buf);
        for (i = 0; i < got; i++) {
            BYTE c = buf[i];

            if (c == '\r') continue;
            if (c < ' ' && c != '\n' && c != '\t' && c != 0x0C) continue;
            T[n] = (char)c;
            CF[n] = 0;
            PF[n] = 0;
            n++;
        }
        at += got;
    }
    T[n] = '\n';
    CF[n] = 0;
    PF[n] = 0;
    g_len = n + 1;
    g_astext = r == 7;
    return 1;
}

static int open_file(const char *path)
{
    BYTE hdr[128];
    OFSTRUCT of;
    int h, ok;

    h = OpenFile((LPSTR)path, &of, OF_READ);
    if (h < 0) {
        say(8217, "%s\nFile not found.", path, MB_OK, NULL);
        return 0;
    }
    new_doc();
    ok = _lread(h, (LPSTR)hdr, 128) == 128 &&
         (rd16(hdr, 0) == 0xBE31 || rd16(hdr, 0) == 0xBE32) &&
         rd16(hdr, 4) == 0xAB00;
    if (ok) {
        ok = load_wri(h, hdr);
        if (!ok) say(8235, "This document is damaged and Write cannot read it.",
                     NULL, MB_OK, NULL);
    } else {
        ok = load_text(h, path);
    }
    _lclose(h);
    if (ok <= 0) {
        new_doc();
        refresh(1);
        retitle();
        if (ok == -2)
            say(8219, "Write has run out of memory for that.",
                NULL, MB_OK, NULL);
        return 0;
    }
    lstrcpy(g_file, of.szPathName);
    set_sel(0, 0);
    refresh(1);
    retitle();
    return 1;
}

/* ---- saving --------------------------------------------------------- */

static int g_wh;
static BYTE g_wbuf[512];
static WORD g_wn;
static DWORD g_wat;
static int g_werr;

static void out_byte(BYTE c)
{
    g_wbuf[g_wn++] = c;
    g_wat++;
    if (g_wn == sizeof g_wbuf) {
        if (_lwrite(g_wh, (LPSTR)g_wbuf, g_wn) != g_wn) g_werr = 1;
        g_wn = 0;
    }
}

static void out_flush(void)
{
    if (g_wn && _lwrite(g_wh, (LPSTR)g_wbuf, g_wn) != g_wn) g_werr = 1;
    g_wn = 0;
}

static void out_pad(void)
{
    while (g_wat & 127) out_byte(0);
}

static void out_page(const BYTE *pg)
{
    int i;

    for (i = 0; i < 128; i++) out_byte(pg[i]);
}

/* A page of runs: fcFirst, the FODs growing up from byte 4, the
   properties growing down from byte 126, and the count in byte 127. */
static BYTE g_fkp[128];
static int g_fkpn, g_fkpprop;

static void fkp_begin(DWORD first)
{
    memset(g_fkp, 0, sizeof g_fkp);
    wr32(g_fkp, 0, first);
    g_fkpn = 0;
    g_fkpprop = 127;
}

static void fkp_add(DWORD lim, const BYTE *prop, int cch, DWORD *first)
{
    int i, at = -1;

    /* the same property already on this page is shared, not repeated */
    for (i = g_fkpprop; i < 127; i += g_fkp[i] + 1)
        if (g_fkp[i] == cch && !memcmp(g_fkp + i + 1, prop, cch)) { at = i; break; }
    if (4 + 6 * (g_fkpn + 1) > (at >= 0 ? g_fkpprop : g_fkpprop - cch - 1)) {
        g_fkp[127] = (BYTE)g_fkpn;
        out_page(g_fkp);
        fkp_begin(*first);
        at = -1;
    }
    if (at < 0) {
        g_fkpprop -= cch + 1;
        at = g_fkpprop;
        g_fkp[at] = (BYTE)cch;
        memcpy(g_fkp + at + 1, prop, cch);
    }
    wr32(g_fkp, 4 + 6 * g_fkpn, lim);
    wr16(g_fkp, 8 + 6 * g_fkpn, (WORD)(at - 4));
    g_fkpn++;
    *first = lim;
}

static void fkp_end(void)
{
    g_fkp[127] = (BYTE)g_fkpn;
    out_page(g_fkp);
}

static int chp_bytes(BYTE k, BYTE *b)
{
    const CHP *c = &g_chp[k];

    b[0] = 0;
    b[1] = (BYTE)(((c->ftc & 63) << 2) | ((c->flags & CHP_BOLD) ? 1 : 0) |
                  ((c->flags & CHP_ITALIC) ? 2 : 0));
    b[2] = c->hps;
    b[3] = (BYTE)(((c->flags & CHP_ULINE) ? 1 : 0) | ((c->ftc >> 6) << 3));
    b[4] = 0;
    b[5] = (BYTE)c->pos;
    if (c->pos) return 6;
    if (b[3]) return 4;
    return 3;
}

static int pap_bytes(BYTE k, BYTE *b)
{
    const PAP *p = &g_pap[k];
    int i;

    memset(b, 0, 22 + 4 * NTAB);
    b[0] = 61;
    b[1] = p->jc;
    b[2] = 30;
    wr16(b, 4, (WORD)p->right);
    wr16(b, 6, (WORD)p->left);
    wr16(b, 8, (WORD)p->first);
    wr16(b, 10, (WORD)(p->spc * 120));
    for (i = 0; i < p->ntab; i++) {
        wr16(b, 22 + 4 * i, (WORD)p->tab[i]);
        b[24 + 4 * i] = (BYTE)(((p->dec >> i) & 1) ? 3 : 0);
    }
    return 22 + 4 * p->ntab;
}

static int save_wri(const char *path)
{
    BYTE hdr[128], prop[80], pg[128];
    OFSTRUCT of;
    DWORD fcmac, first, fc;
    /*
     * **THE SENTINEL IS WRITTEN**: all three samples end their text on
     * the last paragraph's own CRLF, which is where that paragraph's
     * format is attached. Stopping before it lost the mark, and a
     * re-saved README came back one paragraph mark short - measured
     * by diffing the two texts rather than their lengths, which were
     * off by the 28 CRs of 17.8's lone LFs and hid it.
     */
    WORD i, pnpara, pnsep, pnsetb, pnpgtb, pnffntb, pnmac, n = g_len;
    int cch, o, f;
    BYTE k;

    g_wh = OpenFile((LPSTR)path, &of, OF_CREATE | OF_WRITE);
    if (g_wh < 0) return 0;
    g_wn = 0;
    g_wat = 0;
    g_werr = 0;

    memset(hdr, 0, sizeof hdr);
    out_page(hdr);
    for (i = 0; i < n; i++) {
        if (T[i] == '\n') out_byte('\r');
        out_byte((BYTE)T[i]);
    }
    fcmac = g_wat;
    out_pad();

    /* character runs */
    first = 128;
    fkp_begin(first);
    fc = 128;
    k = CF[0];
    for (i = 0; i < n; i++) {
        if (CF[i] != k) {
            cch = chp_bytes(k, prop);
            fkp_add(fc, prop, cch, &first);
            k = CF[i];
        }
        fc += T[i] == '\n' ? 2 : 1;
    }
    if (fcmac > first) {
        cch = chp_bytes(k, prop);
        fkp_add(fcmac, prop, cch, &first);
    }
    fkp_end();
    pnpara = (WORD)(g_wat / 128);

    /* paragraph runs, one per paragraph */
    first = 128;
    fkp_begin(first);
    fc = 128;
    for (i = 0; i < n; i++) {
        fc += T[i] == '\n' ? 2 : 1;
        if (T[i] == '\n') {
            cch = pap_bytes(PF[i], prop);
            fkp_add(fc, prop, cch, &first);
        }
    }
    /* the text now always ends on a mark, so this and its twin above
       are guards: a run left open is closed at the end of the text */
    if (fcmac > first) {
        cch = pap_bytes(PF[g_len - 1], prop);
        fkp_add(fcmac, prop, cch, &first);
    }
    fkp_end();
    pnsep = (WORD)(g_wat / 128);

    /*
     * The section, laid out as all three samples lay theirs: a property
     * of 102 bytes of which this writes the seven fields it knows and
     * copies the rest as they carry them. And the section table naming
     * it, whose word after each position is 2 in two samples and 1 in
     * the third, and is written as the first.
     */
    memset(pg, 0, sizeof pg);
    pg[0] = 0x66;
    pg[2] = 0x02;
    wr16(pg, 3, (WORD)g_yamac);
    wr16(pg, 5, (WORD)g_xamac);
    wr16(pg, 7, (WORD)g_pgn);
    wr16(pg, 9, (WORD)g_mtop);
    wr16(pg, 11, (WORD)(g_yamac - g_mtop - g_mbottom));
    wr16(pg, 13, (WORD)g_mleft);
    wr16(pg, 15, (WORD)(g_xamac - g_mleft - g_mright));
    pg[18] = 0x01;
    wr16(pg, 19, 1080);
    wr16(pg, 21, (WORD)(g_yamac - 1080));
    wr16(pg, 23, 720);
    wr16(pg, 27, 1080);
    wr16(pg, 29, 10440);
    out_page(pg);
    pnsetb = (WORD)(g_wat / 128);

    memset(pg, 0, sizeof pg);
    wr16(pg, 0, 2);
    wr16(pg, 2, 2);
    wr32(pg, 4, fcmac - 128);
    wr16(pg, 8, 2);
    wr32(pg, 10, (DWORD)pnsep * 128);
    wr32(pg, 14, fcmac - 128 + 1);
    wr16(pg, 18, 0x7FFF);
    wr32(pg, 20, 0xFFFFFFFFUL);
    out_page(pg);
    pnpgtb = pnffntb = (WORD)(g_wat / 128);

    /* the fonts, carried over a page boundary by an 0xFFFF entry */
    memset(pg, 0, sizeof pg);
    wr16(pg, 0, (WORD)g_nffn);
    o = 2;
    for (f = 0; f < g_nffn; f++) {
        int len = lstrlen(g_ffn[f].name) + 2;

        if (o + 2 + len + 2 > 128) {
            wr16(pg, o, 0xFFFF);
            out_page(pg);
            memset(pg, 0, sizeof pg);
            o = 0;
        }
        wr16(pg, o, (WORD)len);
        pg[o + 2] = g_ffn[f].ff;
        lstrcpy((LPSTR)(pg + o + 3), g_ffn[f].name);
        o += 2 + len;
    }
    wr16(pg, o, 0);
    out_page(pg);
    pnmac = (WORD)(g_wat / 128);
    out_flush();

    /* and the header, now that every page number is known */
    wr16(hdr, 0, 0xBE31);
    wr16(hdr, 4, 0xAB00);
    wr32(hdr, 14, fcmac);
    wr16(hdr, 18, pnpara);
    wr16(hdr, 20, pnsep);           /* no footnotes: the table is empty */
    wr16(hdr, 22, pnsep);
    wr16(hdr, 24, pnsetb);
    wr16(hdr, 26, pnpgtb);
    wr16(hdr, 28, pnffntb);
    wr16(hdr, 96, pnmac);
    _llseek(g_wh, 0, 0);
    if (_lwrite(g_wh, (LPSTR)hdr, 128) != 128) g_werr = 1;
    _lclose(g_wh);
    return !g_werr;
}

static int save_text(const char *path)
{
    OFSTRUCT of;
    WORD i;

    g_wh = OpenFile((LPSTR)path, &of, OF_CREATE | OF_WRITE);
    if (g_wh < 0) return 0;
    g_wn = 0;
    g_wat = 0;
    g_werr = 0;
    for (i = 0; i + 1 < g_len; i++) {
        if (T[i] == '\n') out_byte('\r');
        out_byte((BYTE)T[i]);
    }
    out_flush();
    _lclose(g_wh);
    return !g_werr;
}

static int ext_is(const char *path, const char *ext)
{
    int i, dot = -1;

    for (i = 0; path[i]; i++) {
        if (path[i] == '\\' || path[i] == ':') dot = -1;
        else if (path[i] == '.') dot = i;
    }
    return dot >= 0 && !lstrcmpi((LPSTR)(path + dot + 1), (LPSTR)ext);
}

/* The extension decides, and a file opened with No Conversion stays text
   under any other name. */
static int store(const char *path)
{
    int text = ext_is(path, "TXT") || (g_astext && !ext_is(path, "WRI"));
    int ok = text ? save_text(path) : save_wri(path);

    if (!ok) {
        say(16390, "Cannot save file.", NULL, MB_OK, NULL);
        return 0;
    }
    lstrcpy(g_file, (LPSTR)path);
    g_dirty = 0;
    retitle();
    return 1;
}

static int ask_file(int saving, char *out)
{
    OPENFILENAME ofn;
    char filter[160], part[48], cap[32];
    int n = 0, i;
    static const int ids[3] = { 102, 101, 106 };
    static const char *pats[3] = { "*.WRI", "*.TXT", "*.*" };
    static const char *defs[3] = { "Write Files (*.WRI)", "Text Files (*.TXT)",
                                   "All Files (*.*)" };

    for (i = 0; i < 3; i++) {
        str(ids[i], part, sizeof part, defs[i]);
        lstrcpy(filter + n, part);
        n += lstrlen(part) + 1;
        lstrcpy(filter + n, (LPSTR)pats[i]);
        n += lstrlen((LPSTR)pats[i]) + 1;
    }
    filter[n] = '\0';
    str(saving ? 97 : 96, cap, sizeof cap, saving ? "Save As" : "Open");

    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner = g_frame;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = out;
    ofn.nMaxFile = sizeof g_file;
    ofn.lpstrTitle = cap;
    ofn.lpstrDefExt = "WRI";
    /* Open asks for a file that is there */
    if (!saving) ofn.Flags |= OFN_FILEMUSTEXIST;
    if (!(saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn))) return 0;

    /* a name typed with no extension gets the one the format has */
    if (saving) {
        int dot = 0;

        for (i = 0; out[i]; i++) {
            if (out[i] == '\\' || out[i] == ':') dot = 0;
            else if (out[i] == '.') dot = 1;
        }
        if (!dot && i + 4 < (int)sizeof g_file) lstrcat(out, ".WRI");
    }
    return 1;
}

static int save_as(void)
{
    char path[144];

    lstrcpy(path, g_file);
    if (!ask_file(1, path)) return 0;
    return store(path);
}

static int offer_save(void)
{
    char untitled[32];
    int answer;

    if (!g_dirty) return 1;
    str(28677, untitled, sizeof untitled, "(Untitled)");
    say(8218, "%s\nThis document has been edited.\n\nDo you want to keep the edits?",
        *g_file ? g_file : untitled, MB_YESNOCANCEL, &answer);
    if (answer == IDCANCEL) return 0;
    if (answer == IDNO) return 1;
    if (!*g_file) return save_as();
    return store(g_file);
}

/* ---- the keyboard and the mouse ------------------------------------- */

static void move_to(WORD cp, int extend)
{
    if (cp >= g_len) cp = g_len - 1;
    g_caret = cp;
    if (!extend) g_anchor = cp;
    pick_ins();
    refresh(0);
}

static WORD word_left(WORD cp)
{
    while (cp > 0 && !wordch((BYTE)T[cp - 1])) cp--;
    while (cp > 0 && wordch((BYTE)T[cp - 1])) cp--;
    return cp;
}

static WORD word_right(WORD cp)
{
    while (cp < g_len - 1 && wordch((BYTE)T[cp])) cp++;
    while (cp < g_len - 1 && !wordch((BYTE)T[cp]) && T[cp] != '\n') cp++;
    if (cp < g_len - 1 && T[cp] == '\n' && cp == g_caret) cp++;
    return cp;
}

static void vertical(int lines, int extend)
{
    int li = line_of(g_caret), to;

    if (g_goalx < 0) g_goalx = x_of(li, g_caret);
    to = li + lines;
    if (to < 0) to = 0;
    if (to >= g_nl) to = g_nl - 1;
    g_caret = cp_at(to, g_goalx);
    if (!extend) g_anchor = g_caret;
    pick_ins();
    refresh(0);
}

static int lines_on_screen(void)
{
    int h = doc_height(), y = 0, n = 0, li;

    for (li = g_top; li < g_nl && y + L[li].h <= h; li++) {
        y += L[li].h;
        n++;
    }
    return n > 1 ? n - 1 : 1;
}

static void key_down(UINT vk)
{
    int shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    int li = line_of(g_caret);

    switch (vk) {
    case VK_LEFT:
        g_goalx = -1;
        if (!shift && g_anchor != g_caret) move_to(selmin(), 0);
        else move_to(ctrl ? word_left(g_caret) : g_caret ? g_caret - 1 : 0, shift);
        break;
    case VK_RIGHT:
        g_goalx = -1;
        if (!shift && g_anchor != g_caret) move_to(selmax(), 0);
        else move_to(ctrl ? word_right(g_caret) : g_caret + 1, shift);
        break;
    case VK_UP:    vertical(-1, shift); break;
    case VK_DOWN:  vertical(1, shift); break;
    case VK_PRIOR: vertical(-lines_on_screen(), shift); break;
    case VK_NEXT:  vertical(lines_on_screen(), shift); break;
    case VK_HOME:
        g_goalx = -1;
        move_to(ctrl ? 0 : L[li].cp, shift);
        break;
    case VK_END:
        g_goalx = -1;
        move_to(ctrl ? g_len - 1 : line_last(li), shift);
        break;
    case VK_DELETE:
        if (shift) { copy_sel(); delete_range(selmin(), selmax()); }
        else if (g_anchor != g_caret) delete_range(selmin(), selmax());
        else if (g_caret < g_len - 1) delete_range(g_caret, g_caret + 1);
        break;
    case VK_INSERT:
        if (ctrl) copy_sel();
        else if (shift) paste();
        break;
    }
}

static void char_typed(UINT c)
{
    char s[1];

    if (GetKeyState(VK_CONTROL) < 0 && c != '\r' && c != '\t') return;
    if (c == '\b') {
        if (g_anchor != g_caret) delete_range(selmin(), selmax());
        else if (g_caret > 0) {
            WORD at = g_caret - 1;

            undo_save(at, 1, 0, UK_TYPING);
            replace(at, 1, NULL, NULL, NULL, 0, 0);
            set_sel(at, at);
            g_goalx = -1;
            refresh(1);
        }
        return;
    }
    if (c == '\r') c = '\n';
    if (c < ' ' && c != '\n' && c != '\t') return;
    s[0] = (char)c;
    type_chars(s, 1);
}

static int hit(int px, int py, WORD *cp)
{
    int y = 0, li;

    for (li = g_top; li < g_nl; li++) {
        if (py < y + L[li].h || li == g_nl - 1) break;
        y += L[li].h;
    }
    if (li >= g_nl) li = g_nl - 1;
    if (py < 0 && g_top > 0) li = g_top;
    *cp = cp_at(li, px - SELBAR + g_xoff);
    return li;
}

static void mouse_down(int x, int y, int dbl)
{
    WORD cp;
    int li = hit(x, y, &cp);
    int shift = GetKeyState(VK_SHIFT) < 0;

    SetFocus(g_doc);
    g_goalx = -1;
    if (x < SELBAR) {
        /* the selection bar: a click takes the line, a double click the
           paragraph, as Write's did */
        if (dbl) set_sel(para_start(L[li].cp), para_end(L[li].cp) + 1);
        else set_sel(L[li].cp, line_end(li));
        refresh(0);
        return;
    }
    if (dbl) {
        WORD a = cp, b = cp;

        while (a > 0 && wordch((BYTE)T[a - 1])) a--;
        while (b < g_len - 1 && wordch((BYTE)T[b])) b++;
        while (b < g_len - 1 && T[b] == ' ') b++;
        set_sel(a, b);
        refresh(0);
        return;
    }
    if (shift) g_caret = cp;
    else g_anchor = g_caret = cp;
    pick_ins();
    g_dragging = 1;
    SetCapture(g_doc);
    refresh(0);
}

static void mouse_move(int x, int y)
{
    WORD cp;

    if (!g_dragging) return;
    if (y < 0 && g_top > 0) g_top--;
    else if (y > doc_height() && g_top < g_nl - 1) g_top++;
    hit(x, y, &cp);
    if (cp != g_caret) {
        g_caret = cp;
        refresh(0);
    }
}

/* ---- the window procedures ------------------------------------------ */

static void scroll_lines(int code, int pos)
{
    int top = g_top;

    switch (code) {
    case SB_LINEUP:       top--; break;
    case SB_LINEDOWN:     top++; break;
    case SB_PAGEUP:       top -= lines_on_screen(); break;
    case SB_PAGEDOWN:     top += lines_on_screen(); break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: top = pos; break;
    case SB_TOP:          top = 0; break;
    case SB_BOTTOM:       top = g_nl - 1; break;
    default: return;
    }
    if (top > g_nl - 1) top = g_nl - 1;
    if (top < 0) top = 0;
    if (top == g_top) return;
    g_top = top;
    SetScrollPos(g_vs, SB_CTL, g_top, TRUE);
    InvalidateRect(g_doc, NULL, TRUE);
    update_page_box();
    place_caret();
}

static void scroll_x(int code, int pos)
{
    int x = g_xoff, range = SELBAR + textw() + 24 - doc_width();

    if (range < 0) range = 0;
    switch (code) {
    case SB_LINEUP:       x -= 16; break;
    case SB_LINEDOWN:     x += 16; break;
    case SB_PAGEUP:       x -= doc_width() / 2; break;
    case SB_PAGEDOWN:     x += doc_width() / 2; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: x = pos; break;
    default: return;
    }
    if (x > range) x = range;
    if (x < 0) x = 0;
    if (x == g_xoff) return;
    g_xoff = x;
    SetScrollPos(g_hs, SB_CTL, g_xoff, TRUE);
    InvalidateRect(g_doc, NULL, TRUE);
    place_caret();
}

long FAR PASCAL _export DocProc(HWND hwnd, UINT msg, UINT wParam, LONG lParam)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);

        paint_doc(dc, &ps.rcPaint);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETFOCUS:
        place_caret();
        return 0;
    case WM_KILLFOCUS:
        DestroyCaret();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT pt;

            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            SetCursor(LoadCursor(NULL, pt.x < SELBAR ? IDC_ARROW : IDC_IBEAM));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        key_down(wParam);
        return 0;
    case WM_CHAR:
        char_typed(wParam);
        return 0;
    case WM_LBUTTONDOWN:
        mouse_down((int)LOWORD(lParam), (int)HIWORD(lParam), 0);
        return 0;
    case WM_LBUTTONDBLCLK:
        mouse_down((int)LOWORD(lParam), (int)HIWORD(lParam), 1);
        return 0;
    case WM_MOUSEMOVE:
        mouse_move((int)LOWORD(lParam), (int)HIWORD(lParam));
        return 0;
    case WM_LBUTTONUP:
        if (g_dragging) {
            g_dragging = 0;
            ReleaseCapture();
        }
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

/* The "Page 1" box: white on black in the system font, measured. */
long FAR PASCAL _export PageProc(HWND hwnd, UINT msg, UINT wParam, LONG lParam)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r;
        char buf[24];
        int page = g_nl ? (int)L[g_top < g_nl ? g_top : g_nl - 1].page : g_pgn;

        GetClientRect(hwnd, &r);
        FillRect(dc, &r, GetStockObject(BLACK_BRUSH));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        wsprintf(buf, "Page %d", page);
        TextOut(dc, 4, (r.bottom - 13) / 2, buf, lstrlen(buf));
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

static void size_children(int w, int h)
{
    int sb = GetSystemMetrics(SM_CXVSCROLL);

    MoveWindow(g_doc, 0, 0, w - sb - 1, h - sb - 1, TRUE);
    MoveWindow(g_vs, w - sb, 0, sb, h - sb - 1, TRUE);
    MoveWindow(g_pg, 0, h - sb, PAGEINFO_W, sb, TRUE);
    MoveWindow(g_hs, PAGEINFO_W + 1, h - sb, w - sb - PAGEINFO_W - 2, sb, TRUE);
}

static void init_menu(HMENU m)
{
    WORD a = selmin(), b = selmax();
    const CHP *c = &g_chp[a < b ? CF[a] : g_ins];
    const PAP *p = &g_pap[PF[para_end(a)]];
    char text[48], kind[16];

    str(1, text, sizeof text, "&Undo ");
    str(g_u.kind == UK_TYPING ? 4 : g_u.kind == UK_FORMAT ? 3 : 2, kind,
        sizeof kind, "Editing");
    lstrcat(text, kind);
    lstrcat(text, "\tCtrl+Z");
    ModifyMenu(m, IDM_UNDO, MF_BYCOMMAND | MF_STRING, IDM_UNDO, text);
    EnableMenuItem(m, IDM_UNDO, MF_BYCOMMAND | (g_u.valid ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_CUT, MF_BYCOMMAND | (a < b ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_COPY, MF_BYCOMMAND | (a < b ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_PASTE, MF_BYCOMMAND |
                   (IsClipboardFormatAvailable(CF_TEXT) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_FINDNEXT, MF_BYCOMMAND | (g_find[0] ? MF_ENABLED : MF_GRAYED));

    CheckMenuItem(m, IDM_REGULAR, MF_BYCOMMAND |
                  (!c->flags && !c->pos ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_BOLD, MF_BYCOMMAND | ((c->flags & CHP_BOLD) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_ITALIC, MF_BYCOMMAND | ((c->flags & CHP_ITALIC) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_ULINE, MF_BYCOMMAND | ((c->flags & CHP_ULINE) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_SUPER, MF_BYCOMMAND | (c->pos > 0 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_SUB, MF_BYCOMMAND | (c->pos < 0 ? MF_CHECKED : MF_UNCHECKED));

    CheckMenuItem(m, IDM_NORMAL, MF_BYCOMMAND |
                  (!p->jc && p->spc == 2 && !p->left && !p->right && !p->first
                   ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_LEFT, MF_BYCOMMAND | (p->jc == 0 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_CENTER, MF_BYCOMMAND | (p->jc == 1 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_RIGHT, MF_BYCOMMAND | (p->jc == 2 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_JUSTIFY, MF_BYCOMMAND | (p->jc == 3 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_SINGLE, MF_BYCOMMAND | (p->spc == 2 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_ONEHALF, MF_BYCOMMAND | (p->spc == 3 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m, IDM_DOUBLE, MF_BYCOMMAND | (p->spc == 4 ? MF_CHECKED : MF_UNCHECKED));
}

static void command(UINT id)
{
    switch (id) {
    case IDM_NEW:
        if (!offer_save()) return;
        new_doc();
        refresh(1);
        retitle();
        return;
    case IDM_OPEN: {
        char path[144];

        if (!offer_save()) return;
        path[0] = '\0';
        if (ask_file(0, path)) open_file(path);
        return;
    }
    case IDM_SAVE:
        if (*g_file) store(g_file);
        else save_as();
        return;
    case IDM_SAVEAS:
        save_as();
        return;
    case IDM_PRINT:      print_doc(); return;
    case IDM_PRINTSETUP: prt_setup(g_frame); return;
    case IDM_REPAGINATE:
        if (DialogBox(g_inst, "REPAGINATE", g_frame, RepaginateProc)) {
            g_shpages = 1;
            refresh(1);
        }
        return;
    case IDM_EXIT:
        SendMessage(g_frame, WM_CLOSE, 0, 0);
        return;

    case IDM_UNDO:  do_undo(); return;
    case IDM_CUT:   copy_sel(); delete_range(selmin(), selmax()); return;
    case IDM_COPY:  copy_sel(); return;
    case IDM_PASTE: paste(); return;

    case IDM_FIND:
        DialogBox(g_inst, "FIND", g_frame, FindProc);
        return;
    case IDM_FINDNEXT:
        if (g_find[0] && !find_next()) not_found(g_frame);
        return;
    case IDM_REPLACE:
        DialogBox(g_inst, "REPLACE", g_frame, ReplaceProc);
        return;
    case IDM_GOTO:
        if (DialogBox(g_inst, "GOTO", g_frame, GotoProc)) {
            int li;

            for (li = 0; li < g_nl; li++)
                if ((L[li].flags & LF_PAGE) && L[li].page == (WORD)g_gotopage)
                    break;
            if (li >= g_nl) {
                say(8199, "No such page.", NULL, MB_OK, NULL);
                return;
            }
            set_sel(L[li].cp, L[li].cp);
            g_top = li;
            refresh(0);
        }
        return;

    case IDM_REGULAR: char_format(CO_REGULAR, NULL); return;
    case IDM_BOLD:    char_format(CO_BOLD, NULL); return;
    case IDM_ITALIC:  char_format(CO_ITALIC, NULL); return;
    case IDM_ULINE:   char_format(CO_ULINE, NULL); return;
    case IDM_SUPER:   char_format(CO_SUPER, NULL); return;
    case IDM_SUB:     char_format(CO_SUB, NULL); return;
    case IDM_REDUCE:  char_format(CO_REDUCE, NULL); return;
    case IDM_ENLARGE: char_format(CO_ENLARGE, NULL); return;
    case IDM_FONTS:   choose_font(); return;

    case IDM_NORMAL:  para_format(PO_NORMAL, 0, NULL); return;
    case IDM_LEFT:    para_format(PO_JC, 0, NULL); return;
    case IDM_CENTER:  para_format(PO_JC, 1, NULL); return;
    case IDM_RIGHT:   para_format(PO_JC, 2, NULL); return;
    case IDM_JUSTIFY: para_format(PO_JC, 3, NULL); return;
    case IDM_SINGLE:  para_format(PO_SPC, 2, NULL); return;
    case IDM_ONEHALF: para_format(PO_SPC, 3, NULL); return;
    case IDM_DOUBLE:  para_format(PO_SPC, 4, NULL); return;
    case IDM_INDENTS:
        g_dlgpap = g_pap[PF[para_end(selmin())]];
        if (DialogBox(g_inst, "INDENTS", g_frame, IndentsProc))
            para_format(PO_INDENTS, 0, &g_dlgpap);
        return;

    /*
     * **TABS ARE THE DOCUMENT'S**, which is what the Document menu that
     * holds them says and what the samples bear out: every paragraph of
     * README.WRI carries the same four stops. So they are set on every
     * paragraph, and that is too large an edit for the one level of
     * undo, which is cleared rather than left holding part of it.
     */
    case IDM_TABS:
        g_dlgpap = g_pap[PF[para_end(selmin())]];
        if (DialogBox(g_inst, "TABS", g_frame, TabsProc)) {
            WORD i;

            for (i = 0; i < g_len; i++) {
                PAP p;

                if (T[i] != '\n') continue;
                p = g_pap[PF[i]];
                p.ntab = g_dlgpap.ntab;
                p.dec = g_dlgpap.dec;
                memcpy(p.tab, g_dlgpap.tab, sizeof p.tab);
                PF[i] = pap_index(&p, PF[i]);
            }
            g_u.valid = 0;
            g_dirty = 1;
            refresh(1);
        }
        return;
    case IDM_PAGELAYOUT:
        if (DialogBox(g_inst, "PAGELAYOUT", g_frame, PageLayoutProc)) {
            g_dirty = 1;
            refresh(1);
        }
        return;

    case IDM_CONTENTS:
    case IDM_HELPSEARCH:
    case IDM_HOWTOUSE: {
        char hlp[32];

        str(11, hlp, sizeof hlp, "WRITE.HLP");
        WinHelp(g_frame, hlp, HELP_INDEX, 0L);
        return;
    }
    case IDM_ABOUT:
        MessageBox(g_frame, "Write\n\nMullion - a clean-room desktop",
                   "About Write", MB_OK);
        return;
    }
}

long FAR PASCAL _export WriteProc(HWND hwnd, UINT msg, UINT wParam, LONG lParam)
{
    switch (msg) {
    case WM_SIZE:
        if (g_doc) {
            size_children(LOWORD(lParam), HIWORD(lParam));
            refresh(0);
        }
        return 0;
    case WM_PAINT: {
        /* the corner below the vertical bar, and the two black rules
           that a window's own scroll bars would have carried */
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r, c;
        int sb = GetSystemMetrics(SM_CXVSCROLL);

        GetClientRect(hwnd, &r);
        c.left = r.right - sb; c.top = r.bottom - sb;
        c.right = r.right; c.bottom = r.bottom;
        FillRect(dc, &c, GetStockObject(LTGRAY_BRUSH));
        c.left = r.right - sb - 1; c.right = c.left + 1;
        c.top = 0; c.bottom = r.bottom;
        FillRect(dc, &c, GetStockObject(BLACK_BRUSH));
        c.left = 0; c.right = r.right;
        c.top = r.bottom - sb - 1; c.bottom = c.top + 1;
        FillRect(dc, &c, GetStockObject(BLACK_BRUSH));
        c.left = PAGEINFO_W; c.right = PAGEINFO_W + 1;
        c.top = r.bottom - sb; c.bottom = r.bottom;
        FillRect(dc, &c, GetStockObject(BLACK_BRUSH));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETFOCUS:
        if (g_doc) SetFocus(g_doc);
        return 0;
    case WM_VSCROLL:
        scroll_lines(wParam, (int)LOWORD(lParam));
        return 0;
    case WM_HSCROLL:
        scroll_x(wParam, (int)LOWORD(lParam));
        return 0;
    case WM_INITMENU:
        init_menu((HMENU)wParam);
        return 0;
    case WM_COMMAND:
        command(wParam);
        return 0;
    case WM_CLOSE:
        if (!offer_save()) return 0;
        DestroyWindow(hwnd);
        return 0;
    case WM_QUERYENDSESSION:
        return offer_save();
    case WM_DESTROY:
        WinHelp(hwnd, "WRITE.HLP", HELP_QUIT, 0L);
        font_flush();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    MSG msg;
    HANDLE accel;
    int i;

    g_inst = inst;

    T = falloc(MAXCP + 2);
    CF = (BYTE __far *)falloc(MAXCP + 2);
    PF = (BYTE __far *)falloc(MAXCP + 2);
    L = (LINE __far *)falloc(MAXLINES * sizeof(LINE));
    for (i = 0; i < 2; i++) {
        UT[i] = falloc(UNDOMAX + 2);
        UC[i] = (BYTE __far *)falloc(UNDOMAX + 2);
        UP[i] = (BYTE __far *)falloc(UNDOMAX + 2);
    }
    KT = falloc(CLIPMAX + 2);
    KC = (BYTE __far *)falloc(CLIPMAX + 2);
    KP = (BYTE __far *)falloc(CLIPMAX + 2);
    if (!T || !CF || !PF || !L || !UT[0] || !UT[1] || !UC[0] || !UC[1] ||
        !UP[0] || !UP[1] || !KT || !KC || !KP) {
        MessageBox(NULL, "Not enough memory to start Write.", "Write", MB_OK);
        return 0;
    }
    g_mdc = CreateCompatibleDC(NULL);

    if (!prev) {
        wc.style         = 0;
        wc.lpfnWndProc   = WriteProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "MW_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(LTGRAY_BRUSH);
        wc.lpszMenuName  = "MW_MENU";
        wc.lpszClassName = "MSWRITE_MENU";
        if (!RegisterClass(&wc)) return 0;

        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = DocProc;
        wc.hIcon         = NULL;
        wc.hCursor       = LoadCursor(NULL, IDC_IBEAM);
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "MSWRITE_DOC";
        if (!RegisterClass(&wc)) return 0;

        wc.style         = 0;
        wc.lpfnWndProc   = PageProc;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = "MSWRITE_PAGE";
        if (!RegisterClass(&wc)) return 0;
    }

    new_doc();

    /*
     * **640 BY 400 IS CHOSEN**, recorded as such: wide enough that the
     * six-inch text column of a new document - 576 pixels - is all on
     * the screen beside its selection bar, which is what a 1993 user at
     * 640 by 480 maximised the window to get.
     */
    g_frame = CreateWindow("MSWRITE_MENU", "Write", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, 0, 640, 400, NULL, NULL, inst, NULL);
    if (!g_frame) return 0;
    g_doc = CreateWindow("MSWRITE_DOC", "", WS_CHILD | WS_VISIBLE,
                         0, 0, 10, 10, g_frame, (HMENU)1, inst, NULL);
    g_vs = CreateWindow("SCROLLBAR", "", WS_CHILD | WS_VISIBLE | SBS_VERT,
                        0, 0, 16, 10, g_frame, (HMENU)2, inst, NULL);
    g_hs = CreateWindow("SCROLLBAR", "", WS_CHILD | WS_VISIBLE | SBS_HORZ,
                        0, 0, 10, 16, g_frame, (HMENU)3, inst, NULL);
    g_pg = CreateWindow("MSWRITE_PAGE", "", WS_CHILD | WS_VISIBLE,
                        0, 0, PAGEINFO_W, 16, g_frame, (HMENU)4, inst, NULL);
    {
        RECT r;

        GetClientRect(g_frame, &r);
        size_children(r.right, r.bottom);
    }
    layout();
    retitle();
    ShowWindow(g_frame, show);
    UpdateWindow(g_frame);
    SetFocus(g_doc);
    refresh(0);

    /* A file named on the command line, as File Manager and ShellExecute
       start an editor - copied near first, because this is the small
       model and `cmdline` is a far pointer. */
    if (cmdline && *cmdline) {
        char path[144];
        int n = 0;

        while (*cmdline == ' ') cmdline++;
        while (cmdline[n] && n < (int)sizeof path - 1) { path[n] = cmdline[n]; n++; }
        path[n] = '\0';
        if (path[0]) open_file(path);
    }

    accel = LoadAccelerators(inst, "MW_ACCTB");
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(g_frame, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return msg.wParam;
}
