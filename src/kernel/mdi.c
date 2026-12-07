/*
 * mdi.c - the multiple document interface: one window class and three
 * entry points.
 *
 * See mdi.h for the argument that this is not new machinery. The short
 * form is that a frame full of clipped, captioned, cascadeable children
 * listed on a Window menu is Program Manager, which has worked since
 * 9.5 - so what is here is the NAME the API gives that arrangement, and
 * the bookkeeping USER did on an application's behalf.
 *
 * **WHAT THE CLIENT ACTUALLY OWNS IS THE LIST AND THE MENU.** The
 * children are ordinary windows and the window manager already knows
 * what to do with them; the client's job is to remember which one is
 * active, to keep the frame's Window menu in step with what exists, and
 * to answer the eleven WM_MDI messages. Every one of those is a few
 * lines, which is why this file is short and the milestone was not.
 */

#include "mdi.h"
#include "window.h"
#include "icon.h"
#include "keyboard.h"
#include "win16seg.h"
#include "win16.h"
#include "seg.h"
#include "vk.h"
#include "serial.h"
#include "scroll.h"

/*
 * The client's window words. A window that keeps its own state in
 * cbWndExtra needs no table keyed by handle and no story about what
 * happens when that table fills - which is the fourth time this project
 * has written that sentence and the first time it has been able to
 * write it before the countdown rather than after.
 */
#define MW_MENU      0          /* the frame's Window menu, or 0 */
#define MW_FIRSTID   2          /* idFirstChild */
#define MW_ACTIVE    4          /* the active child, or 0 */
#define MW_MENUBASE  6          /* how many items the Window menu had */
#define MW_BYTES     8

#define CHILD_MAX    32

static void calc_scroll(HWND client);

/* ------------------------------------------------------------------ */
/* The children                                                        */
/* ------------------------------------------------------------------ */

/*
 * **THE CHILD LIST IS THE WINDOW LIST.** There is no separate array,
 * deliberately: a second record of which windows exist is a thing that
 * can disagree with the first, and this file would be the one to
 * disagree - a child destroyed by DestroyWindow rather than by
 * WM_MDIDESTROY is entirely legal and would leave a stale entry behind.
 *
 * `win_children` answers in CREATION order, which is what the Window
 * menu wants: a menu that reordered itself every time somebody clicked
 * would be unusable, and the z order does exactly that.
 */
static int children_of(HWND client, HWND *out, int max)
{
    return win_children(client, out, max);
}

static int child_index(HWND client, HWND child)
{
    HWND kids[CHILD_MAX];
    int n = children_of(client, kids, CHILD_MAX), i;

    for (i = 0; i < n; i++)
        if (kids[i] == child) return i;
    return -1;
}

int mdi_is_client(HWND h)
{
    struct window *w = win_get(h);
    const char *name;

    if (!w) return 0;
    name = win_class_of(h);
    if (!name) return 0;
    return name[0] == 'M' && name[1] == 'D' && name[2] == 'I';
}

/* ------------------------------------------------------------------ */
/* The Window menu                                                     */
/* ------------------------------------------------------------------ */

/*
 * **THE WINDOW MENU IS REBUILT RATHER THAN EDITED.** Windows inserted
 * and removed single items and kept a count; doing it that way here
 * means the menu and the window list are two records of one fact, and
 * this file already refused to keep one of those. Rebuilding is a
 * DeleteMenu per child and an AppendMenu per child, on a menu with at
 * most nine items in it, and it cannot drift.
 *
 * The base count is remembered because the Window menu is the
 * APPLICATION's: Cascade, Tile and Arrange Icons sit above the child
 * list and must survive a rebuild. It is recorded at WM_CREATE, which
 * is the only moment at which the menu is known to have no children on
 * it yet.
 */
static void menu_rebuild(HWND client)
{
    HMENU menu = (HMENU)GetWindowWord(client, MW_MENU);
    UINT  first = GetWindowWord(client, MW_FIRSTID);
    int   base = (int)GetWindowWord(client, MW_MENUBASE);
    HWND  kids[CHILD_MAX];
    HWND  active = (HWND)GetWindowWord(client, MW_ACTIVE);
    int   n, i;

    if (!menu) return;

    while (GetMenuItemCount(menu) > base)
        DeleteMenu(menu, (UINT)(GetMenuItemCount(menu) - 1), MF_BYPOSITION);

    n = children_of(client, kids, CHILD_MAX);
    if (!n) return;

    if (base) AppendMenu(menu, MF_SEPARATOR, 0, "");

    for (i = 0; i < n && i < 9; i++) {
        char text[80];
        int  at = 0;

        /*
         * "&1 SYSTEM.INI". The digit is the accelerator, which is why
         * the ampersand goes before it and not before the title: a file
         * called "Tile.txt" on a Window menu that already has Tile would
         * otherwise take its underline.
         */
        text[at++] = '&';
        text[at++] = (char)('1' + i);
        text[at++] = ' ';
        GetWindowText(kids[i], text + at, (int)sizeof(text) - at);

        AppendMenu(menu, MF_STRING, first + (UINT)i, text);
        if (kids[i] == active)
            menu_set_state(menu, first + (UINT)i, MF_CHECKED, MF_CHECKED);
    }
}

/* ------------------------------------------------------------------ */
/* A maximised child                                                   */
/* ------------------------------------------------------------------ */

