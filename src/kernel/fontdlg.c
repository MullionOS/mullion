/*
 * fontdlg.c - the common Font dialog, ChooseFont.
 *
 * Wanted by four of the twenty-four - CLOCK, WINFILE, WRITE and PBRUSH -
 * and refused as "cancelled" until there was more than one font to
 * choose. See tfont.h and "A font we are allowed to ship".
 *
 * **THE LAYOUT IS COMMDLG.DLL'S OWN**, read out of its DIALOG resource
 * the way 16.51 read Program Manager's: 264 by 147 dialog units, eighteen
 * controls, at the positions and with the labels the template gives.
 *
 * **AND AT 3.1's OWN PIXEL SIZE**, which is the one departure from how
 * 16.51 did it and the reason is worth saying. A dialog unit is a
 * quarter of the system font's average width across and an eighth of
 * its height down; 3.1's system font made that two pixels each way, so
 * this dialog was 528 by 294 on a 1993 screen. 16.51 kept a template's
 * structure and sized it to OUR font, whose units are smaller, because a
 * label clipped otherwise; here the template is scaled by 3.1's units
 * instead, which puts every control where it was in pixels - and our
 * glyphs, being smaller than the system font's, fit with room to spare.
 *
 * What the template has that this does not:
 *
 * - The three lists are CBS_SIMPLE combo boxes - an edit field with its
 *   list always open under it - and this kernel's COMBOBOX has never had
 *   that form. So each is the two halves it is made of, an EDIT over a
 *   LISTBOX, which is what a simple combo box looked like on the screen.
 * - The font list was owner-drawn with a TT glyph beside each TrueType
 *   name. That is artwork nobody has drawn, so the names are plain.
 * - The colour list was owner-drawn with a swatch per colour; this one
 *   lists the sixteen names.
 * - A hook (CF_ENABLEHOOK) is not called, and says so. Apply is only
 *   meaningful through one, so it is not shown.
 * - The line under the sample is this project's wording, not COMMDLG's.
 */

#include "fontdlg.h"
#include "tfont.h"
#include "font.h"
#include "window.h"
#include "control.h"
#include "dialog.h"
#include "serial.h"

/* 3.1's dialog base units, two pixels a unit each way - see above. */
#define DU(v)   ((v) * 2)

#define IDC_LBL_FONT   1088
#define IDC_LBL_STYLE  1089
#define IDC_LBL_SIZE   1090
#define IDC_LBL_COLOR  1091
#define IDC_FONTS      1136
#define IDC_STYLES     1137
#define IDC_SIZES      1138
#define IDC_COLORS     1139
#define IDC_FONT_ED    1152
#define IDC_STYLE_ED   1153
#define IDC_SIZE_ED    1154
#define IDC_EFFECTS    1072
#define IDC_STRIKE     1040
#define IDC_UNDER      1041
#define IDC_SAMPLE     1073
#define IDC_SAMPLETXT  1092
#define IDC_STATUS     1093
#define IDC_HELP       1038

/* The sample text's box, in the template's units: 104,81 149x37. */
#define SAMPLE_X  DU(104)
#define SAMPLE_Y  DU(81)
#define SAMPLE_W  DU(149)
#define SAMPLE_H  DU(37)

/* ------------------------------------------------------------------ */

/* The faces on offer: the system font and the three Liberation
   families, in the order an enumeration gives them. */
#define FD_FACES (1 + TF_FAMILIES)

static const char *face_name(int i)
{
    return i == 0 ? FONT_FACE_NAME : tfont_family_name(i - 1);
}

static int face_family(int i) { return i == 0 ? TF_SYSTEM : i - 1; }

static const char *const g_styles[4] = {
    "Regular", "Bold", "Italic", "Bold Italic"
};

/* 3.1's own list of TrueType point sizes. */
static const int g_sizes[] = {
    8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72
};

