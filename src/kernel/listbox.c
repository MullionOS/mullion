/*
 * listbox.c - the LISTBOX control.
 *
 * Milestone 16.16, and the first thing in it, because the measurement said
 * so rather than because a list box is interesting. Every DIALOG
 * resource in the twenty-four shipped applications was decoded and its
 * controls counted by class:
 *
 *      807  in 22  BUTTON        done in 16.8
 *      566  in 21  STATIC        done in 16.8
 *      187  in 19  EDIT          done in 16.9
 *       59  in 15  LISTBOX       this
 *       52  in  8  COMBOBOX      next, and built out of this
 *        4  in  2  SCROLLBAR
 *
 * and ten classes an application registers for itself, which are its own
 * business. So a list box is what fifteen of the twenty-four are waiting
 * on, and it is what the common File Open dialog is made of.
 *
 * **The same measurement settles the scope, which is the point of taking
 * it.** Of those 59 controls:
 *
 *      59  LBS_NOTIFY          every one. Notification is not optional.
 *      47  LBS_SORT            the common case rather than an extra.
 *      57  WS_VSCROLL          with the border, effectively all of them.
 *      24  LBS_DISABLENOSCROLL
 *      22  LBS_OWNERDRAWFIXED  of which 20 also keep their strings
 *       5  LBS_USETABSTOPS
 *       2  LBS_MULTIPLESEL     two. Out of fifty-nine.
 *       2  LBS_MULTICOLUMN
 *
 * **LBS_MULTIPLESEL is TWO controls in the whole desktop**, so single
 * selection is the world and multiple selection is a refusal with a line
 * in the log rather than a design constraint. The same for tab stops and
 * columns.
 *
 * **LBS_OWNERDRAWFIXED is DEGRADED rather than refused**, on exactly the
 * terms ES_MULTILINE was in 16.9: twenty of the twenty-two also set
 * LBS_HASSTRINGS, so the strings are there to draw and drawing them puts
 * something sensible in the box where WM_DRAWITEM would have put the
 * program's own picture. A list that is the wrong shape is easier to
 * make sense of than a list that is empty, and the log says which it is.
 *
 * **THE ITEMS ARE THE CONTROL'S, NOT THE WINDOW'S**, which is the one
 * structural difference from EDIT. An edit control's text IS its window
 * text - that is what lets `GetDlgItemText` read a field without knowing
 * what kind it is - and a list box holds many strings and an integer
 * beside each, so it has to own memory. It gives every byte of it back
 * on WM_DESTROY, because a thing that allocates and never frees is the
 * countdown 16.14 and 16.15 each found once.
 */

#include "user.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "font.h"
#include "scroll.h"
#include "control.h"
#include "kalloc.h"
#include "vk.h"
#include "win16seg.h"
#include "win16.h"
#include "seg.h"
#include "serial.h"
#include "dialog.h"
#include "keyboard.h"

/*
 * **A POINTER IN AN lParam IS A WIN16 FAR POINTER**, and that is not a
 * choice this file makes: LPARAM is thirty-two bits and a pointer in
 * this kernel is sixty-four, which milestone 10 settled by refusing to
 * widen the Win16 types. So every LB_ message that carries a string
 * converts with `w16_ptr` exactly as WM_SETTEXT does in defwnd.c.
 *
 * The consequence is that **native code cannot fill a list box by
 * sending it a message**, and must not try - the same shape as a native
 * caller using SetWindowText rather than sending itself WM_SETTEXT. The
 * functions at the bottom of this file are that door, and they are what
 * a File Open dialog written here will use.
 */
#define LB_STR(lp)  ((const char *)w16_ptr((DWORD)(lp)))

#define CR_WINDOW   wm_syscolor(COLOR_WINDOW)
#define CR_TEXT     wm_syscolor(COLOR_WINDOWTEXT)
#define CR_SEL      wm_syscolor(COLOR_HIGHLIGHT)
#define CR_SELTEXT  wm_syscolor(COLOR_HIGHLIGHTTEXT)

/*
 * The margin between the border and the first character, and the height
 * of one row. **Chosen, not measured**, like every other dialog metric:
 * there is no capture of a 3.11 list box to check them against. The row
 * is the font's own cell, which is at least a number this project
 * already uses rather than a second one invented here.
 */
#define LB_MARGIN   2

/*
 * **THE FIRST ROW STARTS AT THE TOP, AND A LAST ROW ONE PIXEL SHORT
 * STILL COUNTS AS SHOWN.** Both chosen, and chosen by a program rather
 * than by taste: Excel 5 sizes its toolbar drop lists itself, at items
 * times LB_GETITEMHEIGHT plus one, which after a one-pixel border each
 * side leaves the client one pixel short of the last row. With the two
 * pixel margin LB_MARGIN had also put above the first row, four fonts
 * needed 54 pixels of 51, so every list grew a scroll bar and the size
 * list opened scrolled past 8. The margin stays where it reads - in
 * front of the text - and the slack is one pixel, so a list two pixels
 * short is still scrolled.
 */
#define LB_TOP      0
#define LB_SLACK    1
#define LB_ROW      FONT_HEIGHT

/*
 * How many list boxes can exist at once, and the one rule that keeps
 * that from being a limit: a slot is given back. See lb_free.
 */
#define MAX_LISTBOX 16

struct listbox {
    HWND   hwnd;
    char **item;                /* each one kalloc'd, and freed */
    DWORD *data;                /* LB_SETITEMDATA, one long per item */
    int    count;
    int    room;                /* how many the arrays hold */
    int    cursel;              /* LB_ERR when nothing is selected */
    int    top;                 /* first item drawn */
    int    told;                /* a style was refused and logged once */

    /*
     * 16.53's three. `itemh` is LB_ROW until a WM_MEASUREITEM or an
     * LB_SETITEMHEIGHT says otherwise; `colw` is zero for a single
     * column, which is how the geometry below tells the two apart
     * without asking for a style; `owner` is the one style bit that
     * changes who draws, cached because it is read once per item per
     * paint.
     */
    int    itemh;
    int    colw;
    int    owner;
    /* Owner-drawn with no LBS_HASSTRINGS: an "item" is the program's
       DWORD, LB_ADDSTRING's lParam is that value rather than a pointer,
       and LB_GETTEXT hands the four bytes back. The real File Manager's
       directory list is one. */
    int    nostr;

    /*
     * **LBS_USETABSTOPS**, which 16.16 degraded and 17.9 needed: Recorder
     * lists each macro as its shortcut key, a TAB and its name, and the
     * tab reached the font as a question mark. Stops in PIXELS, from
     * LB_SETTABSTOPS's dialog units; none means TabbedTextOut's default
     * of eight average characters, which is the SDK's thirty-two dialog
     * units for a list box said another way.
     */
    int     ntabs;
    int16_t tabs[16];

    /*
     * **WHO THE LIST BOX REPORTS TO IS DECIDED WHEN IT IS CREATED**, as
     * 3.1's own list box kept its parent in its instance data from
     * WM_CREATE. Excel 5 builds its font list as a child of its combo
     * and then calls SetParent(list, 0) to put it on the desktop above
     * everything - and still expects the WM_DRAWITEM for every row and
     * every notification at the combo. Asked of the current parent,
     * which is nobody after the move, the list dropped blank.
     */
    HWND    notify;

    /*
     * **A "ComboLBox" DOES NOT TAKE THE FOCUS WHEN IT IS CLICKED.** The
     * combo it belongs to keeps it, which is how the combo knows the
     * user is still choosing - Excel 5's toolbar boxes leave their
     * "editing in a toolbar box" mode when their edit field loses the
     * focus, and with the list taking it the edit lost it to the list
     * and the list lost it to the sheet, so Excel was never told and
     * the status line kept saying "Applies font size".
     */
    int     combo;