/*
 * **A MAXIMISED CHILD GIVES ITS CHROME TO THE FRAME**, which is what 3.1's
 * MDI did: the child's caption and frame lie outside the workspace (see
 * zoom_rect in window.c), its system box becomes the first item of the
 * frame's menu bar - a popup whose submenu IS the child's system menu -
 * its restore box the last, right-aligned by MF_HELP, and the frame's
 * caption reads "Frame - [Child]".
 *
 * Both boxes are drawn from the measured shapes rather than as new
 * artwork: the system box is the caption's flat box with its bar, and the
 * restore box is OBM_RESTORE, whose separator column is the black line
 * between it and the bar's last item.
 *
 * **ONE FUNCTION RECOMPUTES ALL OF IT FROM THE STATE**, rather than each
 * transition adding or removing: maximise, minimise, restore, another
 * child activated, a child destroyed, a new menu from WM_MDISETMENU and a
 * new title all call `deco_sync`, which takes the boxes off whatever menu
 * carries them and puts them back where the state says. A record of what
 * was done is the thing that can disagree with the windows; recomputing
 * cannot.
 */
#define DECO_MAX 4

struct deco {
    HWND  client;
    HWND  child;            /* whose boxes are on the bar, or 0 */
    HMENU menu;             /* the bar that carries them */
    HMENU sysmenu;          /* the popup item's id */
    WORD  sysbm, restbm;
    char  base[80];         /* the frame's own title */
};

static struct deco g_deco[DECO_MAX];
static int g_deco_settext;  /* the frame's caption is being composed here */

static struct deco *deco_of(HWND client, int make)
{
    int i;

    for (i = 0; i < DECO_MAX; i++)
        if (g_deco[i].client == client) return &g_deco[i];
    if (!make) return NULL;
    for (i = 0; i < DECO_MAX; i++)
        if (!g_deco[i].client || !win_get(g_deco[i].client)) {
            struct deco *d = &g_deco[i];
            d->client = client;
            d->child = 0; d->menu = 0; d->sysmenu = 0;
            d->sysbm = d->restbm = 0;
            d->base[0] = 0;
            return d;
        }
    return NULL;
}

/* The caption's system box, flat, with its bar: BTN square. */
static WORD sysbox_bitmap(void)
{
    HDC screen = GetDC(0), mem;
    HBITMAP bm;
    HGDIOBJ old;
    RECT r;
    HBRUSH face;

    if (!screen) return 0;
    bm = CreateCompatibleBitmap(screen, 18, 18);
    mem = CreateCompatibleDC(screen);
    ReleaseDC(0, screen);
    if (!bm || !mem) {
        if (bm) DeleteObject((HGDIOBJ)bm);
        if (mem) DeleteDC(mem);
        return 0;
    }
    old = SelectObject(mem, (HGDIOBJ)bm);
    face = CreateSolidBrush(RGB(0xC0, 0xC0, 0xC0));
    r.left = 0; r.top = 0; r.right = 18; r.bottom = 18;
    FillRect(mem, &r, face);
    DeleteObject(face);
    wm_sysmenu_bar(mem, 0, 0);
    SelectObject(mem, old);
    DeleteDC(mem);
    return (WORD)bm;
}

static int is_maxed(HWND h)
{
    return h && win_get(h) && IsZoomed(h) && !IsIconic(h)
        && IsWindowVisible(h);
}

static void frame_caption(HWND frame, const char *text)
{
    g_deco_settext = 1;
    SetWindowText(frame, text);
    g_deco_settext = 0;
    SendMessage(frame, WM_NCPAINT, 0, 0);
}

/* The boxes off the bar they are on, and the frame's own title back if
   `keep_title` is not set. */
static void deco_off(struct deco *d, int keep_title)
{
    HWND frame = GetParent(d->client);
    int at;

    if (!d->child) return;
    if (d->menu) {
        at = menu_pos_of(d->menu, (UINT)d->sysmenu);
        /* RemoveMenu rather than DeleteMenu: the popup is the child's own
           system menu, which must outlive its place on the bar. */
        if (at >= 0) RemoveMenu(d->menu, (UINT)at, MF_BYPOSITION);
        at = menu_pos_of(d->menu, SC_RESTORE);
        if (at >= 0) RemoveMenu(d->menu, (UINT)at, MF_BYPOSITION);
    }
    if (d->sysbm)  DeleteObject((HGDIOBJ)d->sysbm);
    if (d->restbm) DeleteObject((HGDIOBJ)d->restbm);
    d->sysbm = d->restbm = 0;
    d->child = 0; d->menu = 0; d->sysmenu = 0;
    if (frame && !keep_title) {
        frame_caption(frame, d->base);
        d->base[0] = 0;
    }
    if (frame) SendMessage(frame, WM_NCPAINT, 0, 0);
}

