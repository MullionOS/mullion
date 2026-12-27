/*
 * control.c - the predefined control classes.
 *
 * Milestone 16.8, and the gap milestone 9.6 recorded: everything needing
 * a dialog has been greyed out since the shell was written, because
 * there were no controls to put in one.
 *
 * **A CONTROL IS A WINDOW**, and that is not a design choice made here -
 * it is the whole of what made Windows' controls work. BUTTON, EDIT and
 * STATIC are window classes registered by USER before any program runs,
 * so a program creates one with CreateWindow like any other window, and
 * it answers messages like any other window. Nothing about a dialog is
 * special except that something else creates the children for you.
 *
 * What is here: STATIC, and BUTTON in its push, check box, radio button
 * and group box forms - which between them are most of what a dialog
 * template contains. EDIT, LISTBOX and COMBOBOX are not, and each is a
 * piece of work of its own rather than a variation on these: an edit
 * control is a text editor, not a label that accepts keys.
 *
 * The bevel is `raised()`'s rule, the one measured for the caption
 * buttons in 9.2: a pixel of white along the top and left, two of shadow
 * along the bottom and right, shadow winning at the corners. CLAUDE.md
 * says 3.x bevelled its controls with one rule and not several, so this
 * is that rule rather than a second one invented for buttons.
 */

#include "icon.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "gdiobj.h"
#include "font.h"
#include "control.h"
#include "ctlmsg.h"
#include "dialog.h"
#include "scroll.h"
#include "vk.h"
#include "serial.h"

/*
 * The colours come from wm_syscolor rather than from constants here, for
 * the reason GetSystemMetrics reads wm.c's own values: a second copy of
 * a measured colour is the copy that drifts. `GetSysColor` is the same
 * function a program would call, so a control and an application see the
 * same palette by construction.
 */
#define CR_FACE     wm_syscolor(COLOR_BTNFACE)
#define CR_SHADOW   wm_syscolor(COLOR_BTNSHADOW)
#define CR_HILIGHT  wm_syscolor(COLOR_BTNHIGHLIGHT)
#define CR_FRAME    wm_syscolor(COLOR_WINDOWFRAME)
#define CR_TEXT     wm_syscolor(COLOR_BTNTEXT)
#define CR_WINDOW   wm_syscolor(COLOR_WINDOW)

static void fill(HDC hdc, int x, int y, int w, int h, COLORREF c)
{
    RECT r;
    HBRUSH b = CreateSolidBrush(c);

    r.left = (int16_t)x; r.top = (int16_t)y;
    r.right = (int16_t)(x + w); r.bottom = (int16_t)(y + h);

    if (b) { FillRect(hdc, &r, b); DeleteObject(b); }
}

/* ------------------------------------------------------------------ */
/* STATIC                                                             */
/* ------------------------------------------------------------------ */

/*
 * A label. It does nothing but draw its own text, and the one thing that
 * matters about it is that it must NOT take the focus or respond to a
 * click - which is what HTTRANSPARENT says, and why clicking the text of
 * a dialog does not move the selection off a button.
 */