    /*
     * **MULTIPLE SELECTION, WHICH 16.16 REFUSED ON A COUNT OF TWO.** Two
     * of the shipped desktop's 59 list boxes ask for it; then Office
     * 4.3's Setup did, for the options list every ACME installer shows,
     * where each selected component is drawn checked from
     * OBM_CHECKBOXES - so with the refusal nothing was checked, a click
     * checked only the row it selected, and Space did nothing. One flag
     * per item; `cursel` is then the CARET, the row with the focus
     * rectangle, which is what 3.1's LB_GETCURSEL answered for such a
     * list. `multi` is 1 for LBS_MULTIPLESEL, 2 for LBS_EXTENDEDSEL.
     */
    uint8_t *sel;
    int      multi;
    int      anchor;            /* where a Shift range starts */
};

static struct listbox g_lb[MAX_LISTBOX];

/*
 * Found by searching for the handle rather than by a slot number kept in
 * a window word, which is what 16.12 settled for dialogs and for the same
 * reason: the window words belong to whoever created the control, and a
 * list box in an application's own dialog has no claim on them.
 */
static struct listbox *lb_of(HWND h)
{
    int i;

    for (i = 0; i < MAX_LISTBOX; i++)
        if (g_lb[i].hwnd == h) return &g_lb[i];
    return NULL;
}

/* The window the list box reports to: the parent it was created with
   while that window lives, and its present parent otherwise. */
static HWND lb_owner_of(HWND h, const struct listbox *lb)
{
    struct window *w = win_get(h);

    if (lb && lb->notify && win_get(lb->notify)) return lb->notify;
    return w ? w->parent : 0;
}

static struct listbox *lb_alloc(HWND h)
{
    int i;

    for (i = 0; i < MAX_LISTBOX; i++) {
        uint8_t *p;
        unsigned k;

        if (g_lb[i].hwnd) continue;
        /*
         * **THE SLOT IS CLEARED, NOT LISTED FIELD BY FIELD** - 16.43's
         * rule for a window slot. The list had already missed `nostr`,
         * so a list box made in a slot an owner-drawn one had used kept
         * reading its items as DWORDs; and multiple selection added
         * three more fields to forget.
         */
        p = (uint8_t *)&g_lb[i];
        for (k = 0; k < sizeof g_lb[i]; k++) p[k] = 0;
        g_lb[i].hwnd   = h;
        g_lb[i].cursel = LB_ERR;
        g_lb[i].itemh  = LB_ROW;
        return &g_lb[i];
    }
    kprintf("usr: no room for another list box, all %d in use\n",
            MAX_LISTBOX);
    return NULL;
}

static void lb_free(struct listbox *lb)
{
    int i;

    if (!lb) return;
    for (i = 0; i < lb->count; i++) kfree(lb->item[i]);
    kfree(lb->item);
    kfree(lb->data);
    kfree(lb->sel);
    lb->sel   = NULL;
    lb->multi = 0;
    lb->item  = NULL;
    lb->data  = NULL;
    lb->count = 0;
    lb->room  = 0;
    lb->hwnd  = 0;
}

/* ------------------------------------------------------------------ */

static int str_len(const char *s)
{
    int n = 0;

    while (s && s[n]) n++;
    return n;
}

static char *str_dup(const char *s)
{
    int n = str_len(s), i;
    char *d = (char *)kalloc((size_t)n + 1);

    if (!d) return NULL;
    for (i = 0; i < n; i++) d[i] = s[i];
    d[n] = 0;
    return d;
}

/* Case-insensitive, because LBS_SORT orders the way a person reads a
   list and not the way ASCII orders one: "Zebra" comes after "apple". */
static int str_cmp_nocase(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return x < y ? -1 : 1;
    }
    if (*a == *b) return 0;
    return *a ? 1 : -1;
}

/* Room for one more item, the arrays doubling rather than growing by
   one: a directory listing is hundreds of names and a realloc per name
   is hundreds of copies. */
static int lb_grow(struct listbox *lb)
{
    int want = lb->room ? lb->room * 2 : 16;
    char **ni;
    DWORD *nd;
    uint8_t *ns;
    int i;

    if (lb->count < lb->room) return 1;

    ni = (char **)kalloc((size_t)want * sizeof(char *));
    nd = (DWORD *)kalloc((size_t)want * sizeof(DWORD));
    ns = (uint8_t *)kalloc((size_t)want);
    if (!ni || !nd || !ns) {
        kfree(ni);
        kfree(nd);
        kfree(ns);
        return 0;
    }

    for (i = 0; i < lb->count; i++) {
        ni[i] = lb->item[i];
        nd[i] = lb->data[i];
        ns[i] = lb->sel ? lb->sel[i] : 0;
    }
    for (; i < want; i++) { ni[i] = NULL; nd[i] = 0; ns[i] = 0; }

    kfree(lb->item);
    kfree(lb->data);
    kfree(lb->sel);
    lb->item = ni;
    lb->data = nd;
    lb->sel  = ns;
    lb->room = want;
    return 1;
}

/* ------------------------------------------------------------------ */

/*
 * **THE LAYOUT, WITH NO WINDOW IN IT.**
 *
 * Where item i is, and which item a point is on. Two functions over one
 * description, because the paint, the hit test, the scroll range and
 * LB_GETITEMRECT all need the same answer and four copies of it are four
 * things that drift - which is `bar_rect` in scroll.c and
 * `caption_boxes` in wm.c, and the reason `frame_hit` and `region.c` can
 * be checked against arithmetic rather than against a picture.
 *
 * **A SINGLE COLUMN IS `colw == 0` RATHER THAN A FLAG**, so there is one
 * code path with a different number in it rather than two layouts. The
 * rows run DOWN a column and the columns run ACROSS, which is the whole
 * of what LBS_MULTICOLUMN means: item `top + 1` is below item `top` and
 * item `top + rows` is in the next column along.
 */
struct lb_geom {
    int top;                    /* first item drawn */
    int rows;                   /* rows that fit in one column */
    int itemh;                  /* height of one row */
    int colw;                   /* column width, or 0 for one column */
    int cw, ch;                 /* the client area */
    int count;                  /* how many items there are */
};

static int lb_rows_for(int ch, int itemh)
{
    int n;

    if (itemh < 1) itemh = 1;
    n = (ch - LB_TOP + LB_SLACK) / itemh;
    return n > 0 ? n : 1;
}

/*
 * The rectangle item i occupies, or 0 when it is not on the screen.
 * **"Not on the screen" and "does not exist" are the same answer here**
 * and deliberately so: a caller that wanted one and got the other would
 * be asking where to draw something there is nothing to draw.
 */
static int lb_cell(const struct lb_geom *g, int i, RECT *out)
{
    int rel = i - g->top, col, row;

    if (i < 0 || i >= g->count || rel < 0) return 0;

    if (g->colw > 0) {
        col = rel / g->rows;
        row = rel % g->rows;
        /* A column past the right edge is not drawn, and because the
           items are in order the first one that is ends the walk. */
        if (col * g->colw >= g->cw) return 0;
        out->left  = (int16_t)(col * g->colw);
        out->right = (int16_t)(col * g->colw + g->colw);
    } else {
        row = rel;
        out->left  = 0;
        out->right = (int16_t)g->cw;
    }

    /* **ONE TEST FOR BOTH**, because `row` is already bounded by the
       remainder in the multicolumn case and this is the whole of the
       bound in the single-column one. Two copies of it is how a
       multicolumn list keeps drawing after a single-column one has
       stopped. */
    if (row >= g->rows) return 0;

    out->top    = (int16_t)(LB_TOP + row * g->itemh);
    out->bottom = (int16_t)(out->top + g->itemh);
    return 1;
}

/*
 * Which item a point is on, or LB_ERR for none. Below the last row of a
 * column is not the last item: a click in the empty part of a list box
 * selects nothing, which is what lets a program tell "chose nothing"
 * from "chose the bottom one".
 */
