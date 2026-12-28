/*
 * filemgr.c - File Manager.
 *
 * **THE SHAPE IS WfW 3.11's, MEASURED OFF THE REAL ONE RUNNING ON THIS
 * KERNEL.** Milestone 20 put Microsoft's WINFILE.EXE on the test disk -
 * never in this tree - and gave it the nineteen entry points it lacked,
 * so that its frame, its directory windows and its behaviour could be
 * photographed and read pixel by pixel instead of remembered. What that
 * gave, and what this file draws:
 *
 *   - a frame holding a TOOLBAR (a drive combo and six buttons, 27 rows
 *     and a black rule), a DRIVE BAR (22 rows and a rule), an MDI
 *     workspace and a two-pane STATUS LINE along the bottom;
 *   - DIRECTORY WINDOWS inside it, each captioned "C:\PATH\*.* -
 *     [LABEL]", holding a TREE on the left and the directory's CONTENTS
 *     on the right, divided by a split bar five pixels wide - black,
 *     three of the window, black - and each pane with its own scroll
 *     bars, which stay on the screen whether or not there is anything to
 *     scroll;
 *   - a tree drawn as rows of sixteen, the root's glyph four pixels in
 *     and each level fourteen further, joined by one-pixel lines at the
 *     parent's glyph plus five, with the CURRENT directory the open
 *     folder and highlighted from four pixels before its glyph to just
 *     past its name;
 *   - a contents pane that lists ".." first in any directory but the
 *     root - drawn by File Manager, not read off the disk, which is what
 *     makes it there on a volume like NTFS that has no such entry - and
 *     either columns of names or one row of details per file.
 *
 * **WHY THIS IS A REWRITE.** The File Manager of 9.6 was one window with
 * a one-level "tree" that could not be clicked, and nothing synthesised
 * a parent entry - so on a volume whose directories have no ".." there
 * was no way back out of a folder but a key nobody knew. That is what
 * the person whose project this is hit on the first real machine, and
 * what made this the milestone after printing.
 *
 * LONG FILENAMES ARE SHOWN, a deliberate deviation recorded since 9.6: a
 * filename is data, not chrome. A name that has no long form is shown in
 * lower case, which is what the real one's Lowercase font option - on by
 * default - did to every name; a long name keeps the case it was given.
 * SHOW_LONG_NAMES is the one line that reverses the first half.
 */

#include "user.h"
#include "winhelp.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "scroll.h"
#include "keyboard.h"
#include "vk.h"
#include "vfs.h"
#include "imgdev.h"
#include "netuse.h"
#include "smbfs.h"
#include "dialog.h"
#include "control.h"
#include "commdlg.h"
#include "mdi.h"
#include "profile.h"
#include "win16kernel.h"
#include "rtc.h"
#include "shellexec.h"
#include "kalloc.h"
#include "winexec.h"
#include "serial.h"
#include "fmglyph.h"
#include "cursor.h"
#include "window.h"
#include "registry.h"
#include "fontdlg.h"

int W16SetCursorPos(int x, int y);

#define SHOW_LONG_NAMES 1

/*
 * **FILE MANAGER'S MENU, MEASURED OUT OF FILE MANAGER'S OWN RESOURCE**
 * rather than remembered - WINFILE.EXE's MENU 500, read the way 16.45
 * read PROGMAN's. Every string is that resource's, including the
 * accelerator after the tab; the ids are ours, this being native code.
 * The resource greys nothing: WINFILE greys in WM_INITMENU, so what this
 * shell cannot do at all is greyed where the menu is built and what
 * cannot be done just now is greyed when it is opened.
 */
#define IDM_OPEN        200
#define IDM_MOVE        201
#define IDM_COPY        202
#define IDM_DELETE      203
#define IDM_RENAME      204
#define IDM_PROPS       205
#define IDM_RUN         206
#define IDM_PRINT       207
#define IDM_ASSOC       208
#define IDM_MKDIR       209
#define IDM_SEARCH      210
#define IDM_SELFILES    211
#define IDM_EXIT        212

#define IDM_DCOPY       220
#define IDM_DLABEL      221
#define IDM_DFORMAT     222
#define IDM_DSYS        223
#define IDM_DSELECT     224
#define IDM_DIMGCON     225     /* ours, where WfW put its network items */
#define IDM_DIMGDIS     226
#define IDM_NETCON      227     /* WfW's, inserted at run time */
#define IDM_NETDIS      228
#define IDM_SHARE       229     /* WfW's too, milestone 45 */
#define IDM_STOPSHARE   235

#define IDM_TEXP1       230
#define IDM_TEXPB       231
#define IDM_TEXPA       232
#define IDM_TCOLL       233
#define IDM_TINDIC      234

#define IDM_VBOTH       240
#define IDM_VTREE       241
#define IDM_VDIR        242
#define IDM_VSPLIT      243
#define IDM_VNAME       244
#define IDM_VDETAILS    245
#define IDM_VPARTIAL    246
#define IDM_VSNAME      247
#define IDM_VSTYPE      248
#define IDM_VSSIZE      249
#define IDM_VSDATE      250
#define IDM_VBYTYPE     251

#define IDM_OCONF       260
#define IDM_OFONT       261
#define IDM_OCUSTOM     262
#define IDM_OTOOLBAR    263
#define IDM_ODRIVEBAR   264
#define IDM_OSTATUS     265
#define IDM_OMINUSE     266
#define IDM_OSAVE       267

#define IDM_WNEW        270
#define IDM_WCASCADE    271
#define IDM_WTILEH      272
#define IDM_WTILEV      273
#define IDM_WARRANGE    274
#define IDM_WREFRESH    275

#define IDM_HCONT       280
#define IDM_HSEARCH     281
#define IDM_HUSE        282
#define IDM_HABOUT      283

#define IDM_DRIVE0      300    /* plus the volume's index */
#define IDM_CHILD0      1000   /* the Window menu's list of directory windows */
#define ID_COMBO        3002   /* the real one's id for its drive box */

/*
 * **THE FRAME'S BANDS, MEASURED.** Off the real one maximised on an
 * 800 by 600 screen, in the frame's client coordinates: the toolbar is
 * rows 0 to 26 with a black rule at 27, the drive bar 28 to 49 with a
 * rule at 50, and the status line the bottom eighteen rows - a black
 * rule, a white one, and sixteen of face.
 */
#define TOOLBAR_H    28         /* 27 rows and the rule */
#define DRIVEBAR_H   23         /* 22 rows and the rule */
#define STATUS_H     18

/* The drive combo: 205 by 20 at (8,4); its drop-down 205 deep. */
#define COMBO_X      8
#define COMBO_Y      4
#define COMBO_W      205
#define COMBO_DROP   205

/*
 * The buttons: 24 wide and 22 high with their corners cut, each SHARING
 * its left edge with the one before - so a button every 23 - and a group
 * starting eight after the last button's right edge, from x 221, y 2.
 *
 * **MEASURED AGAIN IN MILESTONE 42**, off the real one with a network,
 * which put its two network buttons first; every edge of all eight lands
 * on this arithmetic. Milestone 20 had read the shared edge as a gap and
 * drawn 22-wide frames a pixel apart from 222 - the same buttons with
 * the outline counted inside rather than shared.
 */
#define TB_X0        221
#define TB_Y         2
#define TB_W         24
#define TB_H         22
#define TB_PITCH     23
#define TB_GROUPGAP  8
#define TB_N         8

/* A drive on the bar: the icon at (4,4) of its slot, the letter after
   it, the selection rectangle round both, and a slot every 38. */
#define DRV_X0       4
#define DRV_PITCH    38
#define DRV_ICON_Y   4
#define DRV_RECT_W   36

/* Rows in either pane are the glyph's sixteen, or the font's height when
   a font chosen in Options - Font is taller. */
#define ROW_H        g_rowh

/* The tree: the root's glyph four in, each level fourteen more, the
   name two after the glyph's sixteen. */
#define TREE_X0      4
#define TREE_INDENT  14
#define TREE_TEXT    18

/* The contents: the glyph four in, the name right after it. */
#define LIST_GLYPH   4
#define LIST_TEXT    20

/* The split bar: black, three of the window, black. */
#define SPLIT_W      5

#define CR_FACE     RGB(0xC0, 0xC0, 0xC0)
#define CR_SHADOW   RGB(0x80, 0x80, 0x80)
#define CR_HILIGHT  RGB(0xFF, 0xFF, 0xFF)
#define CR_FRAME    RGB(0x00, 0x00, 0x00)
#define CR_SELECT   RGB(0x00, 0x00, 0x80)

#define VIEW_BOTH   0
#define VIEW_TREE   1
#define VIEW_DIR    2

#define SORT_NAME   0
#define SORT_TYPE   1
#define SORT_SIZE   2
#define SORT_DATE   3

#define MAX_DIRWIN  8

/* A row of the tree, kept in display order: expanding inserts the
   children after their parent and collapsing takes them out, so the
   array IS what is on the screen and a row is an index. */
struct tnode {
    char    name[VFS_NAME_LEN];
    char    shown[VFS_LONG_LEN];
    int16_t level;
    uint8_t expanded;
    uint8_t kids;           /* 0 not yet read, 1 has some, 2 has none */
    uint8_t last;           /* no later sibling: where a line stops */
};

/* An entry of the contents pane. */
struct fentry {
    char     name[VFS_NAME_LEN];
    char     shown[VFS_LONG_LEN];
    uint8_t  attr;
    uint8_t  sel;
    uint8_t  glyph;
    uint8_t  parent;        /* the ".." File Manager draws */
    int16_t  pi;            /* a search result's path in dw->paths, or -1 */
    uint64_t size;
    int64_t  mtime;
};

struct dirwin {
    HWND hwnd, tree, list;
    char drive;
    char path[VFS_MAX_PATH];        /* "\" or "\SUB\DEEP" */

    struct tnode  *node;
    int nnode, capnode;
    int tsel, ttop;

    struct fentry *ent;
    int nent, capent;
    int caret, anchor, ltop;        /* ltop: first row, or first column */
    int lxoff;                      /* details: pixels scrolled right */

    int split;                      /* the bar's left edge, client x */
    int view, sort, details;        /* details: DET_ flags, 0 is Name */
    char pattern[16];               /* By File Type's name, "*.*" */
    int attribs;                    /* and its kinds, AT_ flags */

    /* A Search Results window: its entries are paths found under
       `path` that match `pattern`, kept whole in `paths`. */
    int search, subdirs;
    char (*paths)[VFS_MAX_PATH];
    int npaths, cappaths;
    int focus;                      /* 0 the tree, 1 the contents */
};

static HWND          g_fm;
static HWND          g_client;
static HWND          g_combo;
static HMENU         g_winmenu;
static HMENU         g_pop[7];      /* the bar's popups, for menu help */
static struct dirwin g_dw[MAX_DIRWIN];

static int g_toolbar   = 1;
static int g_drivebar  = 1;
static int g_statusbar = 1;
static int g_minuse;

/* What a new window starts as. All File Details is the one item the
   resource ships CHECKED; but the real one opened in Name view, and the
   resource's tick is overridden by its own WINFILE.INI default. */
static int g_def_view    = VIEW_BOTH;
static int g_def_sort    = SORT_NAME;
static int g_def_details = 0;

/*
 * **THE DETAIL COLUMNS AND THE FILE TYPES ARE NUMBERED AS WINFILE.INI
 * NUMBERS THEM**, measured by seeding the real one's `dir1=` line with a
 * value and reading which columns it drew, then choosing a view and
 * reading what it wrote back: size 2, date 4, time 8, attributes 16, and
 * All File Details 30. The file types are DOS's attribute bits with
 * three of the real one's own above them - directories 0x10, programs
 * 0x100, documents 0x200, other files 0x400 - and 0x771 is what it
 * writes by default, hidden and system (6) being the bits Show Hidden
 * adds. So a WINFILE.INI either program wrote is read the same by both.
 */
#define DET_SIZE    2
#define DET_DATE    4
#define DET_TIME    8
#define DET_ATTR    16
#define DET_ALL     (DET_SIZE | DET_DATE | DET_TIME | DET_ATTR)

#define AT_HIDSYS   0x006
#define AT_DIRS     0x010
#define AT_PROGS    0x100
#define AT_DOCS     0x200
#define AT_OTHER    0x400
#define AT_DEFAULT  0x771

static int  g_def_attribs = AT_DEFAULT;
static char g_def_pattern[16] = "*.*";

/* Options - Confirmation, every one on, as the real one ships. */
static int g_conf_del = 1, g_conf_subdel = 1, g_conf_replace = 1;
static int g_conf_mouse = 1, g_conf_disk = 1;

/* Save Settings on Exit ships ticked, which the real one's menu shows. */
static int g_save = 1;

/* Names in lower case, the real one's Font dialog's Lowercase box. */
static int g_lower = 1;

/* The panes' font: none is the system font in its sixteen-row cell. */
static HFONT     g_fmfont;
static LOGFONT16 g_fmlf;
static int       g_rowh = 16, g_text_dy = 2;

/* Menu help, while a menu is open: the status line shows it whole. */
static const char *g_help;

/* A press in a contents pane that may become a drag. */
static int g_drag_on, g_drag_down, g_drag_x, g_drag_y;

/* ------------------------------------------------------------------ */
/* Strings                                                            */
/* ------------------------------------------------------------------ */

static int str_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;
    if (!src) { dst[0] = 0; return; }
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static void str_cat(char *dst, const char *src, int max)
{
    int n = str_len(dst);
    str_copy(dst + n, src, max - n);
}

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static void lower(char *s)
{
    for (; *s; s++) *s = low(*s);
}