/*
 * The sixteen colours of the palette 3.x painted with, by the names that
 * are standard for them. The values are `g_icon_palette`'s, written as
 * COLORREFs - blue in the HIGH byte, which is the trap milestone 4 and
 * 16.12 each paid for once.
 */
static const struct { const char *name; COLORREF rgb; } g_colors[16] = {
    { "Black",   RGB(  0,   0,   0) }, { "Maroon",  RGB(128,   0,   0) },
    { "Green",   RGB(  0, 128,   0) }, { "Olive",   RGB(128, 128,   0) },
    { "Navy",    RGB(  0,   0, 128) }, { "Purple",  RGB(128,   0, 128) },
    { "Teal",    RGB(  0, 128, 128) }, { "Gray",    RGB(128, 128, 128) },
    { "Silver",  RGB(192, 192, 192) }, { "Red",     RGB(255,   0,   0) },
    { "Lime",    RGB(  0, 255,   0) }, { "Yellow",  RGB(255, 255,   0) },
    { "Blue",    RGB(  0,   0, 255) }, { "Fuchsia", RGB(255,   0, 255) },
    { "Aqua",    RGB(  0, 255, 255) }, { "White",   RGB(255, 255, 255) },
};

/* ------------------------------------------------------------------ */

struct fd_state {
    struct font_choice *fc;
    HWND dlg;
    int  face;                  /* index into face_name, or -1 */
    int  style;                 /* TF_BOLD | TF_ITALIC */
    int  points;
    int  color;                 /* index into g_colors */
    int  shown[FD_FACES];       /* which faces the flags allow */
};

static struct fd_state g_fd;

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int same(const char *a, const char *b)
{
    while (*a && lower((uint8_t)*a) == lower((uint8_t)*b)) { a++; b++; }
    return !*a && !*b;
}

static void put_int(char *out, int v)
{
    char tmp[12];
    int n = 0, i = 0;

    if (v < 0) { out[i++] = '-'; v = -v; }
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11);
    while (n) out[i++] = tmp[--n];
    out[i] = 0;
}

static int get_int(const char *s, int *out)
{
    int v = 0, any = 0;

    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; any = 1; }
    while (*s == ' ') s++;
    if (!any || *s) return 0;
    *out = v;
    return 1;
}

/* The point size a LOGFONT height comes to on this 96 dpi screen. */
static int points_of(const LOGFONT16 *lf, int family)
{
    int px = lf->lfHeight < 0 ? -lf->lfHeight : lf->lfHeight;

    if (family == TF_SYSTEM || !px) return 0;
    if (lf->lfHeight > 0) {
        struct tfont_map m;
        struct tfont t;

        m.family = family;
        m.style  = 0;
        tfont_realize(&m, lf->lfHeight, 0, 0, &t);
        px = t.px;
    }
    return (px * 72 + 48) / 96;
}

/* The system font is a bitmap of 13 pixels, which is ten points. */
#define SYSTEM_POINTS 10

static void fill_styles(struct fd_state *s)
{
    HWND lb = GetDlgItem(s->dlg, IDC_STYLES);
    int i, n = (s->face == 0) ? 2 : 4;

    listbox_reset(lb);
    for (i = 0; i < n; i++) listbox_add(lb, g_styles[i]);
    if (s->style >= n) s->style &= TF_BOLD;
    listbox_select(lb, s->style);
    SetDlgItemText(s->dlg, IDC_STYLE_ED, g_styles[s->style]);
}

static void fill_sizes(struct fd_state *s)
{
    HWND lb = GetDlgItem(s->dlg, IDC_SIZES);
    struct font_choice *fc = s->fc;
    char buf[12];
    int i, at = -1, k = 0;

    listbox_reset(lb);
    if (s->face == 0) {
        put_int(buf, SYSTEM_POINTS);
        listbox_add(lb, buf);
        s->points = SYSTEM_POINTS;
        at = 0;
    } else {
        for (i = 0; i < (int)(sizeof g_sizes / sizeof g_sizes[0]); i++) {
            if ((fc->flags & CF_LIMITSIZE) &&
                (g_sizes[i] < fc->size_min || g_sizes[i] > fc->size_max))
                continue;
            put_int(buf, g_sizes[i]);
            listbox_add(lb, buf);
            if (g_sizes[i] == s->points) at = k;
            k++;
        }
    }
    if (at >= 0) listbox_select(lb, at);
    put_int(buf, s->points);
    SetDlgItemText(s->dlg, IDC_SIZE_ED, buf);
}