static void deco_sync(HWND client)
{
    HWND frame = GetParent(client);
    HWND child = (HWND)GetWindowWord(client, MW_ACTIVE);
    HMENU bar = frame ? GetMenu(frame) : 0;
    struct deco *d;
    int maxed = is_maxed(child);

    d = deco_of(client, maxed);
    if (!d) return;

    if (d->child && (!maxed || d->child != child || d->menu != bar))
        deco_off(d, maxed);
    if (!maxed) return;

    if (!d->child) {
        if (!d->base[0] && frame) GetWindowText(frame, d->base,
                                                (int)sizeof(d->base));
        d->child = child;
        d->menu = bar;
        if (bar) {
            d->sysmenu = GetSystemMenu(child, FALSE);
            d->sysbm = sysbox_bitmap();
            d->restbm = obm_load(32747);        /* OBM_RESTORE */
            if (d->sysmenu && d->sysbm)
                InsertMenu(bar, 0, MF_BYPOSITION | MF_POPUP | MF_BITMAP,
                           (UINT)d->sysmenu, (LPCSTR)(unsigned long)d->sysbm);
            if (d->restbm)
                AppendMenu(bar, MF_BITMAP | MF_HELP, SC_RESTORE,
                           (LPCSTR)(unsigned long)d->restbm);
        }
    }

    if (frame) {
        char t[200], ct[100];
        int n = 0, i;

        GetWindowText(child, ct, (int)sizeof(ct));
        for (i = 0; d->base[i] && n < 150; i++) t[n++] = d->base[i];
        t[n++] = ' '; t[n++] = '-'; t[n++] = ' '; t[n++] = '[';
        for (i = 0; ct[i] && n < 196; i++) t[n++] = ct[i];
        t[n++] = ']'; t[n] = 0;
        frame_caption(frame, t);
    }
}

void mdi_child_state(HWND child)
{
    HWND client = GetParent(child);

    if (client && mdi_is_client(client)) deco_sync(client);
}

void mdi_window_gone(HWND h)
{
    int i;

    for (i = 0; i < DECO_MAX; i++) {
        struct deco *d = &g_deco[i];

        if (!d->client) continue;
        if (d->client == h) {
            deco_off(d, 0);
            d->client = 0;
        } else if (d->child == h) {
            deco_off(d, 0);
        }
    }
}

/* The maximised child, if there is one. */
static HWND maxed_child(HWND client)
{
    HWND a = (HWND)GetWindowWord(client, MW_ACTIVE);

    return is_maxed(a) ? a : 0;
}

/* ------------------------------------------------------------------ */
/* Activation                                                          */
/* ------------------------------------------------------------------ */

/*
 * **AN MDI CHILD'S ACTIVATION IS THE ORDINARY ONE.** SetActiveWindow
 * and BringWindowToTop already do everything the caption needs, and
 * window.h has recorded since milestone 5 that a frame keeps its active
 * child's caption lit while itself holding the activation. So this adds
 * the two things the window manager has no way to know: which child the
 * client should name when asked, and WM_MDIACTIVATE, which is how a
 * child is told to put its own tools away.
 */
/*
 * **AN ACTIVATED CHILD TAKES THE FOCUS WHEN ITS FRAME IS ACTIVE**,
 * which is 3.1's MDI activation and was missing here. Excel 5 creates
 * its first workbook after its frame already holds the focus and never
 * moves the focus itself: every keystroke went to XLMAIN, which drops
 * them, until a click put the focus on the grid. A child that already
 * holds the focus somewhere inside it keeps it there.
 */
static void focus_child(HWND client, HWND child)
{
    HWND top = client, f = GetFocus(), a;
    struct window *t;

    while ((t = win_get(top)) && (t->style & WS_CHILD) && t->parent)
        top = t->parent;
    a = GetActiveWindow();
    if (a != top && !win_is_ancestor(top, a)) return;
    if (f == child || win_is_ancestor(child, f)) return;
    SetFocus(child);
}

static int g_switching;     /* activate is moving the zoom between children */

static void activate(HWND client, HWND child)
{
    HWND prev = (HWND)GetWindowWord(client, MW_ACTIVE);
    int was_maxed = is_maxed(prev);

    if (!child || !win_get(child)) return;
    if (prev == child) {
        BringWindowToTop(child);
        SetActiveWindow(child);
        deco_sync(client);
        return;
    }

    SetWindowWord(client, MW_ACTIVE, (WORD)child);

    /*
     * **WHILE ONE CHILD IS MAXIMISED, WHICHEVER IS ACTIVE IS**, which is
     * 3.1's rule: Ctrl+F6, the Window menu and a new document each bring
     * the next child up maximised and put the last one back to its own
     * size behind it. Guarded, because showing a child activates it and
     * that comes back here as WM_CHILDACTIVATE.
     */
    if (was_maxed && !g_switching) {
        g_switching = 1;
        if (IsIconic(child)) ShowWindow(child, SW_RESTORE);
        ShowWindow(child, SW_SHOWMAXIMIZED);
        ShowWindow(prev, SW_SHOWNORMAL);
        g_switching = 0;
    }

    /*
     * **THE WINDOW BEING ACTIVATED IS THE LOW WORD AND THE ONE LOSING IT
     * THE HIGH**, which is the 3.1 SDK's order and was the other way
     * round here until 17.9 - invisible while no child read the lParam
     * and only wParam's TRUE or FALSE was used.
     */
    if (prev && win_get(prev))
        SendMessage(prev, WM_MDIACTIVATE, FALSE, (LPARAM)
                    (((DWORD)(WORD)prev << 16) | (WORD)child));
    SendMessage(child, WM_MDIACTIVATE, TRUE, (LPARAM)
                (((DWORD)(WORD)prev << 16) | (WORD)child));

    BringWindowToTop(child);
    SetActiveWindow(child);
    focus_child(client, child);
    menu_rebuild(client);
    deco_sync(client);
}