static int name_cmp(const char *a, const char *b)
{
    int i;
    for (i = 0; a[i] || b[i]; i++) {
        char x = up(a[i]), y = up(b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

static const char *extension(const char *name)
{
    const char *dot = 0;
    int i;
    for (i = 0; name[i]; i++) if (name[i] == '.') dot = name + i + 1;
    return dot ? dot : name + i;
}

static int put_str(char *out, int at, const char *s, int max)
{
    while (*s && at < max - 1) out[at++] = *s++;
    out[at] = 0;
    return at;
}

static int put_num(char *out, int at, uint64_t v, int max)
{
    char tmp[21];
    int n = 0;

    if (!v) tmp[n++] = '0';
    while (v && n < (int)sizeof(tmp)) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n && at < max - 1) out[at++] = tmp[--n];
    out[at] = 0;
    return at;
}

static int put_num2(char *out, int at, uint32_t v, int max)
{
    if (v < 10) at = put_str(out, at, "0", max);
    return put_num(out, at, v, max);
}

static void path_join(char *out, int max, const char *dir, const char *name)
{
    int n;

    str_copy(out, dir, max);
    n = str_len(out);
    if (n > 0 && out[n - 1] != '\\' && n < max - 1) out[n++] = '\\';
    str_copy(out + n, name, max - n);
}

static int dot_entry(const char *name)
{
    return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

/* What a name looks like on the screen: the long one as given, or the
   8.3 one in lower case. */
static void shown_name(char *out, const struct vfs_dirent *e)
{
    if (SHOW_LONG_NAMES && e->long_name[0]
        && name_cmp(e->long_name, e->name) != 0) {
        str_copy(out, e->long_name, VFS_LONG_LEN);
    } else {
        str_copy(out, e->name, VFS_LONG_LEN);
        if (g_lower) lower(out);
    }
}

/*
 * **SIZES THE WAY ITS STRING TABLE SPELLS THEM**: "%s bytes", "%sKB" and
 * "%sMB" are WINFILE.EXE's strings 266, 267 and 268, and "%sGB" 269. Under a kilobyte is
 * bytes, under a megabyte whole kilobytes, and above that megabytes to
 * one place, which is what "27.5MB free" and "105KB" in the real one's
 * status line say. Where each step begins is read off those two lines.
 */
static void format_size(char *out, int max, uint64_t bytes)
{
    int at = 0;

    if (bytes < 1024) {
        at = put_num(out, at, (uint32_t)bytes, max);
        put_str(out, at, " bytes", max);
    } else if (bytes < 1024ull * 1024) {
        at = put_num(out, at, (uint32_t)((bytes + 1023) / 1024), max);
        put_str(out, at, "KB", max);
    } else if (bytes < 1024ull * 1024 * 1024) {
        uint64_t tenths = (bytes * 10 + 512 * 1024) / (1024 * 1024);
        at = put_num(out, at, (uint32_t)(tenths / 10), max);
        at = put_str(out, at, ".", max);
        at = put_num(out, at, (uint32_t)(tenths % 10), max);
        put_str(out, at, "MB", max);
    } else {
        /* String 269, "%sGB", which the real one wrote as "1.99GB" for a
           share: three figures, as its 105KB and 27.5MB have. */
        const uint64_t gb = 1024ull * 1024 * 1024;
        uint64_t hund = (bytes * 100 + gb / 2) / gb;
        int places = hund < 1000 ? 2 : hund < 10000 ? 1 : 0;
        uint64_t v = places == 2 ? hund : places == 1 ? (hund + 5) / 10
                                                      : (hund + 50) / 100;
        uint32_t unit = places == 2 ? 100 : places == 1 ? 10 : 1;

        at = put_num(out, at, (uint32_t)(v / unit), max);
        if (places) {
            at = put_str(out, at, ".", max);
            if (places == 2 && v % unit < 10) at = put_str(out, at, "0", max);
            at = put_num(out, at, (uint32_t)(v % unit), max);
        }
        put_str(out, at, "GB", max);
    }
}

/* ------------------------------------------------------------------ */
/* Dates and times, out of WIN.INI's [intl]                           */
/* ------------------------------------------------------------------ */

/*
 * **THE ORDER, THE WIDTHS AND THE SEPARATOR COME FROM [intl]
 * sShortDate**, which is where 3.x got them and where 16.46 first read
 * them. The real one honours the field widths too - it drew "04/12" for
 * the fourth of December under `dd/MM/yy` - so that is measured now
 * rather than left out.
 *
 * Its year is NOT copied: WINFILE.EXE prints two digits of (year - 1900)
 * and showed 2026 as "<6", a ':' past '9'. That is a bug of 1993's, and
 * the two digits here are the year's own.
 */
static char g_datefmt[16] = "M/d/yy";
static char g_sTime[4] = ":";
static char g_s1159[8] = "AM";
static char g_s2359[8] = "PM";
static int  g_iTime;            /* 1: 24 hours */
static int  g_iTLZero;          /* 1: a leading zero on the hour */

static void read_intl(void)
{
    char buf[8];

    profile_get(w16_win_ini(), "Intl", "sShortDate", "M/d/yy",
                g_datefmt, (int)sizeof(g_datefmt));
    profile_get(w16_win_ini(), "Intl", "sTime", ":", g_sTime,
                (int)sizeof(g_sTime));
    profile_get(w16_win_ini(), "Intl", "s1159", "AM", g_s1159,
                (int)sizeof(g_s1159));
    profile_get(w16_win_ini(), "Intl", "s2359", "PM", g_s2359,
                (int)sizeof(g_s2359));
    profile_get(w16_win_ini(), "Intl", "iTime", "0", buf, (int)sizeof(buf));
    g_iTime = buf[0] == '1';
    profile_get(w16_win_ini(), "Intl", "iTLZero", "0", buf, (int)sizeof(buf));
    g_iTLZero = buf[0] == '1';
}

static int is_date_letter(char c)
{
    return c == 'M' || c == 'm' || c == 'd' || c == 'D' || c == 'y' || c == 'Y';
}

static void format_date(char *out, int max, int64_t t)
{
    struct rtc_time d;
    const char *f = g_datefmt;
    int at = 0, i;

    out[0] = 0;
    if (!t) return;
    rtc_civil_from_time(t, &d);

    for (i = 0; f[i]; i++) {
        char c = f[i];
        int run = 1;
        uint32_t v;

        if (!is_date_letter(c)) {
            if (at < max - 1) { out[at++] = c; out[at] = 0; }
            continue;
        }
        while (f[i + run] == c) run++;

        if (c == 'M' || c == 'm')      v = d.month;
        else if (c == 'd' || c == 'D') v = d.day;
        else v = run > 2 ? (uint32_t)d.year : (uint32_t)(d.year % 100);

        if (run >= 2 && v < 10) at = put_str(out, at, "0", max);
        at = put_num(out, at, v, max);
        i += run - 1;
    }
}

/* Hours, minutes and SECONDS, which the real one shows: "07:42:02AM". */
static void format_time(char *out, int max, int64_t t)
{
    struct rtc_time d;
    int at = 0, h;

    out[0] = 0;
    if (!t) return;
    rtc_civil_from_time(t, &d);

    h = d.hour;
    if (!g_iTime) { h %= 12; if (!h) h = 12; }
    at = (g_iTLZero || g_iTime) ? put_num2(out, at, (uint32_t)h, max)
                                : put_num(out, at, (uint32_t)h, max);
    at = put_str(out, at, g_sTime, max);
    at = put_num2(out, at, d.minute, max);
    at = put_str(out, at, g_sTime, max);
    at = put_num2(out, at, d.second, max);
    if (!g_iTime) put_str(out, at, d.hour < 12 ? g_s1159 : g_s2359, max);
}

/* ------------------------------------------------------------------ */
/* Drawing helpers                                                    */
/* ------------------------------------------------------------------ */

static void fill_rect(HDC hdc, int x, int y, int w, int h, COLORREF c)
{
    HBRUSH br;
    RECT r;

    if (w <= 0 || h <= 0) return;
    br = CreateSolidBrush(c);
    r.left = (int16_t)x; r.top = (int16_t)y;
    r.right = (int16_t)(x + w); r.bottom = (int16_t)(y + h);
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

static void frame_rect(HDC hdc, int x, int y, int w, int h, COLORREF c)
{
    fill_rect(hdc, x, y, w, 1, c);
    fill_rect(hdc, x, y + h - 1, w, 1, c);
    fill_rect(hdc, x, y, 1, h, c);
    fill_rect(hdc, x + w - 1, y, 1, h, c);
}

static void draw_pixels(HDC hdc, int x, int y, const uint8_t *pix,
                        int w, int h)
{
    int i, j;

    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) {
            uint8_t v = pix[j * w + i];
            if (v) SetPixel(hdc, x + i, y + j, fm_glyph_pal[v]);
        }
}

static void draw_glyph(HDC hdc, int x, int y, int g)
{
    draw_pixels(hdc, x, y, &fm_glyph[g][0][0], 16, 16);
}

static void text_at(HDC hdc, int x, int y, const char *s, COLORREF c)
{
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, c);
    TextOut(hdc, x, y, s, -1);
}

/* A string's width in the panes' font, which is the system font until
   Options - Font chooses another. */
static int text_w(const char *s)
{
    HDC d;
    HGDIOBJ was;
    int w;

    if (!g_fmfont) return font_text_width(s, str_len(s));
    d = GetDC(0);
    if (!d) return font_text_width(s, str_len(s));
    was = SelectObject(d, (HGDIOBJ)g_fmfont);
    w = (int)LOWORD(GetTextExtent(d, s, str_len(s)));
    SelectObject(d, was);
    ReleaseDC(0, d);
    return w;
}

/* Rows of text sit two below the top of a sixteen-row cell, or centred in
   a taller one. */
#define TEXT_DY g_text_dy

/* ------------------------------------------------------------------ */
/* Directory windows                                                  */
/* ------------------------------------------------------------------ */

static struct dirwin *dw_of(HWND h)
{
    int i;

    if (!h) return NULL;
    for (i = 0; i < MAX_DIRWIN; i++)
        if (g_dw[i].hwnd && (g_dw[i].hwnd == h || g_dw[i].tree == h
                             || g_dw[i].list == h))
            return &g_dw[i];
    return NULL;
}

static struct dirwin *dw_active(void)
{
    HWND a;

    if (!g_client) return NULL;
    a = (HWND)SendMessage(g_client, WM_MDIGETACTIVE, 0, 0);
    return dw_of(a);
}

/* "C:" + path, which is what the VFS wants. */
static void dw_full(const struct dirwin *dw, char *out, int max)
{
    out[0] = dw->drive;
    out[1] = ':';
    str_copy(out + 2, dw->path, max - 2);
}

static int dw_is_root(const struct dirwin *dw)
{
    return dw->path[0] == '\\' && !dw->path[1];
}

/* An entry's whole VFS path: a search result's own, or the window's
   directory and the entry's name. */
static void entry_path(const struct dirwin *dw, int i, char *out, int max)
{
    const struct fentry *f = &dw->ent[i];
    int n;

    if (f->pi >= 0 && dw->paths) { str_copy(out, dw->paths[f->pi], max); return; }
    dw_full(dw, out, max);
    n = str_len(out);
    if (n > 0 && out[n - 1] != '\\' && n < max - 1) { out[n++] = '\\'; out[n] = 0; }
    str_copy(out + n, f->name, max - n);
}

static void status_update(void);
static void dw_title(struct dirwin *dw);
static void drag_drop(struct dirwin *dw, POINT p);
static void drag_cursor(struct dirwin *dw, POINT p);
static struct dirwin *dw_new(char drive, const char *path);
static struct dirwin *dw_new_search(char drive, const char *path, const char *pat);
static void refresh_all(void);
static void resolve(const struct dirwin *dw, const char *word, char *out, int max);
static char nth_drive(int n);
static void fill_combo(void);
static void combo_follow(char drive);
static void img_connect(const char *path, char letter);
static void list_rescroll(struct dirwin *dw);
static void tree_rescroll(struct dirwin *dw);

/* ---- the contents -------------------------------------------------- */

static int glyph_for(const char *name, uint8_t attr)
{
    const char *e = extension(name);
    char ext[4];
    int i;

    if (attr & VFS_ATTR_DIRECTORY) return FMG_FOLDER;
    if (attr & (VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM)) return FMG_SYSFILE;
    for (i = 0; i < 3 && e[i]; i++) ext[i] = up(e[i]);
    ext[i] = 0;
    if (!name_cmp(ext, "EXE") || !name_cmp(ext, "COM") ||
        !name_cmp(ext, "BAT") || !name_cmp(ext, "PIF"))
        return FMG_PROGRAM;
    /*
     * **A DOCUMENT IS A FILE SOMETHING OPENS**, which is how 3.1 decided
     * the lined page: an association in [Extensions]. The same question
     * ShellExecute asks, so the picture and the double click agree.
     */
    if (ext[0]) {
        char buf[8];
        profile_get(w16_win_ini(), "Extensions", ext, "", buf,
                    (int)sizeof(buf));
        if (buf[0]) return FMG_DOCUMENT;
    }
    return FMG_FILE;
}

/*
 * **DIRECTORIES FIRST, THEN THE KEY, THEN THE NAME.** The ".." sorts
 * before everything. **Size and date run LARGEST AND NEWEST FIRST**,
 * which is measured: once WM_COMPAREITEM was sent the real one's sort
 * could be seen, and a window seeded to Sort by Size listed 57356,
 * 21126, 18076 and one seeded to Sort by Date put a directory made at
 * seven before those made at two. Ascending had been chosen here while
 * it could not be seen.
 */
static int g_sort_now;

static int entry_before(const struct fentry *a, const struct fentry *b)
{
    int ad = (a->attr & VFS_ATTR_DIRECTORY) ? 1 : 0;
    int bd = (b->attr & VFS_ATTR_DIRECTORY) ? 1 : 0;
    int c;

    if (a->parent != b->parent) return a->parent > b->parent;
    if (ad != bd) return ad > bd;

    switch (g_sort_now) {
    case SORT_TYPE:
        c = name_cmp(extension(a->shown), extension(b->shown));
        if (c) return c < 0;
        break;
    case SORT_SIZE:
        if (a->size != b->size) return a->size > b->size;
        break;
    case SORT_DATE:
        if (a->mtime != b->mtime) return a->mtime > b->mtime;
        break;
    default:
        break;
    }
    return name_cmp(a->shown, b->shown) < 0;
}

static void list_sort(struct dirwin *dw)
{
    int i, j;

    g_sort_now = dw->sort;
    for (i = 1; i < dw->nent; i++) {
        struct fentry hold = dw->ent[i];

        for (j = i; j > 0 && entry_before(&hold, &dw->ent[j - 1]); j--)
            dw->ent[j] = dw->ent[j - 1];
        dw->ent[j] = hold;
    }
}

static struct fentry *list_add(struct dirwin *dw)
{
    if (dw->nent >= dw->capent) {
        int cap = dw->capent ? dw->capent * 2 : 64;
        struct fentry *n = (struct fentry *)kalloc((size_t)cap * sizeof(*n));
        int i;

        if (!n) return NULL;
        for (i = 0; i < dw->nent; i++) n[i] = dw->ent[i];
        if (dw->ent) kfree(dw->ent);
        dw->ent = n;
        dw->capent = cap;
    }
    return &dw->ent[dw->nent++];
}

/*
 * **VIEW - BY FILE TYPE**: a name pattern for files, and which kinds of
 * entry are shown. A directory is shown whatever the pattern, which is
 * the real one's rule - "*.TXT" still lists the folders, so there is a
 * way down to the other text files. Hidden and system entries need Show
 * Hidden/System Files, which ships off.
 */
static int type_shown(const struct dirwin *dw, const struct vfs_dirent *e)
{
    if ((e->attr & (VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM))
        && !(dw->attribs & AT_HIDSYS)) return 0;
    if (e->attr & VFS_ATTR_DIRECTORY) return (dw->attribs & AT_DIRS) != 0;
    {
        char pat[16];
        int k;

        for (k = 0; dw->pattern[k] && k < 15; k++) pat[k] = up(dw->pattern[k]);
        pat[k] = 0;
        if (!vfs_match_dos(pat, e->name)) return 0;
    }
    switch (glyph_for(e->name, 0)) {
    case FMG_PROGRAM:  return (dw->attribs & AT_PROGS) != 0;
    case FMG_DOCUMENT: return (dw->attribs & AT_DOCS) != 0;
    default:           return (dw->attribs & AT_OTHER) != 0;
    }
}

static void list_read(struct dirwin *dw)
{
    char path[VFS_MAX_PATH];
    struct vfs_dirent e;
    struct fentry *f;
    int i;

    dw->nent = 0;
    dw->caret = dw->anchor = dw->ltop = dw->lxoff = 0;
    dw_full(dw, path, (int)sizeof(path));

    if (!dw_is_root(dw) && (f = list_add(dw)) != NULL) {
        str_copy(f->name, "..", VFS_NAME_LEN);
        str_copy(f->shown, "..", VFS_LONG_LEN);
        f->attr = VFS_ATTR_DIRECTORY;
        f->sel = 0; f->glyph = FMG_PARENT; f->parent = 1; f->pi = -1;
        f->size = 0; f->mtime = 0;
    }

    for (i = 0; vfs_readdir(path, i, &e) == 0; i++) {
        if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
        if (!type_shown(dw, &e)) continue;
        f = list_add(dw);
        if (!f) break;
        str_copy(f->name, e.name, VFS_NAME_LEN);
        shown_name(f->shown, &e);
        f->attr = e.attr;
        f->sel = 0;
        f->glyph = (uint8_t)glyph_for(e.name, e.attr);
        f->parent = 0;
        f->pi = -1;
        f->size = e.size;
        f->mtime = e.mtime;
    }

    list_sort(dw);
    kprintf("fm: %s has %d entries\n", path, dw->nent);
}

/* ---- the tree ------------------------------------------------------ */

static int tree_reserve(struct dirwin *dw, int more)
{
    if (dw->nnode + more > dw->capnode) {
        int cap = dw->capnode ? dw->capnode : 64;
        struct tnode *n;
        int i;

        while (cap < dw->nnode + more) cap *= 2;
        n = (struct tnode *)kalloc((size_t)cap * sizeof(*n));
        if (!n) return 0;
        for (i = 0; i < dw->nnode; i++) n[i] = dw->node[i];
        if (dw->node) kfree(dw->node);
        dw->node = n;
        dw->capnode = cap;
    }
    return 1;
}

/* Which node is node i's parent: the nearest one above at one level up. */
static int tree_parent(const struct dirwin *dw, int i)
{
    int lv = dw->node[i].level;

    while (--i >= 0)
        if (dw->node[i].level < lv) return i;
    return -1;
}

/* The VFS path of a node: "C:\A\B", or "C:\" for the root. */
static void tree_path(const struct dirwin *dw, int i, char *out, int max)
{
    int chain[32], n = 0, k;

    while (i > 0 && n < 32) { chain[n++] = i; i = tree_parent(dw, i); }
    out[0] = dw->drive; out[1] = ':'; out[2] = '\\'; out[3] = 0;
    for (k = n - 1; k >= 0; k--) {
        if (k != n - 1) str_cat(out, "\\", max);
        str_cat(out, dw->node[chain[k]].name, max);
    }
}

static void tree_marklast(struct dirwin *dw)
{
    int i, j;

    for (i = 0; i < dw->nnode; i++) {
        int lv = dw->node[i].level;

        dw->node[i].last = 1;
        for (j = i + 1; j < dw->nnode && dw->node[j].level >= lv; j++)
            if (dw->node[j].level == lv) { dw->node[i].last = 0; break; }
    }
}

/* The directories directly inside node i, sorted, inserted after it. */
static void tree_expand(struct dirwin *dw, int i)
{
    char path[VFS_MAX_PATH];
    struct vfs_dirent e;
    struct tnode kids[64];
    struct tnode *many = kids;
    int cap = 64, n = 0, k, j;

    if (i < 0 || i >= dw->nnode || dw->node[i].expanded) return;
    tree_path(dw, i, path, (int)sizeof(path));

    for (k = 0; vfs_readdir(path, k, &e) == 0; k++) {
        if (!(e.attr & VFS_ATTR_DIRECTORY) || dot_entry(e.name)) continue;
        if (n == cap) {
            struct tnode *m = (struct tnode *)kalloc((size_t)cap * 2 * sizeof(*m));
            if (!m) break;
            for (j = 0; j < n; j++) m[j] = many[j];
            if (many != kids) kfree(many);
            many = m;
            cap *= 2;
        }
        str_copy(many[n].name, e.name, VFS_NAME_LEN);
        shown_name(many[n].shown, &e);
        many[n].level = (int16_t)(dw->node[i].level + 1);
        many[n].expanded = 0;
        many[n].kids = 0;
        many[n].last = 0;
        /* Insertion by name, as the real one's tree is sorted. */
        for (j = n; j > 0 && name_cmp(many[n].shown, many[j - 1].shown) < 0; j--)
            ;
        if (j != n) {
            struct tnode hold = many[n];
            int m;
            for (m = n; m > j; m--) many[m] = many[m - 1];
            many[j] = hold;
        }
        n++;
    }

    dw->node[i].expanded = 1;
    dw->node[i].kids = n ? 1 : 2;

    if (n && tree_reserve(dw, n)) {
        for (k = dw->nnode - 1; k > i; k--) dw->node[k + n] = dw->node[k];
        for (k = 0; k < n; k++) dw->node[i + 1 + k] = many[k];
        dw->nnode += n;
        if (dw->tsel > i) dw->tsel += n;
    }
    if (many != kids) kfree(many);
    tree_marklast(dw);
}

static void tree_collapse(struct dirwin *dw, int i)
{
    int lv, j, gone;

    if (i < 0 || i >= dw->nnode || !dw->node[i].expanded) return;
    lv = dw->node[i].level;
    for (j = i + 1; j < dw->nnode && dw->node[j].level > lv; j++)
        ;
    gone = j - i - 1;
    if (dw->tsel > i && dw->tsel < j) dw->tsel = i;
    else if (dw->tsel >= j) dw->tsel -= gone;
    for (; j < dw->nnode; j++) dw->node[j - gone] = dw->node[j];
    dw->nnode -= gone;
    dw->node[i].expanded = 0;
    tree_marklast(dw);
}

/* Expand everything under node i, which Expand Branch and Expand All
   are. Bounded by what the table can hold. */
static void tree_expand_all(struct dirwin *dw, int i)
{
    int lv = dw->node[i].level, j;

    tree_expand(dw, i);
    for (j = i + 1; j < dw->nnode && dw->node[j].level > lv; j++)
        if (!dw->node[j].expanded && dw->nnode < 4000) tree_expand(dw, j);
}

static void tree_reset(struct dirwin *dw)
{
    dw->nnode = 0;
    dw->tsel = dw->ttop = 0;
    if (!tree_reserve(dw, 1)) return;
    dw->node[0].name[0] = 0;
    dw->node[0].shown[0] = low(dw->drive);
    dw->node[0].shown[1] = ':';
    dw->node[0].shown[2] = '\\';
    dw->node[0].shown[3] = 0;
    dw->node[0].level = 0;
    dw->node[0].expanded = 0;
    dw->node[0].kids = 0;
    dw->node[0].last = 1;
    dw->nnode = 1;
    tree_expand(dw, 0);
}

/* Find, expanding as it goes, the node for dw->path; select it. */
static void tree_follow(struct dirwin *dw)
{
    const char *p = dw->path;
    int at = 0;

    while (*p == '\\') p++;
    while (*p) {
        char comp[VFS_NAME_LEN];
        int n = 0, j, lv, found = -1;

        while (*p && *p != '\\') {
            if (n < VFS_NAME_LEN - 1) comp[n++] = *p;
            p++;
        }
        comp[n] = 0;
        while (*p == '\\') p++;

        tree_expand(dw, at);
        lv = dw->node[at].level;
        for (j = at + 1; j < dw->nnode && dw->node[j].level > lv; j++)
            if (dw->node[j].level == lv + 1 && !name_cmp(dw->node[j].name, comp)) {
                found = j;
                break;
            }
        if (found < 0) break;
        at = found;
    }
    dw->tsel = at;
}

static int pane_rows(HWND h)
{
    RECT c;

    GetClientRect(h, &c);
    return (c.bottom - c.top) / ROW_H;
}

static void tree_show_sel(struct dirwin *dw)
{
    int rows = pane_rows(dw->tree);

    if (rows < 1) rows = 1;
    if (dw->tsel < dw->ttop) dw->ttop = dw->tsel;
    if (dw->tsel >= dw->ttop + rows) dw->ttop = dw->tsel - rows + 1;
    tree_rescroll(dw);
}

/* ---- going somewhere ------------------------------------------------ */

/*
 * The one door every route to another directory goes through: a click
 * in the tree, a double click on a folder or on "..", Backspace, the
 * drive bar and the combo. It reads the contents, keeps the tree's
 * selection on the same directory, and retitles the window.
 */
static void search_read(struct dirwin *dw);

static void dw_go(struct dirwin *dw, char drive, const char *path)
{
    int newdrive = drive != dw->drive;

    dw->drive = drive;
    str_copy(dw->path, path && path[0] ? path : "\\", (int)sizeof(dw->path));
    if (dw->search) {
        search_read(dw);
        list_rescroll(dw);
        dw_title(dw);
        InvalidateRect(dw->list, NULL, TRUE);
        status_update();
        return;
    }
    if (newdrive || !dw->nnode) tree_reset(dw);
    tree_follow(dw);
    tree_show_sel(dw);
    list_read(dw);
    list_rescroll(dw);
    dw_title(dw);
    InvalidateRect(dw->tree, NULL, TRUE);
    InvalidateRect(dw->list, NULL, TRUE);
    status_update();
}

/* Into the node a tree row names. */
static void dw_go_node(struct dirwin *dw, int i)
{
    char full[VFS_MAX_PATH];

    if (i < 0 || i >= dw->nnode) return;
    tree_path(dw, i, full, (int)sizeof(full));
    dw->tsel = i;
    dw_go(dw, dw->drive, full + 2);
}

static void dw_up(struct dirwin *dw)
{
    char p[VFS_MAX_PATH];
    int n;

    if (dw_is_root(dw)) return;
    str_copy(p, dw->path, (int)sizeof(p));
    n = str_len(p);
    while (n > 1 && p[n - 1] != '\\') n--;
    if (n > 1) n--;
    p[n] = 0;
    dw_go(dw, dw->drive, p);
}

/* The window's caption: "C:\SUB\*.* - [LABEL]", the real one's form -
   and for a network drive "H:\*.* - \\SERVER\SHARE", its connection
   where a disk has its label, which is what the real one showed. */
static void dw_title(struct dirwin *dw)
{
    char t[VFS_MAX_PATH + 32];
    int n;
    struct vfs_mount *m = vfs_by_letter(dw->drive);

    if (dw->search) {
        /* String 127, "Search Results: ", and what was searched for. */
        str_copy(t, "Search Results: ", (int)sizeof(t));
        n = str_len(t);
        dw_full(dw, t + n, (int)sizeof(t) - n);
        if (!dw_is_root(dw)) str_cat(t, "\\", (int)sizeof(t));
        str_cat(t, dw->pattern, (int)sizeof(t));
        SetWindowText(dw->hwnd, t);
        return;
    }
    dw_full(dw, t, (int)sizeof(t));
    if (!dw_is_root(dw)) str_cat(t, "\\", (int)sizeof(t));
    str_cat(t, dw->pattern, (int)sizeof(t));
    {
        char unc[96];

        if (m && m->kind == VFS_KIND_NET
            && smb_connection(dw->drive, unc, (int)sizeof unc) > 0) {
            str_cat(t, " - ", (int)sizeof(t));
            str_cat(t, unc, (int)sizeof(t));
        } else if (m && m->label[0]) {
            str_cat(t, " - [", (int)sizeof(t));
            str_cat(t, m->label, (int)sizeof(t));
            str_cat(t, "]", (int)sizeof(t));
        }
    }
    SetWindowText(dw->hwnd, t);
}

/* ------------------------------------------------------------------ */
/* The tree pane                                                      */
/* ------------------------------------------------------------------ */

static int tree_cell_x(int level) { return TREE_X0 + TREE_INDENT * level; }

static void tree_rescroll(struct dirwin *dw)
{
    int rows = pane_rows(dw->tree);
    int max = dw->nnode - rows;

    if (max < 0) max = 0;
    if (dw->ttop > max) dw->ttop = max;
    if (dw->ttop < 0) dw->ttop = 0;
    scroll_set_range(dw->tree, SB_VERT, 0, max, FALSE, 1);
    SetScrollPos(dw->tree, SB_VERT, dw->ttop, TRUE);
    scroll_set_range(dw->tree, SB_HORZ, 0, 0, FALSE, 1);
}

static void tree_paint(struct dirwin *dw, HDC hdc)
{
    RECT c;
    int r, y;

    GetClientRect(dw->tree, &c);
    fill_rect(hdc, 0, 0, c.right, c.bottom, CR_HILIGHT);
    if (g_fmfont) SelectObject(hdc, (HGDIOBJ)g_fmfont);

    for (r = dw->ttop, y = 0; r < dw->nnode && y < c.bottom; r++, y += ROW_H) {
        const struct tnode *n = &dw->node[r];
        int cx = tree_cell_x(n->level);
        int tx = cx + TREE_TEXT;
        int tw = text_w(n->shown);
        int sel = r == dw->tsel;

        /* The lines: one per ancestor still to have a sibling below, and
           this node's own from its parent's line to just short of it. */
        if (n->level > 0) {
            int l, k = r;
            int lx = tree_cell_x(n->level - 1) + 5;

            fill_rect(hdc, lx, y, 1, n->last ? ROW_H / 2 + 1 : ROW_H,
                      CR_FRAME);
            fill_rect(hdc, lx, y + ROW_H / 2, cx - 5 - lx + 1, 1, CR_FRAME);
            for (l = n->level - 1; l >= 1; l--) {
                k = tree_parent(dw, k);
                if (k < 0) break;
                if (!dw->node[k].last)
                    fill_rect(hdc, tree_cell_x(l - 1) + 5, y, 1, ROW_H, CR_FRAME);
            }
        }

        if (sel && dw->focus == 0 && GetFocus() == dw->tree)
            fill_rect(hdc, cx - 4, y, tx + tw + 3 - (cx - 4), ROW_H, CR_SELECT);
        else if (sel)
            frame_rect(hdc, cx - 4, y, tx + tw + 3 - (cx - 4), ROW_H, CR_FRAME);

        draw_glyph(hdc, cx, y + (ROW_H - 16) / 2,
                   sel ? FMG_FOLDEROPEN : FMG_FOLDER);
        text_at(hdc, tx, y + TEXT_DY, n->shown,
                sel && GetFocus() == dw->tree ? CR_HILIGHT : CR_FRAME);
    }
}

static void tree_select(struct dirwin *dw, int i)
{
    if (i < 0) i = 0;
    if (i >= dw->nnode) i = dw->nnode - 1;
    if (i == dw->tsel) return;
    dw_go_node(dw, i);
}

static void tree_toggle(struct dirwin *dw, int i)
{
    if (i < 0 || i >= dw->nnode) return;
    if (dw->node[i].expanded) tree_collapse(dw, i);
    else tree_expand(dw, i);
    tree_rescroll(dw);
    InvalidateRect(dw->tree, NULL, TRUE);
}

static void dw_focus(struct dirwin *dw, int which);

static LRESULT tree_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct dirwin *dw = dw_of(hwnd);

    if (!dw) return DefWindowProc(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (hdc) { tree_paint(dw, hdc); EndPaint(hwnd, &ps); }
        return 0;
    }

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        if (msg == WM_SETFOCUS) dw->focus = 0;
        InvalidateRect(hwnd, NULL, TRUE);
        status_update();
        return 0;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int row = (int)(int16_t)HIWORD(lp) / ROW_H + dw->ttop;

        SetFocus(hwnd);
        if (row < 0 || row >= dw->nnode) return 0;
        if (msg == WM_LBUTTONDBLCLK) tree_toggle(dw, row);
        else tree_select(dw, row);
        return 0;
    }

    case WM_VSCROLL: {
        int prev = dw->ttop, page = pane_rows(hwnd);

        if (page < 1) page = 1;
        switch (wp) {
        case SB_LINEUP:   dw->ttop--; break;
        case SB_LINEDOWN: dw->ttop++; break;
        case SB_PAGEUP:   dw->ttop -= page; break;
        case SB_PAGEDOWN: dw->ttop += page; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK: dw->ttop = (int)LOWORD(lp); break;
        default: break;
        }
        tree_rescroll(dw);
        if (dw->ttop != prev) InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    }

    case WM_KEYDOWN:
        switch (wp) {
        case VK_UP:    tree_select(dw, dw->tsel - 1); return 0;
        case VK_DOWN:  tree_select(dw, dw->tsel + 1); return 0;
        case VK_HOME:  tree_select(dw, 0); return 0;
        case VK_END:   tree_select(dw, dw->nnode - 1); return 0;
        case VK_PRIOR: tree_select(dw, dw->tsel - pane_rows(hwnd)); return 0;
        case VK_NEXT:  tree_select(dw, dw->tsel + pane_rows(hwnd)); return 0;
        case VK_LEFT: {
            /* To the parent, which is where Left went in 3.1. */
            int p = tree_parent(dw, dw->tsel);
            if (p >= 0) tree_select(dw, p);
            return 0;
        }
        case VK_RIGHT:
            if (dw->tsel + 1 < dw->nnode
                && dw->node[dw->tsel + 1].level > dw->node[dw->tsel].level)
                tree_select(dw, dw->tsel + 1);
            return 0;
        case VK_RETURN: tree_toggle(dw, dw->tsel); return 0;
        case VK_BACK: {
            int p = tree_parent(dw, dw->tsel);
            if (p >= 0) tree_select(dw, p);
            return 0;
        }
        case VK_TAB:
            dw_focus(dw, 1);
            return 0;
        case VK_ADD:      SendMessage(g_fm, WM_COMMAND, IDM_TEXP1, 0); return 0;
        case VK_SUBTRACT: SendMessage(g_fm, WM_COMMAND, IDM_TCOLL, 0); return 0;
        case VK_MULTIPLY:
            SendMessage(g_fm, WM_COMMAND,
                        GetKeyState(VK_CONTROL) < 0 ? IDM_TEXPA : IDM_TEXPB, 0);
            return 0;
        case VK_F5:     SendMessage(g_fm, WM_COMMAND, IDM_WREFRESH, 0); return 0;
        case VK_DELETE: SendMessage(g_fm, WM_COMMAND, IDM_DELETE, 0); return 0;
        case VK_F7:     SendMessage(g_fm, WM_COMMAND, IDM_MOVE, 0); return 0;
        case VK_F8:     SendMessage(g_fm, WM_COMMAND, IDM_COPY, 0); return 0;
        default: break;
        }
        return DefWindowProc(hwnd, msg, wp, lp);

    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) {
            SendMessage(g_fm, WM_COMMAND, IDM_PROPS, 0);
            return 0;
        }
        return DefWindowProc(hwnd, msg, wp, lp);

    case WM_CHAR: {
        /* A letter goes to the next directory whose name begins with it;
           + - and * are the Tree menu's accelerators, as characters. */
        char ch = up((char)wp);
        int i, n = dw->nnode;

        if (ch == '+') { SendMessage(g_fm, WM_COMMAND, IDM_TEXP1, 0); return 0; }
        if (ch == '-') { SendMessage(g_fm, WM_COMMAND, IDM_TCOLL, 0); return 0; }
        if (ch == '*') { SendMessage(g_fm, WM_COMMAND, IDM_TEXPB, 0); return 0; }
        if (ch <= ' ' || ch > '~') return 0;
        for (i = 1; i <= n; i++) {
            int k = (dw->tsel + i) % n;
            if (up(dw->node[k].shown[0]) == ch) { tree_select(dw, k); break; }
        }
        return 0;
    }

    default:
        return DefWindowProc(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */
/* The contents pane                                                  */
/* ------------------------------------------------------------------ */

/* The widest name, which sizes a column in Name view and the name
   column in details. */
static int list_namew(const struct dirwin *dw)
{
    int i, w = 0;

    for (i = 0; i < dw->nent; i++) {
        int t = text_w(dw->ent[i].shown);
        if (t > w) w = t;
    }
    return w;
}

/* Name view: columns of names, filled top to bottom. */
static int list_colw(const struct dirwin *dw)
{
    return LIST_TEXT + list_namew(dw) + 6;
}

/*
 * **THE DETAIL COLUMNS, MEASURED IN THIS FONT.** Off the real one: the
 * size ends 59 pixels after the widest name ends and is right-aligned
 * there; the date begins ten after it; the time 54 after the date, which
 * is the date's own width and eight; the attributes 80 after the time.
 * Expressed as a sample string's width so that a font with other widths
 * lays out the same way.
 */
struct cols { int name, size_end, date, time, attr, right; };

/* A column Partial Details turns off takes no room: the next starts
   where it would have, with the gaps the real one leaves between them. */
static void list_cols(const struct dirwin *dw, struct cols *k)
{
    int x;

    k->name = LIST_TEXT;
    x = k->name + list_namew(dw);
    if (dw->details & DET_SIZE) {
        k->size_end = x + 11 + text_w("99999999");
        x = k->size_end;
    }
    if (dw->details & DET_DATE) {
        k->date = x + 10;
        x = k->date + text_w("00/00/00") - 2;
    }
    if (dw->details & DET_TIME) {
        k->time = x + 10;
        x = k->time + text_w("00:00:00am") + 16;
    }
    if (dw->details & DET_ATTR) {
        k->attr = x + 10;
        x = k->attr + text_w("rhsa");
    }
    k->right = x + 8;
}

static void list_rescroll(struct dirwin *dw)
{
    RECT c;
    int rows, max;

    GetClientRect(dw->list, &c);
    rows = (c.bottom - c.top) / ROW_H;
    if (rows < 1) rows = 1;

    if (dw->details) {
        struct cols k;

        max = dw->nent - rows;
        if (max < 0) max = 0;
        if (dw->ltop > max) dw->ltop = max;
        if (dw->ltop < 0) dw->ltop = 0;
        scroll_set_range(dw->list, SB_VERT, 0, max, FALSE, 1);
        SetScrollPos(dw->list, SB_VERT, dw->ltop, TRUE);

        list_cols(dw, &k);
        max = (k.right - (c.right - c.left) + 7) / 8;
        if (max < 0) max = 0;
        if (dw->lxoff > max * 8) dw->lxoff = max * 8;
        scroll_set_range(dw->list, SB_HORZ, 0, max, FALSE, 1);
        SetScrollPos(dw->list, SB_HORZ, dw->lxoff / 8, TRUE);
    } else {
        int cols = (dw->nent + rows - 1) / rows;
        int seen = (c.right - c.left) / (list_colw(dw) ? list_colw(dw) : 1);

        max = cols - (seen ? seen : 1);
        if (max < 0) max = 0;
        if (dw->ltop > max) dw->ltop = max;
        if (dw->ltop < 0) dw->ltop = 0;
        scroll_set_range(dw->list, SB_HORZ, 0, max, FALSE, 1);
        SetScrollPos(dw->list, SB_HORZ, dw->ltop, TRUE);
    }
}

/* Where entry i is drawn, in the pane's client coordinates. */
static void list_cell(const struct dirwin *dw, int i, int *x, int *y)
{
    RECT c;
    int rows;

    GetClientRect(dw->list, &c);
    rows = (c.bottom - c.top) / ROW_H;
    if (rows < 1) rows = 1;

    if (dw->details) {
        *x = -dw->lxoff;
        *y = (i - dw->ltop) * ROW_H;
    } else {
        *x = (i / rows - dw->ltop) * list_colw(dw);
        *y = (i % rows) * ROW_H;
    }
}

static int list_hit(const struct dirwin *dw, int mx, int my)
{
    RECT c;
    int rows, i;

    GetClientRect(dw->list, &c);
    rows = (c.bottom - c.top) / ROW_H;
    if (rows < 1) rows = 1;
    if (my < 0 || mx < 0) return -1;

    if (dw->details) {
        i = my / ROW_H + dw->ltop;
    } else {
        int col = mx / (list_colw(dw) ? list_colw(dw) : 1) + dw->ltop;
        int row = my / ROW_H;
        if (row >= rows) return -1;
        i = col * rows + row;
    }
    return i >= 0 && i < dw->nent ? i : -1;
}

static void list_paint(struct dirwin *dw, HDC hdc)
{
    RECT c;
    struct cols k;
    int i, focused = GetFocus() == dw->list;

    GetClientRect(dw->list, &c);
    fill_rect(hdc, 0, 0, c.right, c.bottom, CR_HILIGHT);
    if (g_fmfont) SelectObject(hdc, (HGDIOBJ)g_fmfont);
    if (dw->details) list_cols(dw, &k);

    if (!dw->nent) {
        text_at(hdc, 0, TEXT_DY, "No files found.", CR_FRAME);
        return;
    }

    for (i = 0; i < dw->nent; i++) {
        const struct fentry *f = &dw->ent[i];
        int x, y, tw = text_w(f->shown);
        COLORREF ink;

        list_cell(dw, i, &x, &y);
        if (y + ROW_H <= 0 || y >= c.bottom || x >= c.right) continue;
        if (!dw->details && x + list_colw(dw) <= 0) continue;

        if (f->sel)
            fill_rect(hdc, x + LIST_GLYPH - 2, y,
                      LIST_TEXT + tw + 2 - (LIST_GLYPH - 2), ROW_H, CR_SELECT);
        draw_glyph(hdc, x + LIST_GLYPH, y + (ROW_H - 16) / 2, f->glyph);
        ink = f->sel ? CR_HILIGHT : CR_FRAME;
        text_at(hdc, x + LIST_TEXT, y + TEXT_DY, f->shown, ink);

        if (dw->details && !f->parent) {
            char t[24];
            int n = 0;

            ink = CR_FRAME;
            if ((dw->details & DET_SIZE) && !(f->attr & VFS_ATTR_DIRECTORY)) {
                put_num(t, 0, f->size, (int)sizeof(t));
                text_at(hdc, x + k.size_end - text_w(t), y + TEXT_DY, t, ink);
            }
            if (dw->details & DET_DATE) {
                format_date(t, (int)sizeof(t), f->mtime);
                text_at(hdc, x + k.date, y + TEXT_DY, t, ink);
            }
            if (dw->details & DET_TIME) {
                format_time(t, (int)sizeof(t), f->mtime);
                lower(t);
                text_at(hdc, x + k.time, y + TEXT_DY, t, ink);
            }
            if (dw->details & DET_ATTR) {
                if (f->attr & VFS_ATTR_READONLY) t[n++] = 'r';
                if (f->attr & VFS_ATTR_HIDDEN)   t[n++] = 'h';
                if (f->attr & VFS_ATTR_SYSTEM)   t[n++] = 's';
                if (f->attr & VFS_ATTR_ARCHIVE)  t[n++] = 'a';
                t[n] = 0;
                text_at(hdc, x + k.attr, y + TEXT_DY, t, ink);
            }
        }

        if (focused && i == dw->caret) {
            RECT fr;
            fr.left = (int16_t)(x + LIST_GLYPH - 2);
            fr.top = (int16_t)y;
            fr.right = (int16_t)(x + LIST_TEXT + tw + 2);
            fr.bottom = (int16_t)(y + ROW_H);
            DrawFocusRect(hdc, &fr);
        }
    }
}

static void list_show_caret(struct dirwin *dw)
{
    RECT c;
    int rows;

    GetClientRect(dw->list, &c);
    rows = (c.bottom - c.top) / ROW_H;
    if (rows < 1) rows = 1;

    if (dw->details) {
        if (dw->caret < dw->ltop) dw->ltop = dw->caret;
        if (dw->caret >= dw->ltop + rows) dw->ltop = dw->caret - rows + 1;
    } else {
        int col = dw->caret / rows;
        int seen = (c.right - c.left) / (list_colw(dw) ? list_colw(dw) : 1);

        if (seen < 1) seen = 1;
        if (col < dw->ltop) dw->ltop = col;
        if (col >= dw->ltop + seen) dw->ltop = col - seen + 1;
    }
    list_rescroll(dw);
}

/* Select the range anchor..i, or i alone, or toggle i. */
static void list_pick(struct dirwin *dw, int i, int shift, int ctrl)
{
    int j, a, b;

    if (i < 0 || i >= dw->nent) return;
    if (ctrl && !shift) {
        dw->ent[i].sel = !dw->ent[i].sel;
        dw->anchor = i;
    } else {
        for (j = 0; j < dw->nent; j++) dw->ent[j].sel = 0;
        if (!shift) dw->anchor = i;
        a = dw->anchor < i ? dw->anchor : i;
        b = dw->anchor < i ? i : dw->anchor;
        for (j = a; j <= b; j++) dw->ent[j].sel = 1;
    }
    dw->caret = i;
    list_show_caret(dw);
    InvalidateRect(dw->list, NULL, TRUE);
    status_update();
}

static int list_nsel(const struct dirwin *dw)
{
    int i, n = 0;
    for (i = 0; i < dw->nent; i++)
        if (dw->ent[i].sel && !dw->ent[i].parent) n++;
    return n;
}

/*
 * **OPENING IS ShellExecute FOR A FILE AND dw_go FOR A FOLDER.** The ".."
 * goes up. SE_ERR_NOASSOC is the one failure a 1993 program
 * distinguished, so it gets File Manager's own words.
 */
static void list_open(struct dirwin *dw, int i)
{
    char path[VFS_MAX_PATH];
    const struct fentry *f;
    WORD rc;

    if (i < 0 || i >= dw->nent) return;
    f = &dw->ent[i];
    if (f->parent) { dw_up(dw); return; }

    /* A directory in Search Results opens a window of its own there. */
    if ((f->attr & VFS_ATTR_DIRECTORY) && dw->search) {
        entry_path(dw, i, path, (int)sizeof(path));
        dw_new(path[0], path + 2);
        return;
    }
    if (f->attr & VFS_ATTR_DIRECTORY) {
        char p[VFS_MAX_PATH];
        path_join(p, (int)sizeof(p), dw->path, f->name);
        dw_go(dw, dw->drive, p);
        return;
    }

    entry_path(dw, i, path, (int)sizeof(path));

    /*
     * **A DISK IMAGE OPENS AS A DRIVE**: mounted - imgdev.c - and a
     * directory window opened on it, or on the drive it already is.
     * 3.1 had no such thing, so this is ours; Disk - Disconnect Disk
     * Image takes one out again.
     */
    if (img_is_image(f->name)) {
        img_connect(path, 0);
        return;
    }
    rc = ShellExecuteA(dw->hwnd, NULL, path, NULL, NULL, SW_SHOWNORMAL);
    if (rc > 32) {
        if (g_minuse) ShowWindow(g_fm, SW_MINIMIZE);
        return;
    }
    if (rc == SE_ERR_NOASSOC)
        MessageBox(g_fm, "No program is set up to open this "
                         "kind of file.", "File Manager", MB_OK);
    else
        MessageBox(g_fm, "File Manager could not open this file.", "File Manager", MB_OK);
}

static LRESULT list_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct dirwin *dw = dw_of(hwnd);

    if (!dw) return DefWindowProc(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (hdc) { list_paint(dw, hdc); EndPaint(hwnd, &ps); }
        return 0;
    }

    case WM_SIZE:
        list_rescroll(dw);
        return 0;

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        if (msg == WM_SETFOCUS) dw->focus = 1;
        InvalidateRect(hwnd, NULL, TRUE);
        InvalidateRect(dw->tree, NULL, TRUE);
        status_update();
        return 0;

    case WM_LBUTTONDOWN: {
        int i = list_hit(dw, (int)(int16_t)LOWORD(lp), (int)(int16_t)HIWORD(lp));

        SetFocus(hwnd);
        if (i < 0) return 0;
        /* A press on what is already selected keeps the selection, so
           that several files can be dragged together. */
        if (!(dw->ent[i].sel && !(wp & (MK_SHIFT | MK_CONTROL))))
            list_pick(dw, i, (wp & MK_SHIFT) != 0, (wp & MK_CONTROL) != 0);
        else { dw->caret = i; InvalidateRect(hwnd, NULL, TRUE); }
        if (dw->ent[i].sel && !dw->ent[i].parent) {
            g_drag_down = 1;
            g_drag_on = 0;
            g_drag_x = (int)(int16_t)LOWORD(lp);
            g_drag_y = (int)(int16_t)HIWORD(lp);
            SetCapture(hwnd);
        }
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g_drag_down && !g_drag_on) {
            int dx = (int)(int16_t)LOWORD(lp) - g_drag_x;
            int dy = (int)(int16_t)HIWORD(lp) - g_drag_y;
            if (dx > 4 || dx < -4 || dy > 4 || dy < -4) g_drag_on = 1;
        }
        if (g_drag_on) {
            POINT p;

            p.x = (int16_t)LOWORD(lp);
            p.y = (int16_t)HIWORD(lp);
            ClientToScreen(hwnd, &p);
            drag_cursor(dw, p);
        }
        return 0;

    /* Capture makes every message HTCLIENT, so the shape is ours to say
       for the whole of a drag - see wm_drag_hittest's reason. */
    case WM_SETCURSOR:
        if (g_drag_on) return TRUE;
        return DefWindowProc(hwnd, msg, wp, lp);

    case WM_LBUTTONUP:
        if (g_drag_down) {
            int on = g_drag_on;
            POINT p;

            g_drag_down = g_drag_on = 0;
            ReleaseCapture();
            cursor_set(cursor_arrow());
            if (on) {
                p.x = (int16_t)LOWORD(lp);
                p.y = (int16_t)HIWORD(lp);
                ClientToScreen(hwnd, &p);
                drag_drop(dw, p);
            }
        }
        return 0;

    case WM_LBUTTONDBLCLK: {
        int i = list_hit(dw, (int)(int16_t)LOWORD(lp), (int)(int16_t)HIWORD(lp));
        if (i >= 0) list_open(dw, i);
        return 0;
    }

    case WM_VSCROLL:
    case WM_HSCROLL: {
        RECT c;
        int rows, page, *pos, prev;
        int horz_details = msg == WM_HSCROLL && dw->details;

        GetClientRect(hwnd, &c);
        rows = (c.bottom - c.top) / ROW_H;
        if (rows < 1) rows = 1;
        page = dw->details ? rows
             : (c.right - c.left) / (list_colw(dw) ? list_colw(dw) : 1);
        if (page < 1) page = 1;

        if (horz_details) {
            int v = dw->lxoff / 8;
            prev = v;
            switch (wp) {
            case SB_LINELEFT:  v--; break;
            case SB_LINERIGHT: v++; break;
            case SB_PAGELEFT:  v -= (c.right - c.left) / 8; break;
            case SB_PAGERIGHT: v += (c.right - c.left) / 8; break;
            case SB_THUMBPOSITION:
            case SB_THUMBTRACK: v = (int)LOWORD(lp); break;
            default: break;
            }
            if (v < 0) v = 0;
            dw->lxoff = v * 8;
            list_rescroll(dw);
            if (dw->lxoff / 8 != prev) InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }

        pos = &dw->ltop;
        prev = *pos;
        switch (wp) {
        case SB_LINEUP:   (*pos)--; break;
        case SB_LINEDOWN: (*pos)++; break;
        case SB_PAGEUP:   *pos -= page; break;
        case SB_PAGEDOWN: *pos += page; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK: *pos = (int)LOWORD(lp); break;
        default: break;
        }
        list_rescroll(dw);
        if (*pos != prev) InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    }

    case WM_KEYDOWN: {
        int shift = GetKeyState(VK_SHIFT) < 0;
        int rows = pane_rows(hwnd);
        int to = dw->caret;

        if (rows < 1) rows = 1;
        switch (wp) {
        case VK_UP:    to--; break;
        case VK_DOWN:  to++; break;
        case VK_LEFT:  to -= dw->details ? 1 : rows; break;
        case VK_RIGHT: to += dw->details ? 1 : rows; break;
        case VK_HOME:  to = 0; break;
        case VK_END:   to = dw->nent - 1; break;
        case VK_PRIOR: to -= rows; break;
        case VK_NEXT:  to += rows; break;
        case VK_RETURN: list_open(dw, dw->caret); return 0;
        case VK_BACK:  dw_up(dw); return 0;
        case VK_TAB:   dw_focus(dw, 0); return 0;
        case VK_F5:    SendMessage(g_fm, WM_COMMAND, IDM_WREFRESH, 0); return 0;
        case VK_DELETE: SendMessage(g_fm, WM_COMMAND, IDM_DELETE, 0); return 0;
        case VK_F7:    SendMessage(g_fm, WM_COMMAND, IDM_MOVE, 0); return 0;
        case VK_F8:    SendMessage(g_fm, WM_COMMAND, IDM_COPY, 0); return 0;
        default: return DefWindowProc(hwnd, msg, wp, lp);
        }
        if (!dw->nent) return 0;
        if (to < 0) to = 0;
        if (to > dw->nent - 1) to = dw->nent - 1;
        list_pick(dw, to, shift, 0);
        return 0;
    }

    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) {
            SendMessage(g_fm, WM_COMMAND, IDM_PROPS, 0);
            return 0;
        }
        return DefWindowProc(hwnd, msg, wp, lp);

    case WM_CHAR: {
        char ch = up((char)wp);
        int i, n = dw->nent;

        if (ch <= ' ' || ch > '~' || !n) return 0;
        for (i = 1; i <= n; i++) {
            int k = (dw->caret + i) % n;
            if (up(dw->ent[k].shown[0]) == ch) { list_pick(dw, k, 0, 0); break; }
        }
        return 0;
    }

    default:
        return DefWindowProc(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */
/* The directory window: two panes and a split bar                    */
/* ------------------------------------------------------------------ */

static void dw_focus(struct dirwin *dw, int which)
{
    if (dw->view == VIEW_TREE) which = 0;
    if (dw->view == VIEW_DIR) which = 1;
    dw->focus = which;
    SetFocus(which ? dw->list : dw->tree);
}

static void dw_layout(struct dirwin *dw)
{
    RECT c;
    int w, h, split;

    GetClientRect(dw->hwnd, &c);
    w = c.right - c.left;
    h = c.bottom - c.top;

    split = dw->split;
    if (split > w - SPLIT_W) split = w - SPLIT_W;
    if (split < 0) split = 0;

    switch (dw->view) {
    case VIEW_TREE:
        MoveWindow(dw->tree, 0, 0, w, h, TRUE);
        ShowWindow(dw->tree, SW_SHOWNA);
        ShowWindow(dw->list, SW_HIDE);
        break;
    case VIEW_DIR:
        MoveWindow(dw->list, 0, 0, w, h, TRUE);
        ShowWindow(dw->list, SW_SHOWNA);
        ShowWindow(dw->tree, SW_HIDE);
        break;
    default:
        MoveWindow(dw->tree, 0, 0, split, h, TRUE);
        MoveWindow(dw->list, split + SPLIT_W, 0, w - split - SPLIT_W, h, TRUE);
        ShowWindow(dw->tree, SW_SHOWNA);
        ShowWindow(dw->list, SW_SHOWNA);
        break;
    }
    ShowScrollBar(dw->list, SB_VERT, dw->details ? TRUE : FALSE);
    tree_rescroll(dw);
    list_rescroll(dw);
    InvalidateRect(dw->hwnd, NULL, TRUE);
}

/* The split bar: a black rule, three of white, a black rule, and black
   all five across the scroll bars' row. */
static void dw_paint(struct dirwin *dw, HDC hdc)
{
    RECT c;
    int x = dw->split;

    if (dw->view != VIEW_BOTH) return;
    GetClientRect(dw->hwnd, &c);
    fill_rect(hdc, x, 0, 1, c.bottom, CR_FRAME);
    fill_rect(hdc, x + 1, 0, SPLIT_W - 2, c.bottom - SCROLL_SIZE, CR_HILIGHT);
    fill_rect(hdc, x + SPLIT_W - 1, 0, 1, c.bottom, CR_FRAME);
    fill_rect(hdc, x, c.bottom - SCROLL_SIZE, SPLIT_W, SCROLL_SIZE, CR_FRAME);
}

/* Dragging the split: an inverted bar follows the pointer. */
static int g_split_drag, g_split_at;

static void split_xor(struct dirwin *dw, int x)
{
    HDC hdc = GetDC(dw->hwnd);
    RECT c;

    if (!hdc) return;
    GetClientRect(dw->hwnd, &c);
    PatBlt(hdc, x, 0, SPLIT_W, c.bottom, DSTINVERT);
    ReleaseDC(dw->hwnd, hdc);
}

static LRESULT dw_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct dirwin *dw = dw_of(hwnd);

    switch (msg) {
    case WM_CREATE:
        return 0;

    case WM_SIZE:
        if (dw && dw->tree) dw_layout(dw);
        break;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (hdc) { if (dw) dw_paint(dw, hdc); EndPaint(hwnd, &ps); }
        return 0;
    }

    case WM_SETFOCUS:
        if (dw) dw_focus(dw, dw->focus);
        return 0;

    case WM_MDIACTIVATE:
        if (dw && wp) {
            combo_follow(dw->drive);
            if (g_fm) InvalidateRect(g_fm, NULL, FALSE);
            status_update();
        }
        break;

    case WM_LBUTTONDOWN:
        if (dw && dw->view == VIEW_BOTH) {
            int mx = (int)(int16_t)LOWORD(lp);
            if (mx >= dw->split - 2 && mx < dw->split + SPLIT_W + 2) {
                g_split_drag = 1;
                g_split_at = dw->split;
                SetCapture(hwnd);
                split_xor(dw, g_split_at);
            }
        }
        return 0;

    case WM_MOUSEMOVE:
        if (dw && g_split_drag) {
            RECT c;
            int x = (int)(int16_t)LOWORD(lp) - SPLIT_W / 2;

            GetClientRect(hwnd, &c);
            if (x < 0) x = 0;
            if (x > c.right - SPLIT_W) x = c.right - SPLIT_W;
            split_xor(dw, g_split_at);
            g_split_at = x;
            split_xor(dw, g_split_at);
        }
        return 0;

    case WM_LBUTTONUP:
        if (dw && g_split_drag) {
            split_xor(dw, g_split_at);
            g_split_drag = 0;
            ReleaseCapture();
            dw->split = g_split_at;
            dw_layout(dw);
        }
        return 0;

    /* The split bar's arrow over the split bar alone: the tree and the
       list pass the question up, as every child does, and answering it
       for them put the double arrow over the whole window. */
    case WM_SETCURSOR:
        if (dw && dw->view == VIEW_BOTH && (HWND)wp == hwnd
            && LOWORD(lp) == HTCLIENT) {
            cursor_set(cursor_predefined(IDC_SIZEWE));
            return TRUE;
        }
        break;

    case WM_DESTROY:
        if (dw) {
            if (dw->node) kfree(dw->node);
            if (dw->ent) kfree(dw->ent);
            if (dw->paths) kfree(dw->paths);
            dw->node = NULL; dw->ent = NULL; dw->paths = NULL;
            dw->search = 0;
            dw->hwnd = dw->tree = dw->list = 0;
            status_update();
        }
        break;

    default:
        break;
    }
    return DefMDIChildProc(hwnd, msg, wp, lp);
}