static LRESULT static_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct window *w = win_get(hwnd);

    switch (msg) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;

    case WM_GETDLGCODE:
        return DLGC_STATIC;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r;
        UINT fmt = DT_LEFT;
        int asked = 0;          /* the parent answered WM_CTLCOLOR */
        DWORD style = w ? w->style : 0;
        int type = (int)(style & SS_TYPEMASK);

        GetClientRect(hwnd, &r);

        /*
         * **AN SS_ICON STATIC'S WINDOW TEXT IS THE NAME OF AN ICON**,
         * not a label - which is why 16.9 made it draw NOTHING rather
         * than draw the text: the word "WinVer" in the middle of
         * Microsoft's About box is a fabrication, and filling the
         * rectangle white ERASES half the copyright line under it,
         * because an icon static is routinely far larger than its icon.
         *
         * A hole was the honest answer while there was no icon to draw.
         * There is one now, so what goes here is the picture - **and
         * still nothing else**: the rectangle is not filled, for exactly
         * the reason it was not filled before.
         *
         * It is drawn at the control's TOP LEFT rather than centred,
         * because that is where Windows put it and because the static's
         * rectangle is the program's statement about where its icon
         * goes. The instance is the dialog's own, which is what makes
         * the resource findable at all.
         */
        if (type == SS_ICON) {
            char  name[64];
            HICON ico = 0;

            if (GetWindowText(hwnd, name, sizeof name) > 0) {
                WORD inst = GetWindowWord(hwnd, GWW_HINSTANCE);

                ico = icon_from_res(inst, 0, name, 0);
            }

            if (ico) DrawIcon(hdc, 0, 0, ico);
            EndPaint(hwnd, &ps);
            return 0;
        }

        /*
         * COLOR_WINDOW, which in 3.x is WHITE - see the dialog's own
         * background and the note in "Looking like 1993, not 1995". A
         * label filled with button face would be a grey patch on a white
         * dialog, which is the 95 scheme showing through one control.
         */
        /*
         * **TEXT ASKS THE PARENT FOR ITS BRUSH AND COLOURS**, WM_CTLCOLOR
         * with CTLCOLOR_STATIC, as 3.1's static did; the default answer
         * is the window colours, so nothing changes for a parent that does
         * not care. The rectangles and frames are fixed colours and ask
         * nobody.
         */
        if (type == SS_BLACKFRAME || type == SS_GRAYFRAME ||
            type == SS_WHITEFRAME) {
            ;   /* an outline only - below */
        } else if (type == SS_BLACKRECT || type == SS_GRAYRECT ||
                   type == SS_WHITERECT) {
            fill(hdc, 0, 0, r.right, r.bottom,
                 type == SS_BLACKRECT ? CR_FRAME :
                 type == SS_GRAYRECT  ? CR_FACE : CR_WINDOW);
        } else {
            HWND parent = GetParent(hwnd);
            HBRUSH b = parent ? (HBRUSH)SendMessage(parent, WM_CTLCOLOR,
                                  (WPARAM)hdc, MAKELONG(hwnd, CTLCOLOR_STATIC))
                              : 0;

            if (b && (b & H_OBJ_TAG)) {
                FillRect(hdc, &r, b);
                asked = 1;
            } else {
                fill(hdc, 0, 0, r.right, r.bottom, CR_WINDOW);
            }
        }

        /* **THE THREE FRAME KINDS ARE AN OUTLINE AND NOTHING INSIDE**,
           milestone 40: 3.1's frame left its inside to whatever the
           parent drew there, and POWER.DRV draws its battery gauge
           inside one - filled white here, the gauge was painted over
           the moment the frame painted after it. */
        if (type == SS_BLACKFRAME || type == SS_GRAYFRAME
            || type == SS_WHITEFRAME) {
            COLORREF e = type == SS_BLACKFRAME ? CR_FRAME
                       : type == SS_GRAYFRAME  ? CR_FACE : CR_WINDOW;

            fill(hdc, 0, 0, r.right, 1, e);
            fill(hdc, 0, r.bottom - 1, r.right, 1, e);
            fill(hdc, 0, 0, 1, r.bottom, e);
            fill(hdc, r.right - 1, 0, 1, r.bottom, e);
        }

        if (type == SS_BLACKRECT || type == SS_GRAYRECT
            || type == SS_WHITERECT || type == SS_BLACKFRAME
            || type == SS_GRAYFRAME || type == SS_WHITEFRAME) {
            EndPaint(hwnd, &ps);
            return 0;           /* a rectangle has no text */
        }

        if (type == SS_CENTER)     fmt = DT_CENTER;
        else if (type == SS_RIGHT) fmt = DT_RIGHT;

        if (style & SS_NOPREFIX)   fmt |= DT_NOPREFIX;

        /* SS_SIMPLE and SS_LEFTNOWORDWRAP are one line, by definition. */
        if (type == SS_SIMPLE || type == SS_LEFTNOWORDWRAP)
            fmt |= DT_SINGLELINE;
        else
            fmt |= DT_WORDBREAK;

        /* The parent set the colours when it was asked; a disabled label
           is grey text whatever it said. */
        SetBkMode(hdc, asked ? OPAQUE : TRANSPARENT);
        if (!asked || (style & WS_DISABLED))
            SetTextColor(hdc, (style & WS_DISABLED) ? CR_SHADOW : CR_TEXT);
        DrawText(hdc, w ? w->text : "", -1, &r, fmt);

        EndPaint(hwnd, &ps);
        return 0;
    }
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* BUTTON                                                             */
/* ------------------------------------------------------------------ */

/*
 * Which button is held down, whether the pointer is still on it, and
 * whether a check box or radio button is set.
 *
 * A button does not fire when it is pressed, it fires when it is
 * RELEASED over itself - so a person who presses the wrong one can slide
 * off it and let go safely. That behaviour is the reason a button needs
 * state at all, and getting it wrong is not cosmetic: it removes the
 * only chance anybody has to change their mind.
 */
/*
 * **THE INDEX IS A BYTE OFFSET, NOT A WORD NUMBER.** cbWndExtra is
 * counted in bytes and so is the index, which is the SDK's own spelling
 * and is easy to read as "the first word, the second word" - the second
 * word is at 2. An odd index is refused rather than rounded, which is
 * what caught this: the log said "GetWindowWord 1 out of range" five
 * times in a row rather than quietly reading half of each.
 */
#define BTN_PRESSED  0          /* non-zero while the button is down */
#define BTN_CHECK    2          /* 0, 1, or 2 for the middle state */

static int btn_type(struct window *w)
{
    /*
     * **THE TYPE IS THE LOW FOUR BITS**, not a set of flags: a check box
     * is 2 and a radio button is 4, so `style & BS_CHECKBOX` is true for
     * a radio button as well and draws the right control most of the
     * time - which is the worst kind of wrong.
     */
    return w ? (int)(w->style & BS_TYPEMASK) : BS_PUSHBUTTON;
}

static int btn_is_check(int type)
{
    return type == BS_CHECKBOX || type == BS_AUTOCHECKBOX
        || type == BS_3STATE   || type == BS_AUTO3STATE;
}

static int btn_is_radio(int type)
{
    return type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
}

