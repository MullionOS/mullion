/*
 * defwnd.c - DefWindowProc, and the BeginPaint / EndPaint bracket.
 *
 * DefWindowProc is where a window's default behaviour lives: the chrome
 * gets painted, the background gets erased, hit tests get answered, and
 * clicking the caption raises and activates. An application overrides what
 * it cares about and passes the rest here, which is the whole contract.
 */

#include "taskman.h"
#include "icon.h"
#include "seg.h"
#include "user.h"
#include "window.h"
#include "win16seg.h"
#include "cursor.h"
#include "caret.h"
#include "scroll.h"
#include "gdi.h"
#include "gdiobj.h"
#include "serial.h"
#include "hook.h"

/*
 * BeginPaint hands back a DC clipped to the invalid area, with the pointer
 * taken off the screen for the duration. Without that the save-under keeps
 * a copy of whatever the arrow was sitting on and puts it back on top of
 * the fresh paint, which looks like a rectangular smear that follows the
 * mouse. The pointer is put back in EndPaint.
 */
HDC BeginPaint(HWND hwnd, PAINTSTRUCT *ps)
{
    struct window *w = win_get(hwnd);
    HDC hdc;
    RECT dirty;

    if (!w || !ps) return 0;

    hdc = GetDC(hwnd);
    if (!hdc) return 0;
    {
        /* A paint's clip is the update rectangle, made here and not
           remade - see dc_get. An own DC keeps its window. */
        struct dc *pd = dc_get(hdc);

        if (pd && pd->common) pd->own_wnd = 0;
    }

    overlay_suspend();

    /* The update rectangle is in CLIENT coordinates, which is what the
       caller of InvalidateRect passed and what rcPaint reports; the DC
       works in screen coordinates until the viewport origin is set. */
    dirty.left   = (int16_t)(w->client.left + w->update.left);
    dirty.top    = (int16_t)(w->client.top + w->update.top);
    dirty.right  = (int16_t)(w->client.left + w->update.right);
    dirty.bottom = (int16_t)(w->client.top + w->update.bottom);

    /* Never let a paint escape the client area, whatever the update rect
       says: the chrome is WM_NCPAINT's business, not the application's. */
    if (dirty.left   < w->client.left)   dirty.left   = w->client.left;
    if (dirty.top    < w->client.top)    dirty.top    = w->client.top;
    if (dirty.right  > w->client.right)  dirty.right  = w->client.right;
    if (dirty.bottom > w->client.bottom) dirty.bottom = w->client.bottom;

    /* And never outside what an ancestor allows, so a child cannot paint
       over the parent that is supposed to contain it. */
    {
        RECT vis;
        win_visible_rect(hwnd, &vis);
        if (dirty.left   < vis.left)   dirty.left   = vis.left;
        if (dirty.top    < vis.top)    dirty.top    = vis.top;
        if (dirty.right  > vis.right)  dirty.right  = vis.right;
        if (dirty.bottom > vis.bottom) dirty.bottom = vis.bottom;
    }

    SetClipRect(hdc, dirty.left, dirty.top, dirty.right, dirty.bottom);

    /* From here the application draws in client coordinates. */
    dc_set_device_origin(hdc, w->client.left, w->client.top);

    ps->hdc     = hdc;
    ps->fErase  = (BOOL)w->erase;
    ps->fRestore = FALSE;
    ps->fIncUpdate = FALSE;

    /* rcPaint is reported in client coordinates, which is what the
       application is drawing in. */
    ps->rcPaint.left   = (int16_t)(dirty.left - w->client.left);
    ps->rcPaint.top    = (int16_t)(dirty.top - w->client.top);
    ps->rcPaint.right  = (int16_t)(dirty.right - w->client.left);
    ps->rcPaint.bottom = (int16_t)(dirty.bottom - w->client.top);

    if (w->erase) SendMessage(hwnd, WM_ERASEBKGND, (WPARAM)hdc, 0);

    /*
     * **A CHILD THIS PAINT COVERS IS PAINTED AGAIN AFTER IT.** There is
     * one clip rectangle and no WS_CLIPCHILDREN, so a parent draws
     * straight across its children - which is harmless while the paint
     * order is back to front, and destroys a child that a program has
     * already brought up to date with UpdateWindow. Excel 5 does exactly
     * that to its name box when a toolbar list closes: "A1" was drawn,
     * and then the formula bar it sits in painted the area the list had
     * uncovered over the top of it, leaving the box empty. A child
     * already waiting for a paint is left as it is.
     *
     * **ONLY FOR A PARENT THAT ASKED FOR WS_CLIPCHILDREN**, because that
     * style is the promise being kept: such a parent never draws over a
     * child in Windows, so the child's picture has to survive. A parent
     * without it draws over its children there too and they are NOT
     * repainted - and the name box itself depends on that, drawing its
     * text across the edit control inside it, which a repaint of the edit
     * would wipe out.
     */
    if (w->style & WS_CLIPCHILDREN) {
        HWND kids[64];
        int n = win_children(hwnd, kids, 64), i;

        for (i = 0; i < n; i++) {
            struct window *c = win_get(kids[i]);

            if (!c || !(c->style & WS_VISIBLE) || c->needs_paint) continue;
            if (c->rect.right <= dirty.left || c->rect.left >= dirty.right
                || c->rect.bottom <= dirty.top || c->rect.top >= dirty.bottom)
                continue;
            InvalidateRect(kids[i], NULL, TRUE);
        }
    }

    /* The window is clean the moment painting starts. Anything invalidated
       during the paint is a fresh request and must survive it. */
    w->needs_paint = 0;
    w->erase = 0;

    return hdc;
}