/* Set by dw_new_search for the window dw_new is about to make, and
   Search's Search All Subdirectories, which ships ticked. */
static int  g_new_search;
static int  g_srch_sub = 1;
static char g_new_pat[16];

/* A new directory window on a drive and path. */
static struct dirwin *dw_new(char drive, const char *path)
{
    struct dirwin *dw = NULL;
    RECT c;
    int i;

    for (i = 0; i < MAX_DIRWIN; i++)
        if (!g_dw[i].hwnd) { dw = &g_dw[i]; break; }
    if (!dw) {
        MessageBox(g_fm, "No more directory windows can be opened.\n\n"
                         "Close one, then try again.",
                   "File Manager", MB_OK);
        return NULL;
    }

    dw->node = NULL; dw->nnode = dw->capnode = 0;
    dw->ent = NULL; dw->nent = dw->capent = 0;
    dw->search = dw->subdirs = 0;
    dw->paths = NULL; dw->npaths = dw->cappaths = 0;
    dw->tsel = dw->ttop = dw->caret = dw->anchor = dw->ltop = dw->lxoff = 0;
    dw->view = g_def_view;
    dw->sort = g_def_sort;
    dw->details = g_def_details;
    dw->attribs = g_def_attribs;
    str_copy(dw->pattern, g_def_pattern, (int)sizeof(dw->pattern));
    if (g_new_search) {
        dw->search = 1;
        dw->subdirs = g_srch_sub;
        dw->view = VIEW_DIR;
        str_copy(dw->pattern, g_new_pat, (int)sizeof(dw->pattern));
        g_new_search = 0;
    }
    dw->focus = 0;
    dw->drive = drive;
    str_copy(dw->path, path, (int)sizeof(dw->path));

    /* Taken before the window exists, because creating it sends messages
       that look the window up. A placeholder handle is the one way. */
    dw->hwnd = (HWND)0xFFFF;
    dw->tree = dw->list = 0;
    dw->hwnd = mdi_create_native(g_client, "FmDirWin", "", CW_USEDEFAULT, 0,
                                 CW_USEDEFAULT, 0, WS_VSCROLL * 0);
    if (!dw->hwnd) { dw->hwnd = 0; return NULL; }

    GetClientRect(dw->hwnd, &c);
    /*
     * **THE SPLIT STARTS A THIRD OF THE WAY ACROSS, AND TWO PIXELS MORE**,
     * which is fitted to the one directory window measured: a 520-pixel
     * client with its tree pane 175 wide. Recorded as fitted rather than
     * understood.
     */
    dw->split = (c.right - c.left) / 3 + 2;
    dw->tree = CreateWindow("FmTree", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL
                            | WS_HSCROLL, 0, 0, 10, 10, dw->hwnd, (HMENU)1,
                            0, NULL);
    dw->list = CreateWindow("FmList", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL
                            | WS_HSCROLL, 0, 0, 10, 10, dw->hwnd, (HMENU)2,
                            0, NULL);
    dw->drive = 0;                  /* so that dw_go builds the tree */
    dw_go(dw, drive, path);
    dw_layout(dw);
    dw_focus(dw, dw->search ? 1 : 0);
    return dw;
}

/* A Search Results window: what is under `path` matching `pat`. */
static struct dirwin *dw_new_search(char drive, const char *path, const char *pat)
{
    g_new_search = 1;
    str_copy(g_new_pat, pat, (int)sizeof(g_new_pat));
    lower(g_new_pat);
    return dw_new(drive, path);
}

/* ------------------------------------------------------------------ */
/* The frame: toolbar, drive bar, status line                         */
/* ------------------------------------------------------------------ */

static int band_top_drives(void) { return g_toolbar ? TOOLBAR_H : 0; }
static int band_top_client(void)
{
    return band_top_drives() + (g_drivebar ? DRIVEBAR_H : 0);
}

/* The buttons, in order, and which group each is in: the two network
   ones first, as the real one puts them when there is a network. */
static const struct { int tool, cmd, group; } TB[TB_N] = {
    { FMT_NETCON,   IDM_NETCON,   0 },
    { FMT_NETDIS,   IDM_NETDIS,   0 },
    { FMT_BYNAME,   IDM_VNAME,    1 },
    { FMT_DETAILS,  IDM_VDETAILS, 1 },
    { FMT_SORTNAME, IDM_VSNAME,   2 },
    { FMT_SORTTYPE, IDM_VSTYPE,   2 },
    { FMT_SORTSIZE, IDM_VSSIZE,   2 },
    { FMT_SORTDATE, IDM_VSDATE,   2 },
};

static int tb_x(int i) { return TB_X0 + i * TB_PITCH + TB[i].group * TB_GROUPGAP; }

static int tb_down(int i)
{
    struct dirwin *dw = dw_active();
    int d = dw ? dw->details : g_def_details;
    int s = dw ? dw->sort : g_def_sort;

    switch (TB[i].cmd) {
    case IDM_VNAME:    return !d;
    case IDM_VDETAILS: return d;
    case IDM_VSNAME:   return s == SORT_NAME;
    case IDM_VSTYPE:   return s == SORT_TYPE;
    case IDM_VSSIZE:   return s == SORT_SIZE;
    case IDM_VSDATE:   return s == SORT_DATE;
    }
    return 0;
}

static int g_tb_pressed = -1;

/*
 * A button as the real one draws it, measured in milestone 42: an
 * outline with its corners cut; raised, a pixel of highlight on the top
 * and left and two of shadow on the right and bottom; toggled down, the
 * whole face dithered white and nothing else. Pressed with the mouse and
 * not a toggle, a pixel of shadow on the top and left.
 */
static void paint_button(HDC hdc, int i)
{
    int x = tb_x(i), y = TB_Y, w = TB_W, h = TB_H;
    int toggled = tb_down(i), down = toggled || g_tb_pressed == i;
    int off = down ? 1 : 0;

    fill_rect(hdc, x + 1, y, w - 2, 1, CR_FRAME);
    fill_rect(hdc, x + 1, y + h - 1, w - 2, 1, CR_FRAME);
    fill_rect(hdc, x, y + 1, 1, h - 2, CR_FRAME);
    fill_rect(hdc, x + w - 1, y + 1, 1, h - 2, CR_FRAME);
    fill_rect(hdc, x + 1, y + 1, w - 2, h - 2, CR_FACE);
    if (toggled) {
        int a, b;

        for (b = y + 1; b < y + h - 1; b++)
            for (a = x + 1 + ((b + x) & 1 ? 1 : 0); a < x + w - 1; a += 2)
                SetPixel(hdc, a, b, CR_HILIGHT);
    } else if (down) {
        fill_rect(hdc, x + 1, y + 1, w - 2, 1, CR_SHADOW);
        fill_rect(hdc, x + 1, y + 1, 1, h - 2, CR_SHADOW);
    } else {
        fill_rect(hdc, x + 1, y + 1, w - 3, 1, CR_HILIGHT);
        fill_rect(hdc, x + 1, y + 1, 1, h - 3, CR_HILIGHT);
        fill_rect(hdc, x + w - 2, y + 1, 1, h - 2, CR_SHADOW);
        fill_rect(hdc, x + w - 3, y + 2, 1, h - 3, CR_SHADOW);
        fill_rect(hdc, x + 1, y + h - 2, w - 2, 1, CR_SHADOW);
        fill_rect(hdc, x + 2, y + h - 3, w - 3, 1, CR_SHADOW);
    }
    draw_pixels(hdc, x + 4 + off, y + 3 + off, &fm_tool[TB[i].tool][0][0], 16, 15);
}

static void paint_toolbar(HDC hdc, const RECT *c)
{
    int i;

    fill_rect(hdc, 0, 0, c->right, TOOLBAR_H - 1, CR_FACE);
    fill_rect(hdc, 0, TOOLBAR_H - 1, c->right, 1, CR_FRAME);
    for (i = 0; i < TB_N; i++) paint_button(hdc, i);
}

static int drive_slot_x(int n) { return DRV_X0 + n * DRV_PITCH; }

static void paint_drivebar(HDC hdc, const RECT *c)
{
    struct dirwin *dw = dw_active();
    int top = band_top_drives(), n = 0, letter;

    fill_rect(hdc, 0, top, c->right, DRIVEBAR_H - 1, CR_FACE);
    fill_rect(hdc, 0, top + DRIVEBAR_H - 1, c->right, 1, CR_FRAME);

    for (letter = 'A'; letter <= 'Z'; letter++) {
        struct vfs_mount *vm = vfs_by_letter((char)letter);
        char t[2];
        int x;

        if (!vm) continue;
        x = drive_slot_x(n++);
        draw_pixels(hdc, x, top + DRV_ICON_Y,
                    &fm_drive[vm->kind == VFS_KIND_FLOPPY ? FMD_FLOPPY
                              : vm->kind == VFS_KIND_CDROM ? FMD_CDROM
                              : vm->kind == VFS_KIND_NET ? FMD_NETWORK
                              : FMD_HARDDISK][0][0], 23, 14);
        t[0] = low((char)letter); t[1] = 0;
        text_at(hdc, x + 24, top + DRV_ICON_Y + 1, t, CR_FRAME);
        if (dw && dw->drive == letter)
            frame_rect(hdc, x - 3, top + 1, DRV_RECT_W, DRIVEBAR_H - 3, CR_SELECT);
    }
}