static int lb_cell_at(const struct lb_geom *g, int x, int y)
{
    int row, col, i;

    if (y < LB_TOP || x < 0 || x >= g->cw) return LB_ERR;
    row = (y - LB_TOP) / (g->itemh > 0 ? g->itemh : 1);
    if (row >= g->rows) return LB_ERR;
    col = (g->colw > 0) ? x / g->colw : 0;

    i = g->top + col * g->rows + row;
    if (i < 0 || i >= g->count) return LB_ERR;
    return i;
}

/* How many columns there are in all, and how many of them fit. Both are
   in COLUMNS rather than items, because that is what a multicolumn list
   box scrolls by. */
static int lb_cols_total(const struct lb_geom *g)
{
    return (g->count + g->rows - 1) / g->rows;
}

static int lb_cols_shown(const struct lb_geom *g)
{
    int n;

    if (g->colw <= 0) return 1;
    n = g->cw / g->colw;
    return n > 0 ? n : 1;
}

static void lb_geom(HWND h, const struct listbox *lb, struct lb_geom *g)
{
    RECT c;

    GetClientRect(h, &c);
    g->cw    = c.right - c.left;
    g->ch    = c.bottom - c.top;
    g->itemh = lb->itemh > 0 ? lb->itemh : LB_ROW;
    g->colw  = lb->colw;
    g->rows  = lb_rows_for(g->ch, g->itemh);
    g->top   = lb->top;
    g->count = lb->count;
}

static int lb_rows(HWND h, const struct listbox *lb)
{
    struct lb_geom g;

    lb_geom(h, lb, &g);
    return g.rows;
}

/* One screenful, which is a column for a single-column list and every
   visible column for a multicolumn one. What Page Up moves by. */
static int lb_page(HWND h, const struct listbox *lb)
{
    struct lb_geom g;

    lb_geom(h, lb, &g);
    return g.rows * lb_cols_shown(&g);
}

/*
 * **A LIST BOX INSIDE A COMBO BOX REPORTS TO THE COMBO, NOT PAST IT.**
 * The combo turns an LBN_ into the CBN_ its own parent is expecting, and
 * a dropped list has no parent at all - it is a popup, so the ordinary
 * route below would deliver the notification nowhere.
 */
static void lb_notify(HWND h, int code)
{
    struct window *w = win_get(h);

    struct listbox *lb = lb_of(h);
    HWND to = lb ? lb_owner_of(h, lb) : 0;

    if (combo_list_notified(h, code)) return;
    if (!w || !to) return;
    if (!(w->style & LBS_NOTIFY) && code != LBN_SETFOCUS
        && code != LBN_KILLFOCUS)
        return;
    SendMessage(to, WM_COMMAND, (WPARAM)GetWindowWord(h, GWW_ID),
                (LPARAM)MAKELONG(h, code));
}

/*
 * Keep the scroll bar and the top row in step with the item count. The
 * range is in ROWS rather than pixels, so the bar and the list index are
 * the same number and there is nothing to convert.
 */
/*
 * **A MULTICOLUMN LIST BOX SCROLLS SIDEWAYS, AND BY WHOLE COLUMNS.** So
 * the bar is the horizontal one, its range is in COLUMNS rather than
 * items, and `top` is kept on a column boundary - because a first item
 * part way down a column would put the rest of that column off the left
 * edge with nothing to say so.
 */
static void lb_rescroll(HWND h, struct listbox *lb)
{
    struct lb_geom g;
    struct window *w = win_get(h);
    int max;
    /*
     * A list box with nothing to scroll LOSES its bar unless it asked
     * with LBS_DISABLENOSCROLL to keep a disabled one - which is what
     * SetScrollRange does to any window bar whose range is nothing, and
     * 24 of the shipped desktop's 59 list boxes ask to keep theirs.
     */
    int keep = w && (w->style & LBS_DISABLENOSCROLL);

    lb_geom(h, lb, &g);

    if (g.colw > 0) {
        max = lb_cols_total(&g) - lb_cols_shown(&g);
        if (max < 0) max = 0;
        lb->top -= lb->top % g.rows;
        if (lb->top > max * g.rows) lb->top = max * g.rows;
        if (lb->top < 0) lb->top = 0;
        scroll_set_range(h, SB_HORZ, 0, max, FALSE, keep);
        SetScrollPos(h, SB_HORZ, lb->top / g.rows, TRUE);
        return;
    }

    max = lb->count - g.rows;
    if (max < 0) max = 0;
    if (lb->top > max) lb->top = max;
    if (lb->top < 0) lb->top = 0;

    scroll_set_range(h, SB_VERT, 0, max, FALSE, keep);
    SetScrollPos(h, SB_VERT, lb->top, TRUE);
}

static void lb_show(HWND h, struct listbox *lb, int i)
{
    struct lb_geom g;
    int shown;

    if (i < 0) return;
    lb_geom(h, lb, &g);

    if (g.colw > 0) {
        /* Bring the item's COLUMN into view, which is the same
           arithmetic one level up: a column of `rows` items. */
        shown = lb_cols_shown(&g) * g.rows;
        if (i < lb->top) lb->top = i - (i % g.rows);
        else if (i >= lb->top + shown)
            lb->top = i - (i % g.rows) - shown + g.rows;
    } else {
        if (i < lb->top) lb->top = i;
        else if (i >= lb->top + g.rows) lb->top = i - g.rows + 1;
    }
    lb_rescroll(h, lb);
}

static void lb_select(HWND h, struct listbox *lb, int i, int notify)
{
    if (i < -1 || i >= lb->count) i = LB_ERR;
    if (lb->cursel == i) return;

    lb->cursel = i;
    lb_show(h, lb, i);
    InvalidateRect(h, NULL, 0);
    if (notify) lb_notify(h, LBN_SELCHANGE);
}

/* Move the caret alone - a multiple selection's focus rectangle. */
static void lb_caret(HWND h, struct listbox *lb, int i)
{
    if (i < 0 || i >= lb->count) return;
    lb->cursel = i;
    lb_show(h, lb, i);
    InvalidateRect(h, NULL, 0);
}

/*
 * An extended selection's move: the row alone, or with Shift every row
 * from the anchor to it, or with Ctrl (a click's) the row toggled and
 * the rest kept - which is what LBS_EXTENDEDSEL means.
 */
static void lb_extend(HWND h, struct listbox *lb, int i, int shift, int ctrl)
{
    int k, a, b;

    if (ctrl) {
        lb->sel[i] = (uint8_t)!lb->sel[i];
        lb->anchor = i;
    } else if (shift) {
        a = lb->anchor < i ? lb->anchor : i;
        b = lb->anchor < i ? i : lb->anchor;
        for (k = 0; k < lb->count; k++) lb->sel[k] = (uint8_t)(k >= a && k <= b);
    } else {
        for (k = 0; k < lb->count; k++) lb->sel[k] = (uint8_t)(k == i);
        lb->anchor = i;
    }
    lb_caret(h, lb, i);
    lb_notify(h, LBN_SELCHANGE);
}

/* A click, or Space, on row i of a multiple selection. */
static void lb_multi_click(HWND h, struct listbox *lb, int i, int mouse)
{
    if (lb->multi == 2 && mouse) {
        lb_extend(h, lb, i, GetKeyState(VK_SHIFT) < 0,
                  GetKeyState(VK_CONTROL) < 0);
        return;
    }
    lb->sel[i] = (uint8_t)!lb->sel[i];
    lb->anchor = i;
    lb_caret(h, lb, i);
    lb_notify(h, LBN_SELCHANGE);
}

/* ------------------------------------------------------------------ */

static int lb_insert(HWND h, struct listbox *lb, int at, const char *s)
{
    char *copy;
    int i;

    if (!lb_grow(lb)) return LB_ERRSPACE;

    copy = str_dup(s ? s : "");
    if (!copy) return LB_ERRSPACE;

    if (at < 0 || at > lb->count) at = lb->count;

    for (i = lb->count; i > at; i--) {
        lb->item[i] = lb->item[i - 1];
        lb->data[i] = lb->data[i - 1];
        lb->sel[i]  = lb->sel[i - 1];
    }
    lb->item[at] = copy;
    lb->data[at] = 0;
    lb->sel[at]  = 0;
    lb->count++;

    /* The selection is an index, so anything inserted before it moves
       it. Forgetting this is a list that selects the wrong line as soon
       as something is added above the current one. */
    if (lb->cursel >= at) lb->cursel++;

    lb_rescroll(h, lb);
    InvalidateRect(h, NULL, 0);
    return at;
}

