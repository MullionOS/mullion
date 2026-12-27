/*
 * menu.c - menus: the bar, the drop-downs, and tracking.
 *
 * A drop-down is not a window here. 3.x drew menus straight onto the screen
 * and put back what was underneath when they closed, which is why a menu
 * could appear over another application without that application knowing.
 * The save-under is a memory DC and two SRCCOPY blits, the same machinery
 * the pointer uses, and it is the reason this needs no window management at
 * all: the menu is pixels, and closing it is arithmetic.
 *
 * A submenu is another popup on a stack: the drop-down that opened it
 * keeps its pixels and its highlighted item, and closing the submenu puts
 * back what its own save-under held. Photoshop 3 is what asked - every
 * filter its plug-ins add is one level down, in Filter's Blur, Distort
 * and the rest - where the shipped desktop has three such items, all in
 * FAXVIEW.EXE, which nothing here runs.
 */

#include "keyboard.h"
#include "taskman.h"
#include "task.h"
#include "user.h"
#include "vk.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "font.h"
#include "fb.h"
#include "cursor.h"
#include "caret.h"
#include "serial.h"
#include "timer.h"
#include "mdi.h"

/*
 * **SIXTY-FOUR, AND THE NUMBER IS MEASURED.** It was 16, which 16.15
 * had already raised once when the second start of a program found it
 * full - and 17.1 filled it again by adding ONE application to the
 * boot. The peak demand on a boot that loads every module and starts
 * the Clock is **17**, so the old table was one short.
 *
 * What that cost is the part worth keeping: the failure appeared three
 * subsystems away as a window with no menu bar, a GetSystemMenu
 * answering zero, and `menu: KEY SELFTEST WRONG, no menus to build
 * on`. None of those names this table. `menu_peak` is reported at the
 * boot checks now, so the next time it moves there is a figure rather
 * than a surprise.
 *
 * Sixty-four rather than 128: a slot is 24 items of 40 bytes, so about
 * a kilobyte each, and 64KB of .bss against a measured peak of 17
 * leaves room for several more applications at once without pretending
 * the table is free.
 *
 * **AND THEN WORD 6 FILLED IT AT STARTUP**, building its nine menus and
 * their popups for itself and then saying "There is not enough memory
 * to display the menus" over a bar of Move and Close. 256 slots of 64
 * items with 64-character text is about a megabyte, on a floor of four
 * gigabytes - "Size is not a constraint", which the person whose
 * project this is said in so many words.
 */
#define MAX_MENUS   256
#define MAX_ITEMS   64

/*
 * Metrics. The item height and the margins are from the look of the era
 * rather than a measured reference, and are listed as unverified in
 * CLAUDE.md along with the rest of the chrome constants.
 */
#define BAR_PAD     8           /* space either side of a bar label   */
#define BAR_LEFT    2
#define ITEM_H      16          /* a text item in a drop-down          */
#define SEP_H       7           /* a separator                         */
#define POPUP_LEFT  20          /* left margin, where a tick would go  */
#define POPUP_RIGHT 20
#define POPUP_PAD   3           /* border to first item                */
#define ARROW_ROOM  8           /* a submenu's arrow, beside its item   */

/*
 * **THE TICK IS ARTWORK**, on the same terms as the caption glyphs and
 * the cursor: 3.x drew a bold check mark in the left gutter, which is
 * what POPUP_LEFT has been reserving since 9.2 in a comment that says
 * so, and no capture on hand shows one at this size. So its shape is
 * drawn here and joins the drop-down's other metrics under "Fidelity:
 * still unverified".
 *
 * Eight wide so that the rows read as bytes with the leftmost column in
 * the high bit, which is the same way `mkfont.py` holds a glyph.
 */
#define CHECK_W 8
#define CHECK_H 6
static const unsigned char CHECK[CHECK_H] = {
    0x03,       /* ......##  */
    0x06,       /* .....##.  */
    0x0C,       /* ....##..  */
    0x98,       /* #..##...  */
    0xF0,       /* ####....  */
    0x60        /* .##.....  */
};

#define CR_MENU      RGB(0xFF, 0xFF, 0xFF)
#define CR_MENUTXT   RGB(0x00, 0x00, 0x00)
#define CR_GRAYTXT   RGB(0x80, 0x80, 0x80)
#define CR_HILITE    RGB(0x00, 0x00, 0x80)
#define CR_HILITETXT RGB(0xFF, 0xFF, 0xFF)

struct menu_item {
    UINT flags;
    UINT id;                    /* command id, or an HMENU when MF_POPUP */
    char text[64];
    WORD bitmap;                /* MF_BITMAP: drawn instead of text */
};

struct menu {
    int in_use;
    int task16;                 /* loaded for a 16-bit task, and dies with it */

    /*
     * **A SYSTEM MENU DELIVERS WM_SYSCOMMAND WHERE EVERY OTHER MENU
     * DELIVERS WM_COMMAND**, and that is the only thing about it the
     * tracking has to know. Windows drew the same distinction the same
     * way: the item ids ARE the SC_ values, so what decides which
     * message carries them is which menu they came from rather than
     * anything about the id.
     */
    int system;

    int count;
    struct menu_item item[MAX_ITEMS];
};

static struct menu g_menus[MAX_MENUS];

/* Set while the resource loader is building a menu for a 16-bit module,
   so that every popup inside it is marked as well as the bar itself. */
static int g_owner16;

/* Tracking state. Only one menu can be down at a time, which is true of
   the original too: the menu owns the mouse until it closes. */
static int     g_tracking;
static HWND    g_track_wnd;
static int     g_bar_item;      /* which bar item is open, -1 for none */
static HMENU   g_popup;
static RECT    g_popup_rect;
static int     g_popup_col;     /* x of the accelerator column, 0 none */
static int     g_hot;           /* highlighted item in the popup, -1 none */
static HDC     g_save_dc;
static HBITMAP g_save_bm;

/* The drop-downs a submenu was opened from, the first at [0]: the open
   one is always the globals above, and these are what lies under it. */
#define MAX_CASCADE 4
static struct {
    HMENU popup; RECT rect; int col, hot; HDC save_dc; HBITMAP save_bm;
} g_parent[MAX_CASCADE];
static int g_depth;

/* What WM_MENUSELECT last said, and to whom. See menu_select_note. */
static struct {
    HWND  wnd;
    WORD  wparam;
    WORD  flags;
    HMENU menu;
    int   open;
} g_said;

/* ------------------------------------------------------------------ */

static struct menu *menu_get(HMENU h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= MAX_MENUS || !g_menus[i].in_use) return NULL;
    return &g_menus[i];
}

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (!src) { dst[0] = 0; return; }
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/*
 * **AN MF_BITMAP ITEM'S "TEXT" IS A BITMAP HANDLE**, which is how a
 * maximised MDI child puts its system-menu box and its restore button
 * on the frame's menu bar - Word 6 does it with OBM bitmaps - and this
 * read the handle as a string and drew a question mark at each end of
 * the bar. One place sets an item's face, for all three calls.
 */
static void item_face(struct menu_item *it, UINT flags, LPCSTR text)
{
    it->bitmap = 0;
    if (flags & MF_BITMAP) {
        it->bitmap = (WORD)(unsigned long)text;
        it->text[0] = 0;
        return;
    }
    str_copy(it->text, (flags & MF_SEPARATOR) ? "" : text,
             (int)sizeof(it->text));
}

/*
 * **THE HIGH-WATER MARK, BECAUSE THE SIZE OF THIS TABLE HAS BEEN
 * CHOSEN TWICE AND MEASURED NEVER.** 16.15 raised it when the second
 * start of a program found it full, and 17.1 found it full again on
 * the boot that added one more application - with the consequences
 * three subsystems away: a window with no menu bar, a GetSystemMenu
 * answering zero, and a boot check reporting "no menus to build on".
 *
 * A limit that announces itself is a limit; this one announced itself
 * in a place that did not name it. So the number in use is counted and
 * reported, which is what turns the next "full" into a figure rather
 * than a surprise - 16.39's rule for the DC cache, and the same answer
 * the stack watermark is.
 */
static int g_menus_used, g_menus_peak;

int menu_peak(void)  { return g_menus_peak; }
int menu_count(void) { return MAX_MENUS; }

static HMENU menu_alloc(void)
{
    int i;

    for (i = 0; i < MAX_MENUS; i++) {
        if (g_menus[i].in_use) continue;
        g_menus[i].in_use = 1;
        g_menus[i].task16 = g_owner16 ? task_cur() : 0;
        g_menus[i].count = 0;
        if (++g_menus_used > g_menus_peak) g_menus_peak = g_menus_used;
        return (HMENU)(i + 1);
    }
    kprintf("usr: menu table full, all %d in use\n", MAX_MENUS);
    return 0;
}

void menu_owner16(int on)
{
    g_owner16 = on ? 1 : 0;
}

int menu_release_task16(int task)
{
    int i, n = 0;

    for (i = 0; i < MAX_MENUS; i++) {
        if (!g_menus[i].in_use || !task || g_menus[i].task16 != task) continue;
        g_menus[i].in_use = 0;
        g_menus[i].task16 = 0;
        if (g_menus_used) g_menus_used--;
        n++;
    }

    /* A menu that was open when the task died has nothing left to track. */
    if (n) { g_tracking = 0; g_bar_item = -1; g_popup = 0; g_said.open = 0; }
    return n;
}

HMENU CreateMenu(void)      { return menu_alloc(); }

/* Whether a handle names a live menu - PowerPoint 4 asks before it uses one. */
BOOL IsMenu(HMENU h)        { return menu_get(h) ? TRUE : FALSE; }
HMENU CreatePopupMenu(void) { return menu_alloc(); }

BOOL AppendMenu(HMENU h, UINT flags, UINT id, LPCSTR text)
{
    struct menu *m = menu_get(h);
    struct menu_item *it;

    if (!m || m->count >= MAX_ITEMS) return FALSE;

    it = &m->item[m->count++];
    it->flags = flags;
    it->id = id;
    item_face(it, flags, text);
    return TRUE;
}

BOOL DestroyMenu(HMENU h)
{
    struct menu *m = menu_get(h);

    if (!m) return FALSE;
    m->in_use = 0;
    if (g_menus_used) g_menus_used--;
    return TRUE;
}

BOOL SetMenu(HWND hwnd, HMENU h)
{
    struct window *w = win_get(hwnd);

    if (!w) return FALSE;
    w->menu = h;
    wm_client_rect(hwnd, &w->rect, &w->client);
    InvalidateRect(hwnd, NULL, TRUE);
    return TRUE;
}

HMENU GetMenu(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    return w ? w->menu : 0;
}

/* ------------------------------------------------------------------ */
/* The system menu                                                     */

/*
 * **THE ITEM IDS ARE THE SC_ VALUES**, which is what makes this a menu
 * rather than a special case: choosing an item sends its id, `m->system`
 * decides that it travels as WM_SYSCOMMAND, and `defwnd.c` already has a
 * case for every one of them - five of which 16.42 wrote.
 *
 * **AND THIS IS NOW MEASURED RATHER THAN READ OUT OF THE
 * DOCUMENTATION.** USER.EXE carries its own system menu as an ordinary
 * MENU resource, and every one of these nine lines - the wording, the
 * order, where each ampersand sits, the two accelerator texts and the
 * SC_ id of each item - is what is in it. 16.43 wrote the first seven
 * fields from the SDK and the measurement agrees with all of them,
 * which is worth as much as a correction would have been.
 *
 * What the measurement adds is the two columns, and one structural
 * thing: **the resource's BAR ITEM is a single space**, and there is a
 * second menu whose bar item is a HYPHEN and whose Close says Ctrl+F4 -
 * an MDI child's. So Alt+Space and Alt+Hyphen were never special keys
 * in 3.x at all. They are the ordinary letter route applied to a bar
 * whose one item's mnemonic happens to be a space or a hyphen.
 *
 * Here they ARE a special case, because `GetSystemMenu` has to hand a
 * program the POPUP - that is what a program edits - so there is no bar
 * to put a space on. See `menu_key`, which says so at the keystroke.
 */
static const struct { UINT id; const char *text; } SYSITEMS[] = {
    { SC_RESTORE,  "&Restore"    },
    { SC_MOVE,     "&Move"       },
    { SC_SIZE,     "&Size"       },
    { SC_MINIMIZE, "Mi&nimize"   },
    { SC_MAXIMIZE, "Ma&ximize"   },
    { 0,           NULL          },      /* separator */
    { SC_CLOSE,    "&Close\tAlt+F4" },
    { 0,           NULL          },      /* separator */
    { SC_TASKLIST, "S&witch To...\tCtrl+Esc" }
};

/*
 * **AN MDI CHILD'S IS USER.EXE's MENU 2**, measured the same way: the
 * same five, then Close with Ctrl+F4 - which closes the child and not
 * Windows - and Next with Ctrl+F6 where the top-level one has Switch
 * To. Until November 2026 a group window carried the top-level menu, so
 * its Close said Alt+F4.
 */
static const struct { UINT id; const char *text; } CHILDITEMS[] = {
    { SC_RESTORE,    "&Restore"    },
    { SC_MOVE,       "&Move"       },
    { SC_SIZE,       "&Size"       },
    { SC_MINIMIZE,   "Mi&nimize"   },
    { SC_MAXIMIZE,   "Ma&ximize"   },
    { 0,             NULL          },    /* separator */
    { SC_CLOSE,      "&Close\tCtrl+F4" },
    { 0,             NULL          },    /* separator */
    { SC_NEXTWINDOW, "Nex&t\tCtrl+F6" }
};