/* The one after `from` in creation order, wrapping. What Ctrl+F6 and
   WM_MDINEXT mean by "next". */
static HWND next_child(HWND client, HWND from, int backwards)
{
    HWND kids[CHILD_MAX];
    int  n = children_of(client, kids, CHILD_MAX);
    int  at;

    if (n < 1) return 0;
    at = child_index(client, from);
    if (at < 0) return kids[0];
    at = backwards ? (at + n - 1) % n : (at + 1) % n;
    return kids[at];
}

/* ------------------------------------------------------------------ */
/* Creating and destroying                                             */
/* ------------------------------------------------------------------ */

/*
 * WM_MDICREATE's lParam is a far pointer to an MDICREATESTRUCT, which
 * is twenty-six bytes: two far pointers, an instance, four coordinates,
 * a style and a long. It is read a field at a time rather than through
 * a declared structure, for the reason build_createstruct in
 * win16user.c is written the same way - the layout is the 1993 one and
 * saying so in bytes cannot be undone by a compiler's padding.
 */
static WORD rd16(const uint8_t *p, int off)
{
    return (WORD)(p[off] | ((WORD)p[off + 1] << 8));
}

static DWORD rd32(const uint8_t *p, int off)
{
    return (DWORD)rd16(p, off) | ((DWORD)rd16(p, off + 2) << 16);
}

static HWND mdi_make(HWND client, const char *cls, const char *title,
                     int x, int y, int cx, int cy, DWORD style,
                     DWORD lpmcs, HINSTANCE inst);

static HWND mdi_create(HWND client, DWORD lpmcs)
{
    const uint8_t *p = (const uint8_t *)w16_ptr(lpmcs);
    const char *cls, *title;

    if (!p) {
        kprintf("usr: WM_MDICREATE with an unreachable MDICREATESTRUCT\n");
        return 0;
    }

    cls   = (const char *)w16_ptr(rd32(p, 0));
    title = (const char *)w16_ptr(rd32(p, 4));
    if (!cls) return 0;

    return mdi_make(client, cls, title,
                    (int)(int16_t)rd16(p, 10), (int)(int16_t)rd16(p, 12),
                    (int)(int16_t)rd16(p, 14), (int)(int16_t)rd16(p, 16),
                    rd32(p, 18), lpmcs, (HINSTANCE)rd16(p, 8));
}

/*
 * **THE NATIVE DOOR**, for this project's own File Manager: the same child
 * with the same rules, made from C strings rather than from a structure a
 * 16-bit program built - a pointer here is sixty-four bits and will not
 * go through an LPARAM, which is milestone 10's rule for every native
 * caller of a Win16 message.
 */
HWND mdi_create_native(HWND client, const char *cls, const char *title,
                       int x, int y, int cx, int cy, DWORD style)
{
    return mdi_make(client, cls, title, x, y, cx, cy, style, 0, 0);
}

void mdi_client_setup(HWND client, HMENU winmenu, UINT firstid)
{
    SetWindowWord(client, MW_MENU, (WORD)winmenu);
    SetWindowWord(client, MW_FIRSTID, (WORD)firstid);
    SetWindowWord(client, MW_ACTIVE, 0);
    SetWindowWord(client, MW_MENUBASE,
                  (WORD)(winmenu ? GetMenuItemCount(winmenu) : 0));
}

static HWND mdi_make(HWND client, const char *cls, const char *title,
                     int x, int y, int cx, int cy, DWORD style,
                     DWORD lpmcs, HINSTANCE inst)
{
    HWND child;

    /*
     * **CW_USEDEFAULT ON AN MDI CHILD IS USER'S JOB, NOT THE WINDOW
     * MANAGER'S.** window.c gives a CHILD asking for a default position
     * zero and a default size nothing, which is the right general answer
     * - a child with no position sits at its parent's origin and a child
     * with no size has none - and is useless here, because an MDI child
     * is the one child a program creates without knowing where the
     * workspace is. USER cascaded them and sized them against the client
     * area, and that has to happen before CreateWindow rather than
     * inside it, or the rule for every other child changes.
     */
    {
        RECT r;

        if (GetClientRect(client, &r)) {
            int cw = r.right - r.left, ch = r.bottom - r.top;
            HWND kids[CHILD_MAX];
            int step = children_of(client, kids, CHILD_MAX) % 8;

            if (cx == CW_USEDEFAULT || cx <= 0) {
                cx = cw * 2 / 3;
                cy = ch * 2 / 3;
                if (cx < 160) cx = cw;
                if (cy < 80)  cy = ch;
            }
            if (x == CW_USEDEFAULT) { x = step * 20; y = step * 20; }
        }
    }

    /*
     * **THE CHILD IS A WS_CHILD WHATEVER THE PROGRAM ASKED FOR**, and it
     * gets a caption, a border and a system menu because that is what an
     * MDI child IS - the styles in the structure are the ones the
     * program wants ADDED, which is why SYSEDIT's are only
     * WS_MAXIMIZEBOX and friends and its windows still have captions.
     */
    style |= WS_CHILD | WS_VISIBLE | WS_CAPTION | WS_BORDER | WS_SYSMENU;

    /*
     * **AND A SIZING BORDER AND BOTH BOXES, WHATEVER IT ASKED FOR.** The
     * SDK lists four styles as meaningful in MDICREATESTRUCT - minimised,
     * maximised and the two scroll bars - because everything else about
     * an MDI child is fixed, and what is fixed is in the measured
     * capture: every one of Program Manager's group windows has a
     * sizing border, a minimise box and a maximise box. ClipBook
     * Viewer's MDICREATESTRUCT names the scroll bars alone, and until
     * 17.9 its windows came out with neither box and no border to size.
     */
    style |= WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;

    /*
     * **lpCreateParams OF AN MDI CHILD IS THE MDICREATESTRUCT**, which
     * the SDK documents and PowerPoint 4 relies on: its slide window
     * reads the structure's lParam out of WM_CREATE's CREATESTRUCT, and
     * with NULL there it loaded ES as nought and page-faulted on the
     * next read. The instance is the structure's own too, so a child's
     * resources are looked for in the program that asked.
     */
    {
        DWORD saved = w16_get_createparams();

        w16_set_createparams(lpmcs);
        child = CreateWindow(cls, title ? title : "", style, x, y, cx, cy,
                             client, (HMENU)0, inst, NULL);
        w16_set_createparams(saved);
    }
    if (!child) return 0;

    activate(client, child);
    calc_scroll(client);
    return child;
}