static int lb_add(HWND h, struct listbox *lb, const char *s)
{
    struct window *w = win_get(h);
    int at = lb->count;

    if (w && (w->style & LBS_SORT)) {
        for (at = 0; at < lb->count; at++)
            if (str_cmp_nocase(s ? s : "", lb->item[at]) < 0) break;
    }
    return lb_insert(h, lb, at, s);
}

/* Announced before the item goes; defined below, beside the other two
   messages an owner-drawn list box sends its parent. */
static void lb_deleting(HWND h, struct listbox *lb, int i);

static int lb_delete(HWND h, struct listbox *lb, int at)
{
    int i;

    if (at >= 0 && at < lb->count) lb_deleting(h, lb, at);

    if (at < 0 || at >= lb->count) return LB_ERR;

    kfree(lb->item[at]);
    for (i = at; i < lb->count - 1; i++) {
        lb->item[i] = lb->item[i + 1];
        lb->data[i] = lb->data[i + 1];
        lb->sel[i]  = lb->sel[i + 1];
    }
    lb->count--;

    if (lb->cursel == at) lb->cursel = LB_ERR;
    else if (lb->cursel > at) lb->cursel--;

    lb_rescroll(h, lb);
    InvalidateRect(h, NULL, 0);
    return lb->count;
}

static void lb_reset(HWND h, struct listbox *lb)
{
    int i;

    for (i = 0; i < lb->count; i++) lb_deleting(h, lb, i);
    for (i = 0; i < lb->count; i++) { kfree(lb->item[i]); lb->sel[i] = 0; }
    lb->count  = 0;
    lb->cursel = LB_ERR;
    lb->top    = 0;
    lb_rescroll(h, lb);
    InvalidateRect(h, NULL, 0);
}

/*
 * LB_FINDSTRING matches a PREFIX and LB_SELECTSTRING is the same search
 * with the selection moved, which is what makes typing a letter jump to
 * the first name beginning with it. Both start after `after` and wrap,
 * so a second call with the same letter finds the next one.
 */
static int lb_find(struct listbox *lb, int after, const char *s, int exact)
{
    int n = str_len(s), i, k;

    if (lb->count == 0) return LB_ERR;
    if (after < -1 || after >= lb->count) after = -1;

    for (k = 0; k < lb->count; k++) {
        const char *t;
        int j;

        i = (after + 1 + k) % lb->count;
        t = lb->item[i];
        if (exact && str_len(t) != n) continue;
        for (j = 0; j < n; j++) {
            char a = s[j], b = t[j];

            if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            if (a != b) break;
        }
        if (j == n) return i;
    }
    return LB_ERR;
}

/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */

/*
 * **THE PARENT IS ASKED IN WHICHEVER POINTER IT CAN READ.** That is the
 * split 16.18 built for CREATESTRUCT and 16.29 had to extend: an LPARAM
 * is thirty-two bits, so there is no one value that reaches both a 1993
 * program and this kernel's own code.
 *
 * **One block either way**, which is what makes it two spellings of one
 * address rather than two structures. The structure is built in a Win16
 * global block - which lives in the low arena, below the four gigabytes
 * a segment base can describe - so a 16-bit parent is handed the far
 * pointer and a native one the same block's flat address, which is what
 * `seg_pointer` on the other side undoes. MDICLIENT has read
 * lpCreateParams that way since 16.21.
 *
 * And the block is read BACK before it is freed, because
 * MEASUREITEMSTRUCT's `itemHeight` is in-out: the control writes what it
 * would use and the parent may write over it.
 */
LRESULT ctl_ask_parent(HWND parent, UINT msg, WPARAM id,
                             void *s, int bytes)
{
    struct window *pw = win_get(parent);
    void *p;
    DWORD blk;
    LRESULT r;

    if (!pw) return 0;

    blk = w16_block_far(s, bytes);
    if (!blk) return 0;
    p = w16_ptr(blk);
    if (!p) { w16_block_free(blk); return 0; }

    /*
     * **AND A DIALOG'S READER IS ITS PROCEDURE, NOT ITS WINDOW.** A
     * #32770 window's own procedure is ours, and DefDlgProc hands lParam
     * on unchanged to the dialog procedure - a 16-bit one for nearly
     * every program. Office 4.3's ACMSETUP has an owner-drawn list box in
     * one, and was handed a flat address it read as 08D7:xxxx, faulting
     * on the load of the selector. 16.53's only caller was Program
     * Manager, whose dialogs are native through and through.
     */
    r = SendMessage(parent, msg, id,
                    (pw->proc16 || dlg_proc_is16(parent))
                        ? (LPARAM)blk : (LPARAM)seg_linear(p));

    w16_block_read(blk, s, bytes);
    w16_block_free(blk);
    return r;
}

/*
 * **WM_MEASUREITEM IS ASKED ONCE, AT CREATION.** LBS_OWNERDRAWFIXED says
 * every row is the same height, so there is one question and the answer
 * is a property of the control rather than of an item - which is why
 * `itemID` is zero and why LBS_OWNERDRAWVARIABLE, which would ask per
 * item, is refused rather than approximated. **Not one of the 59 LISTBOX
 * controls in the shipped desktop sets it**, so that refusal has no
 * caller at all.
 *
 * The control's own answer goes in before the question is asked, so a
 * parent that does not handle the message leaves a working list box
 * rather than one of zero-height rows.
 */
static void lb_measure(HWND h, struct listbox *lb)
{
    struct window *w = win_get(h);
    MEASUREITEMSTRUCT m;

    if (!lb->owner || !w || !lb_owner_of(h, lb)) return;

    m.CtlType    = ODT_LISTBOX;
    m.CtlID      = (UINT)GetWindowWord(h, GWW_ID);
    m.itemID     = 0;
    m.itemWidth  = 0;
    m.itemHeight = (UINT)lb->itemh;
    m.itemData   = 0;

    ctl_ask_parent(lb_owner_of(h, lb), WM_MEASUREITEM, (WPARAM)m.CtlID,
                  &m, (int)sizeof(m));

    if (m.itemHeight > 0) lb->itemh = (int)m.itemHeight;
}

/*
 * **WM_DELETEITEM IS THE OTHER HALF OF itemData's LIFE.** A program that
 * put a handle or a pointer in an owner-drawn item's long has nothing
 * else to tell it the item has gone, so a list box that deletes without
 * saying so leaks the program's memory rather than its own. Sent before
 * the item is actually removed, which is when the data is still there to
 * read.
 */
static void lb_deleting(HWND h, struct listbox *lb, int i)
{
    struct window *w = win_get(h);
    DELETEITEMSTRUCT d;

    if (!lb->owner || !w || !lb_owner_of(h, lb)) return;
    if (i < 0 || i >= lb->count) return;

    d.CtlType  = ODT_LISTBOX;
    d.CtlID    = (UINT)GetWindowWord(h, GWW_ID);
    d.itemID   = (UINT)i;
    d.hwndItem = h;
    d.itemData = lb->data[i];

    ctl_ask_parent(lb_owner_of(h, lb), WM_DELETEITEM, (WPARAM)d.CtlID,
                  &d, (int)sizeof(d));
}

/*
 * Where a new item goes in a sorted list with no strings: a binary search
 * whose every comparison is the parent's answer to WM_COMPAREITEM, the
 * new item as item 1 - with the id -1, there being no index yet - and the
 * one already there as item 2. Equal goes after, which keeps the order
 * items arrived in among equals.
 */
