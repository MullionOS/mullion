/*
 * combo.c - the COMBOBOX control.
 *
 * Milestone 16.16, and the second half of it. The measurement that chose
 * the list box chose this too: every DIALOG resource in the twenty-four
 * shipped applications decoded and its controls counted, and a combo box
 * is 52 controls across eight of them - second only to the three classes
 * that were already done.
 *
 * **A COMBO BOX IS NOT A CONTROL, IT IS THREE.** That is the whole shape
 * of this file: a list box, optionally an edit control, and a window
 * holding them together. Windows built it exactly that way and so does
 * this, which is why `combo.c` is far shorter than `listbox.c` - almost
 * everything a program asks a combo box, it asks the list box inside it.
 *
 * **The same measurement settles which of its three forms to build.**
 * Of the 52:
 *
 *      41  CBS_DROPDOWNLIST   a label and a button. No edit control.
 *       9  CBS_SIMPLE         an edit, with the list always below it.
 *       2  CBS_DROPDOWN       an edit, with the list dropping down.
 *      26  CBS_AUTOHSCROLL    which only means anything with an edit
 *      20  CBS_OWNERDRAWFIXED of which 20 also keep their strings
 *      18  CBS_SORT
 *
 * So the drop-down LIST is four fifths of the world, and it is the one
 * with the least in it: nothing to type into, so no edit control, so no
 * second place for the text to live. All three are here because the
 * other two are an EDIT child and one branch each once the machinery
 * exists - but the drop-down list is what CHARMAP's font list is, and
 * that is the thing that says whether any of it works.
 *
 * **CBS_SIMPLE IS 1, CBS_DROPDOWN IS 2 AND CBS_DROPDOWNLIST IS 3**, so
 * they are a TYPE in the low two bits rather than three flags. That is
 * the third time this project has met that shape, after `BS_` in 16.8 and
 * `SS_` in 16.9, and the second time it has been written down before
 * rather than after: `style & CBS_TYPEMASK` is the only way to ask.
 */

#include "user.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "font.h"
#include "control.h"
#include "win16seg.h"
#include "scroll.h"
#include "vk.h"
#include "serial.h"

#define CR_FACE     wm_syscolor(COLOR_BTNFACE)
#define CR_FRAME    wm_syscolor(COLOR_WINDOWFRAME)
#define CR_WINDOW   wm_syscolor(COLOR_WINDOW)
#define CR_TEXT     wm_syscolor(COLOR_WINDOWTEXT)
#define CR_SEL      wm_syscolor(COLOR_HIGHLIGHT)
#define CR_SELTEXT  wm_syscolor(COLOR_HIGHLIGHTTEXT)

/*
 * The closed height, and the width of the button on the right. **Chosen
 * rather than measured**, with the rest of the dialog metrics: the
 * button is the scroll bar's width because it carries the scroll bar's
 * arrow, which is at least one number this project already has rather
 * than a new one. See "Fidelity: still unverified".
 */
#define CB_FIELD    (FONT_HEIGHT + 4)       /* the text and its margins */
#define CB_CLOSED   (CB_FIELD + 2)          /* plus the border */
#define CB_BUTTON   SCROLL_SIZE
#define CB_MARGIN   2

#define MAX_COMBO   8

struct combo {
    HWND hwnd;
    HWND list;                  /* the LISTBOX, and where everything is */
    HWND edit;                  /* an EDIT, or 0 for CBS_DROPDOWNLIST */
    int  type;                  /* CBS_SIMPLE, DROPDOWN or DROPDOWNLIST */
    int  dropped;               /* the list is showing */
    int  full_h;                /* the height the template asked for */
};

static struct combo g_cb[MAX_COMBO];

static struct combo *cb_of(HWND h)
{
    int i;

    for (i = 0; i < MAX_COMBO; i++)
        if (g_cb[i].hwnd == h) return &g_cb[i];
    return NULL;
}

/* The combo a list box belongs to, which is how the list's notifications
   find their way back. A dropped list is a POPUP and has no parent, so
   this cannot be answered by asking the window who its parent is. */
static struct combo *cb_of_list(HWND list)
{
    int i;

    for (i = 0; i < MAX_COMBO; i++)
        if (g_cb[i].hwnd && g_cb[i].list == list) return &g_cb[i];
    return NULL;
}