static void mdi_destroy(HWND client, HWND child)
{
    HWND nxt;
    int was_maxed;

    if (!child || !win_get(child)) return;

    nxt = next_child(client, child, 0);
    if (nxt == child) nxt = 0;
    was_maxed = is_maxed(child);

    if ((HWND)GetWindowWord(client, MW_ACTIVE) == child)
        SetWindowWord(client, MW_ACTIVE, 0);

    DestroyWindow(child);

    /* The next one comes up maximised in its place, as in 3.1. */
    if (was_maxed && nxt && win_get(nxt)) {
        g_switching = 1;
        SetWindowWord(client, MW_ACTIVE, (WORD)nxt);
        if (IsIconic(nxt)) ShowWindow(nxt, SW_RESTORE);
        ShowWindow(nxt, SW_SHOWMAXIMIZED);
        SetWindowWord(client, MW_ACTIVE, 0);
        g_switching = 0;
    }

    if (nxt) activate(client, nxt);
    else     menu_rebuild(client);
    calc_scroll(client);
}

/* ------------------------------------------------------------------ */
/* Arranging                                                           */
/* ------------------------------------------------------------------ */

/*
 * Cascade, tile and arrange, which are Program Manager's three and are
 * written again here rather than shared with it. That is a deliberate
 * duplication and worth saying why: progman.c arranges GROUPS, which it
 * holds in its own fixed array and whose iconic state it tracks, and
 * every line of its version reaches into that. What is common between
 * the two is the arithmetic of a stair and a row, which is four lines.
 */
static void cascade(HWND client)
{
    HWND kids[CHILD_MAX];
    RECT r;
    int  n = children_of(client, kids, CHILD_MAX), i, step = 0;
    int  cx, cy;

    if (!n || !GetClientRect(client, &r)) return;
    cx = (r.right - r.left) * 3 / 4;
    cy = (r.bottom - r.top) * 3 / 4;

    for (i = 0; i < n; i++) {
        if (IsIconic(kids[i])) continue;
        MoveWindow(kids[i], step * 20, step * 20, cx, cy, TRUE);
        BringWindowToTop(kids[i]);
        step++;
    }
    activate(client, (HWND)GetWindowWord(client, MW_ACTIVE));
}

static void tile(HWND client, WORD how)
{
    HWND kids[CHILD_MAX];
    RECT r;
    int  n = children_of(client, kids, CHILD_MAX), i, at = 0, open = 0;

    if (!n || !GetClientRect(client, &r)) return;
    for (i = 0; i < n; i++)
        if (!IsIconic(kids[i])) open++;
    if (!open) return;

    for (i = 0; i < n; i++) {
        if (IsIconic(kids[i])) continue;
        if (how & MDITILE_HORIZONTAL) {
            int h = (r.bottom - r.top) / open;
            MoveWindow(kids[i], 0, at * h, r.right - r.left, h, TRUE);
        } else {
            int w = (r.right - r.left) / open;
            MoveWindow(kids[i], at * w, 0, w, r.bottom - r.top, TRUE);
        }
        at++;
    }
    activate(client, (HWND)GetWindowWord(client, MW_ACTIVE));
}

static void arrange_icons(HWND client)
{
    HWND kids[CHILD_MAX];
    RECT r;
    int  n = children_of(client, kids, CHILD_MAX), i, slot = 0;
    int  cx = 75, cy = icon_item_height();

    if (!n || !GetClientRect(client, &r)) return;

    for (i = 0; i < n; i++) {
        if (!IsIconic(kids[i])) continue;
        MoveWindow(kids[i], slot * cx, r.bottom - r.top - cy, cx, cy, TRUE);
        slot++;
    }
}

/* ------------------------------------------------------------------ */
/* The client's window procedure                                       */
/* ------------------------------------------------------------------ */