/* A sunken pane of the status line, with its text. */
static void status_pane(HDC hdc, int x, int y, int w, const char *s)
{
    fill_rect(hdc, x, y, w, 1, CR_SHADOW);
    fill_rect(hdc, x, y, 1, 13, CR_SHADOW);
    text_at(hdc, x + 4, y + 1, s, CR_FRAME);
}

/*
 * **THE STATUS LINE'S WORDS ARE WINFILE.EXE's STRING TABLE'S**: "%c: %s
 * free,  %s total" with its two spaces, "Total %d file(s) (%s)" and
 * "Selected %d file(s) (%s)". The left pane says the drive while the
 * tree has the focus or nothing is selected; the right says the
 * directory. A menu open puts its item's help across the whole line.
 */
static void status_left(char *t, int max)
{
    struct dirwin *dw = dw_active();
    uint32_t cb, total, avail;
    char a[16], b[16];
    int at = 0;

    t[0] = 0;
    if (!dw) return;

    if (dw->focus == 1 && list_nsel(dw)) {
        uint64_t sum = 0;
        int i, n = 0;

        /*
         * **ONE FILE SELECTED IS DESCRIBED RATHER THAN COUNTED**: the
         * real one's left pane read "8 bytes, 04/12/<6 07:42:02AM" with
         * deep.txt selected, string 266's "%s bytes" and the date and
         * time - the time in its own case, where the list lowers it.
         */
        if (list_nsel(dw) == 1) {
            for (i = 0; i < dw->nent; i++)
                if (dw->ent[i].sel && !dw->ent[i].parent) break;
            if (i < dw->nent && !(dw->ent[i].attr & VFS_ATTR_DIRECTORY)) {
                put_num(a, 0, dw->ent[i].size, (int)sizeof(a));
                at = put_str(t, at, a, max);
                at = put_str(t, at, " bytes, ", max);
                format_date(b, (int)sizeof(b), dw->ent[i].mtime);
                at = put_str(t, at, b, max);
                at = put_str(t, at, " ", max);
                format_time(b, (int)sizeof(b), dw->ent[i].mtime);
                put_str(t, at, b, max);
                return;
            }
        }

        for (i = 0; i < dw->nent; i++)
            if (dw->ent[i].sel && !dw->ent[i].parent) { sum += dw->ent[i].size; n++; }
        format_size(a, (int)sizeof(a), sum);
        at = put_str(t, at, "Selected ", max);
        at = put_num(t, at, (uint32_t)n, max);
        at = put_str(t, at, " file(s) (", max);
        at = put_str(t, at, a, max);
        put_str(t, at, ")", max);
        return;
    }

    if (vfs_space(dw->drive, &cb, &total, &avail) != 0) {
        t[0] = dw->drive; t[1] = ':'; t[2] = 0;
        return;
    }
    format_size(a, (int)sizeof(a), (uint64_t)avail * cb);
    format_size(b, (int)sizeof(b), (uint64_t)total * cb);
    t[at++] = dw->drive;
    at = put_str(t, at, ": ", max);
    at = put_str(t, at, a, max);
    at = put_str(t, at, " free,  ", max);
    at = put_str(t, at, b, max);
    put_str(t, at, " total", max);
}

static void status_right(char *t, int max)
{
    struct dirwin *dw = dw_active();
    uint64_t sum = 0;
    char a[16];
    int i, n = 0, at = 0;

    t[0] = 0;
    if (!dw) return;
    for (i = 0; i < dw->nent; i++)
        if (!dw->ent[i].parent) { sum += dw->ent[i].size; n++; }
    if (dw->search) {
        /* String 183, "%d file(s) found". */
        at = put_num(t, at, (uint32_t)n, max);
        put_str(t, at, " file(s) found", max);
        return;
    }
    format_size(a, (int)sizeof(a), sum);
    at = put_str(t, at, "Total ", max);
    at = put_num(t, at, (uint32_t)n, max);
    at = put_str(t, at, " file(s) (", max);
    at = put_str(t, at, a, max);
    put_str(t, at, ")", max);
}

static void paint_status(HDC hdc, const RECT *c)
{
    char t[96];
    int y = c->bottom - STATUS_H;

    fill_rect(hdc, 0, y, c->right, 1, CR_FRAME);
    fill_rect(hdc, 0, y + 1, c->right, 1, CR_HILIGHT);
    fill_rect(hdc, 0, y + 2, c->right, STATUS_H - 2, CR_FACE);

    if (g_help) {
        text_at(hdc, 4, y + 3, g_help, CR_FRAME);
        return;
    }
    status_left(t, (int)sizeof(t));
    status_pane(hdc, 8, y + 3, 208, t);
    status_right(t, (int)sizeof(t));
    status_pane(hdc, 224, y + 3, 160, t);
}

static void status_update(void)
{
    RECT c, r;

    if (!g_fm || !g_statusbar) return;
    GetClientRect(g_fm, &c);
    r = c;
    r.top = (int16_t)(c.bottom - STATUS_H);
    InvalidateRect(g_fm, &r, FALSE);
}

static void frame_layout(void)
{
    RECT c;
    int top, bot;

    if (!g_fm || !g_client) return;
    GetClientRect(g_fm, &c);
    top = band_top_client();
    bot = c.bottom - (g_statusbar ? STATUS_H : 0);
    if (bot < top) bot = top;
    MoveWindow(g_client, 0, top, c.right, bot - top, TRUE);
    if (g_combo) ShowWindow(g_combo, g_toolbar ? SW_SHOWNA : SW_HIDE);
    InvalidateRect(g_fm, NULL, TRUE);
}

/* ------------------------------------------------------------------ */
/* Menu help                                                          */
/* ------------------------------------------------------------------ */

/* The status line's help for each menu item, in this project's words:
   which items have a line is WINFILE.EXE's, at 3984 onwards and 4101
   onwards, and what each line says is ours. */
static const struct { int id; const char *s; } HELP[] = {
    { IDM_OPEN,     "Opens what is selected" },
    { IDM_MOVE,     "Moves what is selected to another place" },
    { IDM_COPY,     "Makes copies of files or directories" },
    { IDM_DELETE,   "Removes files or directories" },
    { IDM_RENAME,   "Gives a file or directory a new name" },
    { IDM_PROPS,    "Shows a file's details and sets its attributes" },
    { IDM_RUN,      "Runs a program, or opens a document in one" },
    { IDM_PRINT,    "Prints a document" },
    { IDM_ASSOC,    "Chooses the program that opens a kind of file" },
    { IDM_MKDIR,    "Makes a new directory" },
    { IDM_SEARCH,   "Looks for files and directories by name" },
    { IDM_SELFILES, "Selects files and directories by name" },
    { IDM_EXIT,     "Ends File Manager" },
    { IDM_DCOPY,    "Duplicates a floppy disk" },
    { IDM_DLABEL,   "Names a disk, or changes its name" },
    { IDM_DFORMAT,  "Prepares a floppy disk for use" },
    { IDM_DSYS,     "Makes a floppy disk that can start MS-DOS" },
    { IDM_DSELECT,  "Changes to another drive" },
    { IDM_SHARE,    "Shares a directory" },
    { IDM_STOPSHARE, "Stops sharing a directory" },
    { IDM_TEXP1,    "Opens the selected directory one level" },
    { IDM_TEXPB,    "Opens every level under the selected directory" },
    { IDM_TEXPA,    "Opens every directory on the drive" },
    { IDM_TCOLL,    "Closes up the selected directory's branch" },
    { IDM_TINDIC,   "Marks directories that hold more directories" },
    { IDM_VBOTH,    "Shows the tree beside the directory's contents" },
    { IDM_VTREE,    "Shows only the tree" },
    { IDM_VDIR,     "Shows only the directory's contents" },
    { IDM_VSPLIT,   "Moves the bar between the tree and the contents" },
    { IDM_VNAME,    "Lists names only" },
    { IDM_VDETAILS, "Lists every detail of each file" },
    { IDM_VPARTIAL, "Chooses which details are listed" },
    { IDM_VSNAME,   "Lists files in order of name" },
    { IDM_VSTYPE,   "Lists files in order of type" },
    { IDM_VSSIZE,   "Lists files in order of size" },
    { IDM_VSDATE,   "Lists files in order of date" },
    { IDM_VBYTYPE,  "Chooses which kinds of file are listed" },
    { IDM_OCONF,    "Chooses which actions ask first" },
    { IDM_OFONT,    "Chooses the font File Manager lists in" },
    { IDM_OCUSTOM,  "Chooses the toolbar's buttons" },
    { IDM_OTOOLBAR, "Shows the toolbar, or hides it" },
    { IDM_ODRIVEBAR,"Shows the drive bar, or hides it" },
    { IDM_OSTATUS,  "Shows the status bar, or hides it" },
    { IDM_OMINUSE,  "Shrinks File Manager to an icon when it runs a program" },
    { IDM_OSAVE,    "Keeps the window layout when File Manager ends" },
    { IDM_WNEW,     "Opens another directory window" },
    { IDM_WCASCADE, "Stacks the windows, each caption showing" },
    { IDM_WTILEH,   "Lays the windows out one above another" },
    { IDM_WTILEV,   "Lays the windows out side by side" },
    { IDM_WARRANGE, "Lines up the icons" },
    { IDM_WREFRESH, "Reads the directory again" },
    { IDM_HSEARCH,  "Finds a File Manager Help topic by keyword" },
};

static const char *POPHELP[7] = {
    "Files: open, copy, move, delete and more",
    "Disks: copy, label, format",
    "The directory tree: open and close branches",
    "What the window shows, and in what order",
    "File Manager's settings",
    "The directory windows",
    "File Manager Help",
};

static void menu_help(WPARAM item, LPARAM lp)
{
    UINT flags = LOWORD(lp);
    const char *was = g_help;
    unsigned i;

    g_help = NULL;
    if (!(flags == 0xFFFF && HIWORD(lp) == 0)) {
        if (flags & MF_POPUP) {
            for (i = 0; i < 7; i++)
                if ((WPARAM)g_pop[i] == item) g_help = POPHELP[i];
        } else {
            for (i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++)
                if (HELP[i].id == (int)item) g_help = HELP[i].s;
        }
        if (!g_help) g_help = "";
    }
    if (g_help != was) status_update();
}

/* ------------------------------------------------------------------ */
/* File - Delete                                                      */
/* ------------------------------------------------------------------ */

/*
 * **DELETE WRITES TO A DISK, AND THAT WAS DECIDED IN NOVEMBER 2026** by
 * the person whose project this is, together with the MS-DOS Prompt's
 * writing commands. `vfs_writable` is asked before anything is
 * confirmed, and since December 2026 its refusal says why - NTFS, a CD,
 * or the system's own directory on a disk that is not ours. The three dialogs
 * are WINFILE.EXE's own templates, read with `dlgscan.py --dump`; the
 * confirmation's icon slot is empty, the message icons being the display
 * driver's. Every delete asks.
 */
#define DEL_CUR    101
#define DEL_NAME   102
#define DEL_HELP   254
#define CONF_NAME  102
#define IDYESALL   107
#define DEL_DEPTH  8

struct fmctl {
    const char *cls;
    DWORD       style;
    const char *text;
    int         x, y, w, h;
    int         id;
};

static int du_x(int v) { return v * (int)LOWORD(GetDialogBaseUnits()) / 4; }
static int du_y(int v) { return v * (int)HIWORD(GetDialogBaseUnits()) / 8; }

static HWND fm_dialog(const char *cap, int cw, int ch, HWND owner,
                      DLGPROC proc, const struct fmctl *c, int n)
{
    HWND dlg = dlg_open(cap, du_x(cw), du_y(ch), owner, proc);
    int  i;

    if (!dlg) return 0;
    for (i = 0; i < n; i++)
        CreateWindow(c[i].cls, c[i].text,
                     c[i].style | WS_CHILD | WS_VISIBLE,
                     du_x(c[i].x), du_y(c[i].y), du_x(c[i].w), du_y(c[i].h),
                     dlg, (HMENU)(UINT)c[i].id, 0, NULL);
    return dlg;
}

#define FM_LBL  "STATIC", SS_LEFTNOWORDWRAP | SS_NOPREFIX
#define FM_BTN  "BUTTON", BS_PUSHBUTTON | WS_TABSTOP
#define FM_DEF  "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP

static char g_del_text[VFS_MAX_PATH * 2];
static char g_del_cur[VFS_MAX_PATH + 24];
static char g_conf_path[VFS_MAX_PATH];

static BOOL del_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, DEL_CUR, g_del_cur);
        SetDlgItemText(dlg, DEL_NAME, g_del_text);
        SetFocus(GetDlgItem(dlg, DEL_NAME));
        SendDlgItemMessage(dlg, DEL_NAME, EM_SETSEL, 0, MAKELONG(0, 0x7fff));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, DEL_NAME, g_del_text, (int)sizeof(g_del_text));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "deleting");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static BOOL conf_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, CONF_NAME, g_conf_path);
        SetFocus(GetDlgItem(dlg, IDYES));
        return FALSE;

    case WM_COMMAND:
        switch ((int)wp) {
        case IDYES: case IDNO: case IDCANCEL: case IDYESALL:
            EndDialog(dlg, (int)wp);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

struct delrun {
    HWND owner;
    char drive;
    char here[VFS_MAX_PATH];
    int  all, stop, gone;
};

static int del_confirm(struct delrun *r, const char *path, int dir)
{
    static const struct fmctl file_c[] = {
        { FM_LBL, "",              25,  3, 203, 10, 104 },
        { FM_LBL, "Delete File:",  25, 18,  44, 10, 100 },
        { FM_LBL, "",              70, 18, 170, 10, CONF_NAME },
        { FM_DEF, "&Yes",          33, 42,  40, 14, IDYES },
        { FM_BTN, "Yes to &All",   79, 42,  40, 14, IDYESALL },
        { FM_BTN, "&No",          125, 42,  40, 14, IDNO },
        { FM_BTN, "Cancel",       171, 42,  40, 14, IDCANCEL },
    };
    static const struct fmctl dir_c[] = {
        { FM_LBL, "",                  25,  3, 203, 10, 104 },
        { FM_LBL, "Delete Directory:", 25, 18,  55, 10, 100 },
        { FM_LBL, "",                  80, 18, 160, 10, CONF_NAME },
        { FM_DEF, "&Yes",              33, 42,  40, 14, IDYES },
        { FM_BTN, "Yes to &All",       79, 42,  40, 14, IDYESALL },
        { FM_BTN, "&No",              125, 42,  40, 14, IDNO },
        { FM_BTN, "Cancel",           171, 42,  40, 14, IDCANCEL },
    };
    HWND dlg;
    int answer;

    if (r->all) return 1;
    /* Options - Confirmation turns either question off. */
    if (dir ? !g_conf_subdel : !g_conf_del) return 1;

    str_copy(g_conf_path, path, (int)sizeof(g_conf_path));
    dlg = dir ? fm_dialog("Confirm Directory Delete", 245, 60, r->owner,
                          conf_proc, dir_c,
                          (int)(sizeof(dir_c) / sizeof(dir_c[0])))
              : fm_dialog("Confirm File Delete", 245, 60, r->owner,
                          conf_proc, file_c,
                          (int)(sizeof(file_c) / sizeof(file_c[0])));
    if (!dlg) { r->stop = 1; return 0; }

    answer = dlg_run(dlg, 0);
    if (answer == IDYESALL) { r->all = 1; return 1; }
    if (answer == IDYES) return 1;
    if (answer != IDNO) r->stop = 1;
    return 0;
}

static void del_failed(HWND owner, const char *path)
{
    char msg[VFS_MAX_PATH + 48];

    str_copy(msg, "Cannot delete ", (int)sizeof(msg));
    str_cat(msg, path, (int)sizeof(msg));
    str_cat(msg, ".", (int)sizeof(msg));
    MessageBox(owner, msg, "Error Deleting File", MB_OK);
}

static void del_path(struct delrun *r, const char *path, int dir, int depth)
{
    if (r->stop) return;
    if (!del_confirm(r, path, dir)) return;

    if (dir) {
        char names[64][VFS_NAME_LEN];
        uint8_t attrs[64];
        char child[VFS_MAX_PATH];
        struct vfs_dirent e;
        int i, n = 0;

        if (depth >= DEL_DEPTH) { del_failed(r->owner, path); r->stop = 1; return; }

        for (i = 0; n < 64 && vfs_readdir(path, i, &e) == 0; i++) {
            if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
            str_copy(names[n], e.name, VFS_NAME_LEN);
            attrs[n++] = e.attr;
        }
        for (i = 0; i < n && !r->stop; i++) {
            path_join(child, (int)sizeof(child), path, names[i]);
            del_path(r, child, (attrs[i] & VFS_ATTR_DIRECTORY) ? 1 : 0,
                     depth + 1);
        }
        if (r->stop) return;
    }

    if (vfs_unlink(path) != 0) {
        if (!dir || r->all) del_failed(r->owner, path);
        return;
    }
    kprintf("fm: deleted %s\n", path);
    r->gone++;
}

static void del_word(struct delrun *r, const char *word)
{
    char path[VFS_MAX_PATH], dir[VFS_MAX_PATH];
    const char *pat;
    struct vfs_dirent e;
    int i, slash = -1, wild = 0, found = 0;

    if (word[0] && word[1] == ':') {
        str_copy(path, word, (int)sizeof(path));
    } else if (word[0] == '\\') {
        path[0] = r->drive; path[1] = ':';
        str_copy(path + 2, word, (int)sizeof(path) - 2);
    } else {
        path_join(path, (int)sizeof(path), r->here, word);
    }

    for (i = 0; path[i]; i++) {
        if (path[i] == '\\') slash = i;
        if (path[i] == '*' || path[i] == '?') wild = 1;
    }

    if (!vfs_writable(path)) {
        char msg[VFS_MAX_PATH + 64];

        str_copy(msg, "Cannot delete ", (int)sizeof(msg));
        str_cat(msg, path, (int)sizeof(msg));
        str_cat(msg, ": ", (int)sizeof(msg));
        str_cat(msg, vfs_why_read_only(path), (int)sizeof(msg));
        MessageBox(r->owner, msg, "Error Deleting File", MB_OK);
        r->stop = 1;
        return;
    }

    if (!wild) {
        if (vfs_stat(path, &e) != 0) {
            del_failed(r->owner, path);
            return;
        }
        del_path(r, path, (e.attr & VFS_ATTR_DIRECTORY) ? 1 : 0, 0);
        return;
    }

    if (slash < 0) return;
    str_copy(dir, path, slash + 2 > (int)sizeof(dir) ? (int)sizeof(dir)
                                                     : slash + 2);
    if (slash > 2) dir[slash] = 0;
    pat = path + slash + 1;

    {
        char names[64][VFS_NAME_LEN];
        uint8_t attrs[64];
        char one[VFS_MAX_PATH];
        int n = 0;

        for (i = 0; n < 64 && vfs_readdir(dir, i, &e) == 0; i++) {
            if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
            if (!vfs_match_dos(pat, e.name)) continue;
            str_copy(names[n], e.name, VFS_NAME_LEN);
            attrs[n++] = e.attr;
        }
        for (i = 0; i < n && !r->stop; i++) {
            path_join(one, (int)sizeof(one), dir, names[i]);
            del_path(r, one, (attrs[i] & VFS_ATTR_DIRECTORY) ? 1 : 0, 0);
            found = 1;
        }
    }
    if (!found && !r->stop) del_failed(r->owner, path);
}

/* The selection, as the names the Delete field would have been typed
   with - the 8.3 ones, separated by spaces - or the tree's directory. */
static void selection_text(struct dirwin *dw, char *out, int max)
{
    int i;

    out[0] = 0;
    if (dw->focus == 0) {
        if (!dw_is_root(dw)) {
            dw_full(dw, out, max);
        }
        return;
    }
    for (i = 0; i < dw->nent; i++) {
        if (!dw->ent[i].sel || dw->ent[i].parent) continue;
        if (out[0]) str_cat(out, " ", max);
        if (dw->search) {
            char p[VFS_MAX_PATH];
            entry_path(dw, i, p, (int)sizeof(p));
            str_cat(out, p, max);
        } else {
            str_cat(out, dw->ent[i].name, max);
        }
    }
}

static void delete_dialog(void)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",         3,  5, 193, 10, DEL_CUR },
        { "STATIC", SS_LEFT, "De&lete:", 3, 20, 35, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | ES_OEMCONVERT | WS_BORDER | WS_TABSTOP,
          "",                40, 19, 155, 12, DEL_NAME },
        { FM_DEF, "OK",     200,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel", 200, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",  200, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    struct delrun r;
    char word[VFS_MAX_PATH];
    HWND dlg;
    int i, n, tree_gone = 0;

    if (!dw) return;
    dw_full(dw, r.here, (int)sizeof(r.here));
    str_copy(g_del_cur, "Current Directory: ", (int)sizeof(g_del_cur));
    str_cat(g_del_cur, r.here, (int)sizeof(g_del_cur));
    selection_text(dw, g_del_text, (int)sizeof(g_del_text));
    if (dw->focus == 0 && !dw_is_root(dw)) {
        /* Deleting the directory the tree has selected: its parent is
           where the window goes afterwards. */
        tree_gone = 1;
    }

    dlg = fm_dialog("Delete", 246, 64, g_fm, del_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;

    r.owner = g_fm;
    r.drive = dw->drive;
    r.all = r.stop = r.gone = 0;

    for (i = 0; g_del_text[i] && !r.stop; ) {
        while (g_del_text[i] == ' ') i++;
        for (n = 0; g_del_text[i] && g_del_text[i] != ' '
                    && n < (int)sizeof(word) - 1; n++)
            word[n] = up(g_del_text[i++]);
        word[n] = 0;
        if (n) del_word(&r, word);
    }

    if (r.gone) {
        struct vfs_dirent e;
        char full[VFS_MAX_PATH];

        dw_full(dw, full, (int)sizeof(full));
        /* The tree is re-read from the root: a directory may have gone. */
        dw->nnode = 0;
        if (tree_gone || vfs_stat(full, &e) != 0) {
            dw_up(dw);
        } else {
            int caret = dw->caret;
            dw_go(dw, dw->drive, dw->path);
            dw->caret = caret < dw->nent ? caret : dw->nent - 1;
            if (dw->caret < 0) dw->caret = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Move, Copy, Rename and the rest of the File menu                   */
/* ------------------------------------------------------------------ */

/*
 * **ONE TEMPLATE FOR THREE COMMANDS**, which is WINFILE.EXE's own: its
 * "Move" dialog, 231 by 64 units with a From field and a To field, is
 * captioned "Copy" or "Rename" - strings 141 and 143 - for the other two.
 * The template's Copy to Clipboard box and its radio button are left out:
 * a file on the clipboard is OLE packaging, which nothing here unpacks.
 *
 * What is done is what the real one did: the From field may name several
 * files and patterns, the To field a directory or, for one file, a name;
 * a file already at the destination is asked about with WINFILE's own
 * Confirm File Replace; a move between volumes is a copy and a delete; a
 * rename stays in its directory. Every write goes through `vfs_writable`,
 * so a disk that cannot be written refuses, saying why, before anything
 * is asked.
 *
 * There is no "Copying..." window while it works - chosen, the copies
 * here being a few files on a local disk - and a file copied carries its
 * attributes but takes today's date, the VFS having no call to set one.
 */
#define OP_MOVE    0
#define OP_COPY    1
#define OP_RENAME  2

#define MV_CUR     101
#define MV_FROM    102
#define MV_TO      103
#define OP_DEPTH   8

static char g_op_from[VFS_MAX_PATH * 2];
static char g_op_to[VFS_MAX_PATH];
static char g_op_cur[VFS_MAX_PATH + 24];

static BOOL op_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, MV_CUR, g_op_cur);
        SetDlgItemText(dlg, MV_FROM, g_op_from);
        SetDlgItemText(dlg, MV_TO, g_op_to);
        SetFocus(GetDlgItem(dlg, g_op_from[0] ? MV_TO : MV_FROM));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, MV_FROM, g_op_from, (int)sizeof(g_op_from));
            GetDlgItemText(dlg, MV_TO, g_op_to, (int)sizeof(g_op_to));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "moving");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

struct oprun {
    HWND owner;
    int  kind;
    int  all, stop, done;
    const char *title;          /* "Error Moving File" and its two sisters */
};

static void op_error(struct oprun *r, const char *verb, const char *path,
                     const char *why)
{
    char msg[VFS_MAX_PATH + 96];

    str_copy(msg, "File Manager cannot ", (int)sizeof(msg));
    str_cat(msg, verb, (int)sizeof(msg));
    str_cat(msg, " ", (int)sizeof(msg));
    str_cat(msg, path, (int)sizeof(msg));
    str_cat(msg, ": ", (int)sizeof(msg));
    str_cat(msg, why, (int)sizeof(msg));
    MessageBox(r->owner, msg, r->title, MB_OK);
}

/* Confirm File Replace, WINFILE.EXE's template: the file there and the
   one coming, with their sizes and dates. */
static char g_rep_old[VFS_MAX_PATH], g_rep_new[VFS_MAX_PATH];
static char g_rep_old2[48], g_rep_new2[48];

static BOOL rep_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 103, g_rep_old);
        SetDlgItemText(dlg, 105, g_rep_old2);
        SetDlgItemText(dlg, 102, g_rep_new);
        SetDlgItemText(dlg, 106, g_rep_new2);
        SetFocus(GetDlgItem(dlg, IDYES));
        return FALSE;
    case WM_COMMAND:
        switch ((int)wp) {
        case IDYES: case IDNO: case IDCANCEL: case IDYESALL:
            EndDialog(dlg, (int)wp);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void describe(char *out, int max, const struct vfs_dirent *e)
{
    char d[16], t[16];
    int at;

    at = put_num(out, 0, e->size, max);
    at = put_str(out, at, " bytes, ", max);
    format_date(d, (int)sizeof(d), e->mtime);
    format_time(t, (int)sizeof(t), e->mtime);
    at = put_str(out, at, d, max);
    at = put_str(out, at, " ", max);
    put_str(out, at, t, max);
}

static int op_replace(struct oprun *r, const char *dst, const struct vfs_dirent *old,
                      const char *src, const struct vfs_dirent *nw)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",              25,  3, 203, 10, 104 },
        { FM_LBL, "Replace File:", 25, 12,  49, 10, 100 },
        { FM_LBL, "",              75, 12, 165, 10, 103 },
        { FM_LBL, "",              75, 22, 170, 10, 105 },
        { FM_LBL, "With File:",    25, 34,  49, 10, 100 },
        { FM_LBL, "",              75, 34, 165, 10, 102 },
        { FM_LBL, "",              75, 44, 170, 10, 106 },
        { FM_DEF, "&Yes",          33, 73,  40, 14, IDYES },
        { FM_BTN, "Yes to &All",   79, 73,  40, 14, IDYESALL },
        { FM_BTN, "&No",          125, 73,  40, 14, IDNO },
        { FM_BTN, "Cancel",       171, 73,  40, 14, IDCANCEL },
    };
    HWND dlg;
    int a;

    if (r->all || !g_conf_replace) return 1;
    str_copy(g_rep_old, dst, (int)sizeof(g_rep_old));
    str_copy(g_rep_new, src, (int)sizeof(g_rep_new));
    describe(g_rep_old2, (int)sizeof(g_rep_old2), old);
    describe(g_rep_new2, (int)sizeof(g_rep_new2), nw);
    dlg = fm_dialog("Confirm File Replace", 245, 95, r->owner, rep_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg) { r->stop = 1; return 0; }
    a = dlg_run(dlg, 0);
    if (a == IDYESALL) { r->all = 1; return 1; }
    if (a == IDYES) return 1;
    if (a != IDNO) r->stop = 1;
    return 0;
}