static void cb_notify(struct combo *cb, int code)
{
    struct window *w = win_get(cb->hwnd);

    if (!w || !w->parent) return;
    SendMessage(w->parent, WM_COMMAND,
                (WPARAM)GetWindowWord(cb->hwnd, GWW_ID),
                (LPARAM)MAKELONG(cb->hwnd, code));
}

/* ------------------------------------------------------------------ */

/*
 * **THE DROPPED LIST IS A TOP-LEVEL WINDOW, AND IT HAS TO BE.** A child
 * is clipped to its parent's client area, and the whole point of a drop
 * down is that it is not - it falls outside the combo box and, for a
 * combo near the bottom of a dialog, outside the dialog too. So it is a
 * WS_POPUP with no parent, which puts it at the top of the z order the
 * moment it is shown.
 *
 * **It is shown with SW_SHOWNA, which does not activate**, and that is
 * load-bearing rather than tidy: 16.14 made ShowWindow activate a
 * top-level window, so an ordinary show would take the activation off
 * the dialog and put the caption out while the list was open. SW_SHOWNA
 * is the case the SDK provides for exactly this.
 */
static void cb_drop(struct combo *cb, int show)
{
    struct window *w = win_get(cb->hwnd);
    int rows;

    if (cb->type == CBS_SIMPLE || !cb->list || !w) return;
    if (!show == !cb->dropped) return;

    if (!show) {
        ShowWindow(cb->list, SW_HIDE);
        cb->dropped = 0;
        cb_notify(cb, CBN_CLOSEUP);
        return;
    }

    /*
     * Where it goes: directly under the combo, the combo's width, and as
     * tall as the template asked for less what the closed combo uses.
     * That is what the extra height in a template IS - a combo declared
     * 40 units tall is not a forty-unit-tall field.
     */
    rows = cb->full_h - CB_CLOSED;
    if (rows < FONT_HEIGHT * 3) rows = FONT_HEIGHT * 3;

    MoveWindow(cb->list, w->rect.left, w->rect.top + CB_CLOSED,
               w->rect.right - w->rect.left, rows, FALSE);
    ShowWindow(cb->list, SW_SHOWNA);
    BringWindowToTop(cb->list);
    cb->dropped = 1;
    cb_notify(cb, CBN_DROPDOWN);
}

/* The selected item's string, which is what the closed combo shows. */
static void cb_text(struct combo *cb, char *buf, int max)
{
    int i;

    if (buf && max > 0) buf[0] = 0;
    if (!cb->list) return;

    i = listbox_cursel(cb->list);
    if (i < 0) return;
    listbox_text(cb->list, i, buf, max);
}

/*
 * The selection changed, so the field has to follow it.
 *
 * **THE FIELD'S TEXT IS THE COMBO'S WINDOW TEXT**, kept there rather
 * than read out of the list every time it is wanted - which looks like
 * storing it twice and is the thing that makes the control work. 16.9
 * settled that an edit control's text IS its window text, and that is
 * why `GetDlgItemText` can read a field without knowing what kind it
 * is; a combo box has to keep the same promise or the same call answers
 * nothing. `GetWindowText` reads the window, so the window is where the
 * answer has to be.
 *
 * SetWindowText is the native call and stores directly, so this cannot
 * come back round through WM_SETTEXT.
 */
static void cb_sync(struct combo *cb)
{
    char buf[128];

    cb_text(cb, buf, (int)sizeof(buf));
    if (cb->edit) SetWindowText(cb->edit, buf);
    SetWindowText(cb->hwnd, buf);
}

/* ------------------------------------------------------------------ */