/*
 * **THE CLIENT'S SCROLL BARS SAY WHETHER ANY CHILD IS OUT OF SIGHT.**
 * A frame that creates its MDICLIENT with WS_HSCROLL and WS_VSCROLL -
 * ClipBook Viewer does - gets bars that appear only while some child
 * lies partly outside the workspace, and scrolling them moves the
 * children rather than any picture. 3.1 called this CalcChildScroll.
 *
 * Until 17.9 the style was simply honoured, so both bars stood on an
 * empty workspace for ever.
 *
 * The range is the union of the visible children and the workspace
 * itself, in the client's own coordinates, with the position always
 * nought: the workspace IS the view, so after a scroll the children
 * have moved and the range is computed again around them. An empty
 * range takes the bar away, which is SetScrollRange's own rule.
 */
static int g_mdi_calc;

static void calc_scroll(HWND client)
{
    struct window *cw = win_get(client);
    HWND kids[CHILD_MAX];
    RECT cr, u;
    int n, i;

    if (!cw || g_mdi_calc) return;
    if (!(cw->style & (WS_HSCROLL | WS_VSCROLL))) return;
    if (!GetClientRect(client, &cr)) return;

    g_mdi_calc = 1;
    u = cr;
    n = children_of(client, kids, CHILD_MAX);
    for (i = 0; i < n; i++) {
        RECT r;
        POINT a, b;

        if (!IsWindowVisible(kids[i])) continue;
        /* A maximised child's frame lies outside on purpose. */
        if (is_maxed(kids[i])) continue;
        if (!GetWindowRect(kids[i], &r)) continue;
        a.x = r.left;  a.y = r.top;
        b.x = r.right; b.y = r.bottom;
        ScreenToClient(client, &a);
        ScreenToClient(client, &b);
        if (a.x < u.left)   u.left   = (int16_t)a.x;
        if (a.y < u.top)    u.top    = (int16_t)a.y;
        if (b.x > u.right)  u.right  = (int16_t)b.x;
        if (b.y > u.bottom) u.bottom = (int16_t)b.y;
    }

    if (cw->style & WS_VSCROLL) {
        int lo = u.top, hi = u.bottom - (cr.bottom - cr.top);
        if (hi <= lo) SetScrollRange(client, SB_VERT, 0, 0, TRUE);
        else {
            SetScrollRange(client, SB_VERT, lo, hi, FALSE);
            SetScrollPos(client, SB_VERT, 0, TRUE);
        }
    }
    if (cw->style & WS_HSCROLL) {
        int lo = u.left, hi = u.right - (cr.right - cr.left);
        if (hi <= lo) SetScrollRange(client, SB_HORZ, 0, 0, TRUE);
        else {
            SetScrollRange(client, SB_HORZ, lo, hi, FALSE);
            SetScrollPos(client, SB_HORZ, 0, TRUE);
        }
    }
    g_mdi_calc = 0;
}

/* Every child moved by (dx, dy), and the range taken again round them. */
static void scroll_children(HWND client, int bar, WORD code, int thumb)
{
    HWND kids[CHILD_MAX];
    RECT cr;
    int lo, hi, page, delta, n, i;

    if (!GetClientRect(client, &cr)) return;
    GetScrollRange(client, bar, &lo, &hi);
    page = (bar == SB_VERT) ? cr.bottom - cr.top : cr.right - cr.left;

    switch (code) {
    case SB_LINEUP:        delta = -8;    break;
    case SB_LINEDOWN:      delta = 8;     break;
    case SB_PAGEUP:        delta = -page; break;
    case SB_PAGEDOWN:      delta = page;  break;
    case SB_TOP:           delta = lo;    break;
    case SB_BOTTOM:        delta = hi;    break;
    case SB_THUMBPOSITION: delta = thumb; break;
    default:               return;      /* THUMBTRACK and ENDSCROLL */
    }
    if (delta < lo) delta = lo;
    if (delta > hi) delta = hi;
    if (!delta) { calc_scroll(client); return; }

    g_mdi_calc = 1;
    n = children_of(client, kids, CHILD_MAX);
    for (i = 0; i < n; i++) {
        RECT r;
        POINT a;

        if (!GetWindowRect(kids[i], &r)) continue;
        a.x = r.left; a.y = r.top;
        ScreenToClient(client, &a);
        if (bar == SB_VERT) a.y -= delta; else a.x -= delta;
        MoveWindow(kids[i], a.x, a.y, r.right - r.left, r.bottom - r.top,
                   TRUE);
    }
    g_mdi_calc = 0;
    calc_scroll(client);
}

void mdi_child_moved(HWND child)
{
    HWND client = GetParent(child);

    if (client && mdi_is_client(client)) calc_scroll(client);
}