static int lb_compare_place(HWND h, struct listbox *lb, DWORD data)
{
    HWND parent = lb_owner_of(h, lb);
    int lo = 0, hi = lb->count;

    if (!parent) return -1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        COMPAREITEMSTRUCT c;
        LRESULT r;

        c.CtlType   = ODT_LISTBOX;
        c.CtlID     = (UINT)GetWindowWord(h, GWW_ID);
        c.hwndItem  = h;
        c.itemID1   = (UINT)0xFFFF;
        c.itemData1 = data;
        c.itemID2   = (UINT)mid;
        c.itemData2 = lb->data[mid];
        r = ctl_ask_parent(parent, WM_COMPAREITEM, (WPARAM)c.CtlID,
                           &c, (int)sizeof(c));
        if ((int)(short)r < 0) hi = mid;
        else lo = mid + 1;
    }
    return lo;
}

static void lb_paint(HWND h, HDC hdc, struct listbox *lb)
{
    struct lb_geom g;
    RECT c, r;
    int i, focus = (GetFocus() == h);
    HBRUSH back = CreateSolidBrush(CR_WINDOW);
    struct window *w = win_get(h);
    HWND parent = w ? lb_owner_of(h, lb) : 0;

    GetClientRect(h, &c);
    if (back) { FillRect(hdc, &c, back); DeleteObject(back); }

    lb_geom(h, lb, &g);

    for (i = lb->top; i < lb->count; i++) {
        int selected = lb->multi ? lb->sel[i] : (i == lb->cursel);
        int caret = (i == lb->cursel) && focus;

        if (!lb_cell(&g, i, &r)) {
            /*
             * A single column stops at its last visible row; a
             * multicolumn one has to keep going, because the column a
             * later item is in may be off the right edge while the one
             * after it is not - which cannot happen, items being in
             * order, so the first refusal ends it either way.
             */
            break;
        }

        /*
         * **THE PARENT OWNS EVERY PIXEL OF AN OWNER-DRAWN ROW**,
         * including the highlight: ODA_SELECT is a request to draw the
         * selected state rather than a promise that the control has
         * already filled it in. A list box that painted the navy first
         * would be drawing underneath a picture it cannot see.
         */
        if (lb->owner) {
            DRAWITEMSTRUCT d;

            if (!parent) continue;
            d.CtlType    = ODT_LISTBOX;
            d.CtlID      = (UINT)GetWindowWord(h, GWW_ID);
            d.itemID     = (UINT)i;
            d.itemAction = ODA_DRAWENTIRE
                           | (selected ? ODA_SELECT : 0)
                           | (caret ? ODA_FOCUS : 0);
            d.itemState  = (selected ? ODS_SELECTED : 0)
                           | (caret ? ODS_FOCUS : 0);
            d.hwndItem   = h;
            d.hDC        = hdc;
            d.rcItem     = r;
            d.itemData   = lb->data[i];

            ctl_ask_parent(parent, WM_DRAWITEM, (WPARAM)d.CtlID,
                          &d, (int)sizeof(d));
            continue;
        }

        if (selected) {
            HBRUSH b = CreateSolidBrush(CR_SEL);

            /*
             * The highlight runs the full width of the item's cell, not
             * only the width of the text: a list box is a column of
             * rows, where a program item's caption in Program Manager
             * is a label with a highlight round it. They look alike and
             * are not the same rule.
             */
            if (b) { FillRect(hdc, &r, b); DeleteObject(b); }
        }

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, selected ? CR_SELTEXT : CR_TEXT);
        if (win_get(lb->hwnd)
            && (win_get(lb->hwnd)->style & LBS_USETABSTOPS))
            tabbed_text_out(hdc, r.left + LB_MARGIN, r.top, lb->item[i], -1,
                            lb->ntabs, lb->ntabs ? lb->tabs : 0,
                            r.left + LB_MARGIN);
        else
            TextOut(hdc, r.left + LB_MARGIN, r.top, lb->item[i], -1);

        /* The dotted rectangle that says which row the keyboard would
           move from. 3.x drew it only when the list had the focus. */
        if (caret) DrawFocusRect(hdc, &r);
    }
}

static int lb_hit(HWND h, struct listbox *lb, int x, int y)
{
    struct lb_geom g;

    lb_geom(h, lb, &g);
    return lb_cell_at(&g, x, y);
}

/*
 * What is left to refuse, which 16.53 reduced to two things and one of
 * them has no caller. Owner draw and columns are implemented now; the
 * line stays for what is not.
 */
static void lb_refuse(HWND h, struct listbox *lb, struct window *w)
{
    DWORD s;

    if (!w || lb->told) return;
    s = w->style;

    if (s & LBS_OWNERDRAWVARIABLE) {
        lb->told = 1;
        kprintf("usr: LISTBOX %d asked for rows of its own heights, drawn "
                "without them\n", (int)GetWindowWord(h, GWW_ID));
    }
}

/* ------------------------------------------------------------------ */