static int btn_is_auto(int type)
{
    return type == BS_AUTOCHECKBOX || type == BS_AUTO3STATE
        || type == BS_AUTORADIOBUTTON;
}

/*
 * **A PRESS AND A RELEASE ARE BM_SETSTATE SENT TO THE BUTTON ITSELF**, so
 * that a program which subclasses the button sees them - which is how
 * WINHELP.EXE tells that one of its buttons was clicked. Its subclass
 * remembers that the last message was WM_LBUTTONUP and fires the button
 * when BM_SETSTATE(FALSE) follows; it ignores WM_COMMAND altogether, so
 * with the state changed quietly every button on its bar did nothing.
 * Sent only on a change, which is also what lets a press abandoned off
 * the button fire nothing.
 */
static int btn_pressed(HWND hwnd);

static void btn_state(HWND hwnd, int down)
{
    if (btn_pressed(hwnd) != !!down)
        SendMessage(hwnd, BM_SETSTATE, (WPARAM)!!down, 0);
}

static int btn_pressed(HWND hwnd)
{
    return GetWindowWord(hwnd, BTN_PRESSED) != 0;
}

static void btn_set_pressed(HWND hwnd, int down)
{
    if (btn_pressed(hwnd) == !!down) return;
    SetWindowWord(hwnd, BTN_PRESSED, (WORD)(down ? 1 : 0));
    InvalidateRect(hwnd, NULL, 0);
}

static void btn_set_check(HWND hwnd, int state)
{
    if ((int)GetWindowWord(hwnd, BTN_CHECK) == state) return;
    SetWindowWord(hwnd, BTN_CHECK, (WORD)state);
    InvalidateRect(hwnd, NULL, 0);
}

/* ---- the two marks, as artwork ------------------------------------ */

/*
 * The radio button is DRAWN HERE, as art, for the reason the font and
 * the icons are: 3.x kept it as a bitmap in its display driver and that
 * bitmap is Microsoft's. Keeping it readable is also the clean-room
 * argument - anyone can see every pixel was placed in this file.
 *
 * Twelve by twelve. **Unverified against a capture**, and the driver's
 * profile does not resolve it - see btn_mark. The check box is measured
 * and drawn by btn_mark, 13 by 13.
 */
#define MARK_W  12
#define MARK_H  12
#define BOX_SIZE 13             /* the check box, measured - see btn_mark */

/*
 * The radio button is a circle rather than a mark on a square, so it
 * carries its own frame: `K` is the black rim, `.` the white inside and
 * `*` the dot, and a space is left alone so the dialog shows through the
 * corners. Two arrays would have let the rim and the dot disagree about
 * where the middle is.
 */
static const char *const g_radio[MARK_H] = {
    "    KKKK    ",
    "  KK....KK  ",
    " K........K ",
    " K........K ",
    "K....**....K",
    "K...****...K",
    "K...****...K",
    "K....**....K",
    " K........K ",
    " K........K ",
    "  KK....KK  ",
    "    KKKK    ",
};

static void mark_draw(HDC hdc, const char *const *art, int x, int y,
                      int checked)
{
    int row, col;

    for (row = 0; row < MARK_H; row++) {
        for (col = 0; col < MARK_W; col++) {
            char c = art[row][col];
            COLORREF ink;

            switch (c) {
            case 'K': ink = CR_FRAME;  break;
            case '.': ink = CR_WINDOW; break;
            case '*':
                if (!checked) continue;
                ink = CR_FRAME;
                break;
            default:  continue;
            }

            fill(hdc, x + col, y + row, 1, 1, ink);
        }
    }
}

/*
 * **THE CHECK BOX IS 13 BY 13 AND ITS MARK IS AN X**, measured out of the
 * display driver's own OBM_CHECKBOXES - the sheet 3.1's BUTTON drew from.
 * Its check-box band's row counts are a one-pixel frame round an X that
 * runs corner to corner inside it, two pixels a row crossing to one, and
 * a two-pixel frame for the pushed state; nothing else reproduces them.
 * The TICK this drew until the installers is Windows 95's, the fifth
 * drift of that kind, and it had been a "twelve-pixel box in shapes drawn
 * here" waiting for exactly this measurement. One painter, so the sheet
 * a program loads and the control the dialog shows cannot disagree.
 *
 * `state` is 0, 1, or 2 for a three-state box's middle; `dither` draws
 * that middle as alternate pixels, for the one-bit sheet, where the
 * control fills it with the button face. The radio button is the art
 * above - composed, not measured: the driver's radio band is summed with
 * its neighbours' in every profile and does not resolve on its own.
 */