/*
 * **THE BACKGROUND IS ERASED BEFORE WM_PAINT IS DELIVERED**, so that the
 * BeginPaint inside it finds nothing left to erase - as in Windows, where
 * the window manager erases a window it shows or moves there and then. A
 * dialog procedure that draws through GetDC when its WM_PAINT arrives and
 * leaves the message to DefDlgProc depends on it: Filter Factory's
 * preview, which DefDlgProc's BeginPaint erased a moment after it had
 * been drawn.
 *
 * **NOT WHILE THE DESKTOP IS STILL TO PAINT**, which covers the whole
 * screen with nothing kept out and leaves every window to repaint over it,
 * erase and all: erased first, the dialog was left grey. Then BeginPaint
 * erases, as it always did.
 */
void win_erase_now(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    HDC hdc;

    if (!w || !w->erase || !w->needs_paint || g_desktop_dirty
        || !win_on_screen(hwnd)) return;
    hdc = GetDC(hwnd);
    if (!hdc) return;
    overlay_suspend();
    w->erase = 0;
    SendMessage(hwnd, WM_ERASEBKGND, (WPARAM)hdc, 0);
    ReleaseDC(hwnd, hdc);
    overlay_resume();
}

BOOL EndPaint(HWND hwnd, const PAINTSTRUCT *ps)
{
    if (!ps) return FALSE;
    ReleaseDC(hwnd, ps->hdc);
    overlay_resume();
    return TRUE;
}

/*
 * The system menu, hung under its own box.
 *
 * One place, because a click on the box and Alt+Space are the same
 * gesture spelled two ways - and **IT HANGS UNDER THE BOX RATHER THAN AT
 * THE POINTER**, which is what every menu in 3.x did and is why the
 * position is computed from the window rather than taken from lParam: a
 * drop-down belongs to the thing that opened it, and one that appeared
 * wherever the click landed would move about under a caption that does
 * not. Alt+Space has no pointer position to take one from at all.
 */