static void redraw_sample(struct fd_state *s)
{
    RECT r;

    r.left = (int16_t)SAMPLE_X;  r.right  = (int16_t)(SAMPLE_X + SAMPLE_W);
    r.top  = (int16_t)SAMPLE_Y;  r.bottom = (int16_t)(SAMPLE_Y + SAMPLE_H);
    InvalidateRect(s->dlg, &r, TRUE);

    SetDlgItemText(s->dlg, IDC_STATUS, s->face == 0
        ? "The system font: one size, drawn from a bitmap."
        : "A TrueType font, drawn at any size.");
}

static void pick_face(struct fd_state *s, int face)
{
    HWND lb = GetDlgItem(s->dlg, IDC_FONTS);
    int i, row = 0;

    s->face = face;
    for (i = 0; i < FD_FACES; i++) {
        if (!s->shown[i]) continue;
        if (i == face) listbox_select(lb, row);
        row++;
    }
    SetDlgItemText(s->dlg, IDC_FONT_ED, face_name(face));
    if (face != 0 && !s->points) s->points = 10;
    fill_styles(s);
    fill_sizes(s);
    redraw_sample(s);
}

/* The face a list row is, counting only the faces on show. */
static int face_at_row(struct fd_state *s, int row)
{
    int i;

    for (i = 0; i < FD_FACES; i++)
        if (s->shown[i] && row-- == 0) return i;
    return -1;
}

/* The LOGFONT the dialog's current state describes. */
static void build_logfont(struct fd_state *s, LOGFONT16 *lf)
{
    int family = face_family(s->face);
    const char *name = face_name(s->face);
    int i;

    for (i = 0; i < (int)sizeof(*lf); i++) ((uint8_t *)lf)[i] = 0;
    lf->lfHeight = (int16_t)(family == TF_SYSTEM
                             ? font_height()
                             : -((s->points * 96 + 36) / 72));
    lf->lfWeight = (int16_t)((s->style & TF_BOLD) ? FW_BOLD : 400);
    lf->lfItalic = (uint8_t)((s->style & TF_ITALIC) != 0);
    if (s->fc->flags & CF_EFFECTS) {
        lf->lfUnderline = (uint8_t)(IsDlgButtonChecked(s->dlg, IDC_UNDER) != 0);
        lf->lfStrikeOut = (uint8_t)(IsDlgButtonChecked(s->dlg, IDC_STRIKE) != 0);
    }
    lf->lfOutPrecision  = 3;
    lf->lfClipPrecision = 2;
    lf->lfQuality       = 1;
    lf->lfPitchAndFamily = (uint8_t)(family == TF_MONO  ? 0x31 :
                                     family == TF_SERIF ? 0x12 : 0x22);
    for (i = 0; name[i] && i < LF_FACESIZE - 1; i++) lf->lfFaceName[i] = name[i];
}