/*
 * One file's bytes into a new one, and its attributes after them - and
 * its DATE, which 3.1's copy kept and ours could not until the VFS could
 * carry one: a copy that takes today's date makes every file that was
 * ever copied look new.
 */
static int copy_file(const char *src, const char *dst, uint8_t attr,
                     int64_t mtime)
{
    static uint8_t buf[16384];
    struct vfs_file *in, *out;
    int n, ok = 1;

    if (vfs_open(src, &in) != 0) return -1;
    if (vfs_create(dst, &out) != 0) { vfs_close(in); return -1; }
    while ((n = vfs_read(in, buf, sizeof(buf))) > 0)
        if (vfs_write(out, buf, (uint32_t)n) != n) { ok = 0; break; }
    if (n < 0) ok = 0;
    if (ok && mtime) vfs_set_mtime(out, mtime);
    vfs_close(in);
    vfs_close(out);
    if (!ok) { vfs_unlink(dst); return -1; }
    vfs_setattr(dst, (uint8_t)(attr & (VFS_ATTR_READONLY | VFS_ATTR_HIDDEN
                                       | VFS_ATTR_SYSTEM | VFS_ATTR_ARCHIVE)));
    return 0;
}

static void op_one(struct oprun *r, const char *src, const char *dst, int depth);

/*
 * **THE COPYING WINDOW**, WINFILE.EXE's "Moving..." template: what is
 * being done, from where and to where, and a Cancel that stops before
 * the next file. Modeless, with the frame disabled while it stands, and
 * the messages pumped between files so that the Cancel can be pressed -
 * which is also when 3.1 let other programs run. The captions and the
 * "Copying:" label are the string table's; "Moving:" and "Renaming:"
 * are this project's, the table carrying no such words.
 */
static HWND g_prog;
static int  g_prog_cancel;

static BOOL prog_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)dlg; (void)lp;
    if (msg == WM_INITDIALOG) return FALSE;
    if (msg == WM_COMMAND && (int)wp == IDCANCEL) {
        g_prog_cancel = 1;
        return TRUE;
    }
    return FALSE;
}

static void prog_open(int kind)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",    5,  5,  49, 10, 104 },
        { FM_LBL, "",   55,  5, 192, 10, 201 },
        { FM_LBL, "To:", 5, 15,  25, 10, 108 },
        { FM_LBL, "",   55, 15, 192, 10, 109 },
        { FM_DEF, "Cancel", 200, 28, 40, 14, IDCANCEL },
    };

    g_prog_cancel = 0;
    g_prog = fm_dialog(kind == OP_COPY ? "Copying..." : kind == OP_MOVE
                       ? "Moving..." : "Renaming...", 250, 46, g_fm,
                       prog_proc, c, (int)(sizeof(c) / sizeof(c[0])));
    if (!g_prog) return;
    SetDlgItemText(g_prog, 104, kind == OP_COPY ? "Copying:" : kind == OP_MOVE
                   ? "Moving:" : "Renaming:");
    EnableWindow(g_fm, FALSE);
    ShowWindow(g_prog, SW_SHOWNORMAL);
    UpdateWindow(g_prog);
}

/* The next file named, and the queue run so Cancel can be heard. */
static int prog_step(const char *src, const char *dst)
{
    MSG m;

    if (!g_prog) return 0;
    SetDlgItemText(g_prog, 201, src);
    SetDlgItemText(g_prog, 109, dst);
    UpdateWindow(g_prog);
    while (PeekMessage(&m, 0, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); break; }
        if (IsDialogMessage(g_prog, &m)) continue;
        TranslateMessage(&m);
        DispatchMessage(&m);
    }
    return g_prog_cancel;
}

static void prog_close(void)
{
    if (!g_prog) return;
    EnableWindow(g_fm, TRUE);
    DestroyWindow(g_prog);
    g_prog = 0;
    SetActiveWindow(g_fm);
}

/* A directory copied: made, then everything in it, a level at a time. */
static void copy_tree(struct oprun *r, const char *src, const char *dst, int depth)
{
    char names[64][VFS_NAME_LEN];
    char a[VFS_MAX_PATH], b[VFS_MAX_PATH];
    struct vfs_dirent e;
    int i, n = 0, base = 0;

    if (depth >= OP_DEPTH) { op_error(r, "copy", src, "It is nested too deeply."); r->stop = 1; return; }
    if (vfs_stat(dst, &e) != 0 && vfs_mkdir(dst) != 0) {
        op_error(r, "create directory", dst, "Access denied.");
        r->stop = 1;
        return;
    }
    /* Sixty-four names at a time, read again until none is new: a copy
       into the same volume adds entries, but not to the source. */
    do {
        n = 0;
        for (i = base; n < 64 && vfs_readdir(src, i, &e) == 0; i++) {
            if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
            str_copy(names[n++], e.name, VFS_NAME_LEN);
        }
        base = i;
        for (i = 0; i < n && !r->stop; i++) {
            path_join(a, (int)sizeof(a), src, names[i]);
            path_join(b, (int)sizeof(b), dst, names[i]);
            op_one(r, a, b, depth + 1);
        }
    } while (n == 64 && !r->stop);
}

/* Remove a tree whose contents have all been copied elsewhere. */
static int remove_tree(const char *path, int depth)
{
    char names[64][VFS_NAME_LEN];
    uint8_t attrs[64];
    char a[VFS_MAX_PATH];
    struct vfs_dirent e;
    int i, n;

    if (depth >= OP_DEPTH) return -1;
    do {
        n = 0;
        for (i = 0; n < 64 && vfs_readdir(path, i, &e) == 0; i++) {
            if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
            str_copy(names[n], e.name, VFS_NAME_LEN);
            attrs[n++] = e.attr;
        }
        for (i = 0; i < n; i++) {
            path_join(a, (int)sizeof(a), path, names[i]);
            if (attrs[i] & VFS_ATTR_DIRECTORY) {
                if (remove_tree(a, depth + 1) != 0) return -1;
            } else if (vfs_unlink(a) != 0) {
                return -1;
            }
        }
    } while (n);
    return vfs_unlink(path);
}

static int same_parent(const char *a, const char *b)
{
    int i, la = -1, lb = -1;

    for (i = 0; a[i]; i++) if (a[i] == '\\') la = i;
    for (i = 0; b[i]; i++) if (b[i] == '\\') lb = i;
    if (la != lb) return 0;
    for (i = 0; i < la; i++) if (up(a[i]) != up(b[i])) return 0;
    return 1;
}

/* One source to one destination, whatever the command. */
static void op_one(struct oprun *r, const char *src, const char *dst, int depth)
{
    struct vfs_dirent se, de;
    const char *verb = r->kind == OP_COPY ? "copy"
                     : r->kind == OP_MOVE ? "move" : "rename";
    int isdir;

    if (r->stop) return;
    if (vfs_stat(src, &se) != 0) {
        op_error(r, verb, src, "There is no such file.");
        return;
    }
    isdir = (se.attr & VFS_ATTR_DIRECTORY) != 0;
    if (!name_cmp(src, dst)) {
        MessageBox(r->owner, "A file cannot be copied or moved onto "
                   "itself.", r->title, MB_OK);
        r->stop = 1;
        return;
    }
    if (!vfs_writable(dst) || (r->kind != OP_COPY && !vfs_writable(src))) {
        op_error(r, verb, src, vfs_why_read_only(vfs_writable(dst) ? src : dst));
        r->stop = 1;
        return;
    }
    if (r->kind == OP_RENAME && !same_parent(src, dst)) {
        MessageBox(r->owner, "Rename keeps a file where it is; use Move "
                   "to put it somewhere else.", r->title, MB_OK);
        r->stop = 1;
        return;
    }

    if (vfs_stat(dst, &de) == 0) {
        if (isdir && (de.attr & VFS_ATTR_DIRECTORY) && r->kind == OP_COPY) {
            copy_tree(r, src, dst, depth);
            return;
        }
        if (r->kind == OP_RENAME || isdir || (de.attr & VFS_ATTR_DIRECTORY)) {
            MessageBox(r->owner, "Something already has that name. Type "
                       "another name in the To box.",
                       r->title, MB_OK);
            r->stop = 1;
            return;
        }
        if (!op_replace(r, dst, &de, src, &se)) return;
        if (vfs_unlink(dst) != 0) {
            op_error(r, verb, dst, "Access denied.");
            return;
        }
    }

    if (!isdir && prog_step(src, dst)) { r->stop = 1; return; }

    if (r->kind == OP_COPY) {
        if (isdir) copy_tree(r, src, dst, depth);
        else if (copy_file(src, dst, se.attr, se.mtime) != 0)
            op_error(r, verb, src, "Access denied.");
        else r->done++;
        return;
    }

    /* A move or a rename: the entry itself where the volume allows. */
    if (vfs_rename(src, dst) == 0) {
        kprintf("fm: %s %s to %s\n", verb, src, dst);
        r->done++;
        return;
    }
    if (r->kind == OP_RENAME) {
        op_error(r, verb, src, "Access denied.");
        return;
    }
    /* Across volumes: copied, then the original removed. */
    if (isdir) {
        int before = r->done;
        copy_tree(r, src, dst, depth);
        if (!r->stop && r->done >= before && remove_tree(src, 0) != 0)
            op_error(r, verb, src, "Access denied.");
    } else if (copy_file(src, dst, se.attr, se.mtime) != 0) {
        op_error(r, verb, src, "Access denied.");
    } else if (vfs_unlink(src) != 0) {
        op_error(r, verb, src, "Access denied.");
    } else {
        r->done++;
    }
}

/* A word of a field, made into a full path against the current one. */
static void resolve(const struct dirwin *dw, const char *word, char *out, int max)
{
    char here[VFS_MAX_PATH];

    if (word[0] && word[1] == ':') {
        str_copy(out, word, max);
    } else if (word[0] == '\\') {
        out[0] = dw->drive; out[1] = ':';
        str_copy(out + 2, word, max - 2);
    } else {
        dw_full(dw, here, (int)sizeof(here));
        path_join(out, max, here, word);
    }
}

/* DOS's rename pattern: "*.BAK" applied to "NOTES.TXT" is NOTES.BAK, the
   stem and the extension each taken from the source where the pattern
   has a star or a question mark and from the pattern elsewhere. */
static int pattern_part(char *out, int at, int max, const char *pat, int pn,
                        const char *src, int sn)
{
    int i, j = 0;

    for (i = 0; i < pn && at < max - 1; i++) {
        if (pat[i] == '*') {
            for (; j < sn && at < max - 1; j++) out[at++] = src[j];
            break;
        }
        if (pat[i] == '?') { if (j < sn) out[at++] = src[j]; j++; continue; }
        out[at++] = pat[i];
        j++;
    }
    return at;
}

static void apply_pattern(char *out, int max, const char *pat, const char *name)
{
    int pd = -1, nd = -1, i, at, pn, nn;

    for (i = 0; pat[i]; i++) if (pat[i] == '.') pd = i;
    for (i = 0; name[i]; i++) if (name[i] == '.') nd = i;
    pn = str_len(pat);
    nn = str_len(name);
    at = pattern_part(out, 0, max, pat, pd < 0 ? pn : pd,
                      name, nd < 0 ? nn : nd);
    if (pd >= 0) {
        int mark = at;
        if (at < max - 1) out[at++] = '.';
        at = pattern_part(out, at, max, pat + pd + 1, pn - pd - 1,
                          nd < 0 ? "" : name + nd + 1, nd < 0 ? 0 : nn - nd - 1);
        if (at == mark + 1) at = mark;
    }
    out[at] = 0;
}

/* The work of op_run, with the Copying window standing round it. */
static int op_run_body(struct dirwin *dw, struct oprun *rp, const char *from,
                       char *dest)
{
    struct oprun r = *rp;
    char word[VFS_MAX_PATH], src[VFS_MAX_PATH];
    char one[VFS_MAX_PATH];
    struct vfs_dirent e;
    int i, n, nsrc = 0, todir = 0, towild = 0;

    for (i = 0; dest[i]; i++) if (dest[i] == '*' || dest[i] == '?') towild = 1;
    if (!towild && vfs_stat(dest, &e) == 0 && (e.attr & VFS_ATTR_DIRECTORY))
        todir = 1;
    if (!towild && dest[1] == ':' && (!dest[2] || (dest[2] == '\\' && !dest[3]))) {
        dest[2] = '\\'; dest[3] = 0;
        todir = 1;
    }
    for (i = 0; from[i]; i++) if (from[i] == ' ') nsrc++;

    for (i = 0; from[i] && !r.stop; ) {
        const char *leaf;
        int k, slash = -1, wild = 0;

        while (from[i] == ' ') i++;
        for (n = 0; from[i] && from[i] != ' ' && n < (int)sizeof(word) - 1; n++)
            word[n] = from[i++];
        word[n] = 0;
        if (!n) continue;
        resolve(dw, word, src, (int)sizeof(src));
        for (k = 0; src[k]; k++) {
            if (src[k] == '\\') slash = k;
            if (src[k] == '*' || src[k] == '?') wild = 1;
        }
        if (slash < 0) continue;

        if (!wild) {
            leaf = src + slash + 1;
            if (todir) path_join(one, (int)sizeof(one), dest, leaf);
            else if (towild) {
                char nm[VFS_NAME_LEN + 8], dir[VFS_MAX_PATH];
                int ds = -1;
                for (k = 0; dest[k]; k++) if (dest[k] == '\\') ds = k;
                str_copy(dir, dest, ds + 1);
                apply_pattern(nm, (int)sizeof(nm), dest + ds + 1, leaf);
                path_join(one, (int)sizeof(one), dir, nm);
            } else if (nsrc) {
                MessageBox(g_fm, "There is no such path.", r.title, MB_OK);
                return r.done;
            } else {
                str_copy(one, dest, (int)sizeof(one));
            }
            op_one(&r, src, one, 0);
            continue;
        }

        {
            char names[64][VFS_NAME_LEN], dir[VFS_MAX_PATH], s2[VFS_MAX_PATH];
            const char *pat = src + slash + 1;
            int m = 0;

            str_copy(dir, src, slash + 1 > 3 ? slash + 1 : 4);
            if (slash <= 2) { dir[2] = '\\'; dir[3] = 0; }
            for (k = 0; m < 64 && vfs_readdir(dir, k, &e) == 0; k++) {
                if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
                if (vfs_match_dos(pat, e.name)) str_copy(names[m++], e.name, VFS_NAME_LEN);
            }
            for (k = 0; k < m && !r.stop; k++) {
                path_join(s2, (int)sizeof(s2), dir, names[k]);
                if (todir) path_join(one, (int)sizeof(one), dest, names[k]);
                else if (towild) {
                    char nm[VFS_NAME_LEN + 8], dd[VFS_MAX_PATH];
                    int ds = -1, q;
                    for (q = 0; dest[q]; q++) if (dest[q] == '\\') ds = q;
                    str_copy(dd, dest, ds + 1);
                    apply_pattern(nm, (int)sizeof(nm), dest + ds + 1, names[k]);
                    path_join(one, (int)sizeof(one), dd, nm);
                } else {
                    MessageBox(g_fm, "There is no such path.", r.title, MB_OK);
                    return r.done;
                }
                op_one(&r, s2, one, 0);
            }
        }
    }
    return r.done;
}

/* Every source the From field names, to where the To field says. */
static int op_run(struct dirwin *dw, int kind, const char *from, const char *to)
{
    struct oprun r;
    char dest[VFS_MAX_PATH];
    int i;

    r.owner = g_fm;
    r.kind = kind;
    r.all = r.stop = r.done = 0;
    r.title = kind == OP_COPY ? "Error Copying File"
            : kind == OP_MOVE ? "Error Moving File" : "Error Renaming File";

    if (!to[0]) return 0;
    resolve(dw, to, dest, (int)sizeof(dest));
    prog_open(kind);
    i = op_run_body(dw, &r, from, dest);
    prog_close();
    return i;
}

/* Every window read again, each staying where it was if it still can. */
static void refresh_all(void)
{
    int i;

    for (i = 0; i < MAX_DIRWIN; i++) {
        struct dirwin *dw = &g_dw[i];
        char full[VFS_MAX_PATH];
        struct vfs_dirent e;
        int caret;

        if (!dw->hwnd || !dw->tree) continue;
        for (;;) {
            dw_full(dw, full, (int)sizeof(full));
            if (dw_is_root(dw) || vfs_stat(full, &e) == 0) break;
            {
                int n = str_len(dw->path);
                while (n > 1 && dw->path[n - 1] != '\\') n--;
                if (n > 1) n--;
                dw->path[n] = 0;
            }
        }
        caret = dw->caret;
        {
            /* What was selected stays selected where it still exists;
               a file renamed is found again at its old place. */
            char keep[16][VFS_NAME_LEN];
            int nk = 0, k, j, any = 0;

            for (k = 0; k < dw->nent && nk < 16; k++)
                if (dw->ent[k].sel && !dw->ent[k].parent)
                    str_copy(keep[nk++], dw->ent[k].name, VFS_NAME_LEN);
            dw->nnode = 0;
            dw_go(dw, dw->drive, dw->path);
            for (k = 0; k < nk; k++)
                for (j = 0; j < dw->nent; j++)
                    if (!name_cmp(dw->ent[j].name, keep[k])) {
                        dw->ent[j].sel = 1;
                        any = 1;
                    }
            dw->caret = caret < dw->nent ? caret : dw->nent - 1;
            if (dw->caret < 0) dw->caret = 0;
            if (nk && !any && dw->nent) dw->ent[dw->caret].sel = 1;
            dw->anchor = dw->caret;
            InvalidateRect(dw->list, NULL, TRUE);
        }
    }
    status_update();
}

static void op_dialog(int kind)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",       3,  6, 182, 10, MV_CUR },
        { "STATIC", SS_LEFT, "&From:", 3, 19, 30, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | ES_OEMCONVERT | WS_BORDER | WS_TABSTOP,
          "",              37, 18, 138, 12, MV_FROM },
        { "STATIC", SS_LEFT, "&To:", 3, 33, 20, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | ES_OEMCONVERT | WS_BORDER | WS_TABSTOP,
          "",              37, 32, 138, 12, MV_TO },
        { FM_DEF, "OK",   185,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel", 185, 23, 40, 14, IDCANCEL },
        { FM_BTN, "&Help", 185, 44, 40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char here[VFS_MAX_PATH];
    HWND dlg;

    if (!dw) return;
    dw_full(dw, here, (int)sizeof(here));
    str_copy(g_op_cur, "Current Directory: ", (int)sizeof(g_op_cur));
    str_cat(g_op_cur, here, (int)sizeof(g_op_cur));
    selection_text(dw, g_op_from, (int)sizeof(g_op_from));
    g_op_to[0] = 0;

    dlg = fm_dialog(kind == OP_COPY ? "Copy" : kind == OP_MOVE ? "Move"
                                             : "Rename",
                    231, 64, g_fm, op_proc, c, (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;
    op_run(dw, kind, g_op_from, g_op_to);
    refresh_all();
}

/* ---- Create Directory ---------------------------------------------- */

static char g_md_name[VFS_MAX_PATH];

static BOOL md_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 101, g_op_cur);
        SetFocus(GetDlgItem(dlg, 201));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 201, g_md_name, (int)sizeof(g_md_name));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "creating");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void mkdir_dialog(void)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",          3,  6, 154, 10, 101 },
        { "STATIC", SS_LEFT, "&Name:", 3, 23, 25, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | ES_OEMCONVERT | WS_BORDER | WS_TABSTOP,
          "",                 30, 22,  90, 12, 201 },
        { FM_DEF, "OK",      157,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",  157, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",   157, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char here[VFS_MAX_PATH], path[VFS_MAX_PATH];
    struct vfs_dirent e;
    HWND dlg;

    if (!dw) return;
    dw_full(dw, here, (int)sizeof(here));
    str_copy(g_op_cur, "Current Directory: ", (int)sizeof(g_op_cur));
    str_cat(g_op_cur, here, (int)sizeof(g_op_cur));
    g_md_name[0] = 0;
    dlg = fm_dialog("Create Directory", 200, 63, g_fm, md_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK || !g_md_name[0]) return;

    resolve(dw, g_md_name, path, (int)sizeof(path));
    if (vfs_stat(path, &e) == 0) {
        MessageBox(g_fm, "There is already a directory of that name.",
                   "Create Directory", MB_OK);
        return;
    }
    if (!vfs_writable(path)) {
        MessageBox(g_fm, vfs_why_read_only(path), "Create Directory", MB_OK);
        return;
    }
    if (vfs_mkdir(path) != 0) {
        MessageBox(g_fm, "The directory could not be made.",
                   "Create Directory", MB_OK);
        return;
    }
    kprintf("fm: made %s\n", path);
    refresh_all();
}

/* ---- Properties ----------------------------------------------------- */

#define PR_RO   215
#define PR_HID  216
#define PR_ARC  217
#define PR_SYS  218

static char    g_pr_name[VFS_NAME_LEN + 64], g_pr_path[VFS_MAX_PATH];
static char    g_pr_when[48], g_pr_size[48], g_pr_count[64];
static uint8_t g_pr_attr, g_pr_mixed, g_pr_set, g_pr_clear;

static void pr_check(HWND dlg, int id, uint8_t bit)
{
    UINT v = (g_pr_mixed & bit) ? 2 : (g_pr_attr & bit) ? 1 : 0;
    CheckDlgButton(dlg, id, v);
}

static BOOL pr_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    static const struct { int id; uint8_t bit; } B[4] = {
        { PR_RO, VFS_ATTR_READONLY }, { PR_HID, VFS_ATTR_HIDDEN },
        { PR_ARC, VFS_ATTR_ARCHIVE }, { PR_SYS, VFS_ATTR_SYSTEM },
    };
    int i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 201, g_pr_name);
        SetDlgItemText(dlg, 101, g_pr_path);
        SetDlgItemText(dlg, 204, g_pr_when);
        SetDlgItemText(dlg, 203, g_pr_size);
        if (g_pr_count[0]) SetDlgItemText(dlg, 100, g_pr_count);
        for (i = 0; i < 4; i++) pr_check(dlg, B[i].id, B[i].bit);
        return TRUE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            g_pr_set = g_pr_clear = 0;
            for (i = 0; i < 4; i++) {
                UINT v = IsDlgButtonChecked(dlg, B[i].id);
                if (v == 1) g_pr_set |= B[i].bit;
                else if (v == 0) g_pr_clear |= B[i].bit;
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "properties");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/*
 * **TWO TEMPLATES, BOTH WINFILE.EXE's**: "Properties for %s" at 250 by
 * 107 for one file - name, path, last change, size and the four
 * attributes - and "Properties" at 206 by 65 for several, whose boxes are
 * three-state, a grey box being "leave as each file has it".
 */