static void open_sysmenu(HWND hwnd)
{
    HMENU sys = GetSystemMenu(hwnd, FALSE);
    int   bx, by;

    if (!sys) return;
    menu_sys_update(hwnd);
    wm_sysmenu_origin(hwnd, &bx, &by);
    TrackPopupMenu(sys, 0, bx, by, 0, hwnd, NULL);
}

/* Client coordinates for a point given in screen coordinates. */
static LPARAM to_client(struct window *w, int x, int y)
{
    return (LPARAM)MAKELONG(x - w->client.left, y - w->client.top);
}

LRESULT DefWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct window *w = win_get(hwnd);

    if (!w) return 0;

    switch (msg) {
    case WM_NCPAINT:
        wm_paint_nonclient(hwnd);
        return 0;

    case WM_NCACTIVATE:
        /* Only the caption changes, but with one clip rectangle there is
           nothing finer to invalidate than the whole frame. */
        wm_paint_nonclient(hwnd);
        win_invalidate_covering(hwnd);
        return 1;

    case WM_ERASEBKGND: {
        HDC hdc = (HDC)wp;
        HBRUSH b = w->background;
        HBRUSH made = 0;
        RECT r;

        /* Client coordinates: BeginPaint has already pointed the viewport
           origin at the client area before sending this. */
        if (!b) return 0;

        /*
         * **AN ICON IS ITS PICTURE AND ITS NAME, NOT A RECTANGLE.** 3.1
         * drew a minimised window's icon and title straight onto what
         * was behind it; erasing the whole window put a white box the
         * size of a grid cell over the workspace and over any group
         * window it overlapped. Painting is back to front, so what is
         * behind has already been drawn when this is asked - leaving it
         * is the transparency. Both the picture and the title are drawn
         * through a mask, so drawing them again over themselves changes
         * nothing.
         */
        if (w->style & WS_MINIMIZE) return 1;

        /*
         * **A CLASS BACKGROUND MAY BE A SYSTEM COLOUR RATHER THAN A
         * BRUSH**, written as COLOR_x + 1 - which is how almost every
         * application of the era spelled "the window colour", because it
         * follows the scheme when the user changes it and a brush made
         * once at registration does not.
         *
         * The two are told apart by the handle: a real GDI handle here
         * carries H_OBJ_TAG, so anything below it is a colour index and
         * cannot be anything else. Windows relied on the same thing.
         *
         * Found by CHARMAP.EXE in 16.16, and the symptom was not a wrong
         * colour: FillRect with a handle of 6 draws NOTHING, so the
         * dialog was transparent and Program Manager showed through the
         * middle of it. Every application before it either painted its
         * own client area or was a #32770, whose brush this file makes.
         */
        if ((b & H_OBJ_TAG) == 0) {
            int idx = (int)b - 1;

            made = CreateSolidBrush(wm_syscolor(idx));
            if (!made) return 0;
            b = made;
        }

        GetClientRect(hwnd, &r);
        FillRect(hdc, &r, b);
        if (made) DeleteObject(made);
        return 1;
    }

    case WM_PAINTICON:
    case WM_PAINT: {
        /*
         * A window that does not paint still has to validate itself, or
         * PeekMessage synthesises WM_PAINT forever and the queue never
         * empties. BeginPaint plus EndPaint is the cheapest way to say
         * "nothing to draw" and mean it.
         *
         * **EXCEPT WHEN IT IS AN ICON, WHERE THE SYSTEM PAINTS AND NOT
         * THE PROGRAM.** A minimised window here is still a window that
         * paints itself - 9.5's decision, and it is what lets Program
         * Manager draw a group's own picture - but an APPLICATION does
         * not paint its own icon and never did: it registers one on its
         * class and Windows draws it. A program minimised without this
         * validates an empty rectangle and leaves a hole in the
         * desktop where its icon belongs.
         */
        PAINTSTRUCT ps;

        if (BeginPaint(hwnd, &ps)) {
            struct window *w = win_get(hwnd);

            if (w && (w->style & WS_MINIMIZE)) {
                HICON ico = (HICON)win_class_word(hwnd, GCW_HICON);
                RECT  rc;

                GetClientRect(hwnd, &rc);
                /* A program's icon is the picture alone: its title is
                   non-client, drawn by wm_paint_nonclient. */
                if (ico && w->proc16) {
                    DrawIcon(ps.hdc, 0, 0, ico);
                } else if (ico) {
                    char cap[64];
                    int n = GetWindowText(hwnd, cap, sizeof cap);

                    icon_draw_item(ps.hdc, (rc.right - rc.left) / 2, 0,
                                   ico, n ? cap : "", FALSE,
                                   rc.right - rc.left);
                }
            }
            EndPaint(hwnd, &ps);
        }
        return 0;
    }

    case WM_NCHITTEST:
        return (LRESULT)wm_hit_test(hwnd, (int)(int16_t)LOWORD(lp),
                                    (int)(int16_t)HIWORD(lp));

    /*
     * **THE CLASS CURSOR, WHICH WAS REMEMBERED AND NOT READ UNTIL
     * 16.34.** `window.c` has stored it since 16.1 with a comment saying
     * there is one cursor, and there was; a program's own shape is a
     * picture nobody here drew, so it had to become an object first.
     *
     * **A CHILD ASKS ITS PARENT FIRST**, which is not politeness: it is
     * what lets a parent OVERRIDE the cursor for everything inside it -
     * a wait cursor over a whole window, say - by handling the message
     * itself instead of passing it here. Only when nobody up the chain
     * claims it does the default below run.
     *
     * **AND THE CLASS IT THEN READS IS wParam'S, NOT ITS OWN.** That is
     * the detail the whole arrangement turns on and it is easy to get
     * wrong, because `hwnd` is right there and self-consistent: wParam
     * names the window the pointer is actually OVER, so the message
     * walks all the way up to a window that claims nothing and the
     * topmost DefWindowProc still answers with the cursor of the child
     * at the bottom. Read as `hwnd` instead, every control in a dialog
     * gets the DIALOG's cursor and a class that names one is ignored -
     * which is exactly what `apitest.exe` caught on its first run.
     *
     * **AND ONLY THE CLIENT AREA IS THE PROGRAM'S.** A caption, a
     * border or a scroll bar belongs to the system and gets the system
     * arrow, which is what stops a paint program's crosshair appearing
     * over its own title bar.
     */
    case WM_SETCURSOR: {
        HWND parent = GetParent(hwnd);
        HWND over = (HWND)wp;
        HCURSOR cur;

        if (parent && SendMessage(parent, WM_SETCURSOR, wp, lp))
            return TRUE;

        /*
         * **A DRAG IN PROGRESS OWNS THE POINTER**, and it has to be asked
         * FIRST because capture forces HTCLIENT: `route` answers HTCLIENT
         * for every message that reaches the window holding the capture,
         * which is what keeps the drag tracking after the pointer has
         * left the border - and it means that without this the shape
         * reverts to the window's class cursor for the whole of a resize,
         * which is precisely when the sizing arrow should be showing.
         *
         * 16.47 found it by photographing a drag and getting the plain
         * arrow back, after the probe had already shown WM_SETCURSOR
         * being answered correctly with HTRIGHT one message earlier.
         */
        {
            int drag = wm_drag_hittest();

            if (drag) lp = (LPARAM)MAKELONG(drag, HIWORD(lp));

            /* And a drag by the keys holding no edge yet is the
               four-headed arrow, which is what 3.x showed. */
            if (!drag && wm_move_by_keys()) {
                HCURSOR four = cursor_predefined(IDC_SIZE);

                cursor_set(four ? four : cursor_arrow());
                return TRUE;
            }
        }

        if (LOWORD(lp) != HTCLIENT) {
            /*
             * **3.x SHOWED A DOUBLE-HEADED ARROW OVER A SIZING BORDER**,
             * and until 16.47 this showed the plain one and said so -
             * because the four shapes were artwork nobody had drawn, on
             * the terms "Visual fidelity" sets.
             *
             * They are drawn now, to the sizes and hotspots 16.47
             * measured out of VGA.DRV, so the border shows what 3.x
             * showed. 16.42 made a border draggable; this is what it
             * looks like while you do it.
             *
             * Which arrow is `cursor_for_hit`'s, which the keyboard size
             * asks as well.
             */
            HCURSOR s = cursor_for_hit((int)LOWORD(lp));

            if (s) {
                cursor_set(s);
                return TRUE;
            }
            cursor_set(cursor_arrow());
            return TRUE;
        }

        cur = (HCURSOR)win_class_word(over ? over : hwnd, GCW_HCURSOR);
        cursor_set(cur ? cur : cursor_arrow());
        return TRUE;
    }

    /* Asked by a press in a window that is not active; a child passes
       the question to its parent and the top-level window says yes. */
    case WM_MOUSEACTIVATE:
        if ((w->style & WS_CHILD) && w->parent) {
            LRESULT r = SendMessage(w->parent, WM_MOUSEACTIVATE, wp, lp);

            if (r) return r;
        }
        return MA_ACTIVATE;

    case WM_NCLBUTTONDOWN: {
        int ht = (int)wp;

        /* Clicking any part of a window's frame raises and activates it. */
        BringWindowToTop(hwnd);
        SetActiveWindow(hwnd);

        if (ht == HTMENU) {
            menu_press(hwnd, (int)(int16_t)LOWORD(lp),
                       (int)(int16_t)HIWORD(lp));
            return 0;
        }
        if (ht == HTCAPTION) {
            /*
             * SC_MOVE is what the original sent, and the move really does
             * begin here rather than in a handler for it.
             *
             * **THE NIBBLE SAYS THE POINT IS REAL**, on the same rule
             * SC_SIZE's carries which edges a drag holds: a zero one is
             * the documented keyboard form, which the SDK spells
             * `SC_MOVE` with an lParam of nothing, and a grab point of
             * 0,0 is a legitimate coordinate that must not be mistaken
             * for it. HTCAPTION, because that is where this drag came
             * from and it is a number this file already has.
             */
            SendMessage(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION,
                        (LPARAM)MAKELONG((int16_t)LOWORD(lp),
                                         (int16_t)HIWORD(lp)));
            return 0;
        }
        if (ht == HTVSCROLL || ht == HTHSCROLL) {
            scroll_press(hwnd, ht, (int)(int16_t)LOWORD(lp),
                         (int)(int16_t)HIWORD(lp));
            return 0;
        }
        if (ht >= HTLEFT && ht <= HTBOTTOMRIGHT) {
            /*
             * SC_SIZE with the direction in its low nibble, the same shape
             * SC_MOVE has - so a program that means to refuse a resize
             * tests `wp & 0xFFF0` and sees SC_SIZE, which is what the
             * switch below masks for. The nibble is ours: see WMSZ_ in
             * user.h, where the 3.x header names nothing.
             */
            return SendMessage(hwnd, WM_SYSCOMMAND,
                               (WPARAM)(SC_SIZE + (ht - HTLEFT + 1)),
                               (LPARAM)MAKELONG((int16_t)LOWORD(lp),
                                                (int16_t)HIWORD(lp)));
        }
        if (ht == HTMINBUTTON)
            return SendMessage(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, lp);
        if (ht == HTMAXBUTTON) {
            /*
             * **THE SAME BOX IS THE RESTORE BOX WHILE THE WINDOW IS
             * MAXIMISED**, which is what 3.x did and is why there is no
             * separate hit test code for one: the box does not move, only
             * its glyph and what it means change.
             */
            return SendMessage(hwnd, WM_SYSCOMMAND,
                               IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE, lp);
        }
        if (ht == HTSYSMENU) {
            /*
             * One click opens the system menu; it is the double click
             * that closes, which is the case below. Closing on a single
             * click would be both wrong and a thoroughly unpleasant
             * surprise.
             */
            open_sysmenu(hwnd);
            return 0;
        }
        return 0;
    }

    case WM_NCLBUTTONUP:
        /*
         * A press on an arrow or a page of a window's own bar does not
         * take the capture - see scroll.c - so its release arrives here
         * rather than as a client message. SB_ENDSCROLL is what a
         * program is told when the user has finished, and SOUNDREC.EXE
         * has a case for it.
         */
        if (scroll_tracking(hwnd)) scroll_release();
        return 0;

    case WM_NCLBUTTONDBLCLK:
        /*
         * The double click on the system menu box is what closes a window.
         * One click opens the menu, which is why the single click must not
         * be wired to SC_CLOSE.
         */
        if ((int)wp == HTSYSMENU)
            return SendMessage(hwnd, WM_SYSCOMMAND, SC_CLOSE, lp);
        /*
         * **AND ON THE CAPTION IT RESTORES OR MAXIMISES**, which is 3.x's
         * rule: an icon - whose whole rectangle answers HTCAPTION, see
         * wm_hit_test - is put back, and a window with a maximise box
         * goes between its two sizes. Before 17.9 a minimised APPLICATION
         * could not be got back at all: its icon was client area, and an
         * application does not handle clicks on its own icon.
         */
        if ((int)wp == HTCAPTION) {
            struct window *w = win_get(hwnd);

            if (w && (w->style & WS_MINIMIZE))
                return SendMessage(hwnd, WM_SYSCOMMAND, SC_RESTORE, lp);
            if (w && (w->style & WS_MAXIMIZEBOX))
                return SendMessage(hwnd, WM_SYSCOMMAND,
                                   (w->style & WS_MAXIMIZE) ? SC_RESTORE
                                                            : SC_MAXIMIZE,
                                   lp);
        }
        return 0;

    case WM_SYSCOMMAND:
        /* A lesson may refuse one - see hook_cbt. */
        if (hook_cbt(HCBT_SYSCOMMAND, wp, lp)) return 0;
        switch (wp & 0xFFF0) {
        case SC_MOVE:
            /*
             * A zero nibble is the keyboard route: a move with no grab
             * point is one the arrow keys drive. Refused by name until
             * 16.55, which drove the same outline from the keys - see
             * `wm_move_keys_begin`. Taking the grab point from the
             * nibble-less lParam instead would start the drag at screen
             * 0,0 and jump on the next mouse move.
             */
            if ((wp & 0x000F) == 0) {
                wm_move_keys_begin(hwnd, 0);
                return 0;
            }
            wm_move_begin(hwnd, (int)(int16_t)LOWORD(lp),
                          (int)(int16_t)HIWORD(lp));
            return 0;

        case SC_SIZE:
            /*
             * The direction is the low nibble, which the mask above took
             * off - and it is needed, because it says WHICH EDGES the drag
             * carries. A zero nibble is the keyboard route, which 3.x
             * resolved with the arrow keys: the first one chooses an edge
             * and the rest drag it. 16.55 is that, on the same outline.
             */
            if ((wp & 0x000F) == 0) {
                wm_move_keys_begin(hwnd, 1);
                return 0;
            }
            wm_size_begin(hwnd, (int)(HTLEFT + (wp & 0x000F) - 1),
                          (int)(int16_t)LOWORD(lp), (int)(int16_t)HIWORD(lp));
            return 0;

        case SC_MINIMIZE:
            ShowWindow(hwnd, SW_MINIMIZE);
            return 0;

        case SC_MAXIMIZE:
            ShowWindow(hwnd, SW_MAXIMIZE);
            return 0;

        case SC_TASKLIST:
            /* the Task List, which Program Manager opens (41) */
            taskman_request();
            return 0;

        case SC_RESTORE:
            ShowWindow(hwnd, SW_RESTORE);
            return 0;

        case SC_CLOSE:
            kprintf("usr: SC_CLOSE to window %u, lParam 0x%08x\n",
                    (uint32_t)hwnd, (uint32_t)lp);
            return SendMessage(hwnd, WM_CLOSE, 0, 0);

        /*
         * **A KEYSTROKE ASKED FOR A MENU, AND THIS IS WHERE IT ARRIVES
         * RATHER THAN WHERE IT WAS PRESSED.** menu_key POSTS this, so a
         * menu's modal pump runs from DispatchMessage the way the
         * pointer's does instead of nesting underneath PeekMessage.
         *
         * lParam carries the character: a space is the system menu -
         * which is not a special key but the ordinary letter route
         * applied to USER.EXE's own system menu, whose one bar item's
         * text IS a space - and anything else is a bar item's mnemonic.
         * Zero is Alt or F10, which select the first item and open
         * nothing.
         *
         * **AND A PROGRAM MAY INTERCEPT IT**, which is the other reason
         * 3.x posted rather than acted: a window procedure that handles
         * WM_SYSCOMMAND itself sees SC_KEYMENU before this does, which is
         * how an application took a keystroke the menus would otherwise
         * have claimed.
         */
        case SC_KEYMENU:
            if ((WORD)lp == ' ') open_sysmenu(hwnd);
            else menu_key_enter(hwnd, (WORD)lp);
            return 0;

        default:
            kprintf("usr: WM_SYSCOMMAND 0x%04x on window %d, not implemented\n",
                    (uint32_t)wp, (int)hwnd);
            return 0;
        }

    /* A window that does not object to the session ending says so, which
       is what DefWindowProc answered in 3.x; zero would be every window
       that never heard of the message vetoing Exit Windows. */
    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_CLOSE:
        /* Said, because a window closing is otherwise silent until its
           destruction - and the first real machine closed one nobody
           asked to close. */
        kprintf("usr: WM_CLOSE to window %u\n", (uint32_t)hwnd);
        DestroyWindow(hwnd);
        return 0;

    case WM_SETTEXT:
        /*
         * **A POINTER IN AN lParam IS selector:offset, AND seg_pointer
         * TAKES A FLAT ADDRESS.** They are different conversions, and
         * `w16_ptr` is the one that starts from a far pointer: it looks
         * the selector up in the LDT first. Handing a far pointer to
         * `seg_pointer` instead reads whatever is at 0x004F0123 when the
         * program meant offset 0x0123 in selector 0x004F - a plausible
         * address in somebody else's memory rather than a refusal.
         *
         * This had been wrong here since the boundary was built and
         * nothing had exercised it: a 16-bit program that sets its own
         * caption calls SetWindowText, and only one that sends itself
         * WM_SETTEXT comes through here. 16.9 wrote the same mistake into
         * the edit control and found both at once.
         */
        SetWindowText(hwnd, (LPCSTR)w16_ptr((DWORD)lp));
        return 1;

    /*
     * **AND THE OTHER HALF, WHICH WAS NEVER HERE** - though combo.c's
     * comment has said since 16.16 that DefWindowProc answers both. A
     * program reading a control's text with GetWindowText was answered,
     * because that reads the window; one SENDING WM_GETTEXT got nothing.
     * Office 4.2's setup reads its Welcome text that way to put the
     * product name into it, and the screen said "%s". wParam is the
     * buffer's size, the NUL included, and the answer is the count
     * copied without it.
     */
    case WM_GETTEXT: {
        char *buf = (char *)w16_ptr((DWORD)lp);
        int i;

        if (!buf || !wp) return 0;
        for (i = 0; w->text && i < (int)wp - 1 && w->text[i]; i++)
            buf[i] = w->text[i];
        buf[i] = 0;
        return i;
    }

    /*
     * **WM_CTLCOLOR, ANSWERED WITH THE WINDOW COLOURS**, which is what
     * DefWindowProc did in 3.1: black text on the window colour, and the
     * window brush. A control that asks and a parent that does not care
     * therefore paint exactly as before; one that does care - Office
     * 4.2's setup turns its dialogs grey this way - returns its own.
     */
    case WM_CTLCOLOR:
        SetTextColor((HDC)wp, wm_syscolor(COLOR_WINDOWTEXT));
        SetBkColor((HDC)wp, wm_syscolor(COLOR_WINDOW));
        return (LRESULT)GetStockObject(WHITE_BRUSH);

    case WM_GETTEXTLENGTH: {
        int n = 0;

        while (w->text && w->text[n]) n++;
        return n;
    }

    case WM_MOUSEMOVE: {
        /* Captured client coordinates, which may be negative; both the move
           and the menu want them back in screen space. */
        int sx = (int)(int16_t)LOWORD(lp) + w->client.left;
        int sy = (int)(int16_t)HIWORD(lp) + w->client.top;

        if (wm_moving())            wm_move_track(sx, sy);
        else if (scroll_tracking(hwnd)) scroll_track(sx, sy);
        else if (menu_tracking())   menu_track(sx, sy);
        return 0;
    }

    case WM_LBUTTONUP: {
        int sx = (int)(int16_t)LOWORD(lp) + w->client.left;
        int sy = (int)(int16_t)HIWORD(lp) + w->client.top;

        if (wm_moving())            wm_move_end();
        else if (scroll_tracking(hwnd)) scroll_release();
        else if (menu_tracking())   menu_release(sx, sy);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int sx = (int)(int16_t)LOWORD(lp) + w->client.left;
        int sy = (int)(int16_t)HIWORD(lp) + w->client.top;

        /*
         * A press ELSEWHERE while a menu is down dismisses it, which is
         * what makes clicking away close the menu. A press ON the menu
         * is the first half of choosing something, and cancelling there
         * left the release with nothing to select.
         */
        if (menu_tracking() && !menu_hits(sx, sy)) menu_cancel();
        return 0;
    }

    case WM_LBUTTONDBLCLK:
        return 0;

    case WM_COMMAND:
    case WM_INITMENU:
    case WM_VSCROLL:
    case WM_HSCROLL:
        return 0;

    /* Yes, go on creating it - see CreateWindow. */
    case WM_NCCREATE:
        return 1;

    /*
     * **A WINDOW REMEMBERS THE FONT IT IS GIVEN**, which every 3.1
     * control did: WM_SETFONT stores it and WM_GETFONT hands it back.
     * Nothing here answered either, so every window said it had none -
     * and PowerPoint 4 asks one of its own for its font, selects the
     * answer into a DC, and counts a nought as a drawing that ran out of
     * resources. Kept in the window for every class rather than in each
     * control, because every control's unhandled messages arrive here.
     * The font is not yet DRAWN with: the chrome's system font is.
     */
    case WM_SETFONT:
        w->font = (HFONT)wp;
        if (LOWORD(lp)) InvalidateRect(hwnd, NULL, TRUE);
        return 0;

    case WM_GETFONT:
        return (LRESULT)w->font;

    case WM_CREATE:
    case WM_DESTROY:
    case WM_SIZE:
    case WM_MOVE:
    case WM_ACTIVATE:
    case WM_SHOWWINDOW:
    case WM_NCMOUSEMOVE:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
        return 0;

    default:
        return 0;
    }
}

/* Unused here, but the conversion belongs next to the other coordinate
   code rather than being open-coded wherever it is next needed. */
LPARAM defwnd_client_point(HWND hwnd, int x, int y)
{
    struct window *w = win_get(hwnd);
    return w ? to_client(w, x, y) : 0;
}