/* What was typed, made into a choice - or a message saying why not. */
static int accept(struct fd_state *s)
{
    char buf[LF_FACESIZE + 8];
    int i, pts;

    GetDlgItemText(s->dlg, IDC_FONT_ED, buf, (int)sizeof buf);
    for (i = 0; i < FD_FACES; i++)
        if (s->shown[i] && same(buf, face_name(i))) break;
    if (i == FD_FACES) {
        MessageBox(s->dlg, "There is no font with that name.\n"
                   "Choose a font from the list.", "Font", MB_OK);
        SetFocus(GetDlgItem(s->dlg, IDC_FONT_ED));
        return 0;
    }
    s->face = i;

    GetDlgItemText(s->dlg, IDC_STYLE_ED, buf, (int)sizeof buf);
    for (i = 0; i < (s->face == 0 ? 2 : 4); i++)
        if (same(buf, g_styles[i])) { s->style = i; break; }

    GetDlgItemText(s->dlg, IDC_SIZE_ED, buf, (int)sizeof buf);
    if (!get_int(buf, &pts) || pts < 1 || pts > 999) {
        MessageBox(s->dlg, "The size must be a whole number of points.",
                   "Font", MB_OK);
        SetFocus(GetDlgItem(s->dlg, IDC_SIZE_ED));
        return 0;
    }
    if ((s->fc->flags & CF_LIMITSIZE) &&
        (pts < s->fc->size_min || pts > s->fc->size_max)) {
        MessageBox(s->dlg, "That size is outside the range this program "
                   "allows.", "Font", MB_OK);
        SetFocus(GetDlgItem(s->dlg, IDC_SIZE_ED));
        return 0;
    }
    s->points = (s->face == 0) ? SYSTEM_POINTS : pts;
    return 1;
}

static void paint_sample(struct fd_state *s)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(s->dlg, &ps);
    LOGFONT16 lf;
    HFONT f, old;
    DWORD ext;
    int w, h;

    build_logfont(s, &lf);
    f = CreateFontIndirect(&lf);
    old = (HFONT)SelectObject(hdc, f);

    IntersectClipRect(hdc, SAMPLE_X, SAMPLE_Y,
                      SAMPLE_X + SAMPLE_W, SAMPLE_Y + SAMPLE_H);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, (s->fc->flags & CF_EFFECTS)
                      ? g_colors[s->color].rgb : RGB(0, 0, 0));

    ext = GetTextExtent(hdc, "AaBbYyZz", 8);
    w = (int)(ext & 0xFFFF);
    h = (int)(ext >> 16);
    TextOut(hdc, SAMPLE_X + (SAMPLE_W - w) / 2, SAMPLE_Y + (SAMPLE_H - h) / 2,
            "AaBbYyZz", 8);

    SelectObject(hdc, old);
    DeleteObject(f);
    EndPaint(s->dlg, &ps);
}