void btn_mark(HDC hdc, int x, int y, int radio, int state, int pushed,
              int dither)
{
    int i, t = pushed ? 2 : 1;

    if (radio) {
        mark_draw(hdc, g_radio, x, y, state == 1);
        return;
    }
    fill(hdc, x, y, BOX_SIZE, BOX_SIZE, CR_WINDOW);
    if (state == 2) {
        if (dither) {
            int r, c;

            for (r = 1; r < BOX_SIZE - 1; r++)
                for (c = 1 + (r & 1); c < BOX_SIZE - 1; c += 2)
                    fill(hdc, x + c, y + r, 1, 1, CR_FRAME);
        } else {
            fill(hdc, x + 1, y + 1, BOX_SIZE - 2, BOX_SIZE - 2, CR_FACE);
        }
    }
    fill(hdc, x, y, BOX_SIZE, t, CR_FRAME);
    fill(hdc, x, y + BOX_SIZE - t, BOX_SIZE, t, CR_FRAME);
    fill(hdc, x, y, t, BOX_SIZE, CR_FRAME);
    fill(hdc, x + BOX_SIZE - t, y, t, BOX_SIZE, CR_FRAME);
    if (state == 1)
        for (i = 1; i < BOX_SIZE - 1; i++) {
            fill(hdc, x + i, y + i, 1, 1, CR_FRAME);
            fill(hdc, x + BOX_SIZE - 1 - i, y + i, 1, 1, CR_FRAME);
        }
}

/* ---- painting ----------------------------------------------------- */

/*
 * **BS_OWNERDRAW: THE PARENT DRAWS IT**, through WM_DRAWITEM with the
 * button's whole client rectangle and its state - pressed, focused,
 * disabled. The control keeps the behaviour of a push button and paints
 * nothing of its own. PowerPoint's Cue Cards are a column of these, each
 * an arrow bitmap and a line of text drawn by MFC.
 */
static void btn_paint_owner(HWND hwnd, HDC hdc, struct window *w)
{
    DRAWITEMSTRUCT d;
    RECT r;

    if (!w || !w->parent) return;
    GetClientRect(hwnd, &r);
    d.CtlType    = ODT_BUTTON;
    d.CtlID      = (UINT)GetWindowWord(hwnd, GWW_ID);
    d.itemID     = 0;
    d.itemAction = ODA_DRAWENTIRE;
    d.itemState  = (btn_pressed(hwnd) ? ODS_SELECTED : 0)
                 | (GetFocus() == hwnd ? ODS_FOCUS : 0)
                 | (IsWindowEnabled(hwnd) ? 0 : ODS_DISABLED);
    d.hwndItem   = hwnd;
    d.hDC        = hdc;
    d.rcItem     = r;
    d.itemData   = 0;
    ctl_ask_parent(w->parent, WM_DRAWITEM, (WPARAM)d.CtlID, &d,
                   (int)sizeof(d));
}