static void cb_paint(HWND hwnd, HDC hdc, struct combo *cb)
{
    RECT c;
    int bx, focus = (GetFocus() == hwnd);
    HBRUSH b;

    GetClientRect(hwnd, &c);
    bx = c.right - CB_BUTTON;

    /*
     * The button first, then the field, so that the field's frame is
     * drawn over the button's left edge rather than under it - which is
     * what makes the two read as one control rather than two.
     */
    wm_raised(hdc, bx, 0, CB_BUTTON, CB_CLOSED);
    /* The arrow OBM_COMBO is - the scroll bar's glyph pointing down,
       measured in VGA.DRV - centred in the button. */
    wm_arrow(hdc, bx + CB_BUTTON / 2, CB_CLOSED / 2, WM_TRI_DOWN);

    /*
     * An edit form draws its own field, so there is nothing left to do
     * but the button. Only a drop-down LIST has text of its own here.
     */
    if (cb->edit) return;

    b = CreateSolidBrush(focus ? CR_SEL : CR_WINDOW);
    if (b) {
        RECT f;

        f.left = 0; f.top = 0;
        f.right = (int16_t)bx; f.bottom = CB_CLOSED;
        FillRect(hdc, &f, b);
        DeleteObject(b);
    }

    b = CreateSolidBrush(CR_FRAME);
    if (b) {
        RECT f;

        f.left = 0; f.top = 0;
        f.right = (int16_t)bx; f.bottom = CB_CLOSED;
        FrameRect(hdc, &f, b);
        DeleteObject(b);
    }

    {
        struct window *w = win_get(hwnd);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, focus ? CR_SELTEXT : CR_TEXT);
        TextOut(hdc, CB_MARGIN + 1, CB_MARGIN, w ? w->text : "", -1);
    }

    if (focus) {
        RECT f;

        f.left = 1; f.top = 1;
        f.right = (int16_t)(bx - 1); f.bottom = CB_CLOSED - 1;
        DrawFocusRect(hdc, &f);
    }
}

/* ------------------------------------------------------------------ */

/*
 * The list box's notifications, which is where a combo box earns its
 * name: the list does the work and the combo turns what it reports into
 * what a combo box is documented to report.
 */
/* Whether a window is some combo box's dropped list - which is a
   top-level popup that SetFocus must not activate. */
int combo_is_list(HWND list)
{
    return list && cb_of_list(list) != NULL;
}

int combo_list_notified(HWND list, int code)
{
    struct combo *cb = cb_of_list(list);

    if (!cb) return 0;

    switch (code) {
    case LBN_SELCHANGE:
        cb_sync(cb);
        cb_notify(cb, CBN_SELCHANGE);
        /*
         * **A DROPPED LIST CLOSES ON A SELECTION.** That is what makes
         * it a drop-down rather than a list that happens to be on top,
         * and it is why CBN_SELENDOK exists as a separate code: the
         * program is told the choice is final rather than merely
         * current.
         */
        if (cb->dropped) {
            cb_notify(cb, CBN_SELENDOK);
            cb_drop(cb, 0);
            SetFocus(cb->hwnd);
        }
        break;

    case LBN_DBLCLK:
        cb_notify(cb, CBN_DBLCLK);
        break;

    case LBN_KILLFOCUS:
        /* Clicking away from an open list closes it, which nothing else
           would do: the list is a top-level window and the dialog does
           not know it is there. */
        if (cb->dropped) {
            cb_notify(cb, CBN_SELENDCANCEL);
            cb_drop(cb, 0);
        }
        break;
    }

    return 1;
}

/* ------------------------------------------------------------------ */