static BOOL fd_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    struct fd_state *s = &g_fd;

    switch (msg) {
    case WM_INITDIALOG: {
        HWND lb = GetDlgItem(dlg, IDC_FONTS);
        int i;

        s->dlg = dlg;
        for (i = 0; i < FD_FACES; i++)
            if (s->shown[i]) listbox_add(lb, face_name(i));
        if (s->fc->flags & CF_EFFECTS) {
            HWND cb = GetDlgItem(dlg, IDC_COLORS);

            for (i = 0; i < 16; i++) combo_add(cb, g_colors[i].name);
            combo_select(cb, s->color);
            CheckDlgButton(dlg, IDC_UNDER, s->fc->lf.lfUnderline ? 1 : 0);
            CheckDlgButton(dlg, IDC_STRIKE, s->fc->lf.lfStrikeOut ? 1 : 0);
        }
        pick_face(s, s->face);
        return TRUE;
    }

    case WM_PAINT:
        paint_sample(s);
        return TRUE;

    case WM_COMMAND: {
        int id = (int)wp, code = (int)HIWORD((DWORD)lp);

        switch (id) {
        case IDOK:
            if (accept(s)) EndDialog(dlg, IDOK);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        case IDC_FONTS:
            if (code == LBN_SELCHANGE) {
                int f = face_at_row(s, listbox_cursel(GetDlgItem(dlg, IDC_FONTS)));
                if (f >= 0) pick_face(s, f);
            }
            return TRUE;
        case IDC_STYLES:
            if (code == LBN_SELCHANGE) {
                int st = listbox_cursel(GetDlgItem(dlg, IDC_STYLES));
                if (st >= 0) {
                    s->style = st;
                    SetDlgItemText(dlg, IDC_STYLE_ED, g_styles[st]);
                    redraw_sample(s);
                }
            }
            return TRUE;
        case IDC_SIZES:
            if (code == LBN_SELCHANGE) {
                char buf[12];
                int sel = listbox_cursel(GetDlgItem(dlg, IDC_SIZES)), pts;

                if (sel >= 0 &&
                    listbox_text(GetDlgItem(dlg, IDC_SIZES), sel, buf, 12) > 0 &&
                    get_int(buf, &pts)) {
                    s->points = pts;
                    SetDlgItemText(dlg, IDC_SIZE_ED, buf);
                    redraw_sample(s);
                }
            }
            return TRUE;
        case IDC_COLORS:
            if (code == CBN_SELCHANGE) {
                int c = combo_cursel(GetDlgItem(dlg, IDC_COLORS));
                if (c >= 0 && c < 16) { s->color = c; redraw_sample(s); }
            }
            return TRUE;
        case IDC_UNDER:
        case IDC_STRIKE:
            if (code == BN_CLICKED) redraw_sample(s);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */

struct fd_ctl {
    const char *cls;
    DWORD       style;
    const char *text;
    int         x, y, w, h;         /* the template's dialog units */
    int         id;
    int         effects;            /* only with CF_EFFECTS */
};

#define LBL  "STATIC",  SS_LEFT
#define ED   "EDIT",    ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP | WS_GROUP
#define LB   "LISTBOX", LBS_NOTIFY | WS_BORDER | WS_VSCROLL
#define BTN  "BUTTON",  BS_PUSHBUTTON | WS_TABSTOP

/*
 * COMMDLG.DLL's "Font" template, control for control. A simple combo box
 * of 54 units is an edit field of 12 and a list of 42 directly under it,
 * which is what each of the three pairs below is. Help and Apply are in
 * the template and hidden unless a flag asks - Help is never asked for
 * here, there being no help file, and Apply needs a hook.
 */
static const struct fd_ctl g_tmpl[] = {
    { LBL, "&Font:",       6,   3,  40,  9, IDC_LBL_FONT,  0 },
    { ED,  "",             6,  13,  94, 12, IDC_FONT_ED,   0 },
    { LB,  "",             6,  25,  94, 42, IDC_FONTS,     0 },
    { LBL, "Font St&yle:", 108, 3,  44,  9, IDC_LBL_STYLE, 0 },
    { ED,  "",           108,  13,  64, 12, IDC_STYLE_ED,  0 },
    { LB,  "",           108,  25,  64, 42, IDC_STYLES,    0 },
    { LBL, "&Size:",     179,   3,  30,  9, IDC_LBL_SIZE,  0 },
    { ED,  "",           179,  13,  32, 12, IDC_SIZE_ED,   0 },
    { LB,  "",           179,  25,  32, 42, IDC_SIZES,     0 },
    { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP, "OK",
                         218,   6,  40, 14, IDOK,          0 },
    { BTN, "Cancel",     218,  23,  40, 14, IDCANCEL,      0 },
    { "BUTTON", BS_GROUPBOX, "Effects",
                           6,  72,  84, 34, IDC_EFFECTS,   1 },
    { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP, "Stri&keout",
                          10,  82,  49, 10, IDC_STRIKE,    1 },
    { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP, "&Underline",
                          10,  94,  51, 10, IDC_UNDER,     1 },
    { LBL, "&Color:",      6, 110,  30,  9, IDC_LBL_COLOR, 1 },
    { "COMBOBOX", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP, "",
                           6, 120,  84, 100, IDC_COLORS,   1 },
    { "BUTTON", BS_GROUPBOX, "Sample",
                          98,  72, 160, 49, IDC_SAMPLE,    0 },
    { "STATIC", SS_CENTER | SS_NOPREFIX, "",
                          98, 124, 160, 20, IDC_STATUS,    0 },
};

BOOL font_dialog(HWND owner, struct font_choice *fc)
{
    struct fd_state *s = &g_fd;
    HWND dlg;
    int i, answer;

    for (i = 0; i < (int)sizeof(*s); i++) ((uint8_t *)s)[i] = 0;
    s->fc = fc;

    if (fc->flags & ~(CF_SCREENFONTS | 0x2 | CF_SHOWHELP |
                      CF_INITTOLOGFONTSTRUCT | CF_USESTYLE | CF_EFFECTS |
                      CF_LIMITSIZE | CF_FIXEDPITCHONLY | CF_FORCEFONTEXIST |
                      CF_SCALABLEONLY | CF_TTONLY | 0x400 | 0x800 | 0x1000))
        kprintf("dlg: ChooseFont flags 0x%08x - the hook, a template and "
                "Apply are not honoured here\n", (uint32_t)fc->flags);

    /* Which faces the flags allow: the system font is neither scalable,
       TrueType nor fixed pitch; Liberation Mono is the one fixed face. */
    for (i = 0; i < FD_FACES; i++) {
        int fam = face_family(i);

        s->shown[i] = (fam == TF_SYSTEM) || tfont_available(fam);
        if (fam == TF_SYSTEM &&
            (fc->flags & (CF_TTONLY | CF_SCALABLEONLY | CF_FIXEDPITCHONLY)))
            s->shown[i] = 0;
        if ((fc->flags & CF_FIXEDPITCHONLY) && fam != TF_MONO) s->shown[i] = 0;
    }

    /* Where to start: the LOGFONT if the program says it is filled in,
       else the first face at ten points. */
    s->face = -1;
    s->points = fc->points10 > 0 ? (fc->points10 + 5) / 10 : 0;
    if (fc->flags & CF_INITTOLOGFONTSTRUCT) {
        struct tfont_map m;

        tfont_map(&fc->lf, &m);
        s->face  = (m.family == TF_SYSTEM) ? 0 : m.family + 1;
        s->style = m.style;
        if (points_of(&fc->lf, m.family)) s->points = points_of(&fc->lf, m.family);
    }
    if (s->face < 0 || !s->shown[s->face])
        for (s->face = 0; s->face < FD_FACES && !s->shown[s->face]; s->face++) ;
    if (s->face >= FD_FACES) return FALSE;
    if (!s->points) s->points = 10;

    for (i = 0; i < 16; i++)
        if (g_colors[i].rgb == (fc->color & 0x00FFFFFF)) s->color = i;

    dlg = dlg_open("Font", DU(264), DU(147), owner, fd_proc);
    if (!dlg) return FALSE;

    for (i = 0; i < (int)(sizeof g_tmpl / sizeof g_tmpl[0]); i++) {
        const struct fd_ctl *c = &g_tmpl[i];

        if (c->effects && !(fc->flags & CF_EFFECTS)) continue;
        CreateWindow(c->cls, c->text, c->style | WS_CHILD | WS_VISIBLE,
                     DU(c->x), DU(c->y), DU(c->w), DU(c->h),
                     dlg, (HMENU)(UINT)c->id, 0, NULL);
    }

    answer = dlg_run(dlg, 0);
    if (answer != IDOK) return FALSE;

    build_logfont(s, &fc->lf);
    fc->points10 = s->points * 10;
    if (fc->flags & CF_EFFECTS) fc->color = g_colors[s->color].rgb;
    fc->font_type = SCREEN_FONTTYPE |
                    ((s->style & TF_BOLD) ? BOLD_FONTTYPE : 0) |
                    ((s->style & TF_ITALIC) ? ITALIC_FONTTYPE : 0) |
                    (s->style ? 0 : REGULAR_FONTTYPE);
    for (i = 0; g_styles[s->style][i] && i < (int)sizeof fc->style - 1; i++)
        fc->style[i] = g_styles[s->style][i];
    fc->style[i] = 0;
    return TRUE;
}