/*
 * **WHICH ITEMS APPLY IS A QUESTION ABOUT THE WINDOW**, and it has to be
 * asked every time the menu is about to be shown rather than once when
 * it is built - the window's state is exactly what changes in between.
 *
 * Greying rather than removing, because a program is entitled to have
 * edited this menu and an item that comes and goes would renumber
 * whatever it added. That is also what 3.x did.
 */
void menu_sys_update(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    HMENU h;
    int zoomed, iconic;

    if (!w || !w->sysmenu) return;
    h = w->sysmenu;

    zoomed = (w->style & WS_MAXIMIZE) ? 1 : 0;
    iconic = (w->style & WS_MINIMIZE) ? 1 : 0;

    /* Restore is the only one that needs the window to be in a state
       there is something to come back from. */
    menu_set_state(h, SC_RESTORE, (zoomed || iconic) ? MF_ENABLED : MF_GRAYED,
                   MF_GRAYED | MF_DISABLED);

    /* A maximised window can be neither moved nor sized, which is 16.42's
       pair of refusals showing through where a user can see them - and an
       iconic one has a caption drag and no border. */
    menu_set_state(h, SC_MOVE, zoomed ? MF_GRAYED : MF_ENABLED,
                   MF_GRAYED | MF_DISABLED);
    menu_set_state(h, SC_SIZE,
                   (zoomed || iconic || !(w->style & WS_THICKFRAME))
                   ? MF_GRAYED : MF_ENABLED,
                   MF_GRAYED | MF_DISABLED);

    /* And the two boxes grey on the same rule the caption paints them
       by, so the menu and the chrome cannot disagree about what a window
       can do. */
    menu_set_state(h, SC_MINIMIZE,
                   (iconic || !(w->style & WS_MINIMIZEBOX))
                   ? MF_GRAYED : MF_ENABLED, MF_GRAYED | MF_DISABLED);
    menu_set_state(h, SC_MAXIMIZE,
                   (zoomed || !(w->style & WS_MAXIMIZEBOX))
                   ? MF_GRAYED : MF_ENABLED, MF_GRAYED | MF_DISABLED);

    /*
     * **AND SWITCH TO OPENS THE TASK LIST**, since milestone 41: it was
     * greyed until then, because there was none, which was the true
     * answer rather than a convenient one.
     */
    menu_set_state(h, SC_TASKLIST, MF_ENABLED, MF_GRAYED | MF_DISABLED);
}

static HMENU sys_build(struct window *w, int child);

HMENU GetSystemMenu(HWND hwnd, BOOL revert)
{
    struct window *w = win_get(hwnd);

    if (!w) return 0;

    /*
     * `revert` throws away whatever the program did to it and builds the
     * default again, which is what a program calls when it wants the
     * menu back the way it found it. It answers zero, because there is
     * nothing useful to hand back - the handle the caller had is gone.
     */
    if (revert) {
        if (w->sysmenu) DestroyMenu(w->sysmenu);
        w->sysmenu = 0;
        return 0;
    }

    if (w->sysmenu) return w->sysmenu;

    /*
     * **THE MDI CHILD'S MENU IS FOR A CHILD OF AN MDICLIENT, AND FOR
     * NOTHING ELSE**, which is where 3.1's USER gave it out: WM_MDICREATE
     * loaded it, and any other window got the top-level one whatever its
     * style. Word 6 runs an MDI of its own - its document window is a
     * WS_CHILD of a desktop window it registers itself - and edits the
     * menu it is given as a top-level one, turning Switch To into Next.
     * Handed the child's menu, which has no Switch To, its ModifyMenu
     * found nothing, and Word destroyed the document window it had just
     * made and said memory was short. Program Manager's groups, which
     * are children of its frame and behave as MDI children, ask for the
     * child's menu by name - see `menu_sys_mdi`.
     */
    return sys_build(w, mdi_is_client(w->parent));
}

int menu_pos_of(HMENU menu, UINT id)
{
    struct menu *m = menu_get(menu);
    int i;

    for (i = 0; m && i < m->count; i++)
        if (m->item[i].id == id) return i;
    return -1;
}

/* Give a window the MDI child's system menu now, for a window that is
   one in all but its parent - Program Manager's groups. */
void menu_sys_mdi(HWND hwnd)
{
    struct window *w = win_get(hwnd);

    if (!w) return;
    if (w->sysmenu) DestroyMenu(w->sysmenu);
    w->sysmenu = 0;
    sys_build(w, 1);
}

static HMENU sys_build(struct window *w, int child)
{
    struct menu *m;
    HMENU h;
    unsigned i;

    h = CreatePopupMenu();
    if (!h) return 0;

    if (child) {
        for (i = 0; i < sizeof(CHILDITEMS) / sizeof(CHILDITEMS[0]); i++) {
            if (CHILDITEMS[i].text)
                AppendMenu(h, MF_STRING, CHILDITEMS[i].id,
                           CHILDITEMS[i].text);
            else
                AppendMenu(h, MF_SEPARATOR, 0, "");
        }
    } else {
        for (i = 0; i < sizeof(SYSITEMS) / sizeof(SYSITEMS[0]); i++) {
            if (SYSITEMS[i].text)
                AppendMenu(h, MF_STRING, SYSITEMS[i].id, SYSITEMS[i].text);
            else
                AppendMenu(h, MF_SEPARATOR, 0, "");
        }
    }

    m = menu_get(h);
    if (m) m->system = 1;

    w->sysmenu = h;
    return h;
}

/*
 * The system menu is the window's, so it goes when the window does -
 * which is the rule this file already follows for a task's menus and
 * which 16.14, 16.15, 16.17, 16.18, 16.19 and 16.23 each paid for once.
 * Written beside the field rather than after the bug.
 */