static LRESULT combo_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct combo *cb = cb_of(hwnd);
    struct window *w = win_get(hwnd);

    if (!cb && msg != WM_CREATE)
        return (msg >= CB_GETEDITSEL && msg <= CB_FINDSTRINGEXACT)
               ? (LRESULT)CB_ERR : DefWindowProc(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CREATE: {
        DWORD style = w ? w->style : 0;
        DWORD lstyle;
        int i;

        for (i = 0; i < MAX_COMBO; i++) if (!g_cb[i].hwnd) break;
        if (i == MAX_COMBO) {
            kprintf("usr: no room for another combo box, all %d in use\n",
                    MAX_COMBO);
            return (LRESULT)-1;
        }

        cb = &g_cb[i];
        cb->hwnd    = hwnd;
        cb->type    = (int)(style & CBS_TYPEMASK);
        cb->dropped = 0;
        cb->edit    = 0;
        cb->full_h  = w ? (w->rect.bottom - w->rect.top) : CB_CLOSED;

        if (cb->type == 0) cb->type = CBS_DROPDOWNLIST;

        /*
         * **WS_VSCROLL ON A COMBO BOX IS THE LIST'S SCROLL BAR, NOT THE
         * COMBO'S.** A template routinely sets it - CHARMAP's does - and
         * it means "the drop-down should have one", which is a statement
         * about a window that does not exist when the style is written
         * down. Taken literally by the window manager it becomes a
         * NON-CLIENT scroll bar on the combo itself: sixteen pixels of
         * the field turned into an up arrow and a down arrow squashed
         * into one row, and nothing anywhere to say why.
         *
         * So it comes off the combo and goes onto the list, which asks
         * for it unconditionally below - every drop-down here has one.
         */
        if (w) w->style &= ~(WS_VSCROLL | WS_HSCROLL);

        if (style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE))
            kprintf("usr: COMBOBOX %d asked for owner draw, its strings "
                    "drawn instead\n", (int)GetWindowWord(hwnd, GWW_ID));

        /*
         * **THE COMBO SHRINKS ITSELF TO ITS CLOSED HEIGHT.** A template
         * declares the height of the combo WITH ITS LIST DOWN, which is
         * the one thing about a combo box's geometry that surprises
         * everybody: a control declared forty units tall is a one-line
         * field with room for a list under it, not a forty-unit field.
         */
        if (w && cb->type != CBS_SIMPLE
            && cb->full_h > CB_CLOSED)
            win_move_screen(hwnd, w->rect.left, w->rect.top,
                       w->rect.right - w->rect.left, CB_CLOSED, FALSE);

        lstyle = WS_CHILD | WS_BORDER | WS_VSCROLL | LBS_NOTIFY;
        if (style & CBS_SORT) lstyle |= LBS_SORT;

        if (cb->type == CBS_SIMPLE) {
            /* Always visible, below the field, inside the combo. */
            cb->list = CreateWindow("LISTBOX", "",
                                    lstyle | WS_VISIBLE,
                                    0, CB_CLOSED,
                                    w ? w->rect.right - w->rect.left : 0,
                                    cb->full_h - CB_CLOSED,
                                    hwnd, 0, 0, NULL);
        } else {
            /* A POPUP, hidden until it drops. See cb_drop. */
            cb->list = CreateWindow("LISTBOX", "",
                                    (lstyle & ~WS_CHILD) | WS_POPUP,
                                    0, 0, 16, 16, 0, 0, 0, NULL);
        }

        if (cb->type != CBS_DROPDOWNLIST) {
            cb->edit = CreateWindow("EDIT", "",
                                    WS_CHILD | WS_VISIBLE | WS_BORDER
                                    | ES_AUTOHSCROLL,
                                    0, 0,
                                    (w ? w->rect.right - w->rect.left : 0)
                                        - CB_BUTTON,
                                    CB_CLOSED,
                                    hwnd, 0, 0, NULL);
        }
        return 0;
    }

    case WM_DESTROY:
        /* The popup is nobody's child, so nothing else would take it. */
        if (cb->list && cb->type != CBS_SIMPLE) DestroyWindow(cb->list);
        cb->hwnd = 0;
        cb->list = 0;
        cb->edit = 0;
        return 0;

    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;

    /*
     * **A COMBO WITH AN EDIT GIVES THE FOCUS TO THE EDIT**, text
     * selected, which is where a keystroke has to land to be typed.
     * Kept here it went nowhere: WM_CHAR below forwards only for a
     * drop-down LIST, so Alt+K on Recorder's shortcut field put the
     * focus on a control that threw the T away (17.9). The edit's own
     * EN_SETFOCUS and EN_KILLFOCUS are then what the parent is told.
     */
    case WM_SETFOCUS:
        if (cb->edit) {
            SetFocus(cb->edit);
            SendMessage(cb->edit, EM_SETSEL, 0, MAKELONG(0, -1));
            return 0;
        }
        InvalidateRect(hwnd, NULL, 0);
        cb_notify(cb, CBN_SETFOCUS);
        return 0;

    case WM_KILLFOCUS:
        if (cb->edit) return 0;
        cb_drop(cb, 0);
        InvalidateRect(hwnd, NULL, 0);
        cb_notify(cb, CBN_KILLFOCUS);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        cb_paint(hwnd, hdc, cb);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        /*
         * A drop-down LIST drops from anywhere on it; the two forms with
         * an edit control drop only from the button, because the rest of
         * them is a field somebody is trying to click into.
         */
        if (cb->type == CBS_DROPDOWNLIST
            || (int)(short)LOWORD(lp) >= (w ? (w->client.right
                                               - w->client.left)
                                              - CB_BUTTON : 0))
            cb_drop(cb, !cb->dropped);
        return 0;

    case WM_KEYDOWN:
        /* Alt is not kept, so F4 alone opens it - which is what the
           SDK documents for a combo box without the extended UI. */
        if (wp == VK_F4) { cb_drop(cb, !cb->dropped); return 0; }
        if (cb->list && (wp == VK_UP || wp == VK_DOWN
                         || wp == VK_PRIOR || wp == VK_NEXT
                         || wp == VK_HOME || wp == VK_END))
            return SendMessage(cb->list, msg, wp, lp);
        return 0;

    case WM_CHAR:
        if (cb->list && cb->type == CBS_DROPDOWNLIST)
            return SendMessage(cb->list, msg, wp, lp);
        return 0;

    /* ---- the CB_ messages, most of which are the list's ----------- */

    case CB_ADDSTRING:
        return SendMessage(cb->list, LB_ADDSTRING, 0, lp);

    case CB_INSERTSTRING:
        return SendMessage(cb->list, LB_INSERTSTRING, wp, lp);

    case CB_DELETESTRING: {
        LRESULT r = SendMessage(cb->list, LB_DELETESTRING, wp, 0);

        cb_sync(cb);
        return r;
    }

    case CB_RESETCONTENT:
        SendMessage(cb->list, LB_RESETCONTENT, 0, 0);
        cb_sync(cb);
        return 0;

    case CB_GETCOUNT:
        return SendMessage(cb->list, LB_GETCOUNT, 0, 0);

    case CB_GETCURSEL:
        return SendMessage(cb->list, LB_GETCURSEL, 0, 0);

    case CB_SETCURSEL: {
        LRESULT r = SendMessage(cb->list, LB_SETCURSEL, wp, 0);

        cb_sync(cb);
        return r;
    }

    case CB_GETLBTEXT:
        return SendMessage(cb->list, LB_GETTEXT, wp, lp);

    case CB_GETLBTEXTLEN:
        return SendMessage(cb->list, LB_GETTEXTLEN, wp, 0);

    case CB_FINDSTRING:
        return SendMessage(cb->list, LB_FINDSTRING, wp, lp);

    case CB_FINDSTRINGEXACT:
        return SendMessage(cb->list, LB_FINDSTRINGEXACT, wp, lp);

    case CB_SELECTSTRING: {
        LRESULT r = SendMessage(cb->list, LB_SELECTSTRING, wp, lp);

        cb_sync(cb);
        return r;
    }

    case CB_GETITEMDATA:
        return SendMessage(cb->list, LB_GETITEMDATA, wp, 0);

    case CB_SETITEMDATA:
        return SendMessage(cb->list, LB_SETITEMDATA, wp, lp);

    case CB_GETITEMHEIGHT:
        return (LRESULT)FONT_HEIGHT;

    case CB_SHOWDROPDOWN:
        cb_drop(cb, wp ? 1 : 0);
        return 0;

    case CB_GETDROPPEDSTATE:
        return (LRESULT)cb->dropped;

    case CB_LIMITTEXT:
        if (cb->edit) return SendMessage(cb->edit, EM_LIMITTEXT, wp, 0);
        return 0;

    case CB_GETEDITSEL:
        if (cb->edit) return SendMessage(cb->edit, EM_GETSEL, 0, 0);
        return (LRESULT)CB_ERR;

    case CB_SETEDITSEL:
        if (cb->edit) return SendMessage(cb->edit, EM_SETSEL, wp, lp);
        return (LRESULT)CB_ERR;

    /*
     * **WM_SETTEXT AND WM_GETTEXT ARE THE FIELD, NOT THE CONTROL'S
     * CAPTION**, which is what makes `SetDlgItemText` and
     * `GetDlgItemText` work on a combo box without knowing what it is -
     * the same property an edit control has and for the same reason.
     */
    /*
     * WM_GETTEXT and WM_GETTEXTLENGTH are not here, deliberately: the
     * field's text is the window's own text, so DefWindowProc answers
     * both with the right thing.
     */
    /*
     * **WHAT IS TYPED INTO THE EDIT IS THE FIELD TOO**, which the
     * selection path above kept and typing did not: the edit's EN_CHANGE
     * came here and went to DefWindowProc, so the combo's window text
     * stayed whatever the last selection put there and GetDlgItemText
     * read nothing at all. Found by Microsoft's Recorder in 17.9, whose
     * shortcut key is typed into a CBS_DROPDOWN: the file it saved had
     * no key in it. The two notifications are passed on under the names
     * a combo box gives them.
     */
    case WM_COMMAND:
        if (cb->edit && (HWND)LOWORD(lp) == cb->edit) {
            char buf[256];

            if (HIWORD(lp) == EN_CHANGE) {
                GetWindowText(cb->edit, buf, (int)sizeof(buf));
                SetWindowText(hwnd, buf);
                cb_notify(cb, CBN_EDITCHANGE);
            } else if (HIWORD(lp) == EN_UPDATE) {
                cb_notify(cb, CBN_EDITUPDATE);
            } else if (HIWORD(lp) == EN_SETFOCUS) {
                cb_notify(cb, CBN_SETFOCUS);
            } else if (HIWORD(lp) == EN_KILLFOCUS) {
                cb_drop(cb, 0);
                cb_notify(cb, CBN_KILLFOCUS);
            }
            return 0;
        }
        break;

    /*
     * **AND THE COMBO'S OWN TEXT MOVES WITH ITS FIELD'S**, because that
     * is what WM_GETTEXT reads back. Forwarded to the edit alone, the
     * combo went on answering the old text - and Word 6 sets its style,
     * font and size boxes in every idle pass only when GetText differs,
     * so it set all four again each time, each repainted, and the paint
     * loop never let the document window draw a typed character.
     */
    case WM_SETTEXT:
        if (cb->edit) {
            LRESULT r = SendMessage(cb->edit, WM_SETTEXT, wp, lp);
            char buf[256];

            GetWindowText(cb->edit, buf, (int)sizeof(buf));
            SetWindowText(hwnd, buf);
            return r;
        }
        /* A drop-down list has no text of its own: the nearest thing to
           setting it is selecting the item that matches. */
        return SendMessage(cb->list, LB_SELECTSTRING, (WPARAM)-1, lp);

    case CB_DIR:
    case CB_SETITEMHEIGHT:
    case CB_SETEXTENDEDUI:
    case CB_GETEXTENDEDUI:
    case CB_GETDROPPEDCONTROLRECT:
        return (LRESULT)CB_ERR;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */

/* The native door, on exactly the terms listbox.c's is: a CB_ message
   carrying a string carries a Win16 far pointer, so the kernel's own
   code cannot use one. */
int combo_add(HWND combo, const char *s)
{
    struct combo *cb = cb_of(combo);

    return cb ? listbox_add(cb->list, s) : CB_ERR;
}

int combo_cursel(HWND combo)
{
    struct combo *cb = cb_of(combo);

    return cb ? listbox_cursel(cb->list) : CB_ERR;
}

int combo_count(HWND combo)
{
    struct combo *cb = cb_of(combo);

    return cb ? listbox_count(cb->list) : 0;
}

/* What the closed field shows, which for a drop-down list is the
   selected item and is the window's own text - see cb_sync. */
int combo_text(HWND combo, char *buf, int max)
{
    struct window *w = win_get(combo);
    int n = 0;

    if (!buf || max <= 0) return 0;
    buf[0] = 0;
    if (!w) return 0;

    while (w->text[n] && n < max - 1) { buf[n] = w->text[n]; n++; }
    buf[n] = 0;
    return n;
}

/*
 * Native code setting a combo's field: SetWindowText from native code
 * writes the window text without a WM_SETTEXT, a 64-bit pointer not
 * fitting an LPARAM, so the edit inside never heard of it.
 */
void combo_set_text(HWND combo, const char *s)
{
    struct combo *cb = cb_of(combo);

    if (!cb) return;
    if (cb->edit) SetWindowText(cb->edit, s ? s : "");
    SetWindowText(combo, s ? s : "");
}

void combo_select(HWND combo, int index)
{
    struct combo *cb = cb_of(combo);

    if (!cb) return;
    listbox_select(cb->list, index);
    cb_sync(cb);
}

void combo_init(void)
{
    WNDCLASS wc;
    int i;

    for (i = 0; i < MAX_COMBO; i++) g_cb[i].hwnd = 0;

    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = combo_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    wc.hbrBackground = 0;
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "ComboBox";
    RegisterClass(&wc);
}