static LRESULT listbox_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct listbox *lb = lb_of(hwnd);
    struct window *w = win_get(hwnd);

    /* Every message but WM_CREATE needs the state, and a control whose
       creation failed answers LB_ERR rather than faulting. */
    if (!lb && msg != WM_CREATE)
        return (msg >= LB_ADDSTRING && msg <= LB_MSGLAST)
               ? (LRESULT)LB_ERR : DefWindowProc(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CREATE:
        lb = lb_alloc(hwnd);
        if (!lb) return (LRESULT)-1;
        lb->notify = w ? w->parent : 0;
        {
            const char *cn = w ? win_class_name((ATOM)(w->cls + 1)) : NULL;

            static const char want[] = "combolbox";
            int k;

            lb->combo = cn != NULL;
            for (k = 0; lb->combo && k < (int)sizeof want; k++) {
                char c = cn[k];

                if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                if (c != want[k]) lb->combo = 0;
            }
        }
        /*
         * **THE STYLE IS READ ONCE, HERE.** `owner` is asked per item
         * per paint, and `colw` has to exist before the first
         * lb_rescroll decides which bar it is setting the range of.
         * LBS_OWNERDRAWVARIABLE is drawn as FIXED rather than refused
         * outright - lb_refuse says so - because nothing in the shipped
         * desktop asks for it and a row of some height beats none.
         */
        if (w && (w->style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)))
            lb->owner = 1;
        if (lb->owner && !(w->style & LBS_HASSTRINGS))
            lb->nostr = 1;
        if (w && (w->style & LBS_EXTENDEDSEL))
            lb->multi = 2;
        else if (w && (w->style & LBS_MULTIPLESEL))
            lb->multi = 1;
        lb->anchor = 0;
        if (w && (w->style & LBS_MULTICOLUMN)) {
            RECT c;

            /*
             * **A COLUMN IS AS WIDE AS THE WHOLE BOX UNTIL SOMEBODY
             * SAYS OTHERWISE**, which makes an unanswered
             * LB_SETCOLUMNWIDTH a one-column list rather than a list of
             * zero-width columns. PROGMAN sets it; so does the Change
             * Icon dialog this project writes.
             */
            GetClientRect(hwnd, &c);
            lb->colw = (c.right - c.left) > 0 ? (c.right - c.left) : 1;
        }
        lb_refuse(hwnd, lb, w);
        lb_measure(hwnd, lb);
        lb_rescroll(hwnd, lb);
        return 0;

    case WM_DESTROY:
        lb_free(lb);
        return 0;

    case WM_GETDLGCODE:
        /*
         * The arrows and the characters, because a letter jumps to the
         * next item beginning with it - and NOT Tab or Enter, which is
         * what leaves the dialog able to move on and to close.
         */
        return DLGC_WANTARROWS | DLGC_WANTCHARS;

    case WM_SETFOCUS:
        InvalidateRect(hwnd, NULL, 0);
        lb_notify(hwnd, LBN_SETFOCUS);
        return 0;

    case WM_KILLFOCUS:
        InvalidateRect(hwnd, NULL, 0);
        lb_notify(hwnd, LBN_KILLFOCUS);
        return 0;

    case WM_SIZE:
        lb_rescroll(hwnd, lb);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        lb_paint(hwnd, hdc, lb);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int i = lb_hit(hwnd, lb, (int)(short)LOWORD(lp),
                       (int)(short)HIWORD(lp));

        if (!lb->combo) SetFocus(hwnd);
        if (i != LB_ERR && lb->multi) lb_multi_click(hwnd, lb, i, 1);
        else if (i != LB_ERR) lb_select(hwnd, lb, i, 1);
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        int i = lb_hit(hwnd, lb, (int)(short)LOWORD(lp),
                       (int)(short)HIWORD(lp));

        if (i != LB_ERR) {
            if (!lb->multi) lb_select(hwnd, lb, i, 1);
            /*
             * **A DOUBLE CLICK IS HOW A LIST BOX IS USED**, not an
             * extra: it is what opens a file in File Open and starts a
             * program in File Manager, and a dialog turns it into the
             * default button's command.
             */
            lb_notify(hwnd, LBN_DBLCLK);
        }
        return 0;
    }

    case WM_VSCROLL: {
        int rows = lb_rows(hwnd, lb);
        int was = lb->top;

        switch (LOWORD(wp)) {
        case SB_LINEUP:        lb->top--;         break;
        case SB_LINEDOWN:      lb->top++;         break;
        case SB_PAGEUP:        lb->top -= rows;   break;
        case SB_PAGEDOWN:      lb->top += rows;   break;
        case SB_TOP:           lb->top = 0;       break;
        case SB_BOTTOM:        lb->top = lb->count; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:    lb->top = (int)HIWORD(wp); break;
        default: return 0;
        }
        lb_rescroll(hwnd, lb);
        if (lb->top != was) InvalidateRect(hwnd, NULL, 0);
        return 0;
    }

    /*
     * **AND THE HORIZONTAL ONE, WHICH IS WHAT A MULTICOLUMN LIST
     * SCROLLS BY.** Every code moves whole COLUMNS, including the line
     * ones: there is nothing between one column and the next to stop
     * at, which is the difference from a window whose horizontal bar
     * scrolls pixels.
     */
    case WM_HSCROLL: {
        struct lb_geom g;
        int was = lb->top;

        lb_geom(hwnd, lb, &g);
        if (g.colw <= 0) return 0;

        switch (LOWORD(wp)) {
        case SB_LINELEFT:
        case SB_PAGELEFT:      lb->top -= g.rows; break;
        case SB_LINERIGHT:
        case SB_PAGERIGHT:     lb->top += g.rows; break;
        case SB_TOP:           lb->top = 0;       break;
        case SB_BOTTOM:        lb->top = lb->count; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:    lb->top = (int)HIWORD(wp) * g.rows; break;
        default: return 0;
        }
        lb_rescroll(hwnd, lb);
        if (lb->top != was) InvalidateRect(hwnd, NULL, 0);
        return 0;
    }

    case WM_KEYDOWN: {
        int i = lb->cursel, rows = lb_page(hwnd, lb);

        switch (wp) {
        case VK_UP:    i = (i == LB_ERR) ? 0 : i - 1;        break;
        case VK_DOWN:  i = (i == LB_ERR) ? 0 : i + 1;        break;
        case VK_PRIOR: i = (i == LB_ERR) ? 0 : i - rows;     break;
        case VK_NEXT:  i = (i == LB_ERR) ? 0 : i + rows;     break;
        case VK_HOME:  i = 0;                                break;
        case VK_END:   i = lb->count - 1;                    break;
        case VK_SPACE:
            /* Space toggles the caret's row, which is how a multiple
               selection is made from the keyboard. */
            if (lb->multi == 1 && lb->cursel != LB_ERR)
                lb_multi_click(hwnd, lb, lb->cursel, 0);
            return 0;
        default:       return 0;
        }
        if (i < 0) i = 0;
        if (i >= lb->count) i = lb->count - 1;
        if (!lb->count) return 0;
        if (lb->multi == 1) {
            lb_caret(hwnd, lb, i);              /* moves; selects nothing */
        } else if (lb->multi == 2) {
            lb_extend(hwnd, lb, i, GetKeyState(VK_SHIFT) < 0, 0);
        } else {
            lb_select(hwnd, lb, i, 1);
        }
        return 0;
    }

    case WM_CHAR: {
        char s[2];
        int i;

        if (wp < ' ' || wp > '~') return 0;
        if (wp == ' ' && lb->multi) return 0;  /* VK_SPACE toggled it */
        s[0] = (char)wp;
        s[1] = 0;
        i = lb_find(lb, lb->cursel, s, 0);
        if (i != LB_ERR) lb_select(hwnd, lb, i, 1);
        return 0;
    }

    /* ---- the LB_ messages, which are the whole interface ---------- */

    case LB_ADDSTRING:
    case LB_INSERTSTRING: {
        int at;

        /*
         * No strings, so a sorted list asks its parent where the item
         * goes - WM_COMPAREITEM, which the real WINFILE's contents pane
         * sorts by and which came out in directory order until 20's
         * leftovers. INSERTSTRING is a position whatever the style.
         */
        if (lb->nostr) {
            struct window *w = win_get(hwnd);

            at = msg == LB_ADDSTRING ? -1 : (int)(short)wp;
            if (msg == LB_ADDSTRING && w && (w->style & LBS_SORT))
                at = lb_compare_place(hwnd, lb, (DWORD)lp);
            at = lb_insert(hwnd, lb, at, "");
            if (at >= 0) lb->data[at] = (DWORD)lp;
            return (LRESULT)at;
        }
        if (msg == LB_ADDSTRING)
            return (LRESULT)lb_add(hwnd, lb, LB_STR(lp));
        return (LRESULT)lb_insert(hwnd, lb, (int)(short)wp, LB_STR(lp));
    }

    case LB_DELETESTRING:
        return (LRESULT)lb_delete(hwnd, lb, (int)wp);

    case LB_RESETCONTENT:
        lb_reset(hwnd, lb);
        return 0;

    case LB_SETCURSEL:
        lb_select(hwnd, lb, (int)(short)wp, 0);
        return (LRESULT)lb->cursel;

    case LB_GETCURSEL:
        return (LRESULT)lb->cursel;

    case LB_GETCOUNT:
        return (LRESULT)lb->count;

    case LB_GETTEXT: {
        char *out = (char *)w16_ptr((DWORD)lp);
        const char *s;
        int i = (int)wp, n;

        if (!out || i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        if (lb->nostr) {
            DWORD d = lb->data[i];

            out[0] = (char)d; out[1] = (char)(d >> 8);
            out[2] = (char)(d >> 16); out[3] = (char)(d >> 24);
            return 4;
        }
        s = lb->item[i];
        for (n = 0; s[n]; n++) out[n] = s[n];
        out[n] = 0;
        return (LRESULT)n;
    }

    case LB_GETTEXTLEN: {
        int i = (int)wp;

        if (i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        if (lb->nostr) return 4;
        return (LRESULT)str_len(lb->item[i]);
    }

    case LB_SELECTSTRING: {
        int i = lb_find(lb, (int)(short)wp, LB_STR(lp), 0);

        if (i != LB_ERR) lb_select(hwnd, lb, i, 0);
        return (LRESULT)i;
    }

    case LB_FINDSTRING:
        return (LRESULT)lb_find(lb, (int)(short)wp, LB_STR(lp), 0);

    case LB_FINDSTRINGEXACT:
        return (LRESULT)lb_find(lb, (int)(short)wp, LB_STR(lp), 1);

    case LB_GETTOPINDEX:
        return (LRESULT)lb->top;

    case LB_SETTOPINDEX:
        lb->top = (int)(short)wp;
        lb_rescroll(hwnd, lb);
        InvalidateRect(hwnd, NULL, 0);
        return 0;

    case LB_GETITEMDATA: {
        int i = (int)wp;

        if (i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        return (LRESULT)lb->data[i];
    }

    case LB_SETITEMDATA: {
        int i = (int)wp;

        if (i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        lb->data[i] = (DWORD)lp;
        return TRUE;
    }

    case LB_GETITEMHEIGHT:
        return (LRESULT)lb->itemh;

    /*
     * **AND A PROGRAM MAY SET IT**, which is the second door onto the
     * number WM_MEASUREITEM answers rather than a second copy of it:
     * both write `itemh` and nothing else holds a row height. wParam is
     * the item for a variable-height list and is ignored here, there
     * being one height.
     */
    case LB_SETITEMHEIGHT:
        if ((int)LOWORD(lp) <= 0) return (LRESULT)LB_ERR;
        lb->itemh = (int)LOWORD(lp);
        lb_rescroll(hwnd, lb);
        InvalidateRect(hwnd, NULL, 0);
        return 0;

    /*
     * The column width, in pixels, and the one thing LBS_MULTICOLUMN
     * cannot work out for itself: how wide a picture the parent means
     * to draw. A list box without the style keeps a single column
     * whatever this says, which is what `colw == 0` is for.
     */
    case LB_SETTABSTOPS: {
        /*
         * The count in wParam and the stops in dialog units behind a far
         * pointer; no stops at all is the default again, and one stop is
         * an interval, which tabbed_text_out already knows.
         */
        const int16_t *in = (wp > 0) ? (const int16_t *)w16_ptr((DWORD)lp)
                                     : 0;
        int k, n = (int)wp;

        if (!w || !(w->style & LBS_USETABSTOPS)) return 0;
        if (n > 16) n = 16;
        if (n > 0 && !in) return 0;
        for (k = 0; k < n; k++)
            lb->tabs[k] = (int16_t)(in[k] * font_avg_width() / 4);
        lb->ntabs = n;
        InvalidateRect(hwnd, NULL, 0);
        return 1;
    }

    case LB_SETCOLUMNWIDTH:
        if (!w || !(w->style & LBS_MULTICOLUMN)) return 0;
        if ((int)LOWORD(wp) <= 0) return 0;
        lb->colw = (int)LOWORD(wp);
        lb_rescroll(hwnd, lb);
        InvalidateRect(hwnd, NULL, 0);
        return 0;

    case LB_GETITEMRECT: {
        RECT *r = (RECT *)w16_ptr((DWORD)lp);
        struct lb_geom g;
        int i = (int)wp;

        if (!r || i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        lb_geom(hwnd, lb, &g);
        if (!lb_cell(&g, i, r)) return (LRESULT)LB_ERR;
        return 0;
    }

    /*
     * The multiple-selection calls. On a single-selection list the
     * three that change or count a selection answer LB_ERR, as 3.1's
     * did; LB_GETSEL answers for either.
     */
    case LB_SETSEL: {
        int i = (int)(short)LOWORD(lp), k;

        if (!lb->multi || i < -1 || i >= lb->count) return (LRESULT)LB_ERR;
        for (k = 0; k < lb->count; k++)
            if (i == -1 || k == i) lb->sel[k] = wp ? 1 : 0;
        if (i >= 0) lb->cursel = i;
        InvalidateRect(hwnd, NULL, 0);
        return 0;
    }
    case LB_GETSEL: {
        int i = (int)(short)wp;

        if (i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        return (LRESULT)(lb->multi ? (lb->sel[i] != 0) : (i == lb->cursel));
    }
    case LB_GETSELCOUNT: {
        int k, n = 0;

        if (!lb->multi) return (LRESULT)LB_ERR;
        for (k = 0; k < lb->count; k++) n += lb->sel[k] != 0;
        return (LRESULT)n;
    }
    case LB_GETSELITEMS: {
        uint8_t *out = (uint8_t *)w16_ptr((DWORD)lp);
        int k, n = 0;

        /* An array of sixteen-bit ints, in the caller's memory. */
        if (!lb->multi || !out) return (LRESULT)LB_ERR;
        for (k = 0; k < lb->count && n < (int)wp; k++)
            if (lb->sel[k]) {
                out[n * 2]     = (uint8_t)k;
                out[n * 2 + 1] = (uint8_t)(k >> 8);
                n++;
            }
        return (LRESULT)n;
    }
    case LB_SELITEMRANGE: {
        int a = (int)(short)LOWORD(lp), b = (int)(short)HIWORD(lp), k;

        if (!lb->multi) return (LRESULT)LB_ERR;
        if (a > b) { k = a; a = b; b = k; }
        for (k = a < 0 ? 0 : a; k <= b && k < lb->count; k++)
            lb->sel[k] = wp ? 1 : 0;
        InvalidateRect(hwnd, NULL, 0);
        return 0;
    }
    case LB_SETCARETINDEX: {
        int i = (int)(short)wp;

        if (i < 0 || i >= lb->count) return (LRESULT)LB_ERR;
        if (lb->multi) lb_caret(hwnd, lb, i);
        else lb_select(hwnd, lb, i, 0);
        return 0;
    }
    case LB_GETCARETINDEX:
        return (LRESULT)lb->cursel;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */

/*
 * **THE NATIVE DOOR.** A list box's messages carry Win16 far pointers,
 * so this kernel's own code cannot fill one by sending it LB_ADDSTRING -
 * the same reason native code calls SetWindowText rather than sending
 * itself WM_SETTEXT. These are the calls File Manager and a File Open
 * dialog written here will use, and they are the same functions the
 * messages dispatch to rather than a second implementation.
 */
int listbox_add(HWND h, const char *s)
{
    struct listbox *lb = lb_of(h);

    return lb ? lb_add(h, lb, s) : LB_ERR;
}

void listbox_reset(HWND h)
{
    struct listbox *lb = lb_of(h);

    if (lb) lb_reset(h, lb);
}

int listbox_count(HWND h)
{
    struct listbox *lb = lb_of(h);

    return lb ? lb->count : 0;
}

int listbox_cursel(HWND h)
{
    struct listbox *lb = lb_of(h);

    return lb ? lb->cursel : LB_ERR;
}

void listbox_select(HWND h, int i)
{
    struct listbox *lb = lb_of(h);

    if (lb) lb_select(h, lb, i, 0);
}

/* The text of one item, copied out. Returns its length, or LB_ERR when
   there is no such item - which is LB_GETTEXT's own contract. */
int listbox_text(HWND h, int i, char *buf, int max)
{
    struct listbox *lb = lb_of(h);
    const char *s;
    int n = 0;

    if (buf && max > 0) buf[0] = 0;
    if (!lb || i < 0 || i >= lb->count || !buf || max <= 0) return LB_ERR;

    s = lb->item[i];
    while (s[n] && n < max - 1) { buf[n] = s[n]; n++; }
    buf[n] = 0;
    return n;
}

/* ------------------------------------------------------------------ */

/*
 * **THE LAYOUT, CHECKED AGAINST ARITHMETIC RATHER THAN A PICTURE.**
 *
 * `lb_cell` and `lb_cell_at` take a description rather than a window, so
 * the whole of 16.53's geometry can be asked questions with nothing
 * created - which is what `region.c` does with a pixel grid and what
 * `frame_hit` does with a style and a rectangle. What a photograph can
 * say about a strip of icons is that it looks right; what this says is
 * that the row under the pointer is the row that was drawn there, which
 * is the property a wrong column width breaks invisibly.
 *
 * **The round trips are the bits that matter**, because position-to-cell
 * and cell-to-position are the two halves a drag reads and a paint
 * writes - 16.32's argument for the scroll thumb, one control along.
 *
 * Twelve bits, so a full pass is 4095.
 */
/*
 * **MULTIPLE SELECTION, BY ITS MESSAGES**, because nothing at boot opens
 * an ACME options list: two selected out of four, the count, a row read
 * both ways, all cleared, a range, the flags moving with a deletion, and
 * the single-selection list's refusal - 3.1's LB_ERR.
 */
int lb_multi_selftest(void)
{
    HWND m = CreateWindow("LISTBOX", "", WS_POPUP | LBS_MULTIPLESEL,
                          0, 0, 100, 100, 0, 0, 0, NULL);
    HWND s = CreateWindow("LISTBOX", "", WS_POPUP, 0, 0, 100, 100,
                          0, 0, 0, NULL);
    int score = 0, i;

    if (!m || !s) {
        kprintf("usr: multiple selection selftest WRONG, no list box\n");
        return 0;
    }
    for (i = 0; i < 4; i++) listbox_add(m, "x");
    listbox_add(s, "x");

    SendMessage(m, LB_SETSEL, 1, 1);
    SendMessage(m, LB_SETSEL, 1, 3);
    if (SendMessage(m, LB_GETSELCOUNT, 0, 0) == 2) score |= 1;
    if (SendMessage(m, LB_GETSEL, 1, 0) == 1 &&
        SendMessage(m, LB_GETSEL, 0, 0) == 0) score |= 2;
    SendMessage(m, LB_SETSEL, 0, (LPARAM)-1);
    if (SendMessage(m, LB_GETSELCOUNT, 0, 0) == 0) score |= 4;
    SendMessage(m, LB_SELITEMRANGE, 1, MAKELONG(0, 2));
    if (SendMessage(m, LB_GETSELCOUNT, 0, 0) == 3) score |= 8;
    /* Delete row 0: rows 1 and 2, still selected, become 0 and 1, and
       row 3, not selected, becomes 2. */
    SendMessage(m, LB_DELETESTRING, 0, 0);
    if (SendMessage(m, LB_GETSEL, 0, 0) == 1 &&
        SendMessage(m, LB_GETSEL, 1, 0) == 1 &&
        SendMessage(m, LB_GETSEL, 2, 0) == 0) score |= 16;
    if (SendMessage(s, LB_SETSEL, 1, 0) == LB_ERR &&
        SendMessage(s, LB_GETSELCOUNT, 0, 0) == LB_ERR) score |= 32;

    DestroyWindow(m);
    DestroyWindow(s);
    kprintf("usr: multiple selection selftest %s, %d of 63\n",
            score == 63 ? "OK" : "WRONG", score);
    return score == 63;
}

int lb_geom_selftest(void)
{
    struct lb_geom g;
    RECT r;
    int score = 0, i, ok;

    /* ---- a single column: colw == 0 ---------------------------- */
    g.top = 0; g.rows = 4; g.itemh = 13; g.colw = 0;
    g.cw = 100; g.ch = 4 * 13 + LB_TOP; g.count = 20;

    if (lb_cell(&g, 0, &r) && r.left == 0 && r.right == 100
        && r.top == LB_TOP && r.bottom == LB_TOP + 13)
        score |= 1 << 0;

    /* The last row that fits is visible and the one after it is not -
       which is where a list box stops drawing rather than where its
       items stop. */
    if (lb_cell(&g, 3, &r) && r.top == LB_TOP + 3 * 13
        && !lb_cell(&g, 4, &r))
        score |= 1 << 1;

    /* An item above the top is as absent as one past the bottom. */
    g.top = 5;
    if (!lb_cell(&g, 4, &r) && lb_cell(&g, 5, &r) && r.top == LB_TOP)
        score |= 1 << 2;

    /* Round trip, every visible row: the middle of the cell the paint
       drew answers the item the hit test is asked about. */
    g.top = 5;
    ok = 1;
    for (i = 5; i < 9; i++) {
        if (!lb_cell(&g, i, &r)) { ok = 0; break; }
        if (lb_cell_at(&g, 50, (r.top + r.bottom) / 2) != i) { ok = 0; break; }
    }
    if (ok) score |= 1 << 3;

    /* Below the last row is nothing, not the last item. */
    if (lb_cell_at(&g, 50, LB_TOP + 4 * 13 + 1) == LB_ERR)
        score |= 1 << 4;

    /* ---- the row height is the control's, not the font's --------
     *
     * **AND THE ONE PIXEL OF SLACK IS PART OF THE COUNT, AT HEIGHTS
     * WHERE THAT SHOWS.** Two rows of 34 are counted in 67 pixels and not
     * in 66: no slack answers one row for both, and two pixels of it
     * answers two for both. (This bit asked about a top margin until
     * Excel 5 settled that there should be none, and the reason it is two
     * heights is the reason it was 68 then: one height cannot fail.)
     *
     * The expected row counts are LITERALS rather than the same
     * arithmetic spelled twice, because a check that reads the thing it
     * is checking agrees with any value in it - 16.47's rule for the
     * cursor table.
     */
    g.top = 0; g.itemh = 34; g.colw = 0;
    g.cw = 100; g.ch = 66; g.count = 20;
    g.rows = lb_rows_for(g.ch, g.itemh);
    if (g.rows == 1 && lb_rows_for(67, 34) == 2
        && lb_cell(&g, 0, &r) && r.bottom - r.top == 34
        && r.top == LB_TOP && !lb_cell(&g, 1, &r))
        score |= 1 << 5;

    /* A box too short for one row still has one, because a count of
       zero rows is a division that never terminates. */
    if (lb_rows_for(1, 34) == 1 && lb_rows_for(0, 13) == 1)
        score |= 1 << 6;

    /* ---- multicolumn: rows run DOWN, columns run ACROSS --------- */
    g.top = 0; g.rows = 4; g.itemh = 13; g.colw = 40;
    g.cw = 120; g.ch = 4 * 13 + LB_TOP; g.count = 20;

    /* Item 0 is the top of the first column and item 3 the bottom of
       it, which is what makes this different from a wrapped row. */
    if (lb_cell(&g, 0, &r) && r.left == 0 && r.right == 40
        && lb_cell(&g, 3, &r) && r.left == 0
        && r.top == LB_TOP + 3 * 13)
        score |= 1 << 7;

    /* And item `rows` is the next column along, at the TOP of it. */
    if (lb_cell(&g, 4, &r) && r.left == 40 && r.right == 80
        && r.top == LB_TOP)
        score |= 1 << 8;

    /* Three columns fit in 120 pixels and the fourth does not, so the
       item that would start it is not drawn. */
    if (lb_cols_shown(&g) == 3 && lb_cell(&g, 11, &r) && r.left == 80
        && !lb_cell(&g, 12, &r))
        score |= 1 << 9;

    /* Twenty items in columns of four is five columns, which is what a
       horizontal scroll range is computed from. */
    if (lb_cols_total(&g) == 5)
        score |= 1 << 10;

    /* Round trip again, across every visible cell: this is the bit a
       wrong column width costs, and nothing a picture shows would. */
    ok = 1;
    for (i = 0; i < 12; i++) {
        if (!lb_cell(&g, i, &r)) { ok = 0; break; }
        if (lb_cell_at(&g, (r.left + r.right) / 2,
                       (r.top + r.bottom) / 2) != i) { ok = 0; break; }
    }
    if (ok) score |= 1 << 11;

    kprintf("lb: geometry selftest %s, %d of 4095\n",
            score == 4095 ? "OK" : "WRONG", score);
    return score;
}

void listbox_init(void)
{
    WNDCLASS wc;
    int i;

    for (i = 0; i < MAX_LISTBOX; i++) g_lb[i].hwnd = 0;

    wc.style         = CS_DBLCLKS;      /* LBN_DBLCLK needs them */
    wc.lpfnWndProc   = listbox_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    wc.hbrBackground = 0;               /* WM_PAINT fills it */
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "ListBox";
    RegisterClass(&wc);

    /*
     * **AND "ComboLBox", THE SAME CONTROL UNDER THE NAME A COMBO BOX'S
     * LIST HAS.** USER registered it as a system class of its own, and a
     * program that builds its own combo - Excel 5's XLCOMBO - creates its
     * drop-down by that name. Refused, Excel said there was not enough
     * memory to run it.
     */
    wc.lpszClassName = "ComboLBox";
    RegisterClass(&wc);
}