static void props_dialog(void)
{
    static const struct fmctl one[] = {
        { FM_DEF, "OK",          194,  6,  50, 14, IDOK },
        { FM_BTN, "Cancel",      194, 23,  50, 14, IDCANCEL },
        { FM_BTN, "&Help",       194, 43,  50, 14, DEL_HELP },
        { "STATIC", SS_LEFT, "&File Name:", 5, 5, 55, 10, 261 },
        { "EDIT", ES_AUTOHSCROLL | ES_READONLY, "", 60, 5, 134, 10, 201 },
        { "STATIC", SS_LEFT, "&Path:",  5, 16, 51, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | ES_READONLY, "", 60, 16, 134, 10, 101 },
        { "STATIC", SS_LEFT, "Last Change:", 5, 27, 62, 10, 100 },
        { "STATIC", SS_LEFT, "",       60, 27,  97, 10, 204 },
        { "STATIC", SS_LEFT, "Size:",   5, 38,  45, 10, 260 },
        { "STATIC", SS_LEFT, "",       60, 38,  90, 10, 203 },
        { "BUTTON", BS_GROUPBOX, "Attributes", 4, 52, 120, 42, 100 },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP, "&Read Only", 9, 64, 52, 12, PR_RO },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP, "H&idden",   71, 64, 49, 12, PR_HID },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP, "&Archive",   9, 76, 52, 12, PR_ARC },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP, "&System",   71, 76, 49, 12, PR_SYS },
    };
    static const struct fmctl many[] = {
        { "STATIC", SS_LEFT, "",          5,  5, 144, 10, 100 },
        { "BUTTON", BS_GROUPBOX, "Attributes", 5, 18, 120, 42, 99 },
        { "BUTTON", BS_AUTO3STATE | WS_TABSTOP | WS_GROUP, "&Read Only", 10, 29, 52, 12, PR_RO },
        { "BUTTON", BS_AUTO3STATE | WS_TABSTOP, "H&idden",  72, 29, 52, 12, PR_HID },
        { "BUTTON", BS_AUTO3STATE | WS_TABSTOP, "&Archive", 10, 41, 52, 12, PR_ARC },
        { "BUTTON", BS_AUTO3STATE | WS_TABSTOP, "&System",  72, 41, 52, 12, PR_SYS },
        { FM_DEF, "OK",     150,  6,  50, 14, IDOK },
        { FM_BTN, "Cancel", 150, 23,  50, 14, IDCANCEL },
        { FM_BTN, "&Help",  150, 43,  50, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char full[VFS_MAX_PATH], cap[VFS_MAX_PATH + 24], d[16], t[16];
    int i, n = 0, first = -1;
    uint64_t sum = 0;
    HWND dlg;

    if (!dw) return;
    dw_full(dw, full, (int)sizeof(full));
    if (dw->focus == 0) return;
    for (i = 0; i < dw->nent; i++) {
        if (!dw->ent[i].sel || dw->ent[i].parent) continue;
        if (first < 0) {
            first = i;
            g_pr_attr = dw->ent[i].attr;
            g_pr_mixed = 0;
        } else {
            g_pr_mixed |= (uint8_t)(g_pr_attr ^ dw->ent[i].attr);
        }
        sum += dw->ent[i].size;
        n++;
    }
    if (!n) return;

    if (n == 1) {
        const struct fentry *f = &dw->ent[first];
        int at;

        str_copy(g_pr_name, f->shown, (int)sizeof(g_pr_name));
        if (dw->search) {
            int k, sl = 2;

            entry_path(dw, first, full, (int)sizeof(full));
            for (k = 0; full[k]; k++) if (full[k] == '\\') sl = k;
            full[sl > 2 ? sl : 3] = 0;
            str_copy(g_pr_name, f->name, (int)sizeof(g_pr_name));
            lower(g_pr_name);
        }
        str_copy(g_pr_path, full, (int)sizeof(g_pr_path));
        format_date(d, (int)sizeof(d), f->mtime);
        format_time(t, (int)sizeof(t), f->mtime);
        at = put_str(g_pr_when, 0, d, (int)sizeof(g_pr_when));
        at = put_str(g_pr_when, at, " ", (int)sizeof(g_pr_when));
        put_str(g_pr_when, at, t, (int)sizeof(g_pr_when));
        at = put_num(g_pr_size, 0, f->size, (int)sizeof(g_pr_size));
        put_str(g_pr_size, at, " bytes", (int)sizeof(g_pr_size));
        g_pr_count[0] = 0;
        str_copy(cap, "Properties for ", (int)sizeof(cap));
        str_cat(cap, f->shown, (int)sizeof(cap));
        dlg = fm_dialog(cap, 250, 107, g_fm, pr_proc, one,
                        (int)(sizeof(one) / sizeof(one[0])));
    } else {
        char sz[16];
        int at;

        at = put_num(g_pr_count, 0, (uint32_t)n, (int)sizeof(g_pr_count));
        at = put_str(g_pr_count, at, " Files Selected, Total ", (int)sizeof(g_pr_count));
        put_num(sz, 0, (uint32_t)sum, (int)sizeof(sz));
        at = put_str(g_pr_count, at, sz, (int)sizeof(g_pr_count));
        put_str(g_pr_count, at, " bytes", (int)sizeof(g_pr_count));
        dlg = fm_dialog("Properties", 206, 65, g_fm, pr_proc, many,
                        (int)(sizeof(many) / sizeof(many[0])));
    }
    g_pr_attr &= (uint8_t)~g_pr_mixed;
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;

    for (i = 0; i < dw->nent; i++) {
        struct fentry *f = &dw->ent[i];
        char p[VFS_MAX_PATH];
        uint8_t a;

        if (!f->sel || f->parent) continue;
        a = (uint8_t)((f->attr | g_pr_set) & ~g_pr_clear);
        a &= VFS_ATTR_READONLY | VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM
             | VFS_ATTR_ARCHIVE | VFS_ATTR_DIRECTORY;
        if (a == f->attr) continue;
        entry_path(dw, i, p, (int)sizeof(p));
        if (!vfs_writable(p)) {
            MessageBox(g_fm, vfs_why_read_only(p), "Properties", MB_OK);
            return;
        }
        if (vfs_setattr(p, a) != 0) {
            MessageBox(g_fm, "File Manager could not change the attributes.",
                       "Properties", MB_OK);
            return;
        }
    }
    refresh_all();
}

/* ---- Run, and Select Files ----------------------------------------- */

static char g_run_cmd[VFS_MAX_PATH];
static int  g_run_min;

static BOOL run_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 101, g_op_cur);
        SetDlgItemText(dlg, 201, g_run_cmd);
        SetFocus(GetDlgItem(dlg, 201));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 201, g_run_cmd, (int)sizeof(g_run_cmd));
            g_run_min = IsDlgButtonChecked(dlg, 214) == 1;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "running");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void run_dialog(void)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",              3,  6, 162, 10, 101 },
        { "STATIC", SS_LEFT, "&Command Line:", 3, 18, 60, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "", 3, 29, 134, 12, 201 },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP, "Run &Minimized", 3, 45, 71, 12, 214 },
        { FM_DEF, "OK",          165,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",      165, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",       165, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char here[VFS_MAX_PATH];
    HWND dlg;

    str_copy(g_op_cur, "Current Directory: ", (int)sizeof(g_op_cur));
    if (dw) {
        dw_full(dw, here, (int)sizeof(here));
        str_cat(g_op_cur, here, (int)sizeof(g_op_cur));
    }
    g_run_cmd[0] = 0;
    if (dw && dw->focus == 1 && dw->caret < dw->nent && dw->ent[dw->caret].sel
        && !(dw->ent[dw->caret].attr & VFS_ATTR_DIRECTORY))
        str_copy(g_run_cmd, dw->ent[dw->caret].name, (int)sizeof(g_run_cmd));
    dlg = fm_dialog("Run", 210, 63, g_fm, run_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK || !g_run_cmd[0]) return;

    /* A bare name is looked for in the directory the window shows. */
    {
        char cmd[VFS_MAX_PATH * 2];
        int i, path = 0;

        for (i = 0; g_run_cmd[i] && g_run_cmd[i] != ' '; i++)
            if (g_run_cmd[i] == '\\' || g_run_cmd[i] == ':') path = 1;
        if (dw && !path) resolve(dw, g_run_cmd, cmd, (int)sizeof(cmd));
        else str_copy(cmd, g_run_cmd, (int)sizeof(cmd));
        if (WinExec(cmd, g_run_min ? SW_SHOWMINIMIZED : SW_SHOW) < 32) {
            char msg[VFS_MAX_PATH + 32];
            str_copy(msg, "There is no program called ", (int)sizeof(msg));
            str_cat(msg, g_run_cmd, (int)sizeof(msg));
            str_cat(msg, ".", (int)sizeof(msg));
            MessageBox(g_fm, msg, "File Manager", MB_OK);
        } else if (g_minuse) {
            ShowWindow(g_fm, SW_MINIMIZE);
        }
    }
}

static char g_sf_pat[VFS_MAX_PATH] = "*.*";
static int  g_sf_how;

static BOOL sf_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 201, g_sf_pat);
        SetFocus(GetDlgItem(dlg, 201));
        SendDlgItemMessage(dlg, 201, EM_SETSEL, 0, MAKELONG(0, 0x7fff));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK || (int)wp == 6) {
            GetDlgItemText(dlg, 201, g_sf_pat, (int)sizeof(g_sf_pat));
            g_sf_how = (int)wp == IDOK ? 1 : 0;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        return FALSE;
    }
    return FALSE;
}

/* Select Files: a pattern, and Select or Deselect - the template's
   default button is Select, and Deselect is id 6. */