static LRESULT client_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE: {
        HWND m = maxed_child(hwnd);

        if (m) win_rezoom(m);
        calc_scroll(hwnd);
        break;
    }

    case WM_VSCROLL:
    case WM_HSCROLL:
        scroll_children(hwnd, msg == WM_VSCROLL ? SB_VERT : SB_HORZ,
                        (WORD)wp, (int)(int16_t)LOWORD(lp));
        return 0;

    case WM_CREATE: {
        /*
         * **lpCreateParams, WHICH IS WHY 16.21 TOUCHED CreateWindow.** A
         * native class created by 16-bit code had no way to reach the
         * creation parameter: W16CreateWindow put the far pointer into
         * the CREATESTRUCT it builds for a 16-bit window procedure and
         * passed NULL to the native one. MDICLIENT is the first native
         * class a 1993 program creates, so it is the first thing that
         * could notice.
         */
        const CLIENTCREATESTRUCT *cc =
            (const CLIENTCREATESTRUCT *)seg_pointer((uint32_t)lp);

        if (!cc) {
            /* A native creator sets the menu afterwards, through
               mdi_client_setup, having no far pointer to hand. */
            mdi_client_setup(hwnd, 0, 0);
            return 0;
        }
        SetWindowWord(hwnd, MW_MENU, (WORD)cc->hWindowMenu);
        SetWindowWord(hwnd, MW_FIRSTID, (WORD)cc->idFirstChild);
        SetWindowWord(hwnd, MW_ACTIVE, 0);
        SetWindowWord(hwnd, MW_MENUBASE,
                      (WORD)(cc->hWindowMenu
                             ? GetMenuItemCount((HMENU)cc->hWindowMenu) : 0));
        kprintf("mdi: client %d, window menu %u, first child id %u\n",
                (int)hwnd, (uint32_t)cc->hWindowMenu,
                (uint32_t)cc->idFirstChild);
        return 0;
    }

    case WM_MDICREATE:
        return (LRESULT)(WORD)mdi_create(hwnd, (DWORD)lp);

    case WM_MDIDESTROY:
        mdi_destroy(hwnd, (HWND)wp);
        return 0;

    case WM_MDIACTIVATE:
        activate(hwnd, (HWND)wp);
        return 0;

    /* The high word says whether it is maximised, which is 3.1's. */
    case WM_MDIGETACTIVE:
        return (LRESULT)(WORD)GetWindowWord(hwnd, MW_ACTIVE)
             | (maxed_child(hwnd) ? 0x10000ul : 0);

    case WM_MDINEXT:
        activate(hwnd, next_child(hwnd,
                                  wp ? (HWND)wp
                                     : (HWND)GetWindowWord(hwnd, MW_ACTIVE),
                                  lp ? 1 : 0));
        return 0;

    case WM_MDIRESTORE:
        ShowWindow((HWND)wp, SW_RESTORE);
        activate(hwnd, (HWND)wp);
        return 0;

    case WM_MDIMAXIMIZE:
        activate(hwnd, (HWND)wp);
        ShowWindow((HWND)wp, SW_SHOWMAXIMIZED);
        return 0;

    case WM_MDITILE:       tile(hwnd, (WORD)wp);   return 0;
    case WM_MDICASCADE:    cascade(hwnd);          return 0;
    case WM_MDIICONARRANGE: arrange_icons(hwnd);   return 0;

    /*
     * **TWO MENUS IN ONE lParam, AND wParam SAYS "ONLY REFRESH".** The
     * low word is the frame's new menu bar and the high word the new
     * Window menu, either nought for "keep it" - which is 3.1's packing,
     * Win32 having moved the pair into wParam and lParam. Read as one
     * value it named the FRAME's bar as the Window menu, so PowerPoint 4
     * got "1 Presentation" appended to its menu bar beside Help. The
     * answer is the frame menu that was there before.
     */
    case WM_MDISETMENU: {
        HWND  frame = GetParent(hwnd);
        HMENU old = frame ? GetMenu(frame) : 0;
        HMENU bar = (HMENU)LOWORD(lp);
        HMENU win = (HMENU)HIWORD(lp);

        if (!wp) {
            if (win) {
                HMENU was = (HMENU)GetWindowWord(hwnd, MW_MENU);
                int   base = (int)GetWindowWord(hwnd, MW_MENUBASE);

                /* The old Window menu gives its child list back. */
                while (was && GetMenuItemCount(was) > base)
                    DeleteMenu(was, (UINT)(GetMenuItemCount(was) - 1),
                               MF_BYPOSITION);
                SetWindowWord(hwnd, MW_MENU, (WORD)win);
                SetWindowWord(hwnd, MW_MENUBASE,
                              (WORD)GetMenuItemCount(win));
            }
            if (bar && frame) SetMenu(frame, bar);
        }
        menu_rebuild(hwnd);
        if (frame) SendMessage(frame, WM_NCPAINT, 0, 0);   /* DrawMenuBar */
        return (LRESULT)(WORD)old;
    }

    /*
     * **A COMMAND FROM THE WINDOW MENU ARRIVES HERE, NOT AT THE FRAME.**
     * DefFrameProc forwards it, because the frame's own procedure sees an
     * id it never created and the client is the only thing that knows
     * what the id MEANS.
     */
    case WM_COMMAND: {
        UINT first = GetWindowWord(hwnd, MW_FIRSTID);
        HWND kids[CHILD_MAX];
        int  n = children_of(hwnd, kids, CHILD_MAX);
        UINT id = (UINT)wp;

        if (first && id >= first && id < first + (UINT)n) {
            HWND child = kids[id - first];

            if (IsIconic(child)) ShowWindow(child, SW_RESTORE);
            activate(hwnd, child);
            return 0;
        }
        break;
    }

    default:
        break;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* What an application's own procedures call                           */
/* ------------------------------------------------------------------ */

/*
 * **DefFrameProc IS DefWindowProc PLUS THREE FORWARDS**, and each of
 * the three is a thing the frame cannot answer:
 *
 *   WM_SIZE     the client fills the frame, and only the frame knows
 *               when the frame changed size
 *   WM_COMMAND  an id in the child range means a child, and only the
 *               client knows what the range is
 *   WM_SETFOCUS the keystrokes belong to whichever child is active
 *
 * Everything else goes where it went before, which is why a program can
 * replace DefWindowProc with this one line for line.
 */