static void btn_paint_push(HWND hwnd, HDC hdc, struct window *w)
{
    RECT r, tr;
    int down = btn_pressed(hwnd);
    DWORD style = w ? w->style : 0;
    int inset = 0;

    GetClientRect(hwnd, &r);

    /*
     * THE DEFAULT BUTTON HAS AN EXTRA BLACK BORDER, drawn outside the
     * button proper - which is why a dialog's default button looks
     * slightly smaller than its neighbours rather than slightly larger.
     */
    if ((style & BS_TYPEMASK) == BS_DEFPUSHBUTTON) {
        fill(hdc, 0, 0, r.right, 1, CR_FRAME);
        fill(hdc, 0, r.bottom - 1, r.right, 1, CR_FRAME);
        fill(hdc, 0, 0, 1, r.bottom, CR_FRAME);
        fill(hdc, r.right - 1, 0, 1, r.bottom, CR_FRAME);
        inset = 1;
    }

    {
        int x = inset, y = inset;
        int cw = r.right - inset * 2, ch = r.bottom - inset * 2;

        /* The black outline every 3.x push button has. */
        fill(hdc, x, y, cw, 1, CR_FRAME);
        fill(hdc, x, y + ch - 1, cw, 1, CR_FRAME);
        fill(hdc, x, y, 1, ch, CR_FRAME);
        fill(hdc, x + cw - 1, y, 1, ch, CR_FRAME);

        x++; y++; cw -= 2; ch -= 2;
        fill(hdc, x, y, cw, ch, CR_FACE);

        /*
         * Raised, by the rule measured for the caption buttons in 9.2.
         * A pressed button is the same shape with the highlight and the
         * shadow exchanged, which is what makes it look pushed in
         * rather than merely darker.
         */
        if (!down) {
            fill(hdc, x, y, cw, 1, CR_HILIGHT);
            fill(hdc, x, y, 1, ch, CR_HILIGHT);
            fill(hdc, x, y + ch - 2, cw, 2, CR_SHADOW);
            fill(hdc, x + cw - 2, y, 2, ch, CR_SHADOW);
        } else {
            fill(hdc, x, y, cw, 1, CR_SHADOW);
            fill(hdc, x, y, 1, ch, CR_SHADOW);
        }

        tr.left   = (int16_t)x;
        tr.top    = (int16_t)y;
        tr.right  = (int16_t)(x + cw);
        tr.bottom = (int16_t)(y + ch);
    }

    /* The caption moves down and right by a pixel when pressed, which
       is most of what says it went in. */
    if (down) {
        tr.left = (int16_t)(tr.left + 1);
        tr.top  = (int16_t)(tr.top + 1);
    }

    SetBkMode(hdc, TRANSPARENT);

    /*
     * **A DISABLED BUTTON HAS TO LOOK DISABLED**, or the only way to find
     * out is to press it and watch nothing happen. Grey text is what 3.x
     * used; the greyed-and-embossed look with a white shadow under it is
     * Windows 95, which is the fifth time that question has come up - see
     * "Looking like 1993, not 1995".
     */
    SetTextColor(hdc, (style & WS_DISABLED) ? CR_SHADOW : CR_TEXT);
    DrawText(hdc, w ? w->text : "", -1, &tr,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static LRESULT button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

int btn_fit_width(HWND hwnd)
{
    struct window *w = win_get(hwnd);
    char text[256];
    const char *s;
    int n = 0;
    DWORD type;

    if (!w || w->proc16) return 0;

    /*
     * **AND SO IS A ONE-LINE TEXT LABEL**, since milestone 40: POWER.DRV's
     * "Battery Level" and "Critical" lost their last letters to our
     * smaller dialog units exactly as 33's years did, a word-wrapping
     * label sending its overflow to a second line its one-line height
     * cannot show. A label two lines high or more wraps on purpose and is
     * left alone; centred and right-aligned ones keep their place.
     */
    if (w->proc == static_proc) {
        type = w->style & SS_TYPEMASK;
        if (type != SS_LEFT && type != SS_SIMPLE && type != SS_LEFTNOWORDWRAP)
            return 0;
        if (w->rect.bottom - w->rect.top >= 2 * font_height()) return 0;
        for (s = w->text ? w->text : ""; *s && n < (int)sizeof(text) - 1;
             s++) {
            if (!(w->style & SS_NOPREFIX)) {
                if (*s == '&' && s[1] != '&') continue;
                if (*s == '&') s++;
            }
            text[n++] = *s;
        }
        text[n] = 0;
        return n ? font_text_width(text, -1) + 1 : 0;
    }

    if (w->proc != button_proc) return 0;
    type = w->style & BS_TYPEMASK;
    if (type != BS_CHECKBOX && type != BS_AUTOCHECKBOX
        && type != BS_RADIOBUTTON && type != BS_AUTORADIOBUTTON
        && type != BS_3STATE && type != BS_AUTO3STATE) return 0;
    if (w->style & BS_LEFTTEXT) return 0;

    /* The ampersand is not drawn, and a doubled one is drawn once. */
    for (s = w->text ? w->text : ""; *s && n < (int)sizeof(text) - 1; s++) {
        if (*s == '&' && s[1] != '&') continue;
        if (*s == '&') s++;
        text[n++] = *s;
    }
    text[n] = 0;
    return n ? BOX_SIZE + 4 + font_text_width(text, -1) : 0;
}

/*
 * A check box or a radio button: the mark on the left, the label beside
 * it, and the whole rectangle is the hit area - which is the behaviour
 * that matters, because the mark is twelve pixels square and nobody aims
 * at it.
 */
static void btn_paint_mark(HWND hwnd, HDC hdc, struct window *w, int radio)
{
    RECT r, tr;
    int checked = (int)GetWindowWord(hwnd, BTN_CHECK);
    int my, tx;

    GetClientRect(hwnd, &r);
    fill(hdc, 0, 0, r.right, r.bottom, CR_WINDOW);

    my = (r.bottom - MARK_H) / 2;
    if (my < 0) my = 0;

    if (radio) {
        btn_mark(hdc, 0, my, 1, checked, 0, 0);
    } else {
        /* A three-state box shows its middle state as a grey interior,
           which is the only thing that tells it from unchecked. */
        my = (r.bottom - BOX_SIZE) / 2;
        if (my < 0) my = 0;
        btn_mark(hdc, 0, my, 0, checked, 0, 0);
    }

    tx = BOX_SIZE + 4;
    tr.left   = (int16_t)tx;
    tr.top    = 0;
    tr.right  = r.right;
    tr.bottom = r.bottom;

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, (w && (w->style & WS_DISABLED)) ? CR_SHADOW
                                                      : CR_TEXT);
    DrawText(hdc, w ? w->text : "", -1, &tr,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

/*
 * A group box is a frame with its label sitting across the top edge, and
 * it is a BUTTON rather than a STATIC because the SDK said so. It takes
 * no input at all.
 */
static void btn_paint_group(HWND hwnd, HDC hdc, struct window *w)
{
    RECT r, tr;
    const char *text = w ? w->text : "";
    int tw = font_text_width(text, -1);
    int top = FONT_HEIGHT / 2;

    /*
     * **THE INSIDE IS THE PARENT'S.** A group box draws its frame and its
     * label and nothing between them, which is what lets a dialog draw
     * inside one: COMMDLG's Font dialog paints its sample text into the
     * space the "Sample" frame surrounds, from its own WM_PAINT. This
     * filled the whole box until fonts arrived, which drew over that
     * sample the moment the frame painted - the parent paints first.
     */
    GetClientRect(hwnd, &r);

    fill(hdc, 0, top, r.right, 1, CR_SHADOW);
    fill(hdc, 0, r.bottom - 1, r.right, 1, CR_SHADOW);
    fill(hdc, 0, top, 1, r.bottom - top, CR_SHADOW);
    fill(hdc, r.right - 1, top, 1, r.bottom - top, CR_SHADOW);

    if (tw > 0) {
        /* The label BREAKS the frame rather than sitting on top of it,
           which is why the line under it is erased first. */
        fill(hdc, 6, top, tw + 4, 1, CR_WINDOW);

        tr.left   = 8;
        tr.top    = 0;
        tr.right  = (int16_t)(8 + tw);
        tr.bottom = FONT_HEIGHT;

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, CR_TEXT);
        DrawText(hdc, text, -1, &tr, DT_LEFT | DT_SINGLELINE);
    }
}

/* ---- the procedure ------------------------------------------------ */

/*
 * What a click does to the state, once it is known the release landed on
 * the button. An AUTO control changes itself; the plain kinds leave that
 * to the dialog, which is the whole difference between the two and the
 * reason both exist.
 */
static void btn_auto_click(HWND hwnd, struct window *w, int type)
{
    int state = (int)GetWindowWord(hwnd, BTN_CHECK);

    if (!btn_is_auto(type)) return;

    if (btn_is_radio(type)) {
        /*
         * **A RADIO BUTTON TURNS OFF ITS GROUP, NOT EVERY RADIO BUTTON
         * IN THE DIALOG.** The group is a RUN through the parent's
         * children in creation order, starting at the one marked
         * WS_GROUP - see win_children, and note that it has to be
         * creation order rather than z order, or a group would change
         * shape when somebody clicked inside it.
         */
        HWND kids[DLG_ITEM_MAX];
        int n = win_children(w->parent, kids, DLG_ITEM_MAX);
        int i, me = -1, first = 0, last;

        for (i = 0; i < n; i++) if (kids[i] == hwnd) me = i;
        if (me < 0) { btn_set_check(hwnd, 1); return; }

        for (i = me; i >= 0; i--) {
            struct window *k = win_get(kids[i]);

            if (k && (k->style & WS_GROUP)) { first = i; break; }
        }
        for (last = first + 1; last < n; last++) {
            struct window *k = win_get(kids[last]);

            if (k && (k->style & WS_GROUP)) break;
        }

        for (i = first; i < last; i++) {
            struct window *k = win_get(kids[i]);

            if (!k) continue;
            if (!btn_is_radio((int)(k->style & BS_TYPEMASK))) continue;
            btn_set_check(kids[i], kids[i] == hwnd ? 1 : 0);
        }
        return;
    }

    if (type == BS_AUTO3STATE)
        btn_set_check(hwnd, (state + 1) % 3);
    else
        btn_set_check(hwnd, state ? 0 : 1);
}

static LRESULT button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct window *w = win_get(hwnd);
    int type = btn_type(w);

    switch (msg) {
    case WM_NCHITTEST:
        if (type == BS_GROUPBOX) return HTTRANSPARENT;
        break;

    /*
     * **WHAT KIND OF BUTTON THIS IS, ASKED BY MESSAGE.** Nothing here
     * answered it, so a program that finds its radio buttons this way
     * found none: MFC's DDX_Radio sends WM_GETDLGCODE to each control
     * of a group and ticks only those that say DLGC_RADIOBUTTON, which
     * is why SimCity 2000's New City dialog came up with nothing ticked.
     */
    case WM_GETDLGCODE:
        if (type == BS_GROUPBOX) return DLGC_STATIC;
        if (type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON)
            return DLGC_RADIOBUTTON | DLGC_BUTTON;
        if (type == BS_DEFPUSHBUTTON) return DLGC_DEFPUSHBUTTON | DLGC_BUTTON;
        if (type == BS_PUSHBUTTON) return DLGC_UNDEFPUSHBUTTON | DLGC_BUTTON;
        return DLGC_BUTTON;

    case BM_GETCHECK:
        return (LRESULT)GetWindowWord(hwnd, BTN_CHECK);

    case BM_SETCHECK:
        btn_set_check(hwnd, (int)wp);
        return 0;

    /* A new button type, which is how a dialog moves its default from
       one push button to another - see DM_SETDEFID. */
    case BM_SETSTYLE:
        if (w) {
            w->style = (w->style & ~0x000Ful) | (wp & 0x000F);
            if (LOWORD(lp)) InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;

    /*
     * **THE STATE CARRIES THE CHECK AS WELL AS THE PRESS**: bits 0 and 1
     * are BM_GETCHECK's answer, 4 is the highlight and 8 the focus. A
     * program that draws its own 3D controls reads the check from here -
     * PowerPoint 4 subclasses every button that way and drew every radio
     * button empty while this answered the press alone.
     */
    case BM_GETSTATE:
        return (LRESULT)((GetWindowWord(hwnd, BTN_CHECK) & 3)
                         | (btn_pressed(hwnd) ? 0x0004 : 0)
                         | (GetFocus() == hwnd ? 0x0008 : 0));

    case BM_SETSTATE:
        btn_set_pressed(hwnd, (int)wp);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        if (type == BS_OWNERDRAW)        btn_paint_owner(hwnd, hdc, w);
        else if (type == BS_GROUPBOX)    btn_paint_group(hwnd, hdc, w);
        else if (btn_is_radio(type))     btn_paint_mark(hwnd, hdc, w, 1);
        else if (btn_is_check(type))     btn_paint_mark(hwnd, hdc, w, 0);
        else                             btn_paint_push(hwnd, hdc, w);

        EndPaint(hwnd, &ps);
        return 0;
    }

    /* The focus is part of an owner-drawn button's picture. */
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        if (type == BS_OWNERDRAW) InvalidateRect(hwnd, NULL, 0);
        break;

    case WM_LBUTTONDOWN:
        if (type == BS_GROUPBOX) return 0;
        SetCapture(hwnd);
        /*
         * Clicking a control gives it the FOCUS, not the activation -
         * which is a thing this kernel could not express until the two
         * were separated in 16.8. The dialog keeps its lit caption.
         */
        SetFocus(hwnd);
        btn_state(hwnd, 1);
        return 0;

    /*
     * **THE SPACE BAR IS A PRESS AND A RELEASE**, and it reaches here at
     * all because keystrokes now follow the focus. A dialog does not
     * have to intercept it: the control that has the focus is sent the
     * key and does exactly what the mouse would have done.
     */
    case WM_KEYDOWN:
        if (wp == VK_SPACE && type != BS_GROUPBOX)
            btn_state(hwnd, 1);
        return 0;

    case WM_KEYUP:
        if (wp == VK_SPACE && type != BS_GROUPBOX && btn_pressed(hwnd)) {
            btn_state(hwnd, 0);
            if (w) {
                btn_auto_click(hwnd, w, type);
                SendMessage(w->parent, WM_COMMAND,
                            (WPARAM)GetWindowWord(hwnd, GWW_ID),
                            (LPARAM)MAKELONG(hwnd, BN_CLICKED));
            }
        }
        return 0;

    case WM_MOUSEMOVE:
        /*
         * Only while held. The button follows the pointer off itself and
         * back, so a press can be abandoned - see the note on BTN_PRESSED.
         */
        if (btn_pressed(hwnd) || GetCapture() == hwnd) {
            RECT r;
            int x = (int)(int16_t)LOWORD(lp), y = (int)(int16_t)HIWORD(lp);

            GetClientRect(hwnd, &r);
            btn_state(hwnd, x >= 0 && y >= 0
                            && x < r.right && y < r.bottom);
        }
        return 0;

    case WM_LBUTTONUP: {
        int was = btn_pressed(hwnd);

        if (GetCapture() == hwnd) ReleaseCapture();
        btn_state(hwnd, 0);

        if (was && w) {
            btn_auto_click(hwnd, w, type);

            /*
             * **THE COMMAND GOES TO THE PARENT, NOT TO THE BUTTON.** A
             * control reports to whoever owns it, identified by the id
             * it was created with - which is what lets a dialog
             * procedure handle every one of its buttons in a single
             * switch, and why a control needs no procedure of its own
             * to be useful.
             */
            SendMessage(w->parent, WM_COMMAND,
                        (WPARAM)GetWindowWord(hwnd, GWW_ID),
                        (LPARAM)MAKELONG(hwnd, BN_CLICKED));
        }
        return 0;
    }
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */

void control_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = static_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    wc.hbrBackground = 0;
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "Static";
    RegisterClass(&wc);

    /*
     * Two window words: the pressed state, and whether a check box or
     * radio button is set. The control ID is USER's rather than the
     * control's, so it lives where GWW_ID says and costs nothing here.
     */
    wc.lpfnWndProc   = button_proc;
    wc.cbWndExtra    = 4;
    wc.lpszClassName = "Button";
    RegisterClass(&wc);

    edit_init();
    listbox_init();
    combo_init();
    scrollbar_init();

    kprintf("usr: control classes: STATIC, BUTTON, EDIT, LISTBOX, COMBOBOX, "
            "SCROLLBAR\n");
    ctlmsg_check();
}

/* ------------------------------------------------------------------ */

/*
 * **THE CONTROL MESSAGE NUMBERS, CHECKED AGAINST THE ONES MICROSOFT
 * PUBLISHED.** This is `win16_check_ordinals` from 16.14 applied to
 * messages instead of entry points, and for the same reason: a number
 * this project types in is a number it can be consistently wrong about
 * on both sides of its own check.
 *
 * It found that immediately. Four of the LB_ values had been written
 * from Win32's numbering, where the tail of the list differs - so
 * LB_FINDSTRINGEXACT held the number Windows uses for LB_GETCARETINDEX
 * and LB_GETCARETINDEX held LB_SETITEMHEIGHT's. **And every BM_ and
 * every EM_ constant in user.h was Win32's**, under a comment saying
 * they were the SDK's: BM_GETCHECK was 0x00F0 where Win16 says 0x0400.
 *
 * None of it could be seen from inside. A dialog calling
 * CheckDlgButton reaches the control through the same header the
 * control was compiled with, so it agreed with itself; apitest's list
 * box pass used our own constants on both sides and answered 32767.
 * The only thing that could have found it is a 1993 binary sending the
 * message itself - and the failure then is silence, because an
 * unrecognised message goes to DefWindowProc and returns zero.
 *
 * Both tables are GENERATED: this one from the macros by the compiler,
 * ctlmsg_gen.c from the vendor's own Win16 header by
 * tools/mkctlmsg.py. Neither can be edited into agreement with the
 * other without the change being visible in the file it came from.
 */
#define CM(name) { #name, (name) }

static const struct ctlmsg g_ours[] = {
    CM(BM_GETCHECK), CM(BM_SETCHECK), CM(BM_GETSTATE), CM(BM_SETSTATE),
    CM(BM_SETSTYLE),

    CM(EM_GETSEL), CM(EM_SETSEL), CM(EM_GETMODIFY), CM(EM_SETMODIFY),
    CM(EM_GETLINECOUNT), CM(EM_LINELENGTH), CM(EM_REPLACESEL),
    CM(EM_GETLINE), CM(EM_LIMITTEXT), CM(EM_SETREADONLY),

    CM(LB_ADDSTRING), CM(LB_INSERTSTRING), CM(LB_DELETESTRING),
    CM(LB_RESETCONTENT), CM(LB_SETSEL), CM(LB_SETCURSEL), CM(LB_GETSEL),
    CM(LB_GETCURSEL), CM(LB_GETTEXT), CM(LB_GETTEXTLEN), CM(LB_GETCOUNT),
    CM(LB_SELECTSTRING), CM(LB_DIR), CM(LB_GETTOPINDEX),
    CM(LB_FINDSTRING), CM(LB_GETSELCOUNT), CM(LB_GETSELITEMS),
    CM(LB_SETTABSTOPS), CM(LB_SETCOLUMNWIDTH), CM(LB_SETTOPINDEX),
    CM(LB_GETITEMRECT), CM(LB_GETITEMDATA), CM(LB_SETITEMDATA),
    CM(LB_SELITEMRANGE), CM(LB_SETCARETINDEX), CM(LB_GETCARETINDEX),
    CM(LB_SETITEMHEIGHT), CM(LB_GETITEMHEIGHT), CM(LB_FINDSTRINGEXACT),

    CM(CB_GETEDITSEL), CM(CB_LIMITTEXT), CM(CB_SETEDITSEL),
    CM(CB_ADDSTRING), CM(CB_DELETESTRING), CM(CB_DIR), CM(CB_GETCOUNT),
    CM(CB_GETCURSEL), CM(CB_GETLBTEXT), CM(CB_GETLBTEXTLEN),
    CM(CB_INSERTSTRING), CM(CB_RESETCONTENT), CM(CB_FINDSTRING),
    CM(CB_SELECTSTRING), CM(CB_SETCURSEL), CM(CB_SHOWDROPDOWN),
    CM(CB_GETITEMDATA), CM(CB_SETITEMDATA), CM(CB_GETDROPPEDCONTROLRECT),
    CM(CB_SETITEMHEIGHT), CM(CB_GETITEMHEIGHT), CM(CB_SETEXTENDEDUI),
    CM(CB_GETEXTENDEDUI), CM(CB_GETDROPPEDSTATE), CM(CB_FINDSTRINGEXACT),
};

static int cm_same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

void ctlmsg_check(void)
{
    int n = (int)(sizeof(g_ours) / sizeof(g_ours[0]));
    int i, j, agree = 0, wrong = 0, unknown = 0;

    for (i = 0; i < n; i++) {
        for (j = 0; j < g_ctlmsg_count; j++) {
            if (!cm_same(g_ours[i].name, g_ctlmsgs[j].name)) continue;

            if (g_ours[i].value == g_ctlmsgs[j].value) {
                agree++;
            } else {
                wrong++;
                kprintf("usr: %s is 0x%04x here and 0x%04x in the "
                        "published table\n", g_ours[i].name,
                        g_ours[i].value, g_ctlmsgs[j].value);
            }
            break;
        }
        /*
         * A name the vendor's header does not carry at all. Not an
         * error - it is how a message this project invented would look -
         * but it is named, because a TYPO in one of ours looks exactly
         * like this and would otherwise pass in silence.
         */
        if (j == g_ctlmsg_count) {
            unknown++;
            kprintf("usr: %s is not in the published table\n",
                    g_ours[i].name);
        }
    }

    kprintf("usr: %d control messages agree with the published table%s\n",
            agree, wrong ? ", SOME DO NOT" : "");
    (void)unknown;
}

/*
 * **A LABEL AND A GROUP BOX ARE NOT WHERE THE POINTER IS.** Both answer
 * WM_NCHITTEST with HTTRANSPARENT, and Windows then went on to the window
 * beneath - which matters once a group box is ABOVE the buttons inside
 * it, as it is in Windows: a control made earlier sits above one made
 * later, so a group box listed first in a template covers its radio
 * buttons and has to let their clicks through. This kernel sends no
 * WM_NCHITTEST when routing the mouse, so the answer those procedures
 * give is read here instead, and only while the window is still on them:
 * a program that subclassed a label answers for itself, and is taken to
 * be where the pointer is.
 */
int ctl_hit_transparent(HWND h)
{
    struct window *w = win_get(h);

    if (!w || w->proc16) return 0;
    if (w->proc == static_proc) return 1;
    if (w->proc == button_proc && btn_type(w) == BS_GROUPBOX) return 1;
    return 0;
}