void menu_sys_window_gone(HWND hwnd)
{
    struct window *w = win_get(hwnd);

    if (w && w->sysmenu) {
        DestroyMenu(w->sysmenu);
        w->sysmenu = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Accelerator marking                                                 */

/*
 * An ampersand marks the next character as the accelerator, and is not
 * itself drawn: "&File" is File with the F underlined. Stripping has to
 * happen before measuring as well as before drawing, or the bar item is
 * one character wider than what appears in it and the hit test drifts off
 * the label.
 *
 * **AND A TAB ENDS THE LABEL**, because what follows it is the
 * accelerator text for the right-hand column and not part of the name.
 * A stripper that copied it through handed a 0x09 to TextOut, and the
 * system font covers printable ASCII - so every one of those items drew
 * a QUESTION MARK where the column should be. "Cut?Ctrl+X" was on the
 * screen in Notepad, Write, Paintbrush, Cardfile, SysEdit, Object
 * Packager, Calculator, Sound Recorder and Minesweeper, which is nine
 * of the nineteen shipped applications that run here, and it had been
 * there since 9.2.
 */
static int strip_accel(const char *src, char *dst, int max, int *accel)
{
    int i = 0, n = 0;

    *accel = -1;
    if (!src) { dst[0] = 0; return 0; }

    for (; src[i] && src[i] != '\t' && src[i] != '\b' && n < max - 1; i++) {
        if (src[i] == '&' && src[i + 1] && src[i + 1] != '\t'
            && src[i + 1] != '\b') {
            if (src[i + 1] == '&') { dst[n++] = '&'; i++; continue; }
            if (*accel < 0) *accel = n;
            continue;
        }
        dst[n++] = src[i];
    }
    dst[n] = 0;
    return n;
}

/*
 * The accelerator text of an item, or NULL.
 *
 * **IT IS IN THE MENU RESOURCE AND ALWAYS WAS**, separated from the
 * label by a tab, which is the thing 16.43 got wrong when it said the
 * right-hand column needed "a second measurement to make": the data is
 * the program's own and there is nothing to measure. 165 of the 1028
 * non-popup menu items the distribution ships carry one, across 27
 * files - and NONE of them uses the `\b` form, which would have meant
 * right-aligning from that point rather than starting a column.
 */
static const char *item_keys(const char *text)
{
    const char *t;

    if (!text) return NULL;
    for (t = text; *t; t++) {
        if (*t == '\t') return t[1] ? t + 1 : NULL;

        /*
         * **AND WORD 6 USES THE \b FORM**, which none of the twenty-four
         * did: "New...\b  Ctrl+N". Read as the same column with its
         * leading spaces dropped, rather than a 0x08 handed to the font
         * as a question mark.
         */
        if (*t == '\b') {
            for (t++; *t == ' '; t++) {}
            return *t ? t : NULL;
        }
    }
    return NULL;
}

/* Text with its accelerator underlined, in the colour given. */
static void draw_accel_text(HDC hdc, int x, int y, const char *text,
                            COLORREF fg)
{
    char buf[40];
    int accel;

    strip_accel(text, buf, (int)sizeof(buf), &accel);
    SetTextColor(hdc, fg);
    TextOut(hdc, x, y, buf, -1);

    if (accel >= 0) {
        HBRUSH b = CreateSolidBrush(fg);
        RECT r;
        int ux = x + font_text_width(buf, accel);
        int uw = font_char_width(buf[accel]);

        /* Just under the baseline, which is where the original put it. */
        r.left   = (int16_t)ux;
        r.top    = (int16_t)(y + FONT_BASELINE + 1);
        r.right  = (int16_t)(ux + uw - 1);
        r.bottom = (int16_t)(y + FONT_BASELINE + 2);
        FillRect(hdc, &r, b);
        DeleteObject(b);
    }
}

static int accel_text_width(HDC hdc, const char *text)
{
    char buf[40];
    int accel;

    strip_accel(text, buf, (int)sizeof(buf), &accel);
    return (int)LOWORD(GetTextExtent(hdc, buf, -1));
}

/* ------------------------------------------------------------------ */
/* The bar                                                             */

/*
 * Where a bar item sits. Measured rather than stored, because the font is
 * the only thing that decides it and the answer has to agree between
 * painting, hit testing and where a drop-down is placed.
 */
static int bar_item_width(HDC hdc, const struct menu_item *it)
{
    if (it->bitmap) {
        int bw = 0, bh = 0;

        gdi_bitmap_size((HBITMAP)it->bitmap, &bw, &bh);
        return bw;
    }
    return accel_text_width(hdc, it->text) + BAR_PAD;
}

static int bar_item_rect(HDC hdc, HWND hwnd, int barx, int index,
                         int *out_x, int *out_w)
{
    struct window *w = win_get(hwnd);
    struct menu *m;
    int i, x = barx + BAR_LEFT, help = -1, ox, oy, right;

    if (!w) return 0;
    m = menu_get(w->menu);
    if (!m || index < 0 || index >= m->count) return 0;

    /*
     * **MF_HELP PUTS AN ITEM, AND EVERY ONE AFTER IT, AGAINST THE RIGHT
     * END OF THE BAR.** It is how 3.x placed a maximised MDI child's
     * restore box - Excel 5 inserts that box itself, its MDI being its
     * own - and left alone it sat beside Help. The right end is worked
     * out from where the bar starts in whatever coordinates the caller
     * passed, so painting and hit testing agree.
     */
    wm_menu_bar_origin(hwnd, &ox, &oy);
    right = barx + (w->rect.right - w->rect.left) - 2 * (ox - w->rect.left);

    for (i = 0; i < m->count; i++)
        if (m->item[i].flags & MF_HELP) { help = i; break; }

    for (i = 0; i < m->count; i++) {
        int iw = bar_item_width(hdc, &m->item[i]);

        if (i == help) {
            int j, rest = 0;

            for (j = help; j < m->count; j++)
                rest += bar_item_width(hdc, &m->item[j]);
            if (right - rest > x) x = right - rest;
        }
        if (i == index) { *out_x = x; *out_w = iw; return 1; }
        x += iw;
    }
    return 0;
}

void menu_paint_bar(HDC hdc, HWND hwnd, int x, int y, int w, int h)
{
    struct window *win = win_get(hwnd);
    struct menu *m;
    int i, ty;

    if (!win) return;
    m = menu_get(win->menu);
    if (!m) return;

    ty = y + (h - FONT_HEIGHT) / 2 + 1;
    (void)w;

    SetBkMode(hdc, TRANSPARENT);
    for (i = 0; i < m->count; i++) {
        int ix, iw;
        COLORREF fg;

        if (!bar_item_rect(hdc, hwnd, x, i, &ix, &iw)) continue;

        /*
         * The open item is drawn inverted, which is how the bar shows
         * which drop-down belongs to it - and an item a program has
         * highlighted with HiliteMenuItem is drawn exactly the same
         * way, because it is the same thing said by somebody else.
         * One condition rather than two paths that drift.
         */
        if ((g_tracking && g_track_wnd == hwnd && g_bar_item == i)
            || (m->item[i].flags & MF_HILITE)) {
            RECT r;
            HBRUSH hi = CreateSolidBrush(CR_HILITE);
            r.left = (int16_t)ix;  r.top = (int16_t)y;
            r.right = (int16_t)(ix + iw); r.bottom = (int16_t)(y + h);
            FillRect(hdc, &r, hi);
            DeleteObject(hi);
            fg = CR_HILITETXT;
        } else {
            fg = (m->item[i].flags & MF_GRAYED) ? CR_GRAYTXT : CR_MENUTXT;
        }

        if (m->item[i].bitmap) {
            HBITMAP bm = (HBITMAP)m->item[i].bitmap;
            HDC mem = CreateCompatibleDC(hdc);
            int bw = 0, bh = 0;

            gdi_bitmap_size(bm, &bw, &bh);
            if (mem) {
                HGDIOBJ was = SelectObject(mem, bm);

                /* An open bitmap item is the bitmap inverted, which is
                   what 3.x did to an item it had no text colour for. */
                BitBlt(hdc, ix, y + (h - bh) / 2, bw, bh, mem, 0, 0,
                       fg == CR_HILITETXT ? NOTSRCCOPY : SRCCOPY);
                SelectObject(mem, was);
                DeleteDC(mem);
            }
            continue;
        }
        draw_accel_text(hdc, ix + BAR_PAD / 2, ty, m->item[i].text, fg);
    }
}

int menu_bar_hit(HWND hwnd, int px, int py)
{
    struct window *w = win_get(hwnd);
    struct menu *m;
    HDC hdc;
    int i, found = -1, barx, bary;

    if (!w) return -1;
    m = menu_get(w->menu);
    if (!m) return -1;

    /* The bar runs from the left of the frame's inside edge, just below
       the caption; wm.c owns those numbers and reports them here. */
    wm_menu_bar_origin(hwnd, &barx, &bary);
    if (py < bary || py >= bary + wm_menu_bar_height()) return -1;

    /* The bar is part of the frame, not of the client area, so this is
       the whole screen and not the window - see GetDC. */
    hdc = GetDC(0);
    if (!hdc) return -1;

    for (i = 0; i < m->count; i++) {
        int ix, iw;
        if (!bar_item_rect(hdc, hwnd, barx, i, &ix, &iw)) continue;
        if (px >= ix && px < ix + iw) { found = i; break; }
    }

    ReleaseDC(hwnd, hdc);
    return found;
}

/* ------------------------------------------------------------------ */
/* Drop-downs                                                          */

static int item_height(const struct menu_item *it)
{
    return (it->flags & MF_SEPARATOR) ? SEP_H : ITEM_H;
}

/*
 * A checked item's tick, in the gutter POPUP_LEFT reserves.
 *
 * **`CheckMenuItem` IS THE SECOND MOST-WANTED MENU CALL IN THE SHIPPED
 * DESKTOP** - eighteen of the twenty-four import it, behind only
 * `GetMenu` - and until 16.43 nothing drew one. The flag was stored,
 * `GetMenuState` reported it back, and the item looked exactly like an
 * unchecked one. So a program toggling a setting gave no feedback at
 * all, which is the whole of what a check mark is for.
 */
static void draw_check(HDC hdc, int x, int y, COLORREF fg)
{
    int row, col;

    for (row = 0; row < CHECK_H; row++)
        for (col = 0; col < CHECK_W; col++)
            if (CHECK[row] & (0x80 >> col))
                SetPixel(hdc, x + col, y + row, fg);
}

/*
 * How wide and how tall, and where the accelerator column starts.
 *
 * **THE COLUMN IS LEFT-ALIGNED, AND THAT IS AN ARGUMENT RATHER THAN A
 * CAPTURE.** No picture on hand shows a 3.11 drop-down with accelerator
 * text in it, so this joins the item height and the margins under
 * "Fidelity: still unverified" - but the two candidates are not equally
 * defensible. Left-aligning every accelerator at one x makes a COLUMN,
 * which is what the thing is called and what lets "Ctrl+X" and "Ctrl+C"
 * read as a list; right-aligning them against the popup's edge lines up
 * nothing, because the strings are different lengths.
 *
 * The gap before it is POPUP_RIGHT rather than a new number, which is
 * 16.16's reasoning for the combo box's drop-down button: a metric this
 * file already has beats one invented for the occasion.
 */
static void popup_measure(HDC hdc, struct menu *m, int *w, int *h, int *colx)
{
    int i, widest = 0, keys = 0, total = POPUP_PAD * 2, subs = 0;

    for (i = 0; i < m->count; i++) {
        if (m->item[i].flags & MF_POPUP) subs = 1;
        const char *k = item_keys(m->item[i].text);
        int tw = accel_text_width(hdc, m->item[i].text);

        if (tw > widest) widest = tw;
        if (k) {
            int kw = (int)LOWORD(GetTextExtent(hdc, (char *)k, -1));
            if (kw > keys) keys = kw;
        }
        total += item_height(&m->item[i]);
    }

    *colx = keys ? POPUP_LEFT + widest + POPUP_RIGHT : 0;
    *w = POPUP_LEFT + widest + POPUP_RIGHT + (keys ? keys + POPUP_RIGHT : 0);
    if (subs && !keys) *w += ARROW_ROOM;
    *h = total;
}

/* Which item a point is over in a drop-down whose top is TOP, or -1.
   Separators are never hit. */
static int popup_item_at(struct menu *m, int top, int py)
{
    int i, y = top + POPUP_PAD;

    for (i = 0; i < m->count; i++) {
        int ih = item_height(&m->item[i]);
        if (py >= y && py < y + ih)
            return (m->item[i].flags & (MF_SEPARATOR | MF_GRAYED)) ? -1 : i;
        y += ih;
    }
    return -1;
}

static void popup_paint(void)
{
    struct menu *m = menu_get(g_popup);
    HDC hdc;
    RECT r;
    int i, y;

    if (!m) return;
    hdc = GetDC(0);
    if (!hdc) return;

    r = g_popup_rect;
    FillRect(hdc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    FrameRect(hdc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));

    SetBkMode(hdc, TRANSPARENT);
    y = r.top + POPUP_PAD;

    for (i = 0; i < m->count; i++) {
        struct menu_item *it = &m->item[i];
        int ih = item_height(it);
        COLORREF fg;

        if (it->flags & MF_SEPARATOR) {
            HPEN old = (HPEN)SelectObject(hdc, GetStockObject(BLACK_PEN));
            MoveTo(hdc, r.left + 2, y + ih / 2);
            LineTo(hdc, r.right - 2, y + ih / 2);
            SelectObject(hdc, old);
        } else {
            if (i == g_hot) {
                RECT hr;
                HBRUSH hi = CreateSolidBrush(CR_HILITE);
                hr.left = (int16_t)(r.left + 1);
                hr.top = (int16_t)y;
                hr.right = (int16_t)(r.right - 1);
                hr.bottom = (int16_t)(y + ih);
                FillRect(hdc, &hr, hi);
                DeleteObject(hi);
                fg = CR_HILITETXT;
            } else {
                fg = (it->flags & MF_GRAYED) ? CR_GRAYTXT : CR_MENUTXT;
            }

            /*
             * **AND THE TICK IS IN THE TEXT'S COLOUR**, which is what
             * makes a checked item that is also highlighted readable:
             * the highlight is the caption navy, so a tick left black
             * would disappear into it. That is the same reason the text
             * itself switches.
             */
            if (it->flags & MF_CHECKED)
                draw_check(hdc, r.left + (POPUP_LEFT - CHECK_W) / 2,
                           y + (ih - CHECK_H) / 2, fg);

            draw_accel_text(hdc, r.left + POPUP_LEFT,
                            y + (ih - FONT_HEIGHT) / 2, it->text, fg);

            /* A submenu's arrow: a solid triangle pointing right, 4 by 7,
               which is the caption's 7 by 4 on its side. Its place and
               size are chosen - no capture on hand shows a 3.1 cascade. */
            if (it->flags & MF_POPUP) {
                int ax = r.right - 4 - 4, ay = y + (ih - 7) / 2, row;

                for (row = 0; row < 7; row++) {
                    int len = row < 4 ? row + 1 : 7 - row, col;

                    for (col = 0; col < len; col++)
                        SetPixel(hdc, ax + col, ay + row, fg);
                }
            }

            /* And the accelerator in the item's OWN colour, for the
               reason the tick is: the highlight is the caption navy, so
               anything left black disappears into it. */
            if (g_popup_col) {
                const char *k = item_keys(it->text);
                if (k) {
                    SetTextColor(hdc, fg);
                    TextOut(hdc, r.left + g_popup_col,
                            y + (ih - FONT_HEIGHT) / 2, (char *)k, -1);
                }
            }
        }
        y += ih;
    }

    ReleaseDC(0, hdc);
}

/*
 * **THE CARET IS PUT AWAY WHILE A DROP-DOWN IS OPEN.** It blinks by
 * inverting pixels on the screen, so a caret under a drop-down went on
 * blinking through it - Word's document caret showed as a bar beside
 * Save All - and a caret drawn when the save-under was taken came back
 * on the screen as stale pixels after it had moved.
 */
static int g_caret_held;

static void popup_save(void)
{
    HDC screen;
    int w = g_popup_rect.right - g_popup_rect.left;
    int h = g_popup_rect.bottom - g_popup_rect.top;

    if (!g_caret_held) { g_caret_held = 1; caret_suspend(); }
    screen = GetDC(0);
    if (!screen) return;

    g_save_dc = CreateCompatibleDC(screen);
    g_save_bm = CreateCompatibleBitmap(screen, w, h);
    if (g_save_dc && g_save_bm) {
        SelectObject(g_save_dc, g_save_bm);
        BitBlt(g_save_dc, 0, 0, w, h, screen,
               g_popup_rect.left, g_popup_rect.top, SRCCOPY);
    }
    ReleaseDC(0, screen);

    /* From here a window's drawing stays out of it - see g_dc_excl. */
    g_dc_excl = g_popup_rect;
    g_dc_excl_on = 1;
}

static void popup_restore(void)
{
    HDC screen;
    int w = g_popup_rect.right - g_popup_rect.left;
    int h = g_popup_rect.bottom - g_popup_rect.top;

    if (!g_depth) g_dc_excl_on = 0;
    if (!g_save_dc) {
        if (g_caret_held && !g_depth) { g_caret_held = 0; caret_resume(); }
        return;
    }
    screen = GetDC(0);
    if (screen) {
        BitBlt(screen, g_popup_rect.left, g_popup_rect.top, w, h,
               g_save_dc, 0, 0, SRCCOPY);
        ReleaseDC(0, screen);
    }

    DeleteDC(g_save_dc);
    DeleteObject(g_save_bm);
    g_save_dc = 0;
    g_save_bm = 0;
    if (g_caret_held && !g_depth) { g_caret_held = 0; caret_resume(); }
}

/* What a window's drawing has to stay out of: every drop-down open. */
static void excl_all(void)
{
    RECT u = g_popup_rect;
    int k;

    for (k = 0; k < g_depth; k++) {
        const RECT *r = &g_parent[k].rect;

        if (r->left < u.left) u.left = r->left;
        if (r->top < u.top) u.top = r->top;
        if (r->right > u.right) u.right = r->right;
        if (r->bottom > u.bottom) u.bottom = r->bottom;
    }
    g_dc_excl = u;
    g_dc_excl_on = 1;
}

/* Where an item's row starts, from its drop-down's top. */
static int item_top(struct menu *m, int index)
{
    int i, y = POPUP_PAD;

    for (i = 0; i < index && i < m->count; i++) y += item_height(&m->item[i]);
    return y;
}

/*
 * The highlighted item's submenu, opened beside it: to the right, or to
 * the left where the right would leave the screen, its first item level
 * with the item that opened it.
 */
static void open_sub(void)
{
    struct menu *m = menu_get(g_popup), *sm;
    HMENU sub;
    HDC hdc;
    RECT pr;
    int pw, ph, col, x, y;

    if (!m || g_hot < 0 || g_hot >= m->count || g_depth >= MAX_CASCADE) return;
    if (!(m->item[g_hot].flags & MF_POPUP) || (m->item[g_hot].flags & MF_GRAYED)) return;
    sub = (HMENU)m->item[g_hot].id;
    SendMessage(g_track_wnd, WM_INITMENUPOPUP, (WPARAM)sub, MAKELONG(g_hot, 0));
    m = menu_get(g_popup);
    sm = menu_get(sub);
    if (!m || !sm || g_hot < 0 || g_hot >= m->count) return;
    hdc = GetDC(0);
    if (!hdc) return;
    popup_measure(hdc, sm, &pw, &ph, &col);
    ReleaseDC(0, hdc);

    pr = g_popup_rect;
    x = pr.right - 4;
    if (x + pw > (int)fb_width()) x = pr.left - pw + 4;
    if (x < 0) x = 0;
    y = pr.top + item_top(m, g_hot) - POPUP_PAD;
    if (y + ph > (int)fb_height()) y = (int)fb_height() - ph;
    if (y < 0) y = 0;

    g_parent[g_depth].popup = g_popup;
    g_parent[g_depth].rect = g_popup_rect;
    g_parent[g_depth].col = g_popup_col;
    g_parent[g_depth].hot = g_hot;
    g_parent[g_depth].save_dc = g_save_dc;
    g_parent[g_depth].save_bm = g_save_bm;
    g_depth++;

    g_popup = sub;
    g_popup_col = col;
    g_hot = -1;
    g_save_dc = 0;
    g_save_bm = 0;
    g_popup_rect.left = (int16_t)x;
    g_popup_rect.top = (int16_t)y;
    g_popup_rect.right = (int16_t)(x + pw);
    g_popup_rect.bottom = (int16_t)(y + ph);

    overlay_suspend();
    popup_save();
    excl_all();
    popup_paint();
    overlay_resume();
}

/* The open submenu closed, and the drop-down under it open again. */
static void close_sub(void)
{
    if (!g_depth) return;
    overlay_suspend();
    popup_restore();
    g_depth--;
    g_popup = g_parent[g_depth].popup;
    g_popup_rect = g_parent[g_depth].rect;
    g_popup_col = g_parent[g_depth].col;
    g_hot = g_parent[g_depth].hot;
    g_save_dc = g_parent[g_depth].save_dc;
    g_save_bm = g_parent[g_depth].save_bm;
    excl_all();
    overlay_resume();
}

static int in_rect(const RECT *r, int x, int y)
{
    return x >= r->left && x < r->right && y >= r->top && y < r->bottom;
}

/* Which drop-down a point is in: g_depth for the open one, a smaller
   number for one under it, -1 for none. */
static int level_at(int x, int y)
{
    int k;

    if (!g_popup) return -1;
    if (in_rect(&g_popup_rect, x, y)) return g_depth;
    for (k = g_depth - 1; k >= 0; k--)
        if (in_rect(&g_parent[k].rect, x, y)) return k;
    return -1;
}

/*
 * A point in a drop-down a submenu hangs from: the submenus over it are
 * closed, unless it is on the very item that opened the one above it,
 * which stays. Nonzero when that is where it is.
 */
static int to_level(int lvl, int x, int y)
{
    if (lvl < 0 || lvl >= g_depth) return 0;
    if (lvl == g_depth - 1) {
        struct menu *pm = menu_get(g_parent[lvl].popup);

        if (pm && popup_item_at(pm, g_parent[lvl].rect.top, y) == g_parent[lvl].hot)
            return 1;
    }
    (void)x;
    while (g_depth > lvl) close_sub();
    return 0;
}

/* ------------------------------------------------------------------ */

static void open_bar_item(HWND hwnd, int index)
{
    struct window *w = win_get(hwnd);
    struct menu *bar = w ? menu_get(w->menu) : NULL;
    struct menu_item *it;
    HDC hdc;
    int barx, bary, ix, iw, pw, ph;

    if (!bar || index < 0 || index >= bar->count) return;
    it = &bar->item[index];
    if (!(it->flags & MF_POPUP) || (it->flags & MF_GRAYED)) return;

    /*
     * **WM_INITMENUPOPUP, WHICH THIS KERNEL HAD NEVER SENT.** It is the
     * moment a program fills in a drop-down that is about to open, and
     * it comes before the drop-down is measured because the program may
     * rename its items. Word 6's File menu ships Close, Save, Save As,
     * Save All and Exit as a single space each and names them here; with
     * no message they opened blank. Only WM_INITMENU was ever sent.
     */
    SendMessage(hwnd, WM_INITMENUPOPUP, (WPARAM)it->id,
                MAKELONG(index, 0));
    w = win_get(hwnd);
    bar = w ? menu_get(w->menu) : NULL;
    if (!bar || index >= bar->count) return;
    it = &bar->item[index];
    if (!(it->flags & MF_POPUP) || (it->flags & MF_GRAYED)) return;

    /* A drop-down is painted straight onto the screen and put back from
       a save-under, which is what lets it appear over another
       application - so it is a screen DC rather than the window's. */
    hdc = GetDC(0);
    if (!hdc) return;
    wm_menu_bar_origin(hwnd, &barx, &bary);
    if (!bar_item_rect(hdc, hwnd, barx, index, &ix, &iw)) {
        ReleaseDC(hwnd, hdc);
        return;
    }
    {
        struct menu *pm = menu_get((HMENU)it->id);
        if (!pm) { ReleaseDC(hwnd, hdc); return; }
        popup_measure(hdc, pm, &pw, &ph, &g_popup_col);
    }
    ReleaseDC(hwnd, hdc);

    g_popup = (HMENU)it->id;
    g_bar_item = index;
    g_hot = -1;
    g_popup_rect.left   = (int16_t)ix;
    g_popup_rect.top    = (int16_t)(bary + wm_menu_bar_height());
    g_popup_rect.right  = (int16_t)(ix + pw);
    g_popup_rect.bottom = (int16_t)(g_popup_rect.top + ph);

    /*
     * The bar is repainted first, so the open item shows inverted, and only
     * then is the area under the drop-down saved. The other order paints
     * the menu and immediately covers it with the frame.
     */
    wm_paint_nonclient(hwnd);

    /*
     * **AND NOTHING MAY STILL BE WAITING TO PAINT.** A drop-down is put
     * on the screen rather than into a window, so a repaint asked for
     * before it opened is serviced afterwards and lands on top of it.
     * See msg_flush_paints.
     */
    msg_flush_paints();

    overlay_suspend();
    popup_save();
    popup_paint();
    overlay_resume();
}

static void popup_repaint(void);

static void close_popup(void)
{
    if (!g_popup) return;
    while (g_depth) close_sub();

    overlay_suspend();
    popup_restore();
    overlay_resume();
    g_popup = 0;
    g_hot = -1;
}

/*
 * WM_MENUSELECT, sent to the menu's owner whenever what is highlighted
 * changes, and once more with 0xFFFF in the flags when the menu closes.
 *
 * **NOTHING HERE HAD EVER SENT IT**, and it is the whole of how a
 * program puts help for a menu item in its status bar: COMMCTRL's
 * MenuHelp is a WM_MENUSELECT handler and nothing else. The real
 * ClipBook Viewer's status line stayed on "Clipboard" with its View
 * menu open, where it should have said what Toolbar does.
 *
 * It is a NOTE of the state rather than a call at each change, because
 * the state is changed in a dozen places by the pointer and the keyboard
 * between them and one forgotten site is a stale help line. Every
 * public entry point calls this on the way out and it sends only when
 * the answer differs from the last one sent.
 *
 * The shape is Win16's: wParam is the item's id, or the popup's HMENU
 * for an item that opens one; lParam is the item's flags with MF_HILITE
 * in the low word and the menu holding it in the high word.
 */
static void menu_select_note(void)
{
    struct menu *m = NULL;
    struct menu_item *it = NULL;
    WORD wparam = 0, flags = 0;
    HMENU in = 0;

    if (!g_tracking) {
        HWND wnd = g_said.wnd;

        if (!g_said.open) return;
        g_said.open = 0;
        g_said.wnd = 0;
        if (wnd && win_get(wnd))
            SendMessage(wnd, WM_MENUSELECT, 0, MAKELONG(0xFFFF, 0));
        return;
    }

    if (g_popup && g_hot >= 0 && (m = menu_get(g_popup)) && g_hot < m->count) {
        it = &m->item[g_hot];
        in = g_popup;
    } else if (g_bar_item >= 0 &&
               (m = menu_get(GetMenu(g_track_wnd))) && g_bar_item < m->count) {
        it = &m->item[g_bar_item];
        in = GetMenu(g_track_wnd);
    }

    if (it) {
        wparam = (WORD)it->id;
        flags  = (WORD)((it->flags & 0x0F7F) | MF_HILITE);
        if (m->system) flags |= MF_SYSMENU;
    } else if (g_popup && (m = menu_get(g_popup))) {
        /* A drop-down of its own with nothing highlighted yet - the
           system menu, or TrackPopupMenu's - names the popup itself. */
        wparam = (WORD)g_popup;
        flags  = MF_POPUP | MF_HILITE | (m->system ? MF_SYSMENU : 0);
        in     = g_popup;
    } else {
        return;
    }

    if (g_said.open && g_said.wnd == g_track_wnd && g_said.wparam == wparam
        && g_said.flags == flags && g_said.menu == in)
        return;

    /* Recorded before the send, so a handler that touches the menu
       cannot have this send the same thing again underneath itself. */
    g_said.open   = 1;
    g_said.wnd    = g_track_wnd;
    g_said.wparam = wparam;
    g_said.flags  = flags;
    g_said.menu   = in;
    SendMessage(g_track_wnd, WM_MENUSELECT, (WPARAM)wparam,
                MAKELONG(flags, (WORD)in));
}

/*
 * Choosing an item, which the pointer and the keyboard both do.
 *
 * It was written out inside `menu_release` and is here so that there is
 * one of it: a second copy is how the two routes come to disagree about
 * whether a system menu's item travels as WM_SYSCOMMAND rather than as
 * WM_COMMAND, which is the difference between Close closing a window and
 * a program being handed a command id it has never heard of.
 */
static void menu_choose(struct menu *m, int index)
{
    HWND hwnd = g_track_wnd;
    UINT id;
    int  sys;

    if (!m || index < 0 || index >= m->count) return;
    id  = m->item[index].id;
    sys = m->system;

    /*
     * **A SYSTEM MENU HUNG ON SOMEBODY ELSE'S MENU BAR SENDS WM_COMMAND**,
     * which is the maximised MDI child's: its system menu is the first
     * popup of the FRAME's bar, the frame is the window tracking it, and
     * a WM_SYSCOMMAND SC_CLOSE to the frame would close the application
     * rather than the document. DefFrameProc forwards an id at or above
     * 0xF000 to the maximised child as the WM_SYSCOMMAND it is.
     */
    if (sys && hwnd) {
        struct window *tw = win_get(hwnd);
        struct menu *bar = tw ? menu_get(tw->menu) : NULL;
        int i;

        for (i = 0; bar && i < bar->count; i++)
            if ((bar->item[i].flags & MF_POPUP)
                && menu_get((HMENU)bar->item[i].id) == m) { sys = 0; break; }
    }

    menu_cancel();
    kprintf("usr: menu %s %u from \"%s\"\n",
            sys ? "syscommand" : "command",
            (uint32_t)id, m->item[index].text);
    SendMessage(hwnd, sys ? WM_SYSCOMMAND : WM_COMMAND, (WPARAM)id, 0);
}

void menu_press(HWND hwnd, int x, int y)
{
    int index = menu_bar_hit(hwnd, x, y);

    if (index < 0) return;

    if (g_tracking && g_bar_item == index) {
        /* Pressing the open item again closes it, as it did. */
        menu_cancel();
        return;
    }

    if (g_tracking) close_popup();

    g_tracking = 1;
    g_track_wnd = hwnd;
    SetCapture(hwnd);
    SendMessage(hwnd, WM_INITMENU, (WPARAM)GetMenu(hwnd), 0);
    open_bar_item(hwnd, index);
    menu_select_note();

    kprintf("usr: menu %d open on window %d\n", index, (int)hwnd);
}

void menu_track(int x, int y)
{
    struct menu *m;
    int over;

    if (!g_tracking) return;

    /* Sliding along the bar moves the open drop-down with the pointer. */
    {
        int bar = menu_bar_hit(g_track_wnd, x, y);
        if (bar >= 0 && bar != g_bar_item) {
            close_popup();
            open_bar_item(g_track_wnd, bar);
            menu_select_note();
            return;
        }
    }

    {
        int lvl = level_at(x, y);

        /* outside every drop-down, a submenu stays as it is */
        if (lvl < 0 && g_depth) return;
        if (to_level(lvl, x, y)) return;
    }
    m = menu_get(g_popup);
    if (!m) return;

    over = (x >= g_popup_rect.left && x < g_popup_rect.right &&
            y >= g_popup_rect.top  && y < g_popup_rect.bottom)
           ? popup_item_at(m, g_popup_rect.top, y) : -1;

    if (over == g_hot) return;
    g_hot = over;

    overlay_suspend();
    popup_paint();
    overlay_resume();
    menu_select_note();
    if (over >= 0 && (m->item[over].flags & MF_POPUP)) open_sub();
}

void menu_release(int x, int y)
{
    struct menu *m = menu_get(g_popup);
    HWND hwnd = g_track_wnd;
    int chosen = -1;

    if (!g_tracking) return;

    if (g_depth) {
        int lvl = level_at(x, y);

        if (lvl < 0) return;                    /* the submenus stay */
        if (to_level(lvl, x, y)) return;        /* on the item that opened one */
        m = menu_get(g_popup);
    }
    if (m && x >= g_popup_rect.left && x < g_popup_rect.right &&
        y >= g_popup_rect.top && y < g_popup_rect.bottom)
        chosen = popup_item_at(m, g_popup_rect.top, y);

    /* an item with a submenu opens it rather than being chosen */
    if (chosen >= 0 && (m->item[chosen].flags & MF_POPUP)) {
        if (g_hot != chosen) { g_hot = chosen; popup_repaint(); }
        open_sub();
        return;
    }

    /*
     * **A BAR ITEM WITH NO DROP-DOWN IS CHOSEN WHERE IT IS RELEASED**,
     * which is how a maximised MDI child's restore box works: it is a
     * plain item at the right of the frame's bar. Nothing on a bar had
     * been anything but a popup before, so a press there did nothing.
     */
    if (chosen < 0) {
        struct window *tw = win_get(hwnd);
        struct menu *bar = tw ? menu_get(tw->menu) : NULL;
        int bi = menu_bar_hit(hwnd, x, y);

        if (bar && bi >= 0 && bi < bar->count
            && !(bar->item[bi].flags
                 & (MF_POPUP | MF_GRAYED | MF_DISABLED | MF_SEPARATOR))) {
            menu_choose(bar, bi);
            return;
        }
    }

    /* Releasing back on the bar item that opened the menu leaves it open,
       which is what makes click-then-click work as well as press-drag. */
    if (chosen < 0 && menu_bar_hit(hwnd, x, y) == g_bar_item) return;

    if (chosen >= 0) menu_choose(m, chosen);
    else menu_cancel();
}

void menu_cancel(void)
{
    HWND hwnd = g_track_wnd;

    if (!g_tracking) return;

    close_popup();
    g_tracking = 0;
    g_bar_item = -1;
    g_track_wnd = 0;
    ReleaseCapture();

    /* The bar item stops being inverted. */
    if (hwnd) wm_paint_nonclient(hwnd);
    menu_select_note();
}

/*
 * Whether a point is inside the drop-down that is open.
 *
 * **A PRESS INSIDE AN OPEN MENU IS NOT A PRESS SOMEWHERE ELSE.**
 * DefWindowProc dismissed the menu on any WM_LBUTTONDOWN, which is right
 * for a click on the window behind it and wrong for a click on the menu
 * itself - the press cancelled the tracking and the release then had
 * nothing to select from, so clicking an item did nothing at all.
 *
 * It had been that way since 9.2 and could not be seen, because the
 * drop-down was being painted over before anyone could look at it; see
 * BringWindowToTop. Two bugs in the same path, and the first one hid the
 * second.
 */
int menu_hits(int x, int y)
{
    if (!g_tracking || !g_popup) return 0;
    return level_at(x, y) >= 0;
}

int menu_tracking(void)
{
    return g_tracking;
}

/*
 * **WHILE A MENU IS OPEN THE MOUSE IS THE MENU'S, AND THE PROGRAM IS NOT
 * TOLD.** The tracking used to take the capture for the window and wait
 * for its window procedure to pass WM_MOUSEMOVE and the button messages
 * on to DefWindowProc - which a program that handles its own mouse does
 * not do. The first real machine found it through the two programs that
 * do exactly that: Minesweeper turns a button-up into a move in the game
 * and Clock into nothing, so a click on a menu item there chose nothing,
 * and Minesweeper's own SetCapture and ReleaseCapture took the mouse away
 * from a menu that went on believing it was open.
 *
 * 3.x tracked a menu in a loop of USER's own that never dispatched a
 * mouse message at all, and that is what this is: DispatchMessage asks
 * here first, with the point in screen coordinates, and a message the
 * menu answers never reaches a window procedure.
 *
 * **A DOUBLE CLICK ON THE SYSTEM MENU BOX STILL CLOSES THE WINDOW**: the
 * first click opened the menu, so the second arrives here, and it is
 * answered by closing the menu and sending what the double click means.
 */
static DWORD g_track_ms;

static int menu_mouse_body(UINT msg, int x, int y)
{
    struct menu *m;

    if (!g_tracking) return 0;

    switch (msg) {
    case WM_MOUSEMOVE:
    case WM_NCMOUSEMOVE:
        menu_track(x, y);
        return 1;

    case WM_LBUTTONDOWN:
    case WM_NCLBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_NCLBUTTONDBLCLK:
        /* A press on the drop-down is the first half of choosing. */
        if (menu_hits(x, y)) return 1;

        m = menu_get(g_popup);
        if (m && m->system && g_track_wnd &&
            wm_hit_test(g_track_wnd, x, y) == HTSYSMENU &&
            timer_ms() - g_track_ms <= GetDoubleClickTime()) {
            HWND hwnd = g_track_wnd;
            menu_cancel();
            PostMessage(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
            return 1;
        }

        /* On the bar of the window whose menu is open, another item. */
        if (g_track_wnd && menu_bar_hit(g_track_wnd, x, y) >= 0) {
            menu_press(g_track_wnd, x, y);
            return 1;
        }

        /* Anywhere else closes the menu, and the click is spent doing
           it - which is what 3.x did with the click that dismissed. */
        menu_cancel();
        return 1;

    case WM_LBUTTONUP:
    case WM_NCLBUTTONUP:
        menu_release(x, y);
        return 1;

    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
        if (msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) menu_cancel();
        return 1;
    }
    return 0;
}

/*
 * **A DROP-DOWN IS ON THE SCREEN, SO A WINDOW'S PAINT IS NOT CLIPPED
 * AGAINST IT.** 3.x made a popup menu a window of its own and the
 * clipping kept everybody else out; here it is pixels and a save-under,
 * which nothing a window draws knows about. So a window repainting under
 * an open menu paints over it - and the first real machine found the one
 * program that does that once a second: Clock, whose system menu was
 * erased a moment after it opened and could therefore never be used to
 * close it.
 *
 * The answer is that such a paint WAITS, which is what `next_dirty` asks
 * this for. The window stays marked, the drop-down closes and puts back
 * what it saved, and the paint then lands on top of that - so the clock
 * stands still while its menu is open, which is a stated deviation
 * rather than a hidden one: 3.x's would have kept going round it.
 */
int menu_popup_covers(const RECT *r)
{
    int k;

    if (!g_popup || !g_save_dc) return 0;
    if (!r) return 1;
    if (r->left < g_popup_rect.right && g_popup_rect.left < r->right &&
        r->top < g_popup_rect.bottom && g_popup_rect.top < r->bottom) return 1;
    for (k = 0; k < g_depth; k++) {
        const RECT *p = &g_parent[k].rect;

        if (r->left < p->right && p->left < r->right &&
            r->top < p->bottom && p->top < r->bottom) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* The keyboard route                                                  */

/*
 * **922 OF THE 1178 MENU ITEMS THE DISTRIBUTION SHIPS CARRY AN
 * AMPERSAND**, and every one of them has had its letter underlined on
 * this screen since 9.2 with nothing behind it. That is the same shape
 * 16.42 found in the sizing border and 16.43 in the system menu box:
 * chrome that is drawn, measured, and does nothing.
 *
 * The measurement settles the one question the design turns on.
 * **EXACTLY ONE DROP-DOWN IN THE WHOLE DISTRIBUTION SHARES A LETTER
 * BETWEEN TWO OF ITS OWN ITEMS** - PIFEDIT's Help menu, where "&Search
 * for Help on..." and "&Standard Options" are both S - so the rule that
 * a letter EXECUTES when it is unique and merely SELECTS when it is not
 * has precisely one reachable caller, and PIFEDIT is one of the nineteen
 * that run here. A simpler version would be right 43 times out of 44,
 * which is the kind of number that decides a thing rather than a
 * judgement about what programs probably do.
 *
 * And 55 items carry no ampersand at all, which is what the arrow keys
 * are for: the letter is the primary route and not the only one.
 */

static int upper(int c)
{
    return (c >= 'a' && c <= 'z') ? c - ('a' - 'A') : c;
}

/* The letter an item's ampersand marks, upper case, or 0 for none. */
static int item_mnemonic(const char *text)
{
    char buf[48];
    int accel;

    strip_accel(text, buf, (int)sizeof(buf), &accel);
    return accel >= 0 ? upper((unsigned char)buf[accel]) : 0;
}

/*
 * The next selectable item in `m` from `from`, wrapping.
 *
 * Separators and greyed items are skipped, which is what
 * `popup_item_at` already answers for the pointer - so the two routes
 * cannot disagree about what is selectable.
 */
static int popup_step(struct menu *m, int from, int dir)
{
    int i;

    if (m->count <= 0) return -1;
    for (i = 0; i < m->count; i++) {
        from = (from + dir + m->count) % m->count;
        if (!(m->item[from].flags & (MF_SEPARATOR | MF_GRAYED)))
            return from;
    }
    return -1;
}

/*
 * Which item a letter names, and how many answer to it.
 *
 * The search starts after `from` and wraps, which is what makes a
 * second press of the same letter move to the next match rather than
 * sitting on the first.
 */
static int popup_letter(struct menu *m, int vk, int from, int *count)
{
    int i, first = -1, next = -1;

    *count = 0;
    for (i = 0; i < m->count; i++) {
        if (m->item[i].flags & (MF_SEPARATOR | MF_GRAYED)) continue;
        if (item_mnemonic(m->item[i].text) != vk) continue;
        (*count)++;
        if (first < 0) first = i;
        if (next < 0 && i > from) next = i;
    }
    return next >= 0 ? next : first;
}

/* The same search over a menu BAR, where nothing is ever a separator. */
static int bar_letter(struct menu *m, int vk)
{
    int i;

    for (i = 0; i < m->count; i++) {
        if (m->item[i].flags & MF_GRAYED) continue;
        if (item_mnemonic(m->item[i].text) == vk) return i;
    }
    return -1;
}

/*
 * The window whose menu bar a keystroke is asking for.
 *
 * **THE ACTIVE WINDOW IS NOT ALWAYS THE ONE WITH THE MENU**, and 16.44
 * assumed it was because every program it was tested on is top-level.
 * An MDI child is active in its own right - milestone 5's active-caption
 * chain lights a frame and its child at once, and `SetActiveWindow` on a
 * group window is what Program Manager does on every click - so Alt on
 * this project's OWN SHELL reached a window with no menu bar at all and
 * opened nothing.
 *
 * Walking up is what an MDI frame does with the same question. It stops
 * at the first ancestor that has one, so a child with a menu of its own
 * keeps it.
 */
static HWND menu_bar_owner(HWND hwnd)
{
    int depth;

    for (depth = 0; hwnd && depth < 8; depth++) {
        if (GetMenu(hwnd)) return hwnd;
        hwnd = GetParent(hwnd);
    }
    return 0;
}

static void popup_repaint(void)
{
    overlay_suspend();
    popup_paint();
    overlay_resume();
}

/* Open a bar item from the keyboard, with an item already selected. */
static void key_open(HWND hwnd, int index, int dir)
{
    struct window *w = win_get(hwnd);
    struct menu *bar = w ? menu_get(w->menu) : NULL;
    struct menu *pm;

    if (!bar || index < 0 || index >= bar->count) return;
    if (!(bar->item[index].flags & MF_POPUP)) {
        /* A bar item that is not a popup is a command, and Enter or
           Down on one chooses it rather than opening nothing. */
        if (!(bar->item[index].flags & MF_GRAYED))
            menu_choose(bar, index);
        return;
    }

    if (g_popup) close_popup();
    g_bar_item = index;
    open_bar_item(hwnd, index);

    pm = menu_get(g_popup);
    if (pm) {
        g_hot = popup_step(pm, dir > 0 ? -1 : pm->count, dir);
        popup_repaint();
    }
}

/*
 * Menu mode entered from the keyboard: the bar item is selected and
 * NOTHING IS OPEN, which is a state the mouse never produces and which
 * the painter already draws - `menu_paint_bar` inverts `g_bar_item`
 * while tracking whether or not a drop-down hangs from it.
 */
static void key_enter(HWND hwnd, int index)
{
    if (g_tracking) return;
    g_tracking  = 1;
    g_track_wnd = hwnd;
    g_bar_item  = index;
    g_hot       = -1;
    g_popup     = 0;
    SetCapture(hwnd);
    SendMessage(hwnd, WM_INITMENU, (WPARAM)GetMenu(hwnd), 0);
    wm_paint_nonclient(hwnd);
}

/*
 * What SC_KEYMENU does when it comes back round, which is the whole
 * reason that message is POSTED rather than acted on where the key
 * arrived.
 *
 * A menu opened from the keyboard is modal exactly as one opened by the
 * pointer is, and the pointer's route reaches it from DispatchMessage -
 * so the keyboard's has to as well. Opening one from inside PeekMessage
 * would put a nested message pump underneath the loop that is delivering
 * the keystroke, which is the shape 16.8 records for a dialog and 16.26
 * for TERMINAL's polling loop.
 *
 * `ch` is the letter that asked, upper case, or zero for Alt and F10 -
 * which select the first item and open nothing, the state the pointer
 * never produces.
 */
void menu_key_enter(HWND hwnd, WORD ch)
{
    struct window *w = win_get(hwnd);
    struct menu *bar = w ? menu_get(w->menu) : NULL;
    int at;

    if (!bar || bar->count <= 0) return;

    if (!ch) {
        at = 0;
        while (at < bar->count && (bar->item[at].flags & MF_GRAYED)) at++;
        if (at >= bar->count) return;
        key_enter(hwnd, at);
        menu_select_note();
        return;
    }

    at = bar_letter(bar, upper(ch));
    if (at < 0) return;
    key_enter(hwnd, at);
    key_open(hwnd, at, 1);
    menu_select_note();
}

/*
 * A key while a menu is down, or the key that brings one down.
 *
 * Consulted from PeekMessage beside the keyboard hook, and for the same
 * reason: a menu owns the keyboard while it is open exactly as it owns
 * the mouse, so the key must not reach the focus. Answering non-zero
 * means the key is gone - which is what `hook_keyboard` already means
 * there, so the caller needed no new shape.
 */
static int g_alt_armed;
static volatile int g_alt_spent;

/*
 * A key the keyboard driver swallowed - the log's Ctrl+Alt+L - is still a
 * key between Alt's press and its release, and has to say so: unsaid,
 * the release read as Alt pressed alone and opened the menu bar, whose
 * repaint covered the log the key had just put up.
 *
 * And it says so about the RELEASE rather than by clearing the flag,
 * because the driver runs ahead of this file: Alt's press is still in
 * the queue when the L is swallowed, so a flag cleared then is armed
 * again a moment later. The release necessarily comes after both.
 */
void menu_disarm_alt(void) { g_alt_spent = 1; }

static int menu_key_body(UINT msg, WORD vk)
{
    struct menu *m;
    HWND hwnd;

    /*
     * Only a key, and that test is HERE rather than at the call site
     * because the answer means "the event is gone": an open menu owns
     * the keyboard and does not own the mouse, so a version that
     * swallowed everything while one was down would take the pointer
     * route away from the menu it had just opened.
     */
    if (msg != WM_KEYDOWN && msg != WM_KEYUP &&
        msg != WM_SYSKEYDOWN && msg != WM_SYSKEYUP)
        return 0;

    /* ---- not in a menu: the keys that ask for one ---- */
    if (!g_tracking) {
        /* **Ctrl+Esc IS THE TASK LIST**, since milestone 41 - 3.1's
           keystroke for it, which its USER turned into SC_TASKLIST to
           the active window, as Switch To on the system menu sends. */
        if (msg == WM_KEYDOWN && vk == VK_ESCAPE &&
            GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) {
            hwnd = GetActiveWindow();
            if (hwnd) PostMessage(hwnd, WM_SYSCOMMAND, SC_TASKLIST, 0);
            else taskman_request();
            return 1;
        }

        if (msg == WM_SYSKEYDOWN && vk == VK_MENU) {
            g_alt_armed = 1;
            return 0;
        }

        if (msg == WM_SYSKEYUP && vk == VK_MENU) {
            /*
             * **ALT ALONE OPENS THE BAR AND ALT WITH ANYTHING DOES
             * NOT**, which is the whole of what `g_alt_armed` is for: a key
             * arriving between the two clears it, so Alt+F4 and a
             * program's own Alt shortcut are not also a request for the
             * menu.
             */
            if (g_alt_spent) { g_alt_spent = 0; g_alt_armed = 0; }
            if (!g_alt_armed) return 0;
            g_alt_armed = 0;
            hwnd = menu_bar_owner(GetActiveWindow());
            if (hwnd) PostMessage(hwnd, WM_SYSCOMMAND, SC_KEYMENU, 0);
            return 1;
        }

        if (msg == WM_SYSKEYDOWN) {
            g_alt_armed = 0;
            hwnd = GetActiveWindow();
            if (!hwnd) return 0;

            /*
             * **Alt+Space IS A SPECIAL CASE HERE AND WAS NOT ONE IN
             * 3.x.** USER.EXE's own system menu is a MENU resource whose
             * bar item's text is a single space, so the keystroke was
             * the ordinary letter route applied to it. `GetSystemMenu`
             * has to hand a program the popup - that is the handle a
             * program edits - so there is no bar here to carry one.
             */
            /*
             * **AND IT IS THE FRAME'S, WHERE ALT+HYPHEN IS THE CHILD'S.**
             * An MDI child holds the activation here in its own right,
             * so Alt+Space opened the CHILD's system menu, and ClipBook
             * Viewer's Alt+Space then Maximize maximised its document
             * window rather than itself. 3.1 gave the frame Alt+Space
             * and the active child Alt+Hyphen - the hyphen being the text
             * of the MDI child system menu's own bar item, see above.
             */
            if (vk == VK_SPACE) {
                HWND top = hwnd;

                while (top && (GetWindowLong(top, GWL_STYLE) & WS_CHILD)
                       && GetParent(top))
                    top = GetParent(top);
                PostMessage(top ? top : hwnd, WM_SYSCOMMAND, SC_KEYMENU,
                            ' ');
                return 1;
            }
            if ((vk == VK_OEM_MINUS || vk == VK_SUBTRACT) &&
                (GetWindowLong(hwnd, GWL_STYLE) & WS_CHILD) &&
                (GetWindowLong(hwnd, GWL_STYLE) & WS_SYSMENU)) {
                PostMessage(hwnd, WM_SYSCOMMAND, SC_KEYMENU, ' ');
                return 1;
            }

            /*
             * **AND Alt+F4 IS HERE BECAUSE THE MENU NOW SAYS SO.** The
             * accelerator column draws "Alt+F4" against Close on every
             * system menu in the system, and a promise drawn and not
             * kept is the thing this milestone is about. Ctrl+Esc,
             * which Switch To names, came with the Task List in 41 and
             * is above, being no Alt key.
             */
            if (vk == VK_F4) {
                kprintf("menu: Alt+F4 closes window %u\n", (uint32_t)hwnd);
                SendMessage(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
                return 1;
            }

            /*
             * The letter, which asks the window that HAS a menu bar
             * rather than the one that is active - see menu_bar_owner,
             * where Alt+Space and Alt+F4 deliberately do not, because a
             * system menu and a close belong to the active window
             * itself.
             */
            {
                HWND owner = menu_bar_owner(hwnd);
                struct menu *bar = owner ? menu_get(GetMenu(owner)) : NULL;

                if (bar && bar_letter(bar, upper(vk)) >= 0) {
                    PostMessage(owner, WM_SYSCOMMAND, SC_KEYMENU,
                                (LPARAM)upper(vk));
                    return 1;
                }
            }
            return 0;           /* not ours: the program may want it */
        }

        /* F10 is the other way in, and arrives without Alt. */
        if (msg == WM_KEYDOWN && vk == VK_F10) {
            hwnd = menu_bar_owner(GetActiveWindow());
            if (hwnd) PostMessage(hwnd, WM_SYSCOMMAND, SC_KEYMENU, 0);
            return 1;
        }
        return 0;
    }

    /* ---- in a menu: every key belongs to it ---- */
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return 1;

    hwnd = g_track_wnd;
    m = menu_get(g_popup);

    switch (vk) {
    case VK_ESCAPE:
        /* One level at a time: a drop-down closes back to its bar item,
           and only then does the bar itself go. */
        if (g_depth) {
            close_sub();
        } else if (m && g_bar_item >= 0) {
            close_popup();
            wm_paint_nonclient(hwnd);
        } else {
            menu_cancel();
        }
        return 1;

    case VK_MENU:
    case VK_F10:
        menu_cancel();
        return 1;

    case VK_LEFT:
    case VK_RIGHT: {
        struct window *w = win_get(hwnd);
        struct menu *bar = w ? menu_get(w->menu) : NULL;
        int dir = (vk == VK_RIGHT) ? 1 : -1;
        int next;

        /* Right on an item with a submenu opens it, its first item
           selected; Left in a submenu goes back to the one under it. */
        if (m && dir > 0 && g_hot >= 0 && (m->item[g_hot].flags & MF_POPUP)) {
            struct menu *sm;

            open_sub();
            if (g_depth && (sm = menu_get(g_popup)) != NULL) {
                g_hot = popup_step(sm, -1, 1);
                popup_repaint();
            }
            return 1;
        }
        if (dir < 0 && g_depth) { close_sub(); return 1; }

        if (!bar || bar->count <= 0 || g_bar_item < 0) return 1;
        next = (g_bar_item + dir + bar->count) % bar->count;
        if (m) key_open(hwnd, next, 1);
        else { g_bar_item = next; wm_paint_nonclient(hwnd); }
        return 1;
    }

    case VK_DOWN:
    case VK_UP:
        if (!m) {
            key_open(hwnd, g_bar_item, vk == VK_DOWN ? 1 : -1);
        } else {
            g_hot = popup_step(m, g_hot, vk == VK_DOWN ? 1 : -1);
            popup_repaint();
        }
        return 1;

    case VK_RETURN:
        if (!m) key_open(hwnd, g_bar_item, 1);
        else if (g_hot >= 0 && (m->item[g_hot].flags & MF_POPUP)) {
            struct menu *sm;

            open_sub();
            if (g_depth && (sm = menu_get(g_popup)) != NULL) {
                g_hot = popup_step(sm, -1, 1);
                popup_repaint();
            }
        }
        else if (g_hot >= 0) menu_choose(m, g_hot);
        return 1;

    default: {
        int at, count;

        if (!m) {
            struct window *w = win_get(hwnd);
            struct menu *bar = w ? menu_get(w->menu) : NULL;
            if (bar) {
                at = bar_letter(bar, upper(vk));
                if (at >= 0) key_open(hwnd, at, 1);
            }
            return 1;
        }

        at = popup_letter(m, upper(vk), g_hot, &count);
        if (at < 0) return 1;

        /*
         * **ONE MATCH EXECUTES AND SEVERAL ONLY SELECT**, which is the
         * behaviour PIFEDIT's Help menu is the distribution's single
         * reachable instance of: two items whose letter is S, so the
         * first press moves to one and the second moves to the other
         * rather than either of them happening at once.
         */
        if (count == 1 && (m->item[at].flags & MF_POPUP)) {
            struct menu *sm;

            g_hot = at;
            popup_repaint();
            open_sub();
            if (g_depth && (sm = menu_get(g_popup)) != NULL) {
                g_hot = popup_step(sm, -1, 1);
                popup_repaint();
            }
        } else if (count == 1) {
            menu_choose(m, at);
        } else {
            g_hot = at;
            popup_repaint();
        }
        return 1;
    }
    }
}

/* The two consulted routes, each noting what WM_MENUSELECT should say
   once the event has been handled. */
int menu_key(UINT msg, WORD vk)
{
    int r = menu_key_body(msg, vk);
    if (r) menu_select_note();
    return r;
}

int menu_mouse(UINT msg, int x, int y)
{
    int r = menu_mouse_body(msg, x, y);
    if (r) menu_select_note();
    return r;
}

void menu_init(void)
{
    int i;

    for (i = 0; i < MAX_MENUS; i++) g_menus[i].in_use = 0;
    g_menus_used = g_menus_peak = 0;
    g_tracking = 0;
    g_bar_item = -1;
    g_hot = -1;
    kprintf("usr: %u menus, %u items each\n",
            (uint32_t)MAX_MENUS, (uint32_t)MAX_ITEMS);
}

/*
 * The popup behind a bar item, by position.
 *
 * A menu built from a resource is a tree the caller never saw being
 * built, so this is how a program reaches into one it did not assemble
 * itself - to grey an item out, or to put a tick beside one. `id` holds
 * the HMENU when the item is a popup, which is why there is nothing to
 * look up.
 */
/*
 * How many items a menu has, which is what a program iterating one asks
 * first. Wanted by five of the twenty-four shipped applications, and it
 * is the only way to check that a call which CHANGES a menu did - see
 * apitest's ChangeMenu pass, where a version that answered TRUE and did
 * nothing would otherwise have passed.
 */
int GetMenuItemCount(HMENU menu)
{
    struct menu *m = menu_get(menu);

    return m ? m->count : -1;
}

HMENU GetSubMenu(HMENU menu, int pos)
{
    struct menu *m = menu_get(menu);

    if (!m || pos < 0 || pos >= m->count) return 0;
    if (!(m->item[pos].flags & MF_POPUP)) return 0;
    return (HMENU)m->item[pos].id;
}

/*
 * **MF_BYCOMMAND SEARCHES THE SUBMENUS TOO**, which is the whole reason
 * a program can write CheckMenuItem(GetMenu(hwnd), IDM_SECONDS, ...)
 * without knowing which popup the item sits in. **A MENU BAR CONTAINS
 * NOTHING BUT POPUPS**, so a search that stops at the top level finds
 * nothing in any application's menu at all - which is what this file
 * did until 16.43, in four separate copies of the same scan.
 *
 * `EnableMenuItem` is imported by nineteen of the twenty-four and
 * `CheckMenuItem` by eighteen, behind only `GetMenu`. CLOCK's startup
 * makes three of those calls in a row and every one answered -1.
 *
 * **THE MENU THE ITEM WAS FOUND IN COMES BACK WITH IT**, because it is
 * not necessarily the one that was asked - and that is exactly what the
 * four copies could not express, which is why they were four. Deleting
 * an item found two levels down has to shorten the menu it is IN.
 *
 * The depth cap is the same assertion `neres.c` makes about a resource
 * tree: a menu cannot contain itself through any route a caller built,
 * so a cycle means the structure has been corrupted and following it is
 * worse than refusing.
 */
static int item_find_at(struct menu *m, UINT item, UINT flags,
                        struct menu **owner, int depth)
{
    int i;

    if (!m || depth > 8) return -1;
    if (owner) *owner = m;

    if (flags & MF_BYPOSITION)
        return (int)item < m->count ? (int)item : -1;

    for (i = 0; i < m->count; i++)
        if (!(m->item[i].flags & MF_POPUP) && m->item[i].id == item)
            return i;

    for (i = 0; i < m->count; i++)
        if (m->item[i].flags & MF_POPUP) {
            struct menu *sub = menu_get((HMENU)m->item[i].id);
            int at;

            if (!sub || sub == m) continue;
            at = item_find_at(sub, item, flags, owner, depth + 1);
            if (at >= 0) return at;
        }

    if (owner) *owner = m;
    return -1;
}

static int item_find(struct menu *m, UINT item, UINT flags,
                     struct menu **owner)
{
    return item_find_at(m, item, flags, owner, 0);
}

/*
 * Tick an item, or grey one out.
 *
 * CheckMenuItem and EnableMenuItem are the same operation with different
 * bits, which is why they share this: find the item, clear the bits in
 * the group being set, and set the ones asked for. Returning the
 * PREVIOUS state is what lets a program toggle without tracking.
 *
 * MF_BYPOSITION is the flag that decides what `item` MEANS - an index or
 * a command id - and getting it backwards ticks the wrong item, which is
 * visible and harmless and therefore easy to leave wrong for a long
 * time.
 */
int menu_set_state(HMENU menu, UINT item, UINT flags, UINT group)
{
    struct menu *owner = NULL;
    int found = item_find(menu_get(menu), item, flags, &owner);
    UINT prev;

    if (found < 0 || !owner) return -1;

    prev = owner->item[found].flags & group;
    owner->item[found].flags &= ~group;
    owner->item[found].flags |= (flags & group);
    return (int)prev;
}


/*
 * **DeleteMenu TAKES AN ITEM OUT, AND THE INDICES AFTER IT MOVE.** That
 * is the whole of the difference from EnableMenuItem with MF_GRAYED, and
 * it is why a program that deletes by position has to delete backwards -
 * a rule nothing here can enforce and which the caller has always owned.
 *
 * Wanted by ten of the twenty-four, all of them for the same thing: a
 * menu built from a resource with every item a program might ever need,
 * with the ones this run does not want removed at startup. CONTROL.EXE
 * and PIFEDIT both do exactly that.
 *
 * **A POPUP'S SUBMENU IS NOT DESTROYED WITH IT.** Windows kept that
 * distinction between DeleteMenu and RemoveMenu, and it matters: a
 * program that pulls a popup out to put it somewhere else would
 * otherwise be left holding a handle to nothing.
 */
BOOL DeleteMenu(HMENU h, UINT item, UINT flags)
{
    struct menu *owner = NULL;
    int i, found = item_find(menu_get(h), item, flags, &owner);

    if (found < 0 || !owner) return FALSE;

    /* The menu shortened is the one the item was IN, which for a command
       id may be two levels below the one that was asked. */
    for (i = found; i < owner->count - 1; i++)
        owner->item[i] = owner->item[i + 1];
    owner->count--;
    return TRUE;
}

/*
 * **InsertMenu PUTS AN ITEM IN FRONT OF ANOTHER ONE**, which is the
 * half of ChangeMenu 16.17 left out rather than fake: an insert done as an
 * append puts the item in the wrong place, and a menu that looks right
 * and reads wrong is the failure this project keeps meeting.
 *
 * Seven of the twenty-four want it. The item it names is found the same
 * two ways everything else in this file finds one - by position or by
 * command id - and MF_BYPOSITION is what says which. **Inserting before
 * the count is appending**, which is documented and is what a program
 * building a menu in a loop relies on.
 */
BOOL InsertMenu(HMENU h, UINT before, UINT flags, UINT id, LPCSTR text)
{
    struct menu *m = menu_get(h);
    struct menu *owner = m;
    int i, at;

    if (!m) return FALSE;

    /* **0xFFFF BY POSITION MEANS THE END**, which is what makes
       InsertMenu able to append and is why the by-position case is not
       simply item_find: that value is not an index. */
    if (flags & MF_BYPOSITION) {
        at = (before == 0xFFFF || (int)before >= m->count)
             ? m->count : (int)before;
    } else {
        at = item_find(m, before, flags, &owner);
        if (at < 0 || !owner) return FALSE;
    }

    if (owner->count >= MAX_ITEMS) return FALSE;

    for (i = owner->count; i > at; i--) owner->item[i] = owner->item[i - 1];
    owner->count++;

    owner->item[at].flags = flags & ~(UINT)MF_BYPOSITION;
    owner->item[at].id    = id;
    item_face(&owner->item[at], flags, text);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Milestone 16.25: what a menu holds, and a popup of one's own       */
/* ------------------------------------------------------------------ */

/* An item by id or by position: `item_find` above, which is the FOURTH
   copy of this scan and the one that all of them became. The other
   three were in menu_set_state, DeleteMenu and InsertMenu, and none of
   the four looked into a popup - see item_find for what that cost. */

/*
 * **GetMenuState ANSWERS 0xFFFF FOR AN ITEM THAT IS NOT THERE**, and
 * not zero - zero is a perfectly ordinary state, meaning enabled and
 * unchecked, so a caller that tested for it would treat every plain
 * item as missing. That is the shape of refusal this project keeps
 * meeting from the other side.
 *
 * For a POPUP the answer carries the number of items in its high byte,
 * which is how a program walked a menu tree without asking twice.
 */
UINT GetMenuState(HMENU h, UINT item, UINT flags)
{
    struct menu *owner = NULL;
    int at = item_find(menu_get(h), item, flags, &owner);

    if (at < 0 || !owner) return 0xFFFF;

    if (owner->item[at].flags & MF_POPUP) {
        struct menu *sub = menu_get((HMENU)owner->item[at].id);

        return (UINT)(owner->item[at].flags
                      | ((sub ? (UINT)sub->count : 0) << 8));
    }
    return owner->item[at].flags;
}

UINT GetMenuItemID(HMENU h, int pos)
{
    struct menu *m = menu_get(h);

    if (!m || pos < 0 || pos >= m->count) return (UINT)-1;

    /* **A POPUP HAS NO COMMAND ID AND ANSWERS -1**, because what is in
       that field is an HMENU. A caller handed the menu handle as an id
       would post it as a WM_COMMAND. */
    if (m->item[pos].flags & MF_POPUP) return (UINT)-1;
    if (m->item[pos].flags & MF_SEPARATOR) return 0;
    return m->item[pos].id;
}

/*
 * The text back, and **the count EXCLUDES the terminator** - the same
 * answer GetClassName gives in 16.24 and atom_name gives in atom.c, and
 * the opposite of RegQueryValue in 16.23. Three calls that look identical
 * and are not, which is why each says so where it is written.
 *
 * A null buffer asks for the LENGTH rather than the text, which is how
 * a program sizes one before allocating it.
 */
int GetMenuString(HMENU h, UINT item, char *buf, int max, UINT flags)
{
    struct menu *owner = NULL;
    const char *s;
    int at, n;

    at = item_find(menu_get(h), item, flags, &owner);
    if (at < 0 || !owner) return 0;
    s = owner->item[at].text;

    if (!buf || max <= 0) {
        for (n = 0; s[n]; n++) ;
        return n;
    }
    for (n = 0; s[n] && n < max - 1; n++) buf[n] = s[n];
    buf[n] = 0;
    return n;
}

/*
 * **ModifyMenu REPLACES AN ITEM IN PLACE, WHICH IS NOT DeleteMenu PLUS
 * InsertMenu.** Doing it as those two moves everything after it and
 * loses its position when the item is named by id rather than by
 * position - and a program that renames its Undo item every time the
 * user does something would slowly reverse its own Edit menu.
 */
BOOL ModifyMenu(HMENU h, UINT item, UINT flags, UINT newid, LPCSTR text)
{
    struct menu *owner = NULL;
    int at = item_find(menu_get(h), item, flags, &owner);

    if (at < 0 || !owner) return FALSE;

    owner->item[at].flags = flags & ~(UINT)MF_BYPOSITION;
    owner->item[at].id    = newid;
    item_face(&owner->item[at], flags, text ? text : "");
    return TRUE;
}

/*
 * **A POPUP WHERE THE PROGRAM SAYS, RATHER THAN UNDER A BAR ITEM.**
 *
 * The tracking is the same tracking - one drop-down, painted onto the
 * screen over a save-under, with the mouse captured - so what this adds
 * is a position and a LOOP. It is modal in exactly the sense 16.8
 * settled for a dialog: nothing is disabled and nothing is locked, the
 * call simply does not return until the menu has been dismissed, and
 * the loop it runs pumps everybody's messages so the screen behind it
 * keeps repainting.
 *
 * `g_bar_item` is -1 throughout, which is what says there is no bar
 * item to invert and no bar to slide along.
 */
BOOL TrackPopupMenu(HMENU h, UINT flags, int x, int y, int reserved,
                    HWND owner, const RECT *unused)
{
    struct menu *m = menu_get(h);
    HDC hdc;
    MSG msg;
    int pw, ph;

    (void)reserved; (void)unused;
    if (!m || g_tracking) return FALSE;

    /* And the same for a menu tracked on its own - a system menu says
       so in the high word, as 3.1's did. Before measuring, for the same
       reason as from the bar. */
    SendMessage(owner, WM_INITMENUPOPUP, (WPARAM)h,
                MAKELONG(0, m->system ? 1 : 0));
    m = menu_get(h);
    if (!m) return FALSE;

    hdc = GetDC(0);
    if (!hdc) return FALSE;
    popup_measure(hdc, m, &pw, &ph, &g_popup_col);
    ReleaseDC(0, hdc);

    /* TPM_CENTERALIGN and TPM_RIGHTALIGN move the menu relative to the
       point rather than the point relative to the menu, which is the
       way round that lets a program align one under a toolbar button. */
    if (flags & TPM_CENTERALIGN)     x -= pw / 2;
    else if (flags & TPM_RIGHTALIGN) x -= pw;

    /* And it must not fall off the screen, which is the one thing a
       caller cannot check for itself: it does not know how big the
       menu it is asking for will turn out to be. */
    if (x + pw > (int)fb_width())  x = (int)fb_width() - pw;
    if (y + ph > (int)fb_height()) y = (int)fb_height() - ph;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    g_tracking  = 1;
    g_track_ms  = timer_ms();
    g_track_wnd = owner;
    g_bar_item  = -1;
    g_hot       = -1;
    g_popup     = h;
    g_popup_rect.left   = (int16_t)x;
    g_popup_rect.top    = (int16_t)y;
    g_popup_rect.right  = (int16_t)(x + pw);
    g_popup_rect.bottom = (int16_t)(y + ph);

    SetCapture(owner);
    SendMessage(owner, WM_INITMENU, (WPARAM)h, 0);

    /* Nothing may still be waiting to paint, or it lands on top of the
       drop-down a moment after it is drawn. 16.21's rule, and this is its
       third call site. */
    msg_flush_paints();

    overlay_suspend();
    popup_save();
    popup_paint();
    overlay_resume();
    menu_select_note();

    kprintf("usr: popup menu tracking at %d,%d\n", x, y);

    while (g_tracking) {
        if (!GetMessage(&msg, 0, 0, 0)) {
            /* A WM_QUIT belongs to the program that posted it, so the
               menu closes and the quit is put back for whoever's loop
               runs next. Swallowing it leaves a program that asked to
               exit still running - 16.8's rule for a dialog, unchanged. */
            menu_cancel();
            PostQuitMessage((int)msg.wParam);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return TRUE;
}

/*
 * **HiliteMenuItem HIGHLIGHTS A MENU BAR ITEM WITHOUT OPENING IT**, and
 * that is a thing a program does rather than a thing the system does -
 * which is why it exists at all. WRITE.EXE brackets one of its own
 * operations with it: highlight the item, do the work, unhighlight, so
 * the user can see which menu the machine is busy on.
 *
 * The state change IS menu_set_state - the same by-command / by-position
 * resolution every other state call uses - so what is left here is the
 * repaint, which the caller cannot do for itself because the bar is
 * non-client area.
 *
 * **MF_UNHILITE IS ZERO**, so "unhighlight" arrives as the absence of
 * MF_HILITE rather than as a flag of its own, and a version that tested
 * for a bit would never turn one off. WRITE's two calls are
 * MF_HILITE|MF_MOUSESELECT and MF_MOUSESELECT alone, which is exactly
 * that pair; MF_MOUSESELECT says the highlight came from the pointer and
 * changes nothing here.
 */
BOOL HiliteMenuItem(HWND hwnd, HMENU menu, UINT item, UINT flags)
{
    int prev;

    if (!win_get(hwnd)) return FALSE;

    prev = menu_set_state(menu, item, flags, MF_HILITE);
    if (prev < 0) return FALSE;

    /* Nothing to repaint if nothing changed, which matters because a
       redundant non-client paint is what 16.9 found wiping out a menu. */
    if ((UINT)prev != (flags & MF_HILITE)) wm_paint_nonclient(hwnd);
    return TRUE;
}

/* ------------------------------------------------------------------ */

/*
 * **WHERE AN ITEM IS FOUND IS CHECKED BY NOBODY.** A menu that ticks
 * the wrong item is visible; a menu that ticks NO item looks exactly
 * like one whose setting is off, and that is what every application's
 * CheckMenuItem did here before 16.43 - the id was in a popup and the
 * search stopped at the bar. So it is checked against arithmetic, on
 * menus built here with no window, no screen and nothing painted.
 *
 * The tree is the shape a real menu bar has: a bar holding one popup,
 * that popup holding an item and a second popup, and that one holding
 * an item two levels down.
 *
 * Eleven bits, 2047 when every one holds.
 */
void menu_selftest(void)
{
    HMENU bar, sub, deep;
    int score = 0;
    char buf[32];

    bar  = CreateMenu();
    sub  = CreatePopupMenu();
    deep = CreatePopupMenu();

    if (!bar || !sub || !deep) {
        kprintf("menu: SELFTEST WRONG, no menus to build on\n");
        return;
    }

    AppendMenu(sub,  MF_STRING, 101, "&Seconds");
    AppendMenu(sub,  MF_STRING, 102, "Da&te");
    AppendMenu(sub,  MF_POPUP, (UINT)deep, "M&ore");
    AppendMenu(deep, MF_STRING, 201, "&Deep");
    AppendMenu(bar,  MF_POPUP, (UINT)sub, "&Settings");

    /*
     * 1. **THE ITEM IS IN THE POPUP AND THE SEARCH STARTS AT THE BAR**,
     *    which is what a program writes and what nothing here could do:
     *    CLOCK's startup makes three of these in a row.
     */
    if (menu_set_state(bar, 101, MF_CHECKED, MF_CHECKED) == 0)
        score |= 1 << 0;

    /*
     * 2. And it is reported back from the same starting point.
     *
     *    **THE 0xFFFF HAS TO BE EXCLUDED OR THIS BIT CANNOT FAIL**: the
     *    not-found answer has every flag bit set in it, so `state &
     *    MF_CHECKED` is true for an item that is not there. Caught by
     *    running the check in the wrong direction, where this was the
     *    one recursion bit that still passed.
     */
    if (GetMenuState(bar, 101, MF_BYCOMMAND) != 0xFFFF
        && (GetMenuState(bar, 101, MF_BYCOMMAND) & MF_CHECKED) == MF_CHECKED)
        score |= 1 << 1;

    /* 3. Greying is the same operation with different bits, so it has to
          reach just as far - and must not disturb the check. */
    if (menu_set_state(bar, 101, MF_GRAYED, MF_GRAYED | MF_DISABLED) == 0
        && (GetMenuState(bar, 101, MF_BYCOMMAND) & MF_GRAYED)
        && (GetMenuState(bar, 101, MF_BYCOMMAND) & MF_CHECKED))
        score |= 1 << 2;

    /* 4. Two levels down, because a search that only opens the first
          popup passes every test a one-level tree can pose. */
    if (menu_set_state(bar, 201, MF_CHECKED, MF_CHECKED) == 0
        && (GetMenuState(bar, 201, MF_BYCOMMAND) & MF_CHECKED))
        score |= 1 << 3;

    /*
     * 5. **AND MF_BYPOSITION DOES NOT RECURSE**, which is the other half
     *    of the rule: a position is an index into the menu that was
     *    asked and nothing else. Position 0 of the bar is the POPUP, so
     *    its state has to come back with MF_POPUP set rather than being
     *    the first item of the drop-down.
     */
    if (GetMenuState(bar, 0, MF_BYPOSITION) & MF_POPUP) score |= 1 << 4;

    /* 6. An id that is nowhere in the tree is still refused, which is
          what says the recursion ends rather than wrapping. */
    if (menu_set_state(bar, 999, MF_CHECKED, MF_CHECKED) < 0
        && GetMenuState(bar, 999, MF_BYCOMMAND) == 0xFFFF)
        score |= 1 << 5;

    /*
     * 7. Reading a string from two levels down - **WITH ITS AMPERSAND**,
     *    which is what Windows answered and what a program setting a
     *    menu item from another one depends on. The ampersand is
     *    stripped where the item is DRAWN and nowhere else; this check
     *    asserted 'D' at the front and was itself what failed.
     */
    if (GetMenuString(bar, 201, buf, (int)sizeof(buf), MF_BYCOMMAND) == 5
        && buf[0] == '&' && buf[4] == 'p')
        score |= 1 << 6;

    /* 8. Renaming in place, keeping the item where it was - which is
          what ModifyMenu is for and why it is not delete plus insert. */
    if (ModifyMenu(bar, 102, MF_STRING, 102, "&Date")
        && GetMenuItemID(sub, 1) == 102
        && GetMenuString(sub, 1, buf, (int)sizeof(buf), MF_BYPOSITION) == 5)
        score |= 1 << 7;

    /*
     * 9. **AN INSERT BY COMMAND GOES INTO THE MENU THE ITEM IS IN**, not
     *    into the one that was asked - which is the whole reason the
     *    finder hands back the owner. Inserted before 102, it is the
     *    submenu that grows and the bar that does not.
     */
    if (InsertMenu(bar, 102, MF_STRING, 103, "&New")
        && GetMenuItemCount(sub) == 4 && GetMenuItemCount(bar) == 1
        && GetMenuItemID(sub, 1) == 103)
        score |= 1 << 8;

    /* 10. And a delete by command shortens that same submenu. */
    if (DeleteMenu(bar, 103, MF_BYCOMMAND)
        && GetMenuItemCount(sub) == 3 && GetMenuItemCount(bar) == 1
        && GetMenuItemID(sub, 1) == 102)
        score |= 1 << 9;

    /*
     * 11. **A MENU THAT CONTAINS ITSELF IS REFUSED RATHER THAN
     *     FOLLOWED.** Nothing a caller can build should produce one, so
     *     a cycle means the structure is corrupt - and the depth cap is
     *     the same assertion `neres.c` makes about a resource tree.
     *     Without it this call does not return.
     */
    AppendMenu(deep, MF_POPUP, (UINT)bar, "&Loop");
    if (menu_set_state(bar, 999, MF_CHECKED, MF_CHECKED) < 0)
        score |= 1 << 10;

    DestroyMenu(deep);
    DestroyMenu(sub);
    DestroyMenu(bar);

    if (score == 2047)
        kprintf("menu: selftest OK, %d of 2047\n", score);
    else
        kprintf("menu: SELFTEST WRONG, %d of 2047\n", score);
}

/*
 * **WHERE A KEYSTROKE LANDS IS CHECKED BY NOBODY EITHER**, and it is
 * worse than the tick: a menu that selects the wrong item looks like a
 * menu, and one that selects a separator looks like a menu with a navy
 * bar in it that nobody would think to call a bug. So the walk is
 * checked against arithmetic here, on menus built with no window and no
 * screen, exactly as `menu_selftest` is.
 *
 * **AND apitest.exe CANNOT SEE ANY OF IT.** `menu_key` is consulted from
 * PeekMessage and a module run as a boot check has a quit posted at it,
 * so no dialog here ever pumps a message - 16.19's rule, which 16.40
 * escaped only because a playback hook is ASKED for input rather than
 * consulted about it. A menu is consulted. So this is the half a
 * program cannot reach and the fifteen bits in `ApiTestMenuProc` are
 * the half the kernel cannot: one sees the walk and the other sees the
 * resource, and neither can see the other's failure.
 *
 * The menu is the shape a real drop-down has - a greyed item, two
 * separators, and two items sharing a letter, which is PIFEDIT's Help
 * menu and the distribution's ONE instance of a shared one.
 *
 * Ten bits, 1023 when every one holds.
 */
void menu_key_selftest(void)
{
    HMENU pop, bar, sub;
    int score = 0, n;
    char buf[32];
    int accel;

    pop = CreatePopupMenu();
    bar = CreateMenu();
    sub = CreatePopupMenu();
    if (!pop || !bar || !sub) {
        kprintf("menu: KEY SELFTEST WRONG, no menus to build on\n");
        return;
    }

    AppendMenu(pop, MF_STRING | MF_GRAYED, 301, "&Undo\tCtrl+Z");
    AppendMenu(pop, MF_SEPARATOR, 0, "");
    AppendMenu(pop, MF_STRING, 302, "Cu&t\tCtrl+X");
    AppendMenu(pop, MF_STRING, 303, "&Search for Help on...");
    AppendMenu(pop, MF_SEPARATOR, 0, "");
    AppendMenu(pop, MF_STRING, 304, "&Standard Options");
    AppendMenu(pop, MF_STRING, 305, "No letter at all");

    /*
     * 1. **THE LABEL STOPS AT THE TAB.** The accelerator is part of the
     *    item's string and the two are split where it is drawn; left in,
     *    the tab reaches the font, which covers printable ASCII and maps
     *    everything else to FONT_MISSING - so nine of the nineteen
     *    applications running here drew "Undo?Ctrl+Z" in their menus,
     *    with a question mark, from 9.2 until now.
     */
    strip_accel("&Undo\tCtrl+Z", buf, (int)sizeof buf, &accel);
    if (buf[0] == 'U' && buf[4] == 0 && accel == 0) score |= 1 << 0;

    /* 2. And what follows it is the column, which is NULL when there is
          no tab rather than an empty string - a caller measures it. */
    if (item_keys("&Undo\tCtrl+Z")
        && item_keys("&Undo\tCtrl+Z")[0] == 'C'
        && !item_keys("&Undo")
        && !item_keys("Trailing tab\t")) score |= 1 << 1;

    /*
     * 3. **THE WALK SKIPS A SEPARATOR AND A GREYED ITEM**, which is what
     *    `popup_item_at` already answers for the pointer - so the two
     *    routes cannot disagree about what is selectable. From nothing
     *    selected, Down lands on Cut: item 0 is greyed and item 1 is a
     *    separator.
     */
    if (popup_step(menu_get(pop), -1, 1) == 2) score |= 1 << 2;

    /* 4. And Up from nothing selected lands on the last selectable one,
          which is the wrap rather than a special case. */
    if (popup_step(menu_get(pop), 7, -1) == 6) score |= 1 << 3;

    /* 5. It wraps at both ends. */
    if (popup_step(menu_get(pop), 6, 1) == 2
        && popup_step(menu_get(pop), 2, -1) == 6) score |= 1 << 4;

    /*
     * 6. **A LETTER WITH ONE MATCH REPORTS ONE**, which is what decides
     *    whether it executes or merely selects.
     */
    if (popup_letter(menu_get(pop), 'T', -1, &n) == 2 && n == 1)
        score |= 1 << 5;

    /*
     * 7. **AND TWO MATCHES REPORT TWO AND CYCLE.** PIFEDIT's Help menu
     *    is the only drop-down in the whole distribution where this can
     *    happen - "&Search for Help on..." and "&Standard Options" - so
     *    the rule has exactly one reachable caller and is measured
     *    rather than assumed.
     */
    if (popup_letter(menu_get(pop), 'S', -1, &n) == 3 && n == 2
        && popup_letter(menu_get(pop), 'S', 3, &n) == 5 && n == 2
        && popup_letter(menu_get(pop), 'S', 5, &n) == 3 && n == 2)
        score |= 1 << 6;

    /* 8. A letter nothing answers to is not item zero. */
    if (popup_letter(menu_get(pop), 'Q', -1, &n) < 0 && n == 0)
        score |= 1 << 7;

    /*
     * 9. **A GREYED ITEM'S LETTER DOES NOT ANSWER**, or Alt+U on a menu
     *    whose Undo is greyed would execute it - the one place where the
     *    keyboard could do what the pointer is refused.
     */
    if (popup_letter(menu_get(pop), 'U', -1, &n) < 0 && n == 0)
        score |= 1 << 8;

    /*
     * 10. The bar is the same search with no separators in it, and a
     *     greyed bar item is still refused.
     */
    AppendMenu(bar, MF_POPUP, (UINT)sub, "&File");
    AppendMenu(bar, MF_POPUP | MF_GRAYED, (UINT)sub, "&Edit");
    if (bar_letter(menu_get(bar), 'F') == 0
        && bar_letter(menu_get(bar), 'E') < 0
        && bar_letter(menu_get(bar), 'Z') < 0) score |= 1 << 9;

    DestroyMenu(sub);
    DestroyMenu(bar);
    DestroyMenu(pop);

    if (score == 1023)
        kprintf("menu: key selftest OK, %d of 1023\n", score);
    else
        kprintf("menu: KEY SELFTEST WRONG, %d of 1023\n", score);
}

/*
 * RemoveMenu takes an item out without destroying a popup under it,
 * which is the difference from DeleteMenu in Windows - and DeleteMenu
 * here destroys nothing either (see above), so the two are one function.
 * Office 4.2's MSSETUP.DLL is what asked.
 */
BOOL RemoveMenu(HMENU h, UINT item, UINT flags)
{
    return DeleteMenu(h, item, flags);
}

/*
 * **A SUBMENU IS A SECOND DROP-DOWN ON A STACK**, opened beside the item
 * that names it, and this asks the stack the questions the pointer and
 * the keyboard ask it, on the real screen through the real save-unders:
 * a submenu opened beside its item, where a point is, that returning to
 * the item that opened one keeps it, that any other item of the drop-down
 * under it closes it, and that closing the menu closes every level. Eight
 * bits, and the screen is as it was afterwards.
 */
void menu_cascade_selftest(void)
{
    HMENU top = CreatePopupMenu(), sub = CreatePopupMenu();
    struct menu *m;
    HDC hdc;
    int score = 0, pw, ph, ix, iy;

    if (!top || !sub || g_tracking) {
        kprintf("menu: CASCADE SELFTEST WRONG, no menus to build on\n");
        if (top) DestroyMenu(top);
        if (sub) DestroyMenu(sub);
        return;
    }
    AppendMenu(top, MF_STRING, 401, "&First");
    AppendMenu(top, MF_POPUP, (UINT)sub, "&Distort");
    AppendMenu(sub, MF_STRING, 402, "&Twirl...");
    AppendMenu(sub, MF_STRING, 403, "&Wave...");
    m = menu_get(top);
    hdc = GetDC(0);
    if (!m || !hdc) {
        kprintf("menu: CASCADE SELFTEST WRONG, no screen\n");
        if (hdc) ReleaseDC(0, hdc);
        DestroyMenu(sub); DestroyMenu(top);
        return;
    }
    popup_measure(hdc, m, &pw, &ph, &g_popup_col);
    ReleaseDC(0, hdc);

    g_tracking = 1;
    g_track_wnd = 0;
    g_bar_item = -1;
    g_popup = top;
    g_popup_rect.left = 40;
    g_popup_rect.top = 40;
    g_popup_rect.right = (int16_t)(40 + pw);
    g_popup_rect.bottom = (int16_t)(40 + ph);
    overlay_suspend();
    popup_save();
    popup_paint();
    overlay_resume();

    /* 1. The submenu opens beside its item, its first row level with it. */
    g_hot = 1;
    open_sub();
    if (g_depth == 1 && g_popup == sub && g_parent[0].hot == 1
        && g_popup_rect.left == 40 + pw - 4
        && g_popup_rect.top == 40 + item_top(m, 1) - POPUP_PAD) score |= 1 << 0;

    /* 2. A point is in the submenu, in the drop-down under it, or in
          neither - and a press in either is the menu's. */
    ix = g_popup_rect.left + 10;
    iy = g_popup_rect.top + POPUP_PAD + 2;
    if (level_at(ix, iy) == 1 && level_at(45, 40 + item_top(m, 0) + 2) == 0
        && level_at(5, 5) == -1 && menu_hits(ix, iy) && menu_hits(45, 45)
        && !menu_hits(5, 5)) score |= 1 << 1;

    /* 3. Back on the item that opened it, the submenu stays. */
    if (to_level(0, 45, 40 + item_top(m, 1) + 2) == 1 && g_depth == 1) score |= 1 << 2;

    /* 4. On another item of the drop-down under it, it closes, and that
          drop-down is the open one again with its own highlight. */
    if (to_level(0, 45, 40 + item_top(m, 0) + 2) == 0 && g_depth == 0
        && g_popup == top && g_hot == 1) score |= 1 << 3;

    /* 5. An item that names no submenu opens none. */
    g_hot = 0;
    open_sub();
    if (g_depth == 0 && g_popup == top) score |= 1 << 4;

    /* 6. A window's drawing keeps out of both while both are open. */
    g_hot = 1;
    open_sub();
    if (g_depth == 1 && g_dc_excl_on && g_dc_excl.left == 40
        && g_dc_excl.right == g_popup_rect.right) score |= 1 << 5;

    /* 7. Closing the menu closes every level, and gives back what the
          window drawing was kept out of. */
    close_popup();
    if (g_depth == 0 && !g_popup && !g_dc_excl_on && !g_save_dc) score |= 1 << 6;

    /* 8. And a submenu's own drop-down is wider for its arrow. */
    {
        int w2, h2, c2, w3;

        hdc = GetDC(0);
        popup_measure(hdc, menu_get(sub), &w3, &h2, &c2);
        ReleaseDC(0, hdc);
        AppendMenu(sub, MF_POPUP, (UINT)top, "&Loop");
        hdc = GetDC(0);
        popup_measure(hdc, menu_get(sub), &w2, &h2, &c2);
        ReleaseDC(0, hdc);
        DeleteMenu(sub, 2, MF_BYPOSITION);
        if (w2 >= w3 + ARROW_ROOM) score |= 1 << 7;
    }

    g_tracking = 0;
    g_hot = -1;
    DestroyMenu(sub);
    DestroyMenu(top);
    if (score == 255)
        kprintf("menu: cascade selftest OK, %d of 255\n", score);
    else
        kprintf("menu: CASCADE SELFTEST WRONG, %d of 255\n", score);
}