LRESULT DefFrameProc(HWND frame, HWND client, UINT msg, WPARAM wp, LPARAM lp)
{
    if (client && win_get(client)) {
        switch (msg) {
        case WM_SIZE: {
            RECT r;

            if (GetClientRect(frame, &r))
                MoveWindow(client, 0, 0, r.right - r.left, r.bottom - r.top,
                           TRUE);
            return 0;
        }

        case WM_SETFOCUS: {
            HWND active = (HWND)SendMessage(client, WM_MDIGETACTIVE, 0, 0);

            SetFocus(active ? active : client);
            return 0;
        }

        case WM_COMMAND:
            /*
             * **AN SC_ ID FROM THE FRAME'S BAR IS THE MAXIMISED CHILD'S**:
             * its system menu and its restore box are items of the bar,
             * so choosing one arrives here as a WM_COMMAND, and 3.1's
             * DefFrameProc passed it on as the WM_SYSCOMMAND it is.
             */
            if ((UINT)wp >= 0xF000) {
                HWND m = maxed_child(client);

                if (m) {
                    SendMessage(m, WM_SYSCOMMAND, wp, lp);
                    return 0;
                }
            }
            if (SendMessage(client, WM_COMMAND, wp, lp) == 0) {
                UINT first = GetWindowWord(client, MW_FIRSTID);
                HWND kids[CHILD_MAX];
                int  n = children_of(client, kids, CHILD_MAX);

                if (first && (UINT)wp >= first
                    && (UINT)wp < first + (UINT)n)
                    return 0;
            }
            break;

        default:
            break;
        }
    }

    return DefWindowProc(frame, msg, wp, lp);
}

/*
 * **A CHILD'S DEFAULT IS ALSO ALMOST DefWindowProc**, and the one that
 * matters is the close: a system menu's Close on an MDI child must NOT
 * destroy the window from under the client, because the client is
 * holding the active handle and the Window menu is listing it. It goes
 * back to the client as WM_MDIDESTROY, which is the only path that
 * tidies both.
 */
LRESULT DefMDIChildProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND client = GetParent(hwnd);

    switch (msg) {
    case WM_CLOSE:
        if (client) {
            SendMessage(client, WM_MDIDESTROY, (WPARAM)hwnd, 0);
            return 0;
        }
        break;

    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE && client) {
            SendMessage(client, WM_MDIDESTROY, (WPARAM)hwnd, 0);
            return 0;
        }
        /* The child's own menu's Next, which Ctrl+F6 is. */
        if ((wp & 0xFFF0) == SC_NEXTWINDOW && client) {
            SendMessage(client, WM_MDINEXT, 0, 0);
            return 0;
        }
        break;

    /* A child that moved may have left the workspace or come back. */
    case WM_MOVE:
    case WM_SIZE:
        mdi_child_moved(hwnd);
        break;

    /* Clicking a child makes it the active one, which the client has to
       hear about or its Window menu ticks the wrong line. */
    case WM_CHILDACTIVATE:
        if (client && mdi_is_client(client) && !g_switching
            && (HWND)GetWindowWord(client, MW_ACTIVE) != hwnd)
            SendMessage(client, WM_MDIACTIVATE, (WPARAM)hwnd, 0);
        return 0;

    case WM_NCACTIVATE:
        if (wp && client && mdi_is_client(client) && !g_switching
            && (HWND)GetWindowWord(client, MW_ACTIVE) != hwnd)
            SendMessage(client, WM_MDIACTIVATE, (WPARAM)hwnd, 0);
        break;

    default:
        break;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/*
 * Ctrl+F4 closes the active child and Ctrl+F6 moves to the next one.
 * **THIS IS CALLED BEFORE TranslateAccelerator, NOT AFTER**, which is
 * what the documentation says and is the point of the call existing: an
 * application whose own accelerator table happens to use Ctrl+F6 gets
 * to keep it only if it looks at its own table first, and none did.
 */
BOOL mdi_sys_accel(HWND client, const MSG *msg)
{
    HWND active;

    if (!client || !msg || !win_get(client)) return FALSE;
    if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN)
        return FALSE;
    if (!(GetKeyState(VK_CONTROL) & 0x8000)) return FALSE;

    active = (HWND)GetWindowWord(client, MW_ACTIVE);
    if (!active) return FALSE;

    switch (msg->wParam) {
    case VK_F4:
        SendMessage(active, WM_CLOSE, 0, 0);
        return TRUE;
    case VK_F6:
    case VK_TAB:
        SendMessage(client, WM_MDINEXT, 0, 0);
        return TRUE;
    default:
        return FALSE;
    }
}

/* ------------------------------------------------------------------ */

void mdi_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = client_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = MW_BYTES;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    /*
     * **THE CLIENT ERASES ITSELF WITH THE APPLICATION WORKSPACE COLOUR**,
     * which it did not until 17.9 on the grounds that the frame's own
     * client area lies under it. That holds for a frame whose class has
     * a background and fails for one whose class has none - ClipBook
     * Viewer's, which leaves the whole workspace to the client, so the
     * window behind showed through it. COLOR_APPWORKSPACE is white,
     * which is Program Manager's workspace in "Fidelity: measured".
     */
    wc.hbrBackground = (HBRUSH)(COLOR_APPWORKSPACE + 1);
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "MDIClient";
    RegisterClass(&wc);
}