static void select_dialog(void)
{
    static const struct fmctl c[] = {
        { "STATIC", SS_LEFT, "&File(s):", 5, 16, 60, 10, 99 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "", 5, 29, 60, 12, 201 },
        { FM_DEF, "&Select",   70,  6, 40, 14, IDOK },
        { FM_BTN, "&Deselect", 70, 23, 40, 14, 6 },
        { FM_BTN, "Cancel",    70, 40, 40, 14, IDCANCEL },
        { FM_BTN, "&Help",     70, 63, 40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    HWND dlg;
    int i;

    if (!dw) return;
    dlg = fm_dialog("Select Files", 116, 83, g_fm, sf_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;
    for (i = 0; i < dw->nent; i++) {
        char pat[VFS_MAX_PATH];
        int k;

        if (dw->ent[i].parent) continue;
        for (k = 0; g_sf_pat[k] && k < (int)sizeof(pat) - 1; k++)
            pat[k] = up(g_sf_pat[k]);
        pat[k] = 0;
        if (vfs_match_dos(pat, dw->ent[i].name)) dw->ent[i].sel = (uint8_t)g_sf_how;
    }
    dw_focus(dw, 1);
    InvalidateRect(dw->list, NULL, TRUE);
    status_update();
}

/* ---- Options, View and the rest of the File menu ------------------- */

/*
 * **EVERY DIALOG BELOW IS WINFILE.EXE's OWN TEMPLATE**, read with
 * `dlgscan.py --dump` - its controls, ids and positions in dialog units -
 * and its words are the template's or the string table's. Their settings
 * are kept in WINFILE.INI's [Settings] under the key names the binary
 * carries, in the form the real one was measured writing: an option the
 * moment it is changed, as "0" or "1", and the windows when it closes.
 */
static const char *fm_ini(void)
{
    static char p[VFS_MAX_PATH];

    if (!p[0]) {
        str_copy(p, w16_windows_dir(), (int)sizeof(p));
        str_cat(p, "\\WINFILE.INI", (int)sizeof(p));
    }
    return p;
}

static void ini_bool(const char *key, int v)
{
    profile_write(fm_ini(), "Settings", key, v ? "1" : "0");
}

static int ini_int(const char *key, int def)
{
    return profile_get_int(fm_ini(), "Settings", key, def);
}

/* A dialog of check boxes, each standing for one int, set when it opens
   and written back on OK. Confirmation and Partial Details are nothing
   more than this. */
static struct { int id; int *val; } g_cb[8];
static int g_ncb;
static const char *g_cb_help;

static BOOL cb_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    int i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        for (i = 0; i < g_ncb; i++)
            CheckDlgButton(dlg, g_cb[i].id, *g_cb[i].val ? 1 : 0);
        return TRUE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            for (i = 0; i < g_ncb; i++)
                *g_cb[i].val = IsDlgButtonChecked(dlg, g_cb[i].id) == 1;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, g_cb_help);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

#define FM_CHK  "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP
#define FM_GRP  "BUTTON", BS_GROUPBOX

/* Options - Confirmation, 164 by 80. */
static void confirm_dialog(void)
{
    static const struct fmctl c[] = {
        { FM_GRP, "Confirm On",          5,  3, 108, 73, 100 },
        { FM_CHK, "File &Delete",       10, 15,  80, 12, 219 },
        { FM_CHK, "D&irectory Delete",  10, 27,  80, 12, 220 },
        { FM_CHK, "File &Replace",      10, 39,  80, 12, 221 },
        { FM_CHK, "&Mouse Action",      10, 51,  80, 12, 249 },
        { FM_CHK, "Dis&k Commands",     10, 63,  80, 12, 251 },
        { FM_DEF, "OK",                118,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",            118, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",             118, 44,  40, 14, DEL_HELP },
    };
    HWND dlg;

    g_ncb = 5;
    g_cb[0].id = 219; g_cb[0].val = &g_conf_del;
    g_cb[1].id = 220; g_cb[1].val = &g_conf_subdel;
    g_cb[2].id = 221; g_cb[2].val = &g_conf_replace;
    g_cb[3].id = 249; g_cb[3].val = &g_conf_mouse;
    g_cb[4].id = 251; g_cb[4].val = &g_conf_disk;
    g_cb_help = "confirmation";
    dlg = fm_dialog("Confirmation", 164, 80, g_fm, cb_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;
    ini_bool("ConfirmDelete", g_conf_del);
    ini_bool("ConfirmSubDel", g_conf_subdel);
    ini_bool("ConfirmReplace", g_conf_replace);
    ini_bool("ConfirmMouse", g_conf_mouse);
    ini_bool("ConfirmFormat", g_conf_disk);
}

/* A window's view changed: laid out, and the frame's buttons redrawn. */
static void dw_reshow(struct dirwin *dw)
{
    dw->ltop = dw->lxoff = 0;
    dw_layout(dw);
    list_show_caret(dw);
    InvalidateRect(dw->list, NULL, TRUE);
    if (g_fm) InvalidateRect(g_fm, NULL, FALSE);
}

/* View - Partial Details, 163 by 65: which of the four columns. */
static void partial_dialog(void)
{
    static const struct fmctl c[] = {
        { FM_GRP, "Details",                  4,  4, 111, 55, 100 },
        { FM_CHK, "&Size",                   11, 15, 100,  9, 203 },
        { FM_CHK, "Last &Modification Date", 11, 25, 100,  9, 204 },
        { FM_CHK, "Last Modification &Time", 11, 35, 100,  9, 205 },
        { FM_CHK, "&File Attributes",        11, 45, 100,  9, 206 },
        { FM_DEF, "OK",                     120,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",                 120, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",                  120, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    int sz, dt, tm, at, d;
    HWND dlg;

    if (!dw) return;
    d = dw->details ? dw->details : DET_ALL;
    sz = (d & DET_SIZE) != 0; dt = (d & DET_DATE) != 0;
    tm = (d & DET_TIME) != 0; at = (d & DET_ATTR) != 0;
    g_ncb = 4;
    g_cb[0].id = 203; g_cb[0].val = &sz;
    g_cb[1].id = 204; g_cb[1].val = &dt;
    g_cb[2].id = 205; g_cb[2].val = &tm;
    g_cb[3].id = 206; g_cb[3].val = &at;
    g_cb_help = "partial details";
    dlg = fm_dialog("Partial Details", 163, 65, g_fm, cb_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;
    dw = dw_active();
    if (!dw) return;
    dw->details = (sz ? DET_SIZE : 0) | (dt ? DET_DATE : 0)
                | (tm ? DET_TIME : 0) | (at ? DET_ATTR : 0);
    g_def_details = dw->details;
    dw_reshow(dw);
}

/* View - By File Type, 157 by 102: a name, and which kinds. */
static char g_bt_pat[16];
static int  g_bt_attr;

static const struct { int id, bit; } BT[] = {
    { 101, AT_DIRS }, { 210, AT_PROGS }, { 211, AT_DOCS },
    { 212, AT_OTHER }, { 250, AT_HIDSYS },
};

static BOOL bt_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    unsigned i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 201, g_bt_pat);
        for (i = 0; i < sizeof(BT) / sizeof(BT[0]); i++)
            CheckDlgButton(dlg, BT[i].id, (g_bt_attr & BT[i].bit) ? 1 : 0);
        SetFocus(GetDlgItem(dlg, 201));
        SendDlgItemMessage(dlg, 201, EM_SETSEL, 0, MAKELONG(0, 0x7fff));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 201, g_bt_pat, (int)sizeof(g_bt_pat));
            for (i = 0; i < sizeof(BT) / sizeof(BT[0]); i++) {
                if (IsDlgButtonChecked(dlg, BT[i].id) == 1)
                    g_bt_attr |= BT[i].bit;
                else
                    g_bt_attr &= ~BT[i].bit;
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "file type");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void bytype_dialog(void)
{
    static const struct fmctl c[] = {
        { "STATIC", SS_LEFT, "&Name:",       5,  8,  23, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
                                             34,  6,  65, 12, 201 },
        { FM_GRP, "File Type",               5, 20,  94, 62, 100 },
        { FM_CHK, "&Directories",           10, 31,  60, 12, 101 },
        { FM_CHK, "&Programs",              10, 43,  60, 12, 210 },
        { FM_CHK, "Docu&ments",             10, 55,  60, 12, 211 },
        { FM_CHK, "&Other Files",           10, 67,  60, 12, 212 },
        { FM_CHK, "Show Hidden/&System Files", 5, 85, 100, 12, 250 },
        { FM_DEF, "OK",                    110,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",                110, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",                 110, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    HWND dlg;

    if (!dw) return;
    str_copy(g_bt_pat, dw->pattern, (int)sizeof(g_bt_pat));
    g_bt_attr = dw->attribs;
    dlg = fm_dialog("By File Type", 157, 102, g_fm, bt_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;
    dw = dw_active();
    if (!dw) return;
    if (!g_bt_pat[0]) str_copy(g_bt_pat, "*.*", (int)sizeof(g_bt_pat));
    lower(g_bt_pat);
    str_copy(dw->pattern, g_bt_pat, (int)sizeof(dw->pattern));
    dw->attribs = g_bt_attr;
    str_copy(g_def_pattern, g_bt_pat, (int)sizeof(g_def_pattern));
    g_def_attribs = g_bt_attr;
    dw_go(dw, dw->drive, dw->path);
    dw_reshow(dw);
}

/*
 * **OPTIONS - FONT IS THE COMMON FONT DIALOG**, which the real one also
 * used, with a template of its own adding a Lowercase box. That box is
 * left out here, the font dialog taking no template; LowerCase is read
 * from WINFILE.INI and written back as it was. A row grows to the
 * font's height when that is more than the glyph's sixteen.
 */
static void font_apply(void)
{
    int i;

    if (g_fmfont) { DeleteObject((HGDIOBJ)g_fmfont); g_fmfont = 0; }
    g_rowh = 16;
    g_text_dy = 2;
    /* The system font chosen is no font of the panes' own: the sixteen-
       row cell and its two-pixel offset, as before anything was chosen. */
    if (g_fmlf.lfFaceName[0] && name_cmp(g_fmlf.lfFaceName, FONT_FACE_NAME))
        g_fmfont = CreateFontIndirect(&g_fmlf);
    if (g_fmfont) {
        HDC d = GetDC(0);

        if (d) {
            TEXTMETRIC tm;
            HGDIOBJ was = SelectObject(d, (HGDIOBJ)g_fmfont);

            GetTextMetrics(d, &tm);
            SelectObject(d, was);
            ReleaseDC(0, d);
            if (tm.tmHeight > g_rowh) g_rowh = tm.tmHeight;
            g_text_dy = (g_rowh - tm.tmHeight) / 2;
        }
    }
    for (i = 0; i < MAX_DIRWIN; i++)
        if (g_dw[i].hwnd && g_dw[i].tree) {
            dw_layout(&g_dw[i]);
            InvalidateRect(g_dw[i].tree, NULL, TRUE);
            InvalidateRect(g_dw[i].list, NULL, TRUE);
        }
}

static void font_choose(void)
{
    struct font_choice fc;
    unsigned i;
    char num[12];

    for (i = 0; i < sizeof(fc); i++) ((char *)&fc)[i] = 0;
    fc.flags = CF_SCREENFONTS;
    if (g_fmlf.lfFaceName[0]) {
        fc.lf = g_fmlf;
        fc.flags |= CF_INITTOLOGFONTSTRUCT;
    }
    if (!font_dialog(g_fm, &fc)) return;
    g_fmlf = fc.lf;
    font_apply();
    profile_write(fm_ini(), "Settings", "Face", g_fmlf.lfFaceName);
    put_num(num, 0, (uint32_t)(fc.points10 / 10), (int)sizeof(num));
    profile_write(fm_ini(), "Settings", "Size", num);
    put_num(num, 0, (uint32_t)g_fmlf.lfWeight, (int)sizeof(num));
    profile_write(fm_ini(), "Settings", "FaceWeight", num);
}

/* ---- Search -------------------------------------------------------- */

/*
 * **FILE - SEARCH**, the template 263 by 63, and the window it opens: a
 * directory window with no tree whose entries are every path under the
 * start that matches - files and directories alike - in the order the
 * disk gives them, titled "Search Results: " with the specification.
 * Searching again is what refreshing it does. None found is string 95.
 */
static char g_srch_pat[VFS_MAX_PATH];
static char g_srch_from[VFS_MAX_PATH];

static BOOL srch_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 201, g_srch_pat);
        SetDlgItemText(dlg, 101, g_srch_from);
        CheckDlgButton(dlg, 232, g_srch_sub ? 1 : 0);
        SetFocus(GetDlgItem(dlg, 201));
        SendDlgItemMessage(dlg, 201, EM_SETSEL, 0, MAKELONG(0, 0x7fff));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 201, g_srch_pat, (int)sizeof(g_srch_pat));
            GetDlgItemText(dlg, 101, g_srch_from, (int)sizeof(g_srch_from));
            g_srch_sub = IsDlgButtonChecked(dlg, 232) == 1;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "searching");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

#define SEARCH_MAX 512

static void search_add(struct dirwin *dw, const char *path,
                       const struct vfs_dirent *e)
{
    struct fentry *f;

    if (dw->nent >= SEARCH_MAX) return;
    if (dw->npaths >= dw->cappaths) {
        int cap = dw->cappaths ? dw->cappaths * 2 : 32, i;
        char (*n)[VFS_MAX_PATH] = kalloc((size_t)cap * VFS_MAX_PATH);

        if (!n) return;
        for (i = 0; i < dw->npaths; i++) str_copy(n[i], dw->paths[i], VFS_MAX_PATH);
        if (dw->paths) kfree(dw->paths);
        dw->paths = n;
        dw->cappaths = cap;
    }
    f = list_add(dw);
    if (!f) return;
    str_copy(dw->paths[dw->npaths], path, VFS_MAX_PATH);
    str_copy(f->name, e->name, VFS_NAME_LEN);
    str_copy(f->shown, path, VFS_LONG_LEN);
    lower(f->shown);
    f->attr = e->attr;
    f->sel = 0;
    f->glyph = (uint8_t)glyph_for(e->name, e->attr);
    f->parent = 0;
    f->pi = (int16_t)dw->npaths++;
    f->size = e->size;
    f->mtime = e->mtime;
}

static void search_walk(struct dirwin *dw, const char *dir, const char *pat,
                        int depth)
{
    char names[64][VFS_NAME_LEN];
    uint8_t attrs[64];
    char p[VFS_MAX_PATH];
    struct vfs_dirent e;
    int i, n, base = 0;

    if (depth > 16) return;
    do {
        n = 0;
        for (i = base; n < 64 && vfs_readdir(dir, i, &e) == 0; i++) {
            if (dot_entry(e.name) || (e.attr & VFS_ATTR_VOLUME)) continue;
            path_join(p, (int)sizeof(p), dir, e.name);
            if (vfs_match_dos(pat, e.name)) search_add(dw, p, &e);
            str_copy(names[n], e.name, VFS_NAME_LEN);
            attrs[n++] = e.attr;
        }
        base = i;
        if (dw->subdirs)
            for (i = 0; i < n; i++)
                if (attrs[i] & VFS_ATTR_DIRECTORY) {
                    path_join(p, (int)sizeof(p), dir, names[i]);
                    search_walk(dw, p, pat, depth + 1);
                }
    } while (n == 64);
}

static void search_read(struct dirwin *dw)
{
    char dir[VFS_MAX_PATH], pat[16];
    int k;

    dw->nent = dw->npaths = 0;
    dw->caret = dw->anchor = dw->ltop = dw->lxoff = 0;
    for (k = 0; dw->pattern[k] && k < 15; k++) pat[k] = up(dw->pattern[k]);
    pat[k] = 0;
    dw_full(dw, dir, (int)sizeof(dir));
    search_walk(dw, dir, pat, 0);
    kprintf("fm: search %s for %s found %d\n", dir, pat, dw->nent);
}

static void search_dialog(void)
{
    static const struct fmctl c[] = {
        { "STATIC", SS_LEFT, "&Search For:", 5,  6,  45, 12, 100 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
                                            52,  5, 160, 12, 201 },
        { "STATIC", SS_LEFT, "Start &From:", 5, 21,  45, 12, 100 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
                                            52, 20, 160, 12, 101 },
        { FM_CHK, "S&earch All Subdirectories", 52, 34, 100, 12, 232 },
        { FM_LBL, "",                        5, 50, 200, 12, 104 },
        { FM_DEF, "OK",                    217,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",                217, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",                 217, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active(), *sw;
    char from[VFS_MAX_PATH], pat[VFS_MAX_PATH];
    struct vfs_dirent e;
    HWND dlg;
    int i, slash = -1;

    if (!g_srch_pat[0]) str_copy(g_srch_pat, "*.*", (int)sizeof(g_srch_pat));
    if (dw) dw_full(dw, g_srch_from, (int)sizeof(g_srch_from));
    else str_copy(g_srch_from, "C:\\", (int)sizeof(g_srch_from));
    dlg = fm_dialog("Search", 263, 63, g_fm, srch_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;

    /* A path in Search For carries its own start, as the real one let it. */
    str_copy(pat, g_srch_pat, (int)sizeof(pat));
    str_copy(from, g_srch_from, (int)sizeof(from));
    for (i = 0; pat[i]; i++) if (pat[i] == '\\') slash = i;
    if (slash >= 0) {
        pat[slash] = 0;
        str_copy(from, pat, (int)sizeof(from));
        str_copy(pat, g_srch_pat + slash + 1, (int)sizeof(pat));
    }
    if (dw && !(from[0] && from[1] == ':')) resolve(dw, from, from, (int)sizeof(from));
    if (from[1] != ':') return;
    if (!from[2]) { from[2] = '\\'; from[3] = 0; }
    if (from[3] && vfs_stat(from, &e) != 0) {
        MessageBox(g_fm, "There is no such path.", "Search", MB_OK);
        return;
    }

    sw = dw_new_search(up(from[0]), from + 2, pat);
    if (sw && !sw->nent) {
        MessageBox(g_fm, "Nothing matched.", "Search", MB_OK);
        SendMessage(g_client, WM_MDIDESTROY, (WPARAM)sw->hwnd, 0);
    }
}

/* ---- Connect and Disconnect Network Drive, milestone 42 ------------ */

/* The dialogs are netuse.c's, which a Win16 program's WNetConnectDialog
   reaches too; what is File Manager's is the drive bar and the windows. */
static void net_connect_cmd(void)
{
    char l = netuse_connect_dialog(g_fm);

    if (!l) return;
    fill_combo();
    dw_new(l, "\\");
    combo_follow(l);
    if (g_fm) InvalidateRect(g_fm, NULL, FALSE);
}

static void net_disconnect_cmd(void)
{
    char l = netuse_disconnect_dialog(g_fm);
    int i;

    if (!l) return;
    for (i = 0; i < MAX_DIRWIN; i++)
        if (g_dw[i].hwnd && g_dw[i].drive == l)
            SendMessage(g_client, WM_MDIDESTROY, (WPARAM)g_dw[i].hwnd, 0);
    fill_combo();
    if (g_fm) InvalidateRect(g_fm, NULL, FALSE);
    status_update();
}

/* Share As: the directory the tree has selected, as WfW proposed it. */
static void share_cmd(void)
{
    struct dirwin *dw = dw_active();
    char p[VFS_MAX_PATH];

    if (dw) dw_full(dw, p, sizeof p);
    else { p[0] = 'C'; p[1] = ':'; p[2] = '\\'; p[3] = 0; }
    if (netuse_share_dialog(g_fm, p) == 0) status_update();
}

/* ---- Connect and Disconnect Disk Image ----------------------------- */

/*
 * **THE TWO DIALOGS ARE WfW'S NETWORK ONES WITH AN IMAGE FOR A PATH**:
 * Connect Network Drive was a Drive box, a Path box and Browse, and
 * Disconnect a list of what is connected. Ours, because 3.1 had nothing
 * of the kind to measure - in its shape, at its sizes in dialog units.
 */
#define IMG_DRIVE   201
#define IMG_PATH    202
#define IMG_BROWSE  203
#define IMG_LIST    204

static char g_img_path[VFS_MAX_PATH];
static char g_img_letter;                   /* 0: the letter it would get */

static BOOL imgcon_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND combo = GetDlgItem(dlg, IMG_DRIVE);
    int l;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        combo_add(combo, "Next free");
        for (l = 'A'; l <= 'Z'; l++) {
            char t[3];

            if (l == 'C' || vfs_by_letter((char)l)) continue;
            t[0] = (char)l; t[1] = ':'; t[2] = 0;
            combo_add(combo, t);
        }
        combo_select(combo, 0);
        SetDlgItemText(dlg, IMG_PATH, g_img_path);
        SetFocus(GetDlgItem(dlg, IMG_PATH));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IMG_BROWSE) {
            char pick[VFS_MAX_PATH];

            GetDlgItemText(dlg, IMG_PATH, pick, (int)sizeof(pick));
            if (file_dialog(dlg, "Browse",
                            "Disk Images (*.IMG;*.IMA;*.VFD;*.ISO)\0"
                            "*.IMG;*.IMA;*.VFD;*.ISO\0"
                            "All Files (*.*)\0*.*\0",
                            pick, (int)sizeof(pick), 0))
                SetDlgItemText(dlg, IMG_PATH, pick);
            return TRUE;
        }
        if ((int)wp == IDOK) {
            int sel = (int)SendMessage(combo, CB_GETCURSEL, 0, 0), n = 0;

            GetDlgItemText(dlg, IMG_PATH, g_img_path, (int)sizeof(g_img_path));
            g_img_letter = 0;
            for (l = 'A'; sel > 0 && l <= 'Z'; l++) {
                if (l == 'C' || vfs_by_letter((char)l)) continue;
                if (++n == sel) { g_img_letter = (char)l; break; }
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "disk images");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/* Mount `path` - on `letter`, or wherever it goes - and open a window on
   it; or say why not. The double click and Connect both come here. */
static void img_connect(const char *path, char letter)
{
    char got = 0, ip[VFS_MAX_PATH], l;
    int k, err;
    const char *why;

    for (k = 0; img_at(k, &l, ip, (int)sizeof ip); k++)
        if (!name_cmp(ip, path)) got = l;
    err = got ? 0 : img_mount(path, letter, &got);
    if (err == 0) {
        fill_combo();
        dw_new(got, "\\");
        combo_follow(got);
        if (g_fm) InvalidateRect(g_fm, NULL, FALSE);
        return;
    }
    why = err == -1 ? "Cannot find the disk image file."
        : err == -2 ? "That drive letter is already in use."
        : err == -3 ? "This file is not a disk image File Manager can read."
        : "No more disk images can be connected.";
    MessageBox(g_fm, why, "Connect Disk Image", MB_OK);
}

static void img_connect_dialog(void)
{
    static const struct fmctl c[] = {
        { "STATIC", SS_LEFT, "&Drive:", 6, 8, 30, 10, 100 },
        { "COMBOBOX", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP,
          "", 40, 6, 60, 80, IMG_DRIVE },
        { "STATIC", SS_LEFT, "&Image:", 6, 26, 30, 10, 101 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
          40, 24, 150, 12, IMG_PATH },
        { FM_DEF, "OK",          200,  6,  44, 14, IDOK },
        { FM_BTN, "Cancel",      200, 23,  44, 14, IDCANCEL },
        { FM_BTN, "&Browse...",  200, 43,  44, 14, IMG_BROWSE },
        { FM_BTN, "&Help",       200, 60,  44, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char path[VFS_MAX_PATH];
    HWND dlg;

    /* The image selected in the window, if one is. */
    g_img_path[0] = 0;
    if (dw && dw->focus == 1 && dw->caret < dw->nent && dw->ent[dw->caret].sel
        && !(dw->ent[dw->caret].attr & VFS_ATTR_DIRECTORY)
        && img_is_image(dw->ent[dw->caret].name)) {
        entry_path(dw, dw->caret, path, (int)sizeof(path));
        str_copy(g_img_path, path, (int)sizeof(g_img_path));
    }
    dlg = fm_dialog("Connect Disk Image", 250, 80, g_fm, imgcon_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK || !g_img_path[0]) return;

    /* A bare name is looked for in the directory the window shows. */
    if (dw && !(g_img_path[0] && g_img_path[1] == ':')) {
        resolve(dw, g_img_path, path, (int)sizeof(path));
        str_copy(g_img_path, path, (int)sizeof(g_img_path));
    }
    img_connect(g_img_path, g_img_letter);
}

static BOOL imgdis_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND lb = GetDlgItem(dlg, IMG_LIST);
    char line[VFS_MAX_PATH + 8], path[VFS_MAX_PATH], l;
    int k;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        for (k = 0; img_at(k, &l, path, (int)sizeof path); k++) {
            line[0] = l; line[1] = ':'; line[2] = ' '; line[3] = ' ';
            str_copy(line + 4, path, (int)sizeof(line) - 4);
            listbox_add(lb, line);
        }
        SendMessage(lb, LB_SETCURSEL, 0, 0);
        SetFocus(lb);
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK
            || (LOWORD(wp) == IMG_LIST && HIWORD(lp) == LBN_DBLCLK)) {
            int sel = (int)SendMessage(lb, LB_GETCURSEL, 0, 0);

            g_img_letter = 0;
            if (sel >= 0 && img_at(sel, &l, NULL, 0)) g_img_letter = l;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "disk images");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void img_disconnect_dialog(void)
{
    static const struct fmctl c[] = {
        { "STATIC", SS_LEFT, "&Disk Image:", 6, 6, 80, 10, 100 },
        { "LISTBOX", LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, "",
          6, 17, 186, 60, IMG_LIST },
        { FM_DEF, "OK",          200,  6,  44, 14, IDOK },
        { FM_BTN, "Cancel",      200, 23,  44, 14, IDCANCEL },
        { FM_BTN, "&Help",       200, 43,  44, 14, DEL_HELP },
    };
    HWND dlg;
    int i, rc;

    dlg = fm_dialog("Disconnect Disk Image", 250, 82, g_fm, imgdis_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK || !g_img_letter) return;

    rc = img_unmount(g_img_letter);
    if (rc == -2) {
        MessageBox(g_fm, "A file on that drive is open. Close it and try "
                   "again.", "Disconnect Disk Image", MB_OK);
        return;
    }
    if (rc != 0) return;

    /* Its windows go with it, as a drive that is gone has nothing to
       show; then the drive box and the drive bar. */
    for (i = 0; i < MAX_DIRWIN; i++)
        if (g_dw[i].hwnd && g_dw[i].drive == g_img_letter)
            SendMessage(g_client, WM_MDIDESTROY, (WPARAM)g_dw[i].hwnd, 0);
    fill_combo();
    if (g_fm) InvalidateRect(g_fm, NULL, FALSE);
    status_update();
}

/* ---- Associate, Print ---------------------------------------------- */

/*
 * **FILE - ASSOCIATE**, 211 by 96: an extension, and what opens it. The
 * list is the registered file types that open with a command, and
 * (None), string 226; what is chosen or typed goes into WIN.INI's
 * [Extensions] in 3.1's own form, "txt=notepad.exe ^.txt", which is
 * what ShellExecute and the document glyph both read. A program's own
 * extension is refused with string 224's words.
 */
static char g_as_ext[8], g_as_cmd[VFS_MAX_PATH];
static char g_as_cls[24][32];
static int  g_as_n;

static void as_fill(HWND dlg)
{
    char key[40], cmd[VFS_MAX_PATH], desc[64], line[VFS_MAX_PATH + 72];
    int i;

    g_as_n = 0;
    SendDlgItemMessage(dlg, 111, LB_RESETCONTENT, 0, 0);
    listbox_add(GetDlgItem(dlg, 111), "(None)");
    for (i = 0; g_as_n < 24 && reg_enum(NULL, i, key, (int)sizeof(key)); i++) {
        char path[96];

        if (key[0] == '.') continue;
        str_copy(path, key, (int)sizeof(path));
        str_cat(path, "\\shell\\open\\command", (int)sizeof(path));
        if (reg_get(path, cmd, (int)sizeof(cmd)) < 0 || !cmd[0]) continue;
        if (reg_get(key, desc, (int)sizeof(desc)) < 0 || !desc[0])
            str_copy(desc, key, (int)sizeof(desc));
        str_copy(line, desc, (int)sizeof(line));
        str_cat(line, " (", (int)sizeof(line));
        str_cat(line, cmd, (int)sizeof(line));
        str_cat(line, ")", (int)sizeof(line));
        str_copy(g_as_cls[g_as_n++], key, 32);
        listbox_add(GetDlgItem(dlg, 111), line);
    }
}

/* The command a list line stands for, without its %1. */
static void as_command_of(int sel, char *out, int max)
{
    char path[96];
    int i, n;

    out[0] = 0;
    if (sel <= 0 || sel > g_as_n) return;
    str_copy(path, g_as_cls[sel - 1], (int)sizeof(path));
    str_cat(path, "\\shell\\open\\command", (int)sizeof(path));
    if (reg_get(path, out, max) < 0) { out[0] = 0; return; }
    for (i = 0; out[i]; i++)
        if (out[i] == '%' && out[i + 1] == '1') {
            n = i;
            while (n > 0 && out[n - 1] == ' ') n--;
            out[n] = 0;
            break;
        }
}

static BOOL as_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG:
        as_fill(dlg);
        SetDlgItemText(dlg, 112, g_as_ext);
        SetDlgItemText(dlg, 113, g_as_cmd[0] ? g_as_cmd : "(None)");
        SendDlgItemMessage(dlg, 111, LB_SETCURSEL, 0, 0);
        SetFocus(GetDlgItem(dlg, 113));
        SendDlgItemMessage(dlg, 113, EM_SETSEL, 0, MAKELONG(0, 0x7fff));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == 111 && HIWORD(lp) == LBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessage(dlg, 111, LB_GETCURSEL, 0, 0);
            char cmd[VFS_MAX_PATH];

            as_command_of(sel, cmd, (int)sizeof(cmd));
            SetDlgItemText(dlg, 113, sel <= 0 ? "(None)" : cmd);
            return TRUE;
        }
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 112, g_as_ext, (int)sizeof(g_as_ext));
            GetDlgItemText(dlg, 113, g_as_cmd, (int)sizeof(g_as_cmd));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == 232) {
            MessageBox(dlg, "Type the program's name in the Associate With "
                       "box.", "Associate", MB_OK);
            return TRUE;
        }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "associating");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void associate_dialog(void)
{
    static const struct fmctl c[] = {
        { "STATIC", SS_LEFT, "&Files with Extension:", 5, 8, 74, 10, 99 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
                                                80,  6,  35, 12, 112 },
        { "STATIC", SS_LEFT, "&Associate With:",  5, 22, 150, 10, 99 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
                                                 5, 32, 148, 12, 113 },
        { "LISTBOX", LBS_NOTIFY | WS_BORDER | WS_VSCROLL | WS_TABSTOP, "",
                                                11, 44, 146, 40, 111 },
        { FM_DEF, "OK",                        165,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",                    165, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Browse...",                165, 43,  40, 14, 232 },
        { FM_BTN, "&Help",                     165, 60,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char line[VFS_MAX_PATH + 16], ext[8];
    HWND dlg;
    int i, k;

    g_as_ext[0] = g_as_cmd[0] = 0;
    if (dw && dw->focus == 1) {
        for (i = 0; i < dw->nent; i++)
            if (dw->ent[i].sel && !dw->ent[i].parent) {
                str_copy(g_as_ext, extension(dw->ent[i].name),
                         (int)sizeof(g_as_ext));
                break;
            }
    }
    lower(g_as_ext);
    if (g_as_ext[0]) {
        profile_get(w16_win_ini(), "Extensions", g_as_ext, "", line,
                    (int)sizeof(line));
        for (k = 0; line[k] && line[k] != ' '; k++) g_as_cmd[k] = line[k];
        g_as_cmd[k] = 0;
    }
    dlg = fm_dialog("Associate", 211, 96, g_fm, as_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK) return;

    for (i = 0, k = 0; g_as_ext[i] && k < 3; i++)
        if (g_as_ext[i] != '.') ext[k++] = low(g_as_ext[i]);
    ext[k] = 0;
    if (!ext[0]) return;
    if (!name_cmp(ext, "exe") || !name_cmp(ext, "com") || !name_cmp(ext, "bat")
        || !name_cmp(ext, "pif")) {
        str_copy(line, "Files ending in .", (int)sizeof(line));
        str_cat(line, ext, (int)sizeof(line));
        str_cat(line, " are programs themselves, so no other program "
                "opens them.", (int)sizeof(line));
        MessageBox(g_fm, line, "Associate", MB_OK);
        return;
    }
    if (!g_as_cmd[0] || !name_cmp(g_as_cmd, "(None)")) {
        profile_write(w16_win_ini(), "Extensions", ext, NULL);
    } else {
        str_copy(line, g_as_cmd, (int)sizeof(line));
        str_cat(line, " ^.", (int)sizeof(line));
        str_cat(line, ext, (int)sizeof(line));
        profile_write(w16_win_ini(), "Extensions", ext, line);
    }
    kprintf("fm: associated .%s with \"%s\"\n", ext, g_as_cmd);
    refresh_all();
}

/*
 * **FILE - PRINT**, 240 by 63: the selected file, printed by the program
 * its type names under `shell\print\command`, which is how 3.1's File
 * Manager printed. A file whose type has no printing command gets string
 * 118's answer rather than a guess at one.
 */
static char g_pt_file[VFS_MAX_PATH], g_pt_cur[VFS_MAX_PATH + 24];

static BOOL pt_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, 101, g_pt_cur);
        SetDlgItemText(dlg, 102, g_pt_file);
        SetFocus(GetDlgItem(dlg, 102));
        SendDlgItemMessage(dlg, 102, EM_SETSEL, 0, MAKELONG(0, 0x7fff));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 102, g_pt_file, (int)sizeof(g_pt_file));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        if ((int)wp == DEL_HELP) {
            winhelp_request("WINFILE.HLP", HELP_KEY, 0, "printing");
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void print_dialog(void)
{
    static const struct fmctl c[] = {
        { FM_LBL, "",                    3,  6, 193, 10, 101 },
        { "STATIC", SS_LEFT, "&Print:",  3, 20,  23, 10, 100 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, "",
                                        27, 18, 160, 12, 102 },
        { FM_LBL, "",                    3, 36, 190, 10, 104 },
        { FM_DEF, "OK",                197,  6,  40, 14, IDOK },
        { FM_BTN, "Cancel",            197, 23,  40, 14, IDCANCEL },
        { FM_BTN, "&Help",             197, 43,  40, 14, DEL_HELP },
    };
    struct dirwin *dw = dw_active();
    char path[VFS_MAX_PATH], cmd[VFS_MAX_PATH], here[VFS_MAX_PATH];
    HWND dlg;
    int i;

    if (!dw) return;
    dw_full(dw, here, (int)sizeof(here));
    str_copy(g_pt_cur, "Current Directory: ", (int)sizeof(g_pt_cur));
    str_cat(g_pt_cur, here, (int)sizeof(g_pt_cur));
    g_pt_file[0] = 0;
    for (i = 0; i < dw->nent; i++)
        if (dw->ent[i].sel && !dw->ent[i].parent) {
            if (dw->search) entry_path(dw, i, g_pt_file, (int)sizeof(g_pt_file));
            else str_copy(g_pt_file, dw->ent[i].name, (int)sizeof(g_pt_file));
            break;
        }
    dlg = fm_dialog("Print", 240, 63, g_fm, pt_proc, c,
                    (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg || dlg_run(dlg, 0) != IDOK || !g_pt_file[0]) return;

    resolve(dw, g_pt_file, path, (int)sizeof(path));
    if (!shell_find_command(path, "print", cmd, (int)sizeof(cmd))) {
        MessageBox(g_fm, "No program is set up to print this kind "
                   "of file.\n\nOpen it in the program that made it, "
                   "and print it from there.",
                   "Cannot Print File", MB_OK);
        return;
    }
    if (ShellExecuteA(g_fm, "print", path, NULL, NULL, SW_SHOWMINIMIZED) <= 32)
        MessageBox(g_fm, "The file could not be printed.\n\nCheck that "
                   "a printer is set up and chosen as the default.",
                   "Cannot Print File", MB_OK);
}

/* ---- Saving and reading the windows -------------------------------- */

static int parse_ints(const char *s, int *v, int n, const char **rest)
{
    int k = 0;

    while (k < n) {
        int neg = 0, x = 0, any = 0;

        while (*s == ' ') s++;
        if (*s == '-') { neg = 1; s++; }
        while (*s >= '0' && *s <= '9') { x = x * 10 + (*s++ - '0'); any = 1; }
        v[k++] = any ? (neg ? -x : x) : 0;
        while (*s == ' ') s++;
        if (*s != ',') break;
        s++;
    }
    if (rest) *rest = s;
    return k;
}

static int put_int(char *out, int at, int v, int max)
{
    if (v < 0) { at = put_str(out, at, "-", max); v = -v; }
    return put_num(out, at, (uint32_t)v, max);
}

/*
 * **THE WINDOWS GO AT EXIT, IN THE FORM THE REAL ONE WROTE.** Measured
 * by seeding its WINFILE.INI and reading back what it saved:
 *
 *   Window=x,y,cx,cy, , ,show
 *   dirN=left,top,right,bottom,iconx,icony,show,view,sort,types,split,
 *        C:\PATH\*.*
 *
 * the directory rectangle in the workspace's coordinates, view the
 * DET_ flags, sort the View menu's ids 201 to 204 (name, type, size,
 * date) and types the AT_ flags. **Tree Only and Directory Only are a
 * split at the right edge and at nought** - a reading, there being no
 * other field for them.
 */
static void save_settings(void)
{
    HWND kids[MAX_DIRWIN * 2];
    char t[VFS_MAX_PATH + 96], key[8];
    RECT r;
    int i, n, at, k = 0;

    if (!g_fm || !g_save) return;

    GetWindowRect(g_fm, &r);
    at = put_int(t, 0, r.left, (int)sizeof(t));
    at = put_str(t, at, ",", (int)sizeof(t));
    at = put_int(t, at, r.top, (int)sizeof(t));
    at = put_str(t, at, ",", (int)sizeof(t));
    at = put_int(t, at, r.right - r.left, (int)sizeof(t));
    at = put_str(t, at, ",", (int)sizeof(t));
    at = put_int(t, at, r.bottom - r.top, (int)sizeof(t));
    at = put_str(t, at, ", , ,", (int)sizeof(t));
    put_int(t, at, IsZoomed(g_fm) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL,
            (int)sizeof(t));
    profile_write(fm_ini(), "Settings", "Window", t);

    n = g_client ? win_children(g_client, kids, (int)(sizeof(kids) / sizeof(kids[0]))) : 0;
    for (i = 0; i < n; i++) {
        struct dirwin *dw = dw_of(kids[i]);
        POINT a, b;
        RECT cr;
        int split, show;

        if (!dw || dw->search) continue;
        GetWindowRect(dw->hwnd, &r);
        if (IsIconic(dw->hwnd) || IsZoomed(dw->hwnd)) {
            /* The rectangle it will be restored to, which GetWindowRect
               does not say; the workspace corner when nothing does. */
            r.left = 0; r.top = 0; r.right = 400; r.bottom = 250;
            a.x = 0; a.y = 0; ClientToScreen(g_client, &a);
            r.left += a.x; r.right += a.x; r.top += a.y; r.bottom += a.y;
        }
        a.x = r.left; a.y = r.top; b.x = r.right; b.y = r.bottom;
        ScreenToClient(g_client, &a);
        ScreenToClient(g_client, &b);
        show = IsIconic(dw->hwnd) ? SW_SHOWMINIMIZED
             : IsZoomed(dw->hwnd) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        GetClientRect(dw->hwnd, &cr);
        split = dw->view == VIEW_TREE ? cr.right : dw->view == VIEW_DIR
              ? 0 : dw->split;

        at = put_int(t, 0, a.x, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, a.y, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, b.x, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, b.y, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, a.x, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, a.y, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, show, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, dw->details, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, 201 + dw->sort, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, dw->attribs, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        at = put_int(t, at, split, (int)sizeof(t));
        at = put_str(t, at, ",", (int)sizeof(t));
        {
            char dr[3];

            dr[0] = dw->drive; dr[1] = ':'; dr[2] = 0;
            at = put_str(t, at, dr, (int)sizeof(t));
        }
        at = put_str(t, at, dw->path, (int)sizeof(t));
        if (!dw_is_root(dw)) at = put_str(t, at, "\\", (int)sizeof(t));
        put_str(t, at, dw->pattern, (int)sizeof(t));

        at = put_str(key, 0, "dir", (int)sizeof(key));
        put_num(key, at, (uint32_t)++k, (int)sizeof(key));
        profile_write(fm_ini(), "Settings", key, t);
    }
    /* The windows that no longer exist go from the file too. */
    for (i = k + 1; i <= MAX_DIRWIN; i++) {
        at = put_str(key, 0, "dir", (int)sizeof(key));
        put_num(key, at, (uint32_t)i, (int)sizeof(key));
        profile_write(fm_ini(), "Settings", key, NULL);
    }
    kprintf("fm: settings saved, %d directory window(s)\n", k);
}

/* The options, before the frame is made. */
static void load_options(void)
{
    char face[LF_FACESIZE];
    int size;

    g_toolbar   = ini_int("ToolBar", 1) != 0;
    g_drivebar  = ini_int("DriveBar", 1) != 0;
    g_statusbar = ini_int("StatusBar", 1) != 0;
    g_minuse    = ini_int("MinOnRun", 0) != 0;
    g_save      = ini_int("Save Settings", 1) != 0;
    g_conf_del     = ini_int("ConfirmDelete", 1) != 0;
    g_conf_subdel  = ini_int("ConfirmSubDel", 1) != 0;
    g_conf_replace = ini_int("ConfirmReplace", 1) != 0;
    g_conf_mouse   = ini_int("ConfirmMouse", 1) != 0;
    g_conf_disk    = ini_int("ConfirmFormat", 1) != 0;
    g_lower        = ini_int("LowerCase", 1) != 0;

    profile_get(fm_ini(), "Settings", "Face", "", face, (int)sizeof(face));
    size = ini_int("Size", 0);
    if (face[0] && size > 0) {
        unsigned i;

        for (i = 0; i < sizeof(g_fmlf); i++) ((char *)&g_fmlf)[i] = 0;
        str_copy(g_fmlf.lfFaceName, face, LF_FACESIZE);
        g_fmlf.lfHeight = (int16_t)-(size * 96 / 72);
        g_fmlf.lfWeight = (int16_t)ini_int("FaceWeight", 400);
        font_apply();
    }
}

/* One dirN line made into a window, or 0 if there is none. */
static int load_window(int n)
{
    char key[8], line[VFS_MAX_PATH + 96], path[VFS_MAX_PATH], pat[16];
    const char *rest;
    struct dirwin *dw;
    int v[11], at, i, slash = -1;

    at = put_str(key, 0, "dir", (int)sizeof(key));
    put_num(key, at, (uint32_t)n, (int)sizeof(key));
    profile_get(fm_ini(), "Settings", key, "", line, (int)sizeof(line));
    if (!line[0] || parse_ints(line, v, 11, &rest) < 11) return 0;
    if (rest[0] < 'A' || rest[1] != ':') return 0;

    str_copy(path, rest, (int)sizeof(path));
    for (i = 0; path[i]; i++) if (path[i] == '\\') slash = i;
    if (slash < 2) return 0;
    str_copy(pat, path + slash + 1, (int)sizeof(pat));
    path[slash > 2 ? slash : 3] = 0;
    if (!vfs_by_letter(up(path[0]))) return 0;
    {
        struct vfs_dirent e;
        if (path[3] && vfs_stat(path, &e) != 0) { path[2] = '\\'; path[3] = 0; }
    }

    g_def_details = v[7] & DET_ALL;
    g_def_sort = (v[8] >= 201 && v[8] <= 204) ? v[8] - 201 : SORT_NAME;
    g_def_attribs = v[9] ? v[9] : AT_DEFAULT;
    str_copy(g_def_pattern, pat[0] ? pat : "*.*", (int)sizeof(g_def_pattern));
    dw = dw_new(up(path[0]), path + 2);
    if (!dw) return 0;
    if (v[2] > v[0] && v[3] > v[1])
        MoveWindow(dw->hwnd, v[0], v[1], v[2] - v[0], v[3] - v[1], TRUE);
    {
        RECT cr;

        GetClientRect(dw->hwnd, &cr);
        if (v[10] <= 0)                       dw->view = VIEW_DIR;
        else if (v[10] >= cr.right - SPLIT_W) dw->view = VIEW_TREE;
        else { dw->view = VIEW_BOTH; dw->split = v[10]; }
    }
    dw_layout(dw);
    if (v[6] == SW_SHOWMINIMIZED) ShowWindow(dw->hwnd, SW_MINIMIZE);
    else if (v[6] == SW_SHOWMAXIMIZED) ShowWindow(dw->hwnd, SW_SHOWMAXIMIZED);
    return 1;
}

/* ---- dragging ------------------------------------------------------- */

/*
 * **A FILE DRAGGED IS MOVED ON ITS OWN DRIVE AND COPIED TO ANOTHER**,
 * Ctrl making it a copy and Alt a move, which is 3.1's rule. It may be
 * dropped on a folder in a list, on a node of a tree, on a drive on the
 * drive bar, or on a window's contents, which means that window's
 * directory - and it is asked about first, with WINFILE.EXE's own
 * strings 121 and 122 in a box captioned Confirm Mouse Operation.
 *
 * The pointer does not change while it is dragged: the real one drew a
 * page, with a plus for a copy, and that is artwork nobody has drawn.
 */
static int drop_target(char *out, int max, POINT p)
{
    HWND h = WindowFromPoint(p);
    struct dirwin *t = dw_of(h);
    POINT c = p;
    int i;

    if (h && h == g_fm) {
        int top = band_top_drives();
        ScreenToClient(g_fm, &c);
        if (!g_drivebar || c.y < top || c.y >= top + DRIVEBAR_H) return 0;
        for (i = 0; nth_drive(i); i++)
            if (c.x >= drive_slot_x(i) - 3 && c.x < drive_slot_x(i) - 3 + DRV_RECT_W) {
                out[0] = nth_drive(i); out[1] = ':'; out[2] = '\\'; out[3] = 0;
                return 1;
            }
        return 0;
    }
    if (!t || t->search) return 0;
    ScreenToClient(h, &c);
    if (h == t->tree) {
        int row = c.y / ROW_H + t->ttop;
        if (row < 0 || row >= t->nnode) return 0;
        tree_path(t, row, out, max);
        return 1;
    }
    if (h == t->list) {
        i = list_hit(t, c.x, c.y);
        dw_full(t, out, max);
        if (i >= 0 && t->ent[i].parent) {
            int n = str_len(out);
            while (n > 3 && out[n - 1] != '\\') n--;
            if (n > 3) n--;
            out[n] = 0;
        } else if (i >= 0 && (t->ent[i].attr & VFS_ATTR_DIRECTORY)
                   && !t->ent[i].sel) {
            path_join(out, max, out, t->ent[i].name);
        }
        return 1;
    }
    return 0;
}

/*
 * What the drag would do where the pointer is, shown on the pointer: a
 * page for one file and two for several, with a plus while it would be a
 * copy - which is Ctrl, or another drive without Alt, drag_drop's rule.
 */
static void drag_cursor(struct dirwin *dw, POINT p)
{
    char dest[VFS_MAX_PATH];
    int copy;

    if (GetKeyState(VK_CONTROL) < 0) copy = 1;
    else if (GetKeyState(VK_MENU) < 0) copy = 0;
    else copy = drop_target(dest, (int)sizeof(dest), p)
                && up(dest[0]) != up(dw->drive);
    cursor_set(cursor_drag(list_nsel(dw) > 1, copy));
}

static void drag_drop(struct dirwin *dw, POINT p)
{
    char dest[VFS_MAX_PATH], from[VFS_MAX_PATH * 2], here[VFS_MAX_PATH];
    char q[VFS_MAX_PATH + 96];
    int kind;

    if (!drop_target(dest, (int)sizeof(dest), p)) return;
    dw_full(dw, here, (int)sizeof(here));
    if (!name_cmp(dest, here)) return;
    selection_text(dw, from, (int)sizeof(from));
    if (!from[0]) return;

    if (GetKeyState(VK_CONTROL) < 0) kind = OP_COPY;
    else if (GetKeyState(VK_MENU) < 0) kind = OP_MOVE;
    else kind = up(dest[0]) == up(dw->drive) ? OP_MOVE : OP_COPY;

    str_copy(q, kind == OP_COPY
                ? "Copy everything selected "
                  "into "
                : "Move everything selected "
                  "into ", (int)sizeof(q));
    str_cat(q, dest, (int)sizeof(q));
    str_cat(q, "?", (int)sizeof(q));
    if (g_conf_mouse
        && MessageBox(g_fm, q, "Confirm Mouse Operation", MB_YESNO) != IDYES)
        return;
    op_run(dw, kind, from, dest);
    refresh_all();
}

/* ------------------------------------------------------------------ */
/* The frame                                                          */
/* ------------------------------------------------------------------ */

static void about_box(void)
{
    MessageBox(g_fm,
               "Mullion File Manager\r\n"
               "Reading a real volume through the VFS, with long names "
               "shown because a filename is data rather than chrome.",
               "About File Manager", MB_OK);
}

static void set_check(HMENU bar, UINT id, int on)
{
    menu_set_state(bar, id, (UINT)(on ? MF_CHECKED : MF_UNCHECKED), MF_CHECKED);
}

static void set_grey(HMENU bar, UINT id, int on)
{
    menu_set_state(bar, id, (UINT)(on ? MF_ENABLED : MF_GRAYED),
                   MF_GRAYED | MF_DISABLED);
}

static void fill_combo(void)
{
    int letter;

    if (!g_combo) return;
    SendMessage(g_combo, CB_RESETCONTENT, 0, 0);
    for (letter = 'A'; letter <= 'Z'; letter++) {
        struct vfs_mount *m = vfs_by_letter((char)letter);
        char t[104], unc[96];
        int at;

        if (!m) continue;
        t[0] = (char)letter; t[1] = ':'; t[2] = 0;
        if (m->kind == VFS_KIND_NET
            && smb_connection((char)letter, unc, (int)sizeof unc) > 0) {
            at = put_str(t, 2, " ", (int)sizeof(t));
            put_str(t, at, unc, (int)sizeof(t));
        } else if (m->label[0]) {
            at = put_str(t, 2, " [", (int)sizeof(t));
            at = put_str(t, at, m->label, (int)sizeof(t));
            put_str(t, at, "]", (int)sizeof(t));
        }
        combo_add(g_combo, t);
    }
    if (dw_active()) combo_follow(dw_active()->drive);
}

/* The combo shows the drive of the window that is active. */
static void combo_follow(char drive)
{
    int i, n = 0;

    for (i = 'A'; g_combo && i <= 'Z'; i++) {
        if (!vfs_by_letter((char)i)) continue;
        if (i == drive) { combo_select(g_combo, n); break; }
        n++;
    }
}

/* The n-th volume's letter, as the drive bar and the combo count them. */
static char nth_drive(int n)
{
    int letter;

    for (letter = 'A'; letter <= 'Z'; letter++) {
        if (!vfs_by_letter((char)letter)) continue;
        if (!n--) return (char)letter;
    }
    return 0;
}

static void set_drive(char letter)
{
    struct dirwin *dw = dw_active();

    if (!letter) return;
    if (!dw) { dw_new(letter, "\\"); return; }
    if (letter != dw->drive) dw_go(dw, letter, "\\");
    InvalidateRect(g_fm, NULL, FALSE);
}

static LRESULT fm_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    RECT c;
    struct dirwin *dw;

    switch (msg) {
    case WM_CREATE:
        read_intl();
        return 0;

    case WM_SIZE:
        frame_layout();
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        if (!hdc) return 0;
        GetClientRect(hwnd, &c);
        if (g_toolbar) paint_toolbar(hdc, &c);
        if (g_drivebar) paint_drivebar(hdc, &c);
        if (g_statusbar) paint_status(hdc, &c);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int mx = (int)(int16_t)LOWORD(lp);
        int my = (int)(int16_t)HIWORD(lp);
        int top = band_top_drives(), i;

        if (g_toolbar && my < TOOLBAR_H) {
            for (i = 0; i < TB_N; i++)
                if (mx >= tb_x(i) && mx < tb_x(i) + TB_W
                    && my >= TB_Y && my < TB_Y + TB_H) {
                    g_tb_pressed = i;
                    InvalidateRect(hwnd, NULL, FALSE);
                    UpdateWindow(hwnd);
                    g_tb_pressed = -1;
                    SendMessage(hwnd, WM_COMMAND, (WPARAM)TB[i].cmd, 0);
                    return 0;
                }
            return 0;
        }
        if (g_drivebar && my >= top && my < top + DRIVEBAR_H) {
            for (i = 0; nth_drive(i); i++)
                if (mx >= drive_slot_x(i) - 3
                    && mx < drive_slot_x(i) - 3 + DRV_RECT_W) {
                    /* A double click opens the drive in a new window,
                       which is what the real one's drive bar did. */
                    if (msg == WM_LBUTTONDBLCLK) dw_new(nth_drive(i), "\\");
                    else set_drive(nth_drive(i));
                    return 0;
                }
        }
        return 0;
    }

    case WM_MENUSELECT:
        menu_help(wp, lp);
        return 0;

    case WM_INITMENU: {
        HMENU bar = GetMenu(hwnd);
        int have, view, det, sort;

        dw = dw_active();
        if (!bar) return 0;
        have = dw && (dw->focus == 0 ? !dw_is_root(dw) : list_nsel(dw) > 0);
        view = dw ? dw->view : g_def_view;
        det  = dw ? dw->details : g_def_details;
        sort = dw ? dw->sort : g_def_sort;

        set_grey(bar, IDM_OPEN, dw != NULL);
        set_grey(bar, IDM_DELETE, have);
        set_grey(bar, IDM_MOVE, have);
        set_grey(bar, IDM_COPY, have);
        set_grey(bar, IDM_RENAME, have);
        set_grey(bar, IDM_PRINT, dw && dw->focus == 1 && list_nsel(dw) == 1
                 && !(dw->ent[dw->caret].attr & VFS_ATTR_DIRECTORY)
                 && dw->ent[dw->caret].sel);
        set_grey(bar, IDM_VPARTIAL, dw != NULL);
        set_grey(bar, IDM_VBYTYPE, dw && !dw->search);
        set_grey(bar, IDM_VBOTH, !dw || !dw->search);
        set_grey(bar, IDM_VTREE, !dw || !dw->search);
        set_grey(bar, IDM_PROPS, dw && dw->focus == 1 && list_nsel(dw) > 0);
        set_grey(bar, IDM_MKDIR, dw != NULL);
        set_grey(bar, IDM_DIMGDIS, img_at(0, NULL, NULL, 0));
        set_grey(bar, IDM_SELFILES, dw != NULL);
        set_grey(bar, IDM_TEXP1, dw && dw->view != VIEW_DIR);
        set_grey(bar, IDM_TEXPB, dw && dw->view != VIEW_DIR);
        set_grey(bar, IDM_TEXPA, dw && dw->view != VIEW_DIR);
        set_grey(bar, IDM_TCOLL, dw && dw->view != VIEW_DIR);
        set_grey(bar, IDM_VSPLIT, dw && view == VIEW_BOTH);

        set_check(bar, IDM_VBOTH, view == VIEW_BOTH);
        set_check(bar, IDM_VTREE, view == VIEW_TREE);
        set_check(bar, IDM_VDIR,  view == VIEW_DIR);
        set_check(bar, IDM_VNAME, !det);
        set_check(bar, IDM_VDETAILS, det == DET_ALL);
        set_check(bar, IDM_VPARTIAL, det && det != DET_ALL);
        set_check(bar, IDM_VSNAME, sort == SORT_NAME);
        set_check(bar, IDM_VSTYPE, sort == SORT_TYPE);
        set_check(bar, IDM_VSSIZE, sort == SORT_SIZE);
        set_check(bar, IDM_VSDATE, sort == SORT_DATE);
        set_check(bar, IDM_OTOOLBAR, g_toolbar);
        set_check(bar, IDM_ODRIVEBAR, g_drivebar);
        set_check(bar, IDM_OSTATUS, g_statusbar);
        set_check(bar, IDM_OMINUSE, g_minuse);
        set_check(bar, IDM_OSAVE, g_save);
        return 0;
    }

    case WM_COMMAND:
        dw = dw_active();

        if (wp == ID_COMBO) {
            if (HIWORD(lp) == CBN_SELCHANGE)
                set_drive(nth_drive(combo_cursel(g_combo)));
            return 0;
        }
        if (wp >= IDM_DRIVE0 && wp < IDM_DRIVE0 + 26) {
            set_drive((char)('C' + (wp - IDM_DRIVE0)));
            return 0;
        }
        if (wp >= IDM_CHILD0)
            return DefFrameProc(hwnd, g_client, msg, wp, lp);

        switch (wp) {
        case IDM_OPEN:
            if (!dw) return 0;
            if (dw->focus == 0) tree_toggle(dw, dw->tsel);
            else list_open(dw, dw->caret);
            return 0;

        case IDM_DELETE:
            delete_dialog();
            return 0;
        case IDM_MOVE:     op_dialog(OP_MOVE); return 0;
        case IDM_COPY:     op_dialog(OP_COPY); return 0;
        case IDM_RENAME:   op_dialog(OP_RENAME); return 0;
        case IDM_PROPS:    props_dialog(); return 0;
        case IDM_MKDIR:    mkdir_dialog(); return 0;
        case IDM_RUN:      run_dialog(); return 0;
        case IDM_DIMGCON:  img_connect_dialog(); return 0;
        case IDM_DIMGDIS:  img_disconnect_dialog(); return 0;
        case IDM_NETCON:   net_connect_cmd(); return 0;
        case IDM_NETDIS:   net_disconnect_cmd(); return 0;
        case IDM_SHARE:    share_cmd(); return 0;
        case IDM_STOPSHARE:
            if (netuse_stop_share_dialog(g_fm) == 0) status_update();
            return 0;
        case IDM_SELFILES: select_dialog(); return 0;
        case IDM_PRINT:    print_dialog(); return 0;
        case IDM_ASSOC:    associate_dialog(); return 0;
        case IDM_SEARCH:   search_dialog(); return 0;
        case IDM_VPARTIAL: partial_dialog(); return 0;
        case IDM_VBYTYPE:  bytype_dialog(); return 0;
        case IDM_OCONF:    confirm_dialog(); return 0;
        case IDM_OFONT:    font_choose(); return 0;
        case IDM_OSAVE:
            g_save = !g_save;
            ini_bool("Save Settings", g_save);
            return 0;

        case IDM_EXIT:
            DestroyWindow(hwnd);
            return 0;

        case IDM_TEXP1:
            if (dw) tree_toggle(dw, dw->node[dw->tsel].expanded ? -1 : dw->tsel);
            return 0;
        case IDM_TEXPB:
            if (dw) {
                tree_expand_all(dw, dw->tsel);
                tree_rescroll(dw);
                InvalidateRect(dw->tree, NULL, TRUE);
            }
            return 0;
        case IDM_TEXPA:
            if (dw) {
                tree_expand_all(dw, 0);
                tree_rescroll(dw);
                InvalidateRect(dw->tree, NULL, TRUE);
            }
            return 0;
        case IDM_TCOLL:
            if (dw) tree_toggle(dw, dw->node[dw->tsel].expanded ? dw->tsel : -1);
            return 0;

        case IDM_VBOTH: case IDM_VTREE: case IDM_VDIR:
            if (!dw) return 0;
            dw->view = wp == IDM_VBOTH ? VIEW_BOTH
                     : wp == IDM_VTREE ? VIEW_TREE : VIEW_DIR;
            g_def_view = dw->view;
            dw_layout(dw);
            dw_focus(dw, dw->focus);
            return 0;

        case IDM_VSPLIT:
            if (dw && dw->view == VIEW_BOTH) {
                POINT p;
                p.x = (int16_t)(dw->split + SPLIT_W / 2);
                p.y = 20;
                ClientToScreen(dw->hwnd, &p);
                W16SetCursorPos(p.x, p.y);
                g_split_drag = 1;
                g_split_at = dw->split;
                SetCapture(dw->hwnd);
                split_xor(dw, g_split_at);
            }
            return 0;

        case IDM_VNAME: case IDM_VDETAILS:
            if (!dw) return 0;
            dw->details = wp == IDM_VDETAILS ? DET_ALL : 0;
            g_def_details = dw->details;
            dw->ltop = dw->lxoff = 0;
            dw_layout(dw);
            list_show_caret(dw);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        case IDM_VSNAME: case IDM_VSTYPE: case IDM_VSSIZE: case IDM_VSDATE:
            if (!dw) return 0;
            dw->sort = wp == IDM_VSNAME ? SORT_NAME : wp == IDM_VSTYPE
                     ? SORT_TYPE : wp == IDM_VSSIZE ? SORT_SIZE : SORT_DATE;
            g_def_sort = dw->sort;
            list_sort(dw);
            InvalidateRect(dw->list, NULL, TRUE);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        /* Written the moment they change, which is what the real one
           was measured doing. */
        case IDM_OTOOLBAR:
            g_toolbar = !g_toolbar;
            ini_bool("ToolBar", g_toolbar);
            frame_layout();
            return 0;
        case IDM_ODRIVEBAR:
            g_drivebar = !g_drivebar;
            ini_bool("DriveBar", g_drivebar);
            frame_layout();
            return 0;
        case IDM_OSTATUS:
            g_statusbar = !g_statusbar;
            ini_bool("StatusBar", g_statusbar);
            frame_layout();
            return 0;
        case IDM_OMINUSE:
            g_minuse = !g_minuse;
            ini_bool("MinOnRun", g_minuse);
            return 0;

        case IDM_WNEW:
            if (dw) dw_new(dw->drive, dw->path);
            else dw_new(nth_drive(0), "\\");
            return 0;
        case IDM_WCASCADE: SendMessage(g_client, WM_MDICASCADE, 0, 0); return 0;
        case IDM_WTILEH:
            SendMessage(g_client, WM_MDITILE, MDITILE_HORIZONTAL, 0);
            return 0;
        case IDM_WTILEV:
            SendMessage(g_client, WM_MDITILE, MDITILE_VERTICAL, 0);
            return 0;
        case IDM_WARRANGE: SendMessage(g_client, WM_MDIICONARRANGE, 0, 0); return 0;

        case IDM_WREFRESH:
            read_intl();
            fill_combo();
            if (dw) {
                dw->nnode = 0;
                dw_go(dw, dw->drive, dw->path);
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        case IDM_HCONT:
            winhelp_request("WINFILE.HLP", HELP_INDEX, 0, NULL);
            return 0;
        case IDM_HSEARCH:
            winhelp_request("WINFILE.HLP", HELP_PARTIALKEY, 0, "");
            return 0;
        case IDM_HUSE:
            winhelp_request("WINFILE.HLP", HELP_HELPONHELP, 0, NULL);
            return 0;
        case IDM_HABOUT:
            about_box();
            return 0;

        default:
            return DefFrameProc(hwnd, g_client, msg, wp, lp);
        }

    case WM_DESTROY:
        save_settings();
        g_fm = 0;
        g_client = 0;
        g_combo = 0;
        kprintf("fm: closed\n");
        return 0;

    default:
        break;
    }
    return DefFrameProc(hwnd, g_client, msg, wp, lp);
}

/* ------------------------------------------------------------------ */

static HMENU build_menu(void)
{
    HMENU bar  = CreateMenu();
    HMENU file = CreatePopupMenu();
    HMENU disk = CreatePopupMenu();
    HMENU tree = CreatePopupMenu();
    HMENU view = CreatePopupMenu();
    HMENU opts = CreatePopupMenu();
    HMENU wind = CreatePopupMenu();
    HMENU help = CreatePopupMenu();

    /*
     * **GREYED HERE MEANS "THIS SHELL CANNOT DO IT AT ALL"**: the Disk
     * menu, which writes whole disks, and Customize Toolbar, which is
     * COMMCTRL's. What needs a selection greys in WM_INITMENU.
     */
    AppendMenu(file, MF_STRING, IDM_OPEN,                 "&Open\tEnter");
    AppendMenu(file, MF_STRING, IDM_MOVE,     "&Move...\tF7");
    AppendMenu(file, MF_STRING, IDM_COPY,     "&Copy...\tF8");
    AppendMenu(file, MF_STRING, IDM_DELETE,               "&Delete...\tDel");
    AppendMenu(file, MF_STRING, IDM_RENAME,   "Re&name...");
    AppendMenu(file, MF_STRING, IDM_PROPS, "Proper&ties...\tAlt+Enter");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_RUN,      "&Run...");
    AppendMenu(file, MF_STRING, IDM_PRINT,    "&Print...");
    AppendMenu(file, MF_STRING, IDM_ASSOC,    "&Associate...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_MKDIR, "Cr&eate Directory...");
    AppendMenu(file, MF_STRING, IDM_SEARCH,   "Searc&h...");
    AppendMenu(file, MF_STRING, IDM_SELFILES, "&Select Files...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_EXIT,                 "E&xit");

    /* Every item on the Disk menu writes a whole disk, so they stay
       greyed; the drive bar and the combo are how a drive is chosen. */
    AppendMenu(disk, MF_STRING | MF_GRAYED, IDM_DCOPY,   "&Copy Disk...");
    AppendMenu(disk, MF_STRING | MF_GRAYED, IDM_DLABEL,  "&Label Disk...");
    AppendMenu(disk, MF_SEPARATOR, 0, NULL);
    AppendMenu(disk, MF_STRING | MF_GRAYED, IDM_DFORMAT, "&Format Disk...");
    AppendMenu(disk, MF_STRING | MF_GRAYED, IDM_DSYS,
               "&Make System Disk...");
    /*
     * **WfW's NETWORK ITEMS, WHERE WfW PUT THEM**: WINFILE.EXE's own
     * resource has none - WfW inserted "Co&nnect Network Drive..." and
     * "D&isconnect Network Drive..." here at run time when there was a
     * network - and since milestone 42 there is one (netuse.c). Milestone
     * 21's disk images had taken their place while there was not, and
     * follow them now with letters of their own. And since milestone 45
     * Share As and Stop Sharing after them, WINFILE.EXE's strings 803
     * and 804, the server being smbsrv.c.
     */
    AppendMenu(disk, MF_SEPARATOR, 0, NULL);
    AppendMenu(disk, MF_STRING, IDM_NETCON, "Co&nnect Network Drive...");
    AppendMenu(disk, MF_STRING, IDM_NETDIS, "D&isconnect Network Drive...");
    AppendMenu(disk, MF_STRING, IDM_SHARE, "Share &As...");
    AppendMenu(disk, MF_STRING, IDM_STOPSHARE, "S&top Sharing...");
    AppendMenu(disk, MF_SEPARATOR, 0, NULL);
    AppendMenu(disk, MF_STRING, IDM_DIMGCON, "Connect &Disk Image...");
    AppendMenu(disk, MF_STRING, IDM_DIMGDIS, "Disconnect Disk Ima&ge...");
    AppendMenu(disk, MF_SEPARATOR, 0, NULL);
    AppendMenu(disk, MF_STRING | MF_GRAYED, IDM_DSELECT, "&Select Drive...");

    AppendMenu(tree, MF_STRING, IDM_TEXP1, "E&xpand One Level\t+");
    AppendMenu(tree, MF_STRING, IDM_TEXPB, "Expand &Branch\t*");
    AppendMenu(tree, MF_STRING, IDM_TEXPA, "Expand &All\tCtrl+*");
    AppendMenu(tree, MF_STRING, IDM_TCOLL, "&Collapse Branch\t-");
    AppendMenu(tree, MF_SEPARATOR, 0, NULL);
    AppendMenu(tree, MF_STRING | MF_GRAYED, IDM_TINDIC,
               "&Indicate Expandable Branches");

    AppendMenu(view, MF_STRING, IDM_VBOTH, "T&ree and Directory");
    AppendMenu(view, MF_STRING, IDM_VTREE, "Tr&ee Only");
    AppendMenu(view, MF_STRING, IDM_VDIR,  "Directory &Only");
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    AppendMenu(view, MF_STRING, IDM_VSPLIT, "Sp&lit");
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    AppendMenu(view, MF_STRING, IDM_VNAME,    "&Name");
    AppendMenu(view, MF_STRING, IDM_VDETAILS, "&All File Details");
    AppendMenu(view, MF_STRING, IDM_VPARTIAL, "&Partial Details...");
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    AppendMenu(view, MF_STRING, IDM_VSNAME, "&Sort by Name");
    AppendMenu(view, MF_STRING, IDM_VSTYPE, "Sort &by Type");
    AppendMenu(view, MF_STRING, IDM_VSSIZE, "Sort by Si&ze");
    AppendMenu(view, MF_STRING, IDM_VSDATE, "Sort by &Date");
    AppendMenu(view, MF_SEPARATOR, 0, NULL);
    AppendMenu(view, MF_STRING, IDM_VBYTYPE, "By File &Type...");

    AppendMenu(opts, MF_STRING, IDM_OCONF,   "&Confirmation...");
    AppendMenu(opts, MF_STRING, IDM_OFONT,   "&Font...");
    AppendMenu(opts, MF_STRING | MF_GRAYED, IDM_OCUSTOM,
               "Customize Tool&bar...");
    AppendMenu(opts, MF_SEPARATOR, 0, NULL);
    AppendMenu(opts, MF_STRING, IDM_OTOOLBAR,  "&Toolbar");
    AppendMenu(opts, MF_STRING, IDM_ODRIVEBAR, "&Drivebar");
    AppendMenu(opts, MF_STRING, IDM_OSTATUS,   "&Status Bar");
    AppendMenu(opts, MF_SEPARATOR, 0, NULL);
    AppendMenu(opts, MF_STRING, IDM_OMINUSE, "&Minimize on Use");
    AppendMenu(opts, MF_STRING, IDM_OSAVE, "Save Settings on &Exit");

    AppendMenu(wind, MF_STRING, IDM_WNEW,     "&New Window");
    AppendMenu(wind, MF_STRING, IDM_WCASCADE, "&Cascade\tShift+F5");
    AppendMenu(wind, MF_STRING, IDM_WTILEH,   "Tile &Horizontally");
    AppendMenu(wind, MF_STRING, IDM_WTILEV,   "&Tile Vertically\tShift+F4");
    AppendMenu(wind, MF_STRING, IDM_WARRANGE, "&Arrange Icons");
    AppendMenu(wind, MF_STRING, IDM_WREFRESH, "&Refresh\tF5");

    AppendMenu(help, MF_STRING, IDM_HCONT,   "&Contents");
    AppendMenu(help, MF_STRING, IDM_HSEARCH, "&Search for Help on...");
    AppendMenu(help, MF_STRING, IDM_HUSE,    "&How to Use Help");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, MF_STRING, IDM_HABOUT, "&About File Manager...");

    AppendMenu(bar, MF_POPUP, (UINT)file, "&File");
    AppendMenu(bar, MF_POPUP, (UINT)disk, "&Disk");
    AppendMenu(bar, MF_POPUP, (UINT)tree, "&Tree");
    AppendMenu(bar, MF_POPUP, (UINT)view, "&View");
    AppendMenu(bar, MF_POPUP, (UINT)opts, "&Options");
    AppendMenu(bar, MF_POPUP, (UINT)wind, "&Window");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");

    g_pop[0] = file; g_pop[1] = disk; g_pop[2] = tree; g_pop[3] = view;
    g_pop[4] = opts; g_pop[5] = wind; g_pop[6] = help;
    g_winmenu = wind;
    return bar;
}

void filemgr_open(void)
{
    static int registered;
    WNDCLASS wc;
    char first = 0;
    int i;

    if (g_fm) {
        BringWindowToTop(g_fm);
        SetActiveWindow(g_fm);
        return;
    }

    if (!registered) {
        wc.style         = 0;
        wc.lpfnWndProc   = fm_proc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = 0;
        wc.hIcon         = 0;
        wc.hCursor       = 0;
        wc.hbrBackground = (HBRUSH)GetStockObject(LTGRAY_BRUSH);
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "FmFrame";
        if (!RegisterClass(&wc)) return;

        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = dw_proc;
        wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
        wc.lpszClassName = "FmDirWin";
        if (!RegisterClass(&wc)) return;

        wc.lpfnWndProc   = tree_proc;
        wc.lpszClassName = "FmTree";
        if (!RegisterClass(&wc)) return;

        wc.lpfnWndProc   = list_proc;
        wc.lpszClassName = "FmList";
        if (!RegisterClass(&wc)) return;
        registered = 1;
    }

    for (i = 0; i < MAX_DIRWIN; i++) g_dw[i].hwnd = 0;
    for (first = 'C'; first <= 'Z'; first++)
        if (vfs_by_letter(first)) break;
    if (first > 'Z') first = 'C';

    load_options();
    {
        char line[64];
        int v[4], fx = 40, fy = 40, fcx = 640, fcy = 440;

        profile_get(fm_ini(), "Settings", "Window", "", line, (int)sizeof(line));
        if (line[0] && parse_ints(line, v, 4, NULL) == 4
            && v[2] >= 200 && v[3] >= 150) {
            fx = v[0]; fy = v[1]; fcx = v[2]; fcy = v[3];
        }
        g_fm = CreateWindow("FmFrame", "File Manager",
                            WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                            fx, fy, fcx, fcy, 0, build_menu(), 0, NULL);
    }
    if (!g_fm) return;

    g_client = CreateWindow("MDIClient", "", WS_CHILD | WS_VISIBLE
                            | WS_CLIPCHILDREN, 0, 0, 10, 10, g_fm, (HMENU)1,
                            0, NULL);
    if (g_client) mdi_client_setup(g_client, g_winmenu, IDM_CHILD0);

    g_combo = CreateWindow("COMBOBOX", "", WS_CHILD | WS_VISIBLE
                           | CBS_DROPDOWNLIST | WS_VSCROLL,
                           COMBO_X, COMBO_Y, COMBO_W, COMBO_DROP, g_fm,
                           (HMENU)ID_COMBO, 0, NULL);
    fill_combo();
    combo_select(g_combo, 0);
    frame_layout();

    /* The frame is made active before the window inside it, or the
       child's caption is drawn as though it were not. */
    SetActiveWindow(g_fm);
    {
        int n = 0;

        while (n < MAX_DIRWIN && load_window(n + 1)) n++;
        g_def_attribs = AT_DEFAULT;
        str_copy(g_def_pattern, "*.*", (int)sizeof(g_def_pattern));
        if (!n) dw_new(first, "\\");
    }
}

void filemgr_drives_changed(void);

void filemgr_open_drive(char letter)
{
    filemgr_open();
    if (!g_fm) return;
    filemgr_drives_changed();
    if (vfs_by_letter(letter)) dw_new(letter, "\\");
}

void filemgr_drives_changed(void)
{
    int i;

    if (!g_fm) return;
    kprintf("fm: the drives changed\n");
    for (i = 0; i < MAX_DIRWIN; i++)
        if (g_dw[i].hwnd && !vfs_by_letter(g_dw[i].drive))
            SendMessage(g_client, WM_MDIDESTROY, (WPARAM)g_dw[i].hwnd, 0);
    fill_combo();
    InvalidateRect(g_fm, NULL, FALSE);
    status_update();
}
