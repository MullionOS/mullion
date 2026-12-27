/*
 * dialog.c - dialogs, the templates they are built from, and the message
 * box built on both.
 *
 * Milestone 16.8. MessageBox had been a stub since 16.2, logging its two
 * strings and answering IDOK, and the note beside it said the honest
 * version needed a modal dialog. This is that, and then the thing every
 * shipped application actually uses: a DIALOG resource.
 *
 * **WHAT MAKES A DIALOG MODAL IS A MESSAGE LOOP OF ITS OWN**, and that
 * is the whole of the mechanism. Nothing is disabled, nothing is locked:
 * the call does not return, so the code that asked the question cannot
 * continue until it is answered. Everything else - the frame, the
 * buttons, the text - is ordinary windows.
 *
 * That works here for the same reason WinExec does, and it is worth
 * saying twice because it is the shape of the system: there is ONE
 * message queue and DispatchMessage routes by window handle, so a loop
 * running inside a dialog pumps everybody's messages. The shell keeps
 * repainting behind the dialog without knowing there is one.
 *
 * It also means a dialog raised BY 16-BIT CODE works without anything
 * special: the 16-bit program called DialogBox, which is a thunk into
 * here, which runs this loop until EndDialog. The program is suspended
 * inside its own API call exactly as it would have been in 1993 - and
 * its dialog procedure is entered from that loop, at ring 3, on its own
 * stack.
 *
 * **THE DIALOG MANAGER CREATES NO CONTROL TYPES OF ITS OWN.** Every
 * control in a template is a CreateWindow of a registered class, which
 * is why control.c and this file barely refer to each other: the
 * template says "BUTTON", and BUTTON is a class.
 */

#include "task.h"
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "vk.h"
#include "dialog.h"
#include "control.h"
#include "keyboard.h"
#include "neres.h"
#include "vfs.h"
#include "dosfs.h"
#include "hook.h"
#include "win16.h"
#include "serial.h"
#include "gdiobj.h"
#include "ldt.h"
#include "seg.h"
#include "fb.h"

/* ------------------------------------------------------------------ */
/* What a dialog remembers                                            */
/* ------------------------------------------------------------------ */

/*
 * One record per open dialog, found from the window through its first
 * window word. That word is why the class asks for `cbWndExtra`: a table
 * keyed by handle would work and would need a size, a lookup and a story
 * about what happens when it fills - which is the argument 9.5 settled
 * for the group windows and it has not changed.
 *
 * **DIALOGS NEST**, which the first version of this file refused. A
 * program that asks a question and then reports an error about the
 * answer is ordinary, and a single set of globals could only ever hold
 * one answer - so a second dialog would have answered the first one's
 * caller.
 */
struct dlg {
    int     in_use;
    int     task;               /* which task's, for its sweep */
    HWND    hwnd;
    int     done;               /* EndDialog has been called */
    int     result;
    int     modal;
    DLGPROC proc;               /* a native dialog procedure, or NULL */
    DWORD   proc16;             /* a 16-bit one, as a far address */
    UINT    in_msg;             /* the message it is running for */
    int     in_proc;            /* and whether it is */
    int     defid;              /* the id Enter chooses */

    /*
     * **WHAT WAS ACTIVE BEFORE, SO THAT IT CAN BE ACTIVE AGAIN.** A
     * modal dialog takes the activation and DestroyWindow gives it to
     * nobody, so a program that put up two message boxes in a row ended
     * the second one with NOTHING active - every caption on the screen
     * drawn inactive, and the next keystroke going wherever the focus
     * happened to be. Windows returned the activation to the dialog's
     * owner, and this is that.
     */
    HWND    prev_active;

    HFONT   font;               /* the template's, made here and freed here */

    /*
     * **THE OWNER, WHICH A MODAL DIALOG DISABLES FOR AS LONG AS IT IS
     * UP**, as DialogBox and MessageBox did - and which this did not
     * until 17.9, so a click on Notepad's caption with its save prompt
     * showing activated Notepad, moved it, and Alt+F opened its menu
     * behind the prompt. `owner_off` is what was disabled here, so that
     * an owner the PROGRAM had already disabled is not enabled again.
     */
    HWND    owner;
    HWND    owner_off;
};

static struct dlg g_dlg[DLG_MAX];

/*
 * **A DIALOG IS FOUND BY ITS HANDLE, NOT BY A WINDOW WORD.**
 *
 * It kept its slot in window word 0, which is fine for as long as every
 * dialog belongs to the `#32770` class this file registers - and wrong
 * the moment a template names a class of its own, because then word 0
 * belongs to the APPLICATION. Windows had the same problem and answered
 * it by telling everybody to reserve DLGWINDOWEXTRA bytes for it; here
 * there are eight dialogs at most, so looking for the handle costs
 * nothing and asks the application for nothing.
 */
static struct dlg *dlg_of(HWND hwnd)
{
    int i;

    if (!hwnd) return NULL;
    for (i = 0; i < DLG_MAX; i++)
        if (g_dlg[i].in_use && g_dlg[i].hwnd == hwnd) return &g_dlg[i];
    return NULL;
}

/* Whether a dialog's procedure is 16-bit, which is who reads a pointer
   in a message sent to it - see ctl_ask_parent. */
int dlg_proc_is16(HWND hwnd)
{
    struct dlg *d = dlg_of(hwnd);

    return d && d->proc16;
}

static struct dlg *dlg_alloc(void)
{
    int i;

    for (i = 0; i < DLG_MAX; i++) {
        if (g_dlg[i].in_use) continue;
        g_dlg[i].in_use = 1;
        g_dlg[i].task   = task_cur();
        g_dlg[i].hwnd   = 0;
        g_dlg[i].done   = 0;
        g_dlg[i].result = IDCANCEL;
        g_dlg[i].modal  = 0;
        g_dlg[i].proc   = NULL;
        g_dlg[i].proc16 = 0;
        g_dlg[i].in_proc = 0;
        g_dlg[i].in_msg = 0;
        g_dlg[i].defid  = IDOK;
        g_dlg[i].prev_active = 0;
        g_dlg[i].font   = 0;
        g_dlg[i].owner = 0;
        g_dlg[i].owner_off = 0;
        return &g_dlg[i];
    }

    kprintf("dlg: %d dialogs open already, refused\n", DLG_MAX);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* The dialog's own window procedure                                  */
/* ------------------------------------------------------------------ */

/*
 * **DefDlgProc IS WHAT CALLS THE DIALOG PROCEDURE.** That is the whole
 * of what it is for, and getting it wrong is invisible: a dialog
 * procedure that is never entered produces a dialog that is perfect and
 * inert, which is the same failure shape 16.12 recorded for a template
 * whose class was thrown away.
 *
 * A dialog procedure is not a window procedure, and the difference is
 * one value: it returns TRUE when it handled the message and FALSE when
 * it did not, rather than returning a result. What is left over is
 * handled here.
 *
 * **THIS IS THE `#32770` CLASS'S WINDOW PROCEDURE AND ALSO THE PUBLIC
 * DefDlgProc**, which is not two jobs but one. A template may name a
 * class of its own - 16.12 - and then the APPLICATION'S window procedure
 * is what the system calls; the way the dialog procedure still gets its
 * messages is that the class procedure passes what it declines to
 * DefDlgProc, and DefDlgProc calls it. CHARMAP.EXE does exactly that,
 * with a custom class AND a real dialog procedure, which is the pair
 * 16.12's CALC did not have.
 *
 * The guard is because the two roles can meet: a program whose dialog
 * procedure calls DefDlgProc - which the SDK says not to do and which
 * some do anyway - would otherwise be called again for the same message,
 * for ever.
 *
 * **IT IS PER MESSAGE RATHER THAN PER DIALOG**, which is the difference
 * between a guard and a bug: a dialog procedure that sets a control's
 * text from WM_INITDIALOG can cause a WM_COMMAND to arrive while it is
 * still on the stack, and that one has to be delivered. Only the SAME
 * message coming back round is refused.
 */
static int cls_is(HWND h, const char *name);

LRESULT DefDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct dlg *d = dlg_of(hwnd);
    BOOL handled = FALSE;

    if (d && !(d->in_proc && d->in_msg == msg)) {
        UINT was_msg = d->in_msg;
        int  was_in  = d->in_proc;

        d->in_proc = 1;
        d->in_msg  = msg;
        /*
         * **A DIALOG PROCEDURE ANSWERS A BOOL, WHICH IS AX AND NOTHING
         * ELSE.** win16_wndproc hands back DX:AX because a window
         * procedure's LRESULT is a long - and a BOOL procedure leaves
         * whatever it last had in DX. Read whole, a FALSE with junk in DX
         * was "handled", so DefDlgProc did none of its own work for that
         * message. TERMINAL.EXE's file dialog hook was where it showed:
         * its OK answered FALSE, read as TRUE, and the dialog never
         * closed (17.9).
         */
        if (d->proc16) {
            WORD r = (WORD)win16_wndproc(d->proc16, (HANDLE16)hwnd,
                                         (WORD)msg, (WORD)wp, (LONG)lp);
            handled = r != 0;
            /* **WM_CTLCOLOR's ANSWER IS THE BRUSH**, the one message whose
               dialog-procedure return is a value rather than a BOOL. */
            if (msg == WM_CTLCOLOR && r) {
                d->in_proc = was_in;
                d->in_msg  = was_msg;
                return (LRESULT)r;
            }
        } else if (d->proc) {
            handled = d->proc(hwnd, msg, wp, lp);
        }
        d->in_proc = was_in;
        d->in_msg  = was_msg;
    }

    if (handled) return TRUE;

    switch (msg) {
    /*
     * **A DIALOG ERASES WITH THE BRUSH IT ASKS ITSELF FOR**, CTLCOLOR_DLG
     * - which is how 3.1 let a program colour a dialog without a class of
     * its own, and how Office 4.2's setup turns its dialogs grey. The
     * default answer is the window brush, so a dialog that does not care
     * is white as it always was.
     */
    case WM_ERASEBKGND: {
        HBRUSH b = (HBRUSH)SendMessage(hwnd, WM_CTLCOLOR, wp,
                                       MAKELONG(hwnd, CTLCOLOR_DLG));
        RECT r;

        if (!b || !(b & H_OBJ_TAG)) break;
        GetClientRect(hwnd, &r);
        FillRect((HDC)wp, &r, b);
        return 1;
    }

    /*
     * **THE DEFAULT BUTTON IS THE DIALOG'S TO MOVE**: DM_SETDEFID names
     * the control Enter presses, and the push buttons are restyled so the
     * thick border follows it. PowerPoint 4's wizards move it to Next on
     * every page; without these Enter sent IDOK, and the wizard read it as
     * Finish.
     */
    case DM_GETDEFID:
        if (!d) return 0;
        return MAKELONG(d->defid, DC_HASDEFID);

    case DM_SETDEFID:
        if (d) {
            HWND old = GetDlgItem(hwnd, d->defid);
            HWND neu = GetDlgItem(hwnd, (int)wp);

            if (old && old != neu && cls_is(old, "BUTTON")
                && (GetWindowLong(old, GWL_STYLE) & 0x000F) == BS_DEFPUSHBUTTON)
                SendMessage(old, BM_SETSTYLE, BS_PUSHBUTTON, 1);
            if (neu && cls_is(neu, "BUTTON")
                && (GetWindowLong(neu, GWL_STYLE) & 0x000F) == BS_PUSHBUTTON)
                SendMessage(neu, BM_SETSTYLE, BS_DEFPUSHBUTTON, 1);
            d->defid = (int)wp;
        }
        return TRUE;

    case WM_COMMAND:
        /*
         * **IDOK AND IDCANCEL END A DIALOG THAT DID NOT SAY OTHERWISE.**
         * That is DefDlgProc's behaviour and it is what lets a dialog
         * with nothing but an OK button have no procedure at all - which
         * is most About boxes ever written.
         */
        /*
         * **BUT NOT ONE THE PROGRAM HAS ALREADY ENDED.** Recorder's
         * "Recording Suspended" box calls EndDialog with the radio
         * button's id - 45 for Save Macro - and then returns FALSE from
         * its procedure, so the IDOK here ended it again with 1 and
         * Recorder was told to resume a recording it had been asked to
         * save (17.9). The program's result stands.
         */
        if (d && !d->done && ((int)wp == IDOK || (int)wp == IDCANCEL))
            EndDialog(hwnd, (int)wp);
        return 0;

    case WM_CLOSE:
        /* Closing a dialog is Cancel, which is what the system menu's
           Close does and what Escape does. */
        if (d) EndDialog(hwnd, IDCANCEL);
        return 0;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

static void dlg_class(void)
{
    static int done;
    WNDCLASS wc;

    if (done) return;
    done = 1;

    /*
     * **CS_DBLCLKS, WHICH THE DIALOG CLASS HAS AND THIS HAD NOT.**
     * Windows registered `#32770` with CS_SAVEBITS, CS_DBLCLKS and
     * CS_BYTEALIGNWINDOW; the first is a repaint optimisation and the
     * third a placement one, and neither means anything here. The
     * middle one is behaviour: without it a dialog is told about two
     * ordinary presses, which 9.5 recorded as documented rather than an
     * oversight.
     *
     * **WHAT NEEDED IT WAS MEASURED RATHER THAN ASSUMED**, and the
     * measurement went the other way first. 17.6's Mouse applet wants
     * a TEST box that answers a double click, and the obvious route is
     * `SS_NOTIFY` - which `dlgscan.py` says **not one of the 775 STATIC
     * controls in the shipped desktop and its five .CPL files asks
     * for.** The real Mouse applet's own static 529 is an
     * SS_BLACKFRAME, a box outline, and a STATIC returns HTTRANSPARENT
     * - so the click reaches the DIALOG, and this one word is how it
     * becomes a double one.
     */
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = DefDlgProc;
    wc.cbClsExtra    = 0;
    /* DLGWINDOWEXTRA, the thirty bytes Windows gave every dialog for
       DWL_MSGRESULT, DWL_DLGPROC and DWL_USER. The dialog manager keeps
       its own state in g_dlg, so they are the program's; Office 4.2's
       setup writes DWL_MSGRESULT and was refused when there were two. */
    wc.cbWndExtra    = 30;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    /*
     * **A DIALOG ERASES ITS OWN BACKGROUND**, and a class with no brush
     * does not - which does not look like a missing brush, it looks like
     * a transparent window: the first attempt showed Program Manager's
     * menu bar through the middle of the message box.
     *
     * **COLOR_WINDOW, WHICH IS WHITE.** The first version used button
     * face, and that is the Windows 95 dialog rather than the 3.x one -
     * the FOURTH time this project has drifted into 95 by reaching for
     * the colour that feels obviously right. The menu bar did it twice
     * and the desktop did it once. See "Looking like 1993, not 1995";
     * grey was not yet Microsoft's favourite colour.
     */
    wc.hbrBackground = (HBRUSH)CreateSolidBrush(wm_syscolor(COLOR_WINDOW));
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "#32770";        /* what Windows called its own */
    RegisterClass(&wc);
}

/* ------------------------------------------------------------------ */
/* Dialog units                                                       */
/* ------------------------------------------------------------------ */

/*
 * **A TEMPLATE IS NOT LAID OUT IN PIXELS**, which is the single thing
 * most likely to make a parsed dialog come out looking plausible and
 * wrong. Horizontal units are QUARTERS of the average character width
 * and vertical ones EIGHTHS of its height, so a control at x=100 is
 * twenty-five characters across and not a hundred pixels.
 *
 * The values come from the system font because that is what a dialog is
 * laid out in, and the two axes divide by different numbers because the
 * original chose four and eight rather than one number.
 */
DWORD GetDialogBaseUnits(void)
{
    /*
     * **THE AVERAGE CHARACTER WIDTH, WHICH IS tmAveCharWidth** - and it
     * comes out of font.c because GetTextMetrics answers with the same
     * number. The version this replaced was the width of "A" doubled,
     * which is about twice the real average in a proportional font:
     * every dialog built from a template would have come out twice as
     * wide as the template asked for, with everything still in
     * proportion and therefore still looking deliberate.
     */
    return MAKELONG(font_avg_width(), FONT_HEIGHT);
}

static int du_x(int units)
{
    return (units * (int)LOWORD(GetDialogBaseUnits())) / 4;
}

static int du_y(int units)
{
    return (units * (int)HIWORD(GetDialogBaseUnits())) / 8;
}

BOOL MapDialogRect(HWND dlg, RECT *r)
{
    if (!r) return FALSE;
    (void)dlg;

    r->left   = (int16_t)du_x(r->left);
    r->right  = (int16_t)du_x(r->right);
    r->top    = (int16_t)du_y(r->top);
    r->bottom = (int16_t)du_y(r->bottom);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* The template                                                       */
/* ------------------------------------------------------------------ */

/*
 * A DIALOG resource, as every linker of the era wrote one:
 *
 *      style       (4)
 *      item count  (1)
 *      x y cx cy   (2 each, in DIALOG UNITS, signed)
 *      menu        a name, an ordinal, or none
 *      class       a name, an ordinal, or none
 *      caption     NUL-terminated
 *      [DS_SETFONT only] point size (2), typeface name
 *
 *      then `item count` of:
 *          x y cx cy id (2 each)
 *          style        (4)
 *          class        a NUL-terminated name, OR one byte 0x80-0x85
 *          text         NUL-terminated, or 0xFF and a word
 *          extra        (1) how many bytes of creation data follow
 *
 * **THE THREE PLACES THIS CAN GO WRONG ALL STILL PARSE**, which is what
 * makes a template like the menu resource in 16.4 rather than like a
 * format that fails loudly:
 *
 *  - DS_SETFONT changes how much there is to READ, not how it looks. A
 *    parser that ignores it starts reading the first control where the
 *    typeface name is, and gets a control at an enormous coordinate.
 *  - A control's class is ONE BYTE when it is one of the predefined
 *    six, with the high bit set, and a NUL-terminated string otherwise.
 *    They are told apart by that bit and by nothing else.
 *  - The trailing creation-data count is one byte that is almost always
 *    zero, so a parser that forgets it works on every template until it
 *    meets the one that is not.
 */

struct tmpl {
    const uint8_t *p;
    uint32_t       len;
    uint32_t       at;
    int            bad;
};

static uint8_t t8(struct tmpl *t)
{
    if (t->at >= t->len) { t->bad = 1; return 0; }
    return t->p[t->at++];
}

static uint16_t t16(struct tmpl *t)
{
    uint16_t lo = t8(t);

    return (uint16_t)(lo | ((uint16_t)t8(t) << 8));
}

static int t16s(struct tmpl *t)
{
    /* Coordinates are signed, and a negative one is ordinary in a
       template that positions something relative to a right edge. */
    return (int)(int16_t)t16(t);
}

static DWORD t32(struct tmpl *t)
{
    DWORD lo = t16(t);

    return lo | ((DWORD)t16(t) << 16);
}

/* A NUL-terminated string, copied out and always terminated. */
static void tsz(struct tmpl *t, char *buf, int max)
{
    int i = 0;

    for (;;) {
        uint8_t c = t8(t);

        if (t->bad) break;
        if (!c) break;
        if (i < max - 1) buf[i++] = (char)c;
    }
    if (max > 0) buf[i < max ? i : max - 1] = 0;
}

/*
 * The header's menu and class fields, which may be absent, an ordinal or
 * a name. Both are now USED as well as consumed - the class since 16.12,
 * the menu since 16.30 - and the comment that used to sit here said a
 * dialog with a menu bar was not something any of the twenty-four
 * shipped. **That was a guess and it is now measured**: of the 588
 * DIALOG templates in the distribution exactly four name a menu, and
 * two of those four are MPLAYER.EXE and SOUNDREC.EXE, which are the two
 * that also name a class of their own. The two fields go together,
 * because a template that names a class is an application's MAIN WINDOW
 * rather than a dialog, and a main window has a menu bar.
 *
 * They still have to be consumed whatever happens to them, or everything
 * after them is read from the wrong place.
 */
/*
 * A name-or-ordinal field, kept rather than skipped. Three forms: a lone
 * 0x00 for "none", 0xFF and a word for an ordinal, or a NUL-terminated
 * string. Only the string can name something this kernel can look up, so
 * an ordinal comes back empty and the one call site that cares says so.
 */
static void tnameord(struct tmpl *t, char *buf, int max)
{
    buf[0] = 0;

    if (t->at >= t->len) { t->bad = 1; return; }

    if (t->p[t->at] == 0x00) { t->at++; return; }
    if (t->p[t->at] == 0xFF) {
        t->at += 3;
        if (t->at > t->len) t->bad = 1;
        return;
    }

    tsz(t, buf, max);
}

/*
 * The menu field, which is the one place a template's name-or-ordinal
 * has to keep BOTH forms: `LoadMenu` takes a name or a number and a
 * resource may be either, where a class is always a name. Answers
 * whether the template named one at all, which is a third thing again -
 * an ordinal of zero is a legal resource id.
 */
static int tmenuord(struct tmpl *t, char *buf, int max, uint16_t *ord)
{
    buf[0] = 0;
    *ord = 0;

    if (t->at >= t->len) { t->bad = 1; return 0; }

    if (t->p[t->at] == 0x00) { t->at++; return 0; }
    if (t->p[t->at] == 0xFF) {
        if (t->at + 3 > t->len) { t->at = t->len; t->bad = 1; return 0; }
        *ord = (uint16_t)(t->p[t->at + 1] | (t->p[t->at + 2] << 8));
        t->at += 3;
        return 1;
    }

    tsz(t, buf, max);
    return buf[0] != 0;
}

/*
 * A control's class. One byte with the high bit set names one of the six
 * predefined classes; anything else is a name.
 */
static const char *tclass(struct tmpl *t, char *buf, int max)
{
    uint8_t b;

    if (t->at >= t->len) { t->bad = 1; return ""; }

    b = t->p[t->at];
    if (b & 0x80) {
        t->at++;
        switch (b) {
        case 0x80: return "BUTTON";
        case 0x81: return "EDIT";
        case 0x82: return "STATIC";
        case 0x83: return "LISTBOX";
        case 0x84: return "SCROLLBAR";
        case 0x85: return "COMBOBOX";
        default:   return "";
        }
    }

    tsz(t, buf, max);
    return buf;
}

/* A control's text, which may be an ordinal - an icon control names its
   icon that way rather than carrying a string. */
static void ttext(struct tmpl *t, char *buf, int max)
{
    if (t->at < t->len && t->p[t->at] == 0xFF) {
        t->at += 3;
        if (t->at > t->len) t->bad = 1;
        if (max > 0) buf[0] = 0;
        return;
    }
    tsz(t, buf, max);
}

/*
 * The first tabstop among a dialog's children, in creation order, which
 * is what WM_INITDIALOG carries and where the focus goes.
 */
static HWND first_tabstop(HWND dlg)
{
    HWND kids[DLG_ITEM_MAX];
    int n = win_children(dlg, kids, DLG_ITEM_MAX);
    int i;

    for (i = 0; i < n; i++) {
        struct window *k = win_get(kids[i]);

        if (k && (k->style & WS_TABSTOP) && !(k->style & WS_DISABLED))
            return kids[i];
    }

    return 0;
}

/*
 * Initialise a dialog and put it on the screen. Both kinds end up here -
 * the one built from a template and the one the caller built - because
 * everything in it is about the dialog rather than about where its
 * controls came from.
 *
 * **THE ORDER IS THE WHOLE OF IT, AND IT IS NOT THE OBVIOUS ONE.**
 *
 * WM_INITDIALOG carries the first tabstop, and what the procedure
 * RETURNS decides where the focus goes: TRUE means "the default is
 * fine", FALSE means "I have put it somewhere myself". So the answer has
 * to be worked out before the window is shown - and then put back
 * AFTERWARDS, because `SetActiveWindow` takes the focus for the window
 * it activates. Sending WM_INITDIALOG after the activation instead would
 * show a dialog with empty fields for one frame.
 */
/*
 * **THE DIALOG MANAGER SELECTS A FIELD IT GIVES THE FOCUS TO**, which is
 * what DLGC_HASSETSEL is for: an edit control answers it, and the dialog
 * - not the control - selects the whole text when it moves the focus
 * there by Tab or at the start. That is why typing into a file dialog
 * REPLACES the "*.WRI" it opened with. `edit.c` has answered the flag
 * since 16.9 and nothing read it, so typed text went in front of the
 * pattern; found by 17.8's Write, the first program here whose test
 * typed a name into File - Open. A procedure that puts the focus
 * somewhere itself is left alone, as Windows left it.
 */
static void dlg_focus(HWND h)
{
    SetFocus(h);
    if (h && (SendMessage(h, WM_GETDLGCODE, 0, 0) & DLGC_HASSETSEL))
        SendMessage(h, EM_SETSEL, 0, MAKELONG(0, 0xFFFF));
}

static void dlg_start(struct dlg *d, LPARAM param, int show)
{
    HWND dlg = d->hwnd;
    HWND first = first_tabstop(dlg);
    HWND want;
    int dflt;

    dflt = SendMessage(dlg, WM_INITDIALOG, (WPARAM)first, param) != 0;
    want = dflt ? first           /* the default is fine */
                : GetFocus();     /* wherever the procedure put it */

    /*
     * **AND THE FOCUS MUST END UP INSIDE THE DIALOG.** "FALSE means the
     * procedure put it somewhere itself" is only true if the procedure
     * actually moved it; one that returns FALSE and touches nothing
     * leaves GetFocus() naming whatever had the focus BEFORE the dialog
     * existed, and this then dutifully put it back there.
     *
     * That was invisible for four milestones because nothing had the
     * focus when a dialog went up: the window underneath was the one
     * raising it and usually held no focus at all, so the fallback was
     * reached by accident. SYSEDIT.EXE is the first program here to put
     * up a message box over an EDIT CONTROL OF ITS OWN - and the box
     * appeared, took the activation, and every keystroke went on being
     * typed into the editor behind it. **IsDialogMessage declines a
     * message that is not the dialog's**, correctly, so Enter did
     * nothing at all and there was no error anywhere to say why.
     *
     * The dialog itself is the last resort, which is what Windows did
     * for a dialog with no tabstop in it: the keys reach the dialog and
     * IsDialogMessage recognises them.
     */
    if (want != dlg && !win_is_ancestor(dlg, want)) want = first;
    if (!want) want = dlg;

    if (d->done) return;      /* answered from WM_INITDIALOG */

    /*
     * **A MODELESS DIALOG IS SHOWN ONLY IF ITS TEMPLATE SAYS WS_VISIBLE.**
     * DialogBox always shows; CreateDialog leaves the rest to the program,
     * which shows it when it wants it. This showed every one, and SimCity
     * 2000 creates its five graph windows hidden and builds each one's
     * buffers only when it shows it - so they were painted with nothing
     * to paint from, and the game faulted. One hidden is left hidden, and
     * takes neither the activation nor the focus.
     */
    if (!show) return;

    d->prev_active = GetActiveWindow();
    ShowWindow(dlg, SW_SHOW);
    SetActiveWindow(dlg);
    if (dflt && want == first) dlg_focus(want);
    else SetFocus(want);
}

/* ------------------------------------------------------------------ */
/* Building one                                                       */
/* ------------------------------------------------------------------ */

/*
 * **A TEMPLATE MAY BE IN MEMORY RATHER THAN IN A RESOURCE**, which is
 * what DialogBoxIndirectParam and CreateDialogIndirectParam are - Excel 5
 * builds dialogs that way. The bytes are the same format, so the only
 * difference is where they come from: one template at a time, taken by
 * dlg_build before it can call anything that might nest another.
 */
static const uint8_t *g_mem_tmpl;
static uint32_t       g_mem_len;

/*
 * **A CHECK BOX OR RADIO BUTTON TOO NARROW FOR ITS LABEL IS WIDENED.**
 * The dialog base units follow our font, 6 by 13 where 3.1's system
 * font gave 8 by 16, so a template comes out smaller than it did - and
 * a label measured against 3.1's font loses its last letters in ours:
 * SimCity 2000's years, "1900" in twenty-six units beside a mark,
 * lost their last digit. The mark and its label are one control, so
 * the control is what grows - to the right, as far as the dialog's
 * edge or the nearest control beginning to its right in the same row,
 * and never past either. What the template put there stays put.
 */
static void fit_marks(HWND dlg)
{
    HWND  c, o;
    RECT  cr;
    POINT org = { 0, 0 };

    GetClientRect(dlg, &cr);
    ClientToScreen(dlg, &org);

    for (c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        RECT r, q;
        int  need = btn_fit_width(c), edge;

        if (!need) continue;
        GetWindowRect(c, &r);
        if (r.right - r.left >= need) continue;

        edge = org.x + cr.right;
        for (o = GetWindow(dlg, GW_CHILD); o; o = GetWindow(o, GW_HWNDNEXT)) {
            if (o == c) continue;
            GetWindowRect(o, &q);
            if (q.left >= r.right && q.left < edge
                && q.top < r.bottom && q.bottom > r.top)
                edge = q.left;
            /* a group box round it: inside its frame, by a pixel */
            if (q.left <= r.left && q.right >= r.right && q.top <= r.top
                && q.bottom >= r.bottom && q.right - 1 < edge)
                edge = q.right - 1;
        }
        if (edge > r.left + need) edge = r.left + need;
        if (edge <= r.right) continue;
        MoveWindow(c, r.left - org.x, r.top - org.y, edge - r.left,
                   r.bottom - r.top, 0);
    }
}

/*
 * The two halves of SimCity 2000's New City dialog, asked of controls
 * made here rather than of the game: what a button says it is, which
 * MFC's DDX_Radio reads before it ticks anything, and how far a mark
 * whose label does not fit is widened - to its label, and never past
 * what is on its right.
 */
void dlg_marks_selftest(void)
{
    HWND p, r1, r2, c1, d1, s1, w1, l1, l2;
    RECT q;
    int score = 0, need, label;

#define MK(cls, text, style, x, cx) \
    CreateWindow(cls, text, WS_CHILD | (style), x, 10, cx, 16, p, 0, 0, 0)

    p = CreateWindow("STATIC", "", WS_POPUP, 0, 0, 300, 100, 0, 0, 0, 0);
    if (!p) {
        kprintf("dlg: marks selftest could not start\n");
        return;
    }
    r1 = MK("BUTTON", "1900", BS_AUTORADIOBUTTON, 10, 20);
    r2 = MK("BUTTON", "1950", BS_RADIOBUTTON, 100, 20);
    MK("STATIC", "x", SS_LEFT, 130, 40);    /* what stops r2 */
    c1 = MK("BUTTON", "&Easy", BS_AUTOCHECKBOX, 200, 90);
    d1 = MK("BUTTON", "OK", BS_DEFPUSHBUTTON, 200, 40);
    s1 = MK("STATIC", "1900", SS_LEFT, 250, 40);
    w1 = MK("BUTTON", "2000", BS_RADIOBUTTON, 150, 80);
    /* labels on rows of their own, below the marks: one a line high,
       one two lines high */
    l1 = CreateWindow("STATIC", "Battery Level", WS_CHILD | SS_LEFT, 10, 40,
                      30, 16, p, 0, 0, 0);
    l2 = CreateWindow("STATIC", "Battery Level", WS_CHILD | SS_LEFT, 10, 60,
                      30, 2 * font_height(), p, 0, 0, 0);
#undef MK
    label = font_text_width("1900", -1);
    need  = 17 + label;

    /* 1-4. what each kind of control says it is */
    if (SendMessage(r1, WM_GETDLGCODE, 0, 0) & DLGC_RADIOBUTTON) score |= 1;
    if ((SendMessage(c1, WM_GETDLGCODE, 0, 0)
         & (DLGC_RADIOBUTTON | DLGC_BUTTON)) == DLGC_BUTTON) score |= 2;
    if (SendMessage(d1, WM_GETDLGCODE, 0, 0) & DLGC_DEFPUSHBUTTON)
        score |= 4;
    if (SendMessage(s1, WM_GETDLGCODE, 0, 0) == DLGC_STATIC) score |= 8;

    /* 5-7. the width a mark needs: its label after a 17-pixel mark,
            the ampersand not counted, and none for a push button */
    if (btn_fit_width(r1) == need) score |= 16;
    if (btn_fit_width(c1) == 17 + font_text_width("Easy", -1)) score |= 32;
    if (btn_fit_width(d1) == 0) score |= 64;

    fit_marks(p);

    /* 8. a narrow mark with room grows to exactly its label */
    GetWindowRect(r1, &q);
    if (q.right - q.left == need) score |= 128;

    /* 9. and one with a control beside it stops at that control */
    GetWindowRect(r2, &q);
    if (q.right == 130 && q.right - q.left < need) score |= 256;

    /* 10. one already wide enough is left as the template had it */
    GetWindowRect(w1, &q);
    if (q.right - q.left == 80) score |= 512;

    /* 11. a one-line text label too narrow grows to exactly its text, and
           12. one two lines high, which wraps on purpose, is left alone */
    GetWindowRect(l1, &q);
    if (q.right - q.left == font_text_width("Battery Level", -1) + 1)
        score |= 1024;
    GetWindowRect(l2, &q);
    if (q.right - q.left == 30) score |= 2048;

    DestroyWindow(p);
    kprintf("dlg: marks selftest %s, %d of 4095\n",
            score == 4095 ? "OK" : "WRONG", score);
}

static HWND dlg_build(WORD inst, WORD id, const char *name, HWND owner,
                      DLGPROC proc, DWORD proc16, LPARAM param, int modal)
{
    const uint8_t *res;
    uint32_t       reslen;
    struct tmpl    t;
    struct dlg    *d;
    HWND           dlg;
    DWORD          style;
    int            count, x, y, cx, cy, i;
    char           caption[256];
    char           clsname[32];
    char           menuname[32];
    uint16_t       menuord = 0;
    int            has_menu;
    HMENU          hmenu = 0;
    const char    *dlgclass = "#32770";
    int            ox = 0, oy = 0;
    int            placed = 0;
    char           idbuf[8];
    const char    *what;
    int            font_pt = 0;
    char           font_face[40];
    HFONT          dfont = 0;

    dlg_class();

    /*
     * What to call it in the log. A template named by NAME has an id of
     * zero, so reporting the id alone said "DIALOG 0" for every one of
     * them - which is true and useless.
     */
    if (name) {
        what = name;
    } else {
        int n = 0, v = id, i;

        do { idbuf[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < 6);
        for (i = 0; i < n / 2; i++) {
            char c = idbuf[i];

            idbuf[i] = idbuf[n - 1 - i];
            idbuf[n - 1 - i] = c;
        }
        idbuf[n] = 0;
        what = idbuf;
    }

    if (g_mem_tmpl) {
        res = g_mem_tmpl;
        reslen = g_mem_len;
        g_mem_tmpl = NULL;
        what = "(in memory)";
    } else {
        res = ne_res_find(inst, RT_DIALOG, id, name, &reslen);
    }
    if (!res) {
        kprintf("dlg: no DIALOG resource %s in instance 0x%04x\n",
                what, (uint32_t)inst);
        return 0;
    }

    t.p = res; t.len = reslen; t.at = 0; t.bad = 0;

    style = t32(&t);
    count = (int)t8(&t);
    x  = t16s(&t);
    y  = t16s(&t);
    cx = t16s(&t);
    cy = t16s(&t);

    has_menu = tmenuord(&t, menuname, (int)sizeof(menuname), &menuord);
    tnameord(&t, clsname, (int)sizeof(clsname));
    tsz(&t, caption, (int)sizeof(caption));

    if (style & DS_SETFONT) {
        char face[40];

        font_pt = (int)t16(&t);         /* the point size */
        tsz(&t, face, (int)sizeof(face));
        for (i = 0; face[i] && i < (int)sizeof(font_face) - 1; i++)
            font_face[i] = face[i];
        font_face[i] = 0;
        /*
         * **READ AND IGNORED, DELIBERATELY.** There is one font here and
         * the chrome is laid out in it; honouring a template's typeface
         * would put a second font in the chrome, which "A font we are
         * allowed to ship" says is not what DejaVu is for. What matters
         * is that the bytes were consumed.
         */
    }

    if (t.bad) {
        kprintf("dlg: DIALOG %s is truncated at its header\n", what);
        return 0;
    }

    if (count > DLG_ITEM_MAX) {
        kprintf("dlg: DIALOG %s has %d controls, %d is the limit\n",
                what, count, DLG_ITEM_MAX);
        count = DLG_ITEM_MAX;
    }

    d = dlg_alloc();
    if (!d) return 0;

    d->proc   = proc;
    d->proc16 = proc16;
    d->in_proc = 0;
    d->in_msg  = 0;
    d->modal  = modal;
    d->owner  = owner;

    /*
     * **THE TEMPLATE'S POSITION IS RELATIVE TO THE OWNER'S CLIENT AREA**,
     * not to the screen, which is how one dialog resource can be used by
     * a window anywhere on the desktop. With no owner it is the screen,
     * which is what a message box gets.
     */
    if (owner) {
        POINT p;

        p.x = 0; p.y = 0;
        ClientToScreen(owner, &p);
        ox = p.x; oy = p.y;
    }

    /*
     * **A TEMPLATE MAY NAME ITS OWN WINDOW CLASS, AND CALC.EXE DOES.**
     *
     * The header's class field was read and thrown away, which is the
     * same shape of mistake as the other three this file has made about
     * templates: it parses, and it is wrong. A dialog whose template
     * says `CLASS "SciCalc"` is a window of the APPLICATION'S class with
     * the application's own window procedure - and the dialog procedure
     * such a program hands to CreateDialog is legitimately NULL, which
     * is exactly what CALC hands over.
     *
     * Creating it as `#32770` instead produces a window that looks
     * entirely right: correct caption, correct size, every control from
     * the template present and painting. It simply never calls the
     * program about anything. No WM_INITDIALOG, no WM_COMMAND, and no
     * WM_PAINT - so a calculator that draws its own keypad draws
     * nothing, and there is no error anywhere to say why.
     *
     * The class has to be REGISTERED first, and when that happens is the
     * program's business rather than ours: CALC registers "SciCalc"
     * immediately before it calls CreateDialog. If it is not there,
     * `#32770` is the honest fallback and it says so - a dialog that
     * cannot reach its program is a worse answer than no dialog, but it
     * is a better one than a refusal that loses the window too.
     */
    if (clsname[0]) {
        if (win_class_exists(clsname))
            dlgclass = clsname;
        else
            kprintf("dlg: DIALOG %s wants class \"%s\", which is not "
                    "registered; using #32770\n", what, clsname);
    }

    /*
     * **AND A TEMPLATE MAY NAME ITS OWN MENU**, which is the field
     * immediately before the class and was read and thrown away for
     * exactly as long as the class was. Four of the distribution's 588
     * templates name one and two of those are applications that run
     * here, so it is a small piece of work with a measured reason
     * rather than a completeness exercise - see the note on tmenuord.
     *
     * It is loaded here and handed to `CreateWindow` rather than set
     * afterwards, because a menu bar is a row of the window's chrome:
     * the client rectangle is computed at creation, and a menu arriving
     * later would leave every control below where the program put it.
     * A CHILD has no menu bar, its ninth argument being a control id -
     * the trap 16.8 records.
     */
    if (has_menu && !(style & WS_CHILD)) {
        hmenu = ne_res_menu(inst, menuord, menuname[0] ? menuname : NULL);
        if (!hmenu)
            kprintf("dlg: DIALOG %s wants menu \"%s\" (%u), which is not "
                    "in instance 0x%04x\n", what, menuname,
                    (uint32_t)menuord, (uint32_t)inst);
    }

    /*
     * **A TEMPLATE THAT ASKS FOR WS_CHILD MEANS IT**, and this had been
     * forcing WS_POPUP onto every dialog and giving none of them a
     * parent. A child dialog is not an exotic case: it is how a 3.x
     * application laid out its own client area - one resource, edited
     * in the dialog editor, created inside the frame and left to fill
     * it - and REGEDIT.EXE is built that way.
     *
     * Three things follow from the style and all three were wrong for
     * such a dialog: it was not clipped to the frame, its position was
     * read as the screen's rather than the parent's client area, and
     * `SetWindowPos` therefore moved it somewhere else again. A program
     * that then measures where its own client area ended up gets an
     * answer with no relation to the window it belongs to.
     *
     * The owner is the parent for a child, and `CreateWindow` converts
     * a child's position itself - which is why the origin is added for
     * a popup and not for a child.
     *
     * **AND A POPUP IS HANDED ITS OWNER TOO**, since 17.9, which is what
     * CreateWindow keeps for a non-child as `owner`: GW_OWNER on a
     * dialog answered zero before, and a modeless one destroyed while
     * active gave the activation to nobody.
     */
    /*
     * **A TEMPLATE POSITION OF 0x8000 IS A SENTINEL, NOT A PLACE**, and
     * it has to be caught BEFORE the dialog units are applied. MPLAYER's
     * own template carries it, and -32768 dialog units through
     * `du_x` is -40960 pixels: a window a long way off the left of the
     * screen whose children then land 24576 pixels off the right of it,
     * because a window's rectangle is sixteen bits and -40960 wraps to
     * +24576 on the way in.
     *
     * It is the same value `CW_USEDEFAULT` has and for the same reason -
     * it is the one number in the range that cannot be a coordinate - so
     * it is passed straight through to `CreateWindow`, which has known
     * what to do with it since 16.18. **Recorded as a reading rather than
     * a certainty**: no capture or document on hand says what 3.x did
     * with it, and what IS certain is that multiplying it by the dialog
     * base units is wrong.
     */
    if (x == -32768) {
        dlg = CreateWindow(dlgclass, caption,
                           (style & ~(DWORD)WS_VISIBLE)
                           | ((style & WS_CHILD) ? 0 : WS_POPUP),
                           CW_USEDEFAULT, 0, du_x(cx), du_y(cy),
                           owner, hmenu, inst, NULL);
        placed = 1;
    } else if (style & WS_CHILD)
        dlg = CreateWindow(dlgclass, caption,
                           style & ~(DWORD)WS_VISIBLE,
                           du_x(x), du_y(y), du_x(cx), du_y(cy),
                           owner, 0, inst, NULL);
    else
        dlg = CreateWindow(dlgclass, caption,
                           (style & ~(DWORD)WS_VISIBLE) | WS_POPUP,
                           ox + du_x(x), oy + du_y(y),
                           du_x(cx), du_y(cy),
                           owner, hmenu, inst, NULL);
    if (!dlg) {
        d->in_use = 0;
        kprintf("dlg: no window for DIALOG %s\n", what);
        return 0;
    }

    d->hwnd = dlg;

    /*
     * **AND THE TEMPLATE'S FONT IS MADE AND HANDED OUT**, as 3.1's dialog
     * manager did: the dialog and every control are sent WM_SETFONT, so
     * WM_GETFONT answers with it - which a program selects into a DC to
     * measure in, and PowerPoint 4 counts a nought there as a failed
     * draw. Making it changes nothing on the screen: a raster name such
     * as Helv maps to the system font in tfont.c, and the controls still
     * draw in the system font. The dialog owns it and frees it.
     */
    if (font_pt > 0) {
        LOGFONT16 lf;
        int b;

        for (b = 0; b < (int)sizeof(lf); b++) ((uint8_t *)&lf)[b] = 0;
        lf.lfHeight = (int16_t)-((font_pt * 96 + 36) / 72);
        lf.lfWeight = 700;              /* a 3.x dialog's text is bold */
        for (b = 0; font_face[b] && b < LF_FACESIZE - 1; b++)
            lf.lfFaceName[b] = font_face[b];
        dfont = CreateFontIndirect(&lf);
        d->font = dfont;
        if (dfont) SendMessage(dlg, WM_SETFONT, (WPARAM)dfont, 0);
    }

    /*
     * **GROWN TO FIT, RATHER THAN GUESSED AT.** The template's cx and cy
     * are the CLIENT size, and CreateWindow takes the WINDOW size - which
     * differs by a caption and two borders that depend on the style.
     * Asking the window what client area it ended up with and adding the
     * shortfall gets the arithmetic from the code that draws the frame,
     * rather than repeating its constants here. That is the same reason
     * GetSystemMetrics reads wm.c's own values.
     */
    {
        RECT cr, wr;
        int want_w = du_x(cx), want_h = du_y(cy);
        int at_x, at_y;

        /*
         * **NOT FROM THE WINDOW'S OWN CLIENT AREA, WHICH IS CLAMPED.** A
         * window smaller than its own frame has a client area of nought,
         * so "wanted minus what it got" is nought too when the template
         * asks for nothing - and PowerPoint 4 builds its dialogs from an
         * EMPTY template, then sizes them by adding GetWindowRect minus
         * GetClientRect to what its contents need. With no frame in the
         * window that difference was zero and every one came out cut off
         * at the bottom. AdjustWindowRect runs the same frame arithmetic
         * unclamped.
         */
        cr.left = cr.top = 0;
        cr.right = (int16_t)want_w;
        cr.bottom = (int16_t)want_h;
        AdjustWindowRect(&cr, GetWindowLong(dlg, GWL_STYLE), hmenu != 0);
        cr.right  = (int16_t)(want_w - ((cr.right - cr.left) - want_w));
        cr.bottom = (int16_t)(want_h - ((cr.bottom - cr.top) - want_h));
        cr.left = cr.top = 0;

        /* A dialog the system placed keeps where it was put; only its
           size is corrected. */
        if (placed) {
            GetWindowRect(dlg, &wr);
            at_x = wr.left;
            at_y = wr.top;
        } else {
            at_x = (style & WS_CHILD) ? du_x(x) : ox + du_x(x);
            at_y = (style & WS_CHILD) ? du_y(y) : oy + du_y(y);
        }

        /*
         * **A POPUP IS KEPT ON THE SCREEN.** Its position is relative to
         * its owner, so one placed near an owner's right edge ran off the
         * screen - Excel's "Replace existing file?" came out a fifth past
         * the right of a 800x600 desktop. Pulled back so the whole frame
         * is visible, top left winning when it cannot all fit. A reading
         * of what 3.x's dialog manager did rather than a measurement.
         */
        {
            int fw = want_w + (want_w - (cr.right - cr.left));
            int fh = want_h + (want_h - (cr.bottom - cr.top));

            if (!(style & WS_CHILD)) {
                int sw = (int)fb_width();
                int sh = (int)fb_height();

                if (at_x + fw > sw) at_x = sw - fw;
                if (at_y + fh > sh) at_y = sh - fh;
                if (at_x < 0) at_x = 0;
                if (at_y < 0) at_y = 0;
            }
            MoveWindow(dlg, at_x, at_y, fw, fh, 0);
        }
    }

    /* ---- the controls ------------------------------------------ */

    for (i = 0; i < count && !t.bad; i++) {
        int   ix, iy, icx, icy, iid, extra;
        DWORD istyle;
        char  clsbuf[32], text[512];   /* Office 4.2 carries paragraphs */
        const char *cls;
        HWND  ctl;

        ix  = t16s(&t);
        iy  = t16s(&t);
        icx = t16s(&t);
        icy = t16s(&t);
        iid = (int)t16(&t);
        istyle = t32(&t);

        cls = tclass(&t, clsbuf, (int)sizeof(clsbuf));
        ttext(&t, text, (int)sizeof(text));

        extra = (int)t8(&t);            /* creation data, almost always 0 */
        t.at += (uint32_t)extra;
        if (t.at > t.len) t.bad = 1;

        if (t.bad) {
            kprintf("dlg: DIALOG %s is truncated at control %d\n",
                    what, i);
            break;
        }

        if (!cls[0]) continue;

        /*
         * **A CONTROL THE TEMPLATE LEAVES HIDDEN STAYS HIDDEN.** WS_VISIBLE
         * was forced here, and 72 of the 6475 controls in the media's
         * templates ship without it - COMMDLG's, WINFILE's, PBRUSH's -
         * for a program to show when it wants them. A resource compiler
         * sets the bit by default, so everything written here has it.
         */
        ctl = CreateWindow(cls, text,
                           istyle | WS_CHILD,
                           du_x(ix), du_y(iy), du_x(icx), du_y(icy),
                           dlg, (HMENU)(UINT)iid, inst, NULL);

        if (!ctl) {
            /*
             * Named rather than skipped. A dialog missing one control
             * looks like a layout problem and is really a table that
             * filled or a class that is not registered - EDIT, LISTBOX
             * and COMBOBOX all reach here, which is the honest report of
             * what is not implemented.
             */
            kprintf("dlg: DIALOG %s: no %s control for id %d\n",
                    what, cls, iid);
            continue;
        }
        if (dfont) SendMessage(ctl, WM_SETFONT, (WPARAM)dfont, 0);

        if ((istyle & BS_TYPEMASK) == BS_DEFPUSHBUTTON && cls[0] == 'B')
            d->defid = iid;
    }

    fit_marks(dlg);

    /* ---- and then it is a window --------------------------------- */

    kprintf("dlg: DIALOG %s \"%s\", %d controls, %s, class \"%s\", "
            "owner %u%s\n",
            what, caption, count, modal ? "modal" : "modeless", dlgclass,
            (unsigned)owner, (style & WS_CHILD) ? ", a child" : "");

    dlg_start(d, param, modal || (style & WS_VISIBLE));
    return dlg;
}

/* ------------------------------------------------------------------ */
/* The modal loop                                                     */
/* ------------------------------------------------------------------ */

/*
 * It is `while (GetMessage) { TranslateMessage; DispatchMessage; }` and
 * nothing else - the same three calls as any other loop, for the same
 * reason: everything the system must do on every message lives inside
 * them. See "The painting, and where system work belongs".
 *
 * It ends when EndDialog says so rather than on WM_QUIT, because a
 * WM_QUIT belongs to the program that posted it and a dialog must not
 * swallow one. If it arrives it is put back.
 */
static int dlg_loop(struct dlg *d)
{
    HWND hwnd = d->hwnd;
    MSG  msg;
    int  result;

    /* The owner's top-level window, disabled for the dialog's life. */
    if (d->owner) {
        struct window *o = win_get(d->owner);

        while (o && o->parent && (o->style & WS_CHILD))
            o = win_get(o->parent);
        if (o && o->handle != hwnd && !(o->style & WS_DISABLED)) {
            EnableWindow(o->handle, FALSE);
            d->owner_off = o->handle;
        }
    }

    while (!d->done) {
        if (!GetMessage(&msg, 0, 0, 0)) {
            /*
             * WM_QUIT reached us. The program wants to end, so the
             * dialog answers Cancel and the quit is posted again for
             * whoever's loop runs next - swallowing it would leave a
             * program that asked to exit still running.
             */
            PostQuitMessage((int)msg.wParam);
            d->result = IDCANCEL;
            break;
        }

        /*
         * **THE MESSAGE FILTER COMES BEFORE THE DIALOG'S OWN KEYBOARD
         * HANDLING**, and that order is the whole point of the hook: a
         * program installs WH_MSGFILTER so that it can answer F1 inside
         * a dialog whose loop it did not write, and Tab and Enter would
         * otherwise be taken by IsDialogMessage first. A non-zero answer
         * means the filter dealt with it, so nothing else may.
         *
         * `hook_any` is asked first because the MSG has to be copied
         * into Win16 memory to be passed at all, and there is no point
         * doing that for a hook nobody installed.
         */
        /* **AND ITS ANSWER IS A BOOL, WHICH IS AX ALONE**: 3.1's own
           loops took the filter's DWORD into a sixteen-bit BOOL, so a
           filter written to return one leaves DX holding whatever was
           there - and read whole, WINFILE.EXE's answered "handled" for
           every message of a dialog it called WNetConnectDialog for, which
           then never painted (milestone 42). 17.9 found the same of a
           dialog procedure's answer. */
        if (hook_any(WH_MSGFILTER)
            && (WORD)hook_call(WH_MSGFILTER, MSGF_DIALOGBOX, 0,
                               (LONG)w16_msg_far(&msg)))
            continue;

        if (IsDialogMessage(hwnd, &msg)) continue;

        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    result = d->result;
    d->in_use = 0;

    /* Enabled BEFORE the dialog goes, so that the activation it gives
       back lands on a window that can take it. */
    if (d->owner_off && win_get(d->owner_off))
        EnableWindow(d->owner_off, TRUE);
    d->owner_off = 0;
    {
        HWND back = d->prev_active;

        DestroyWindow(hwnd);
        if (back && win_get(back)) SetActiveWindow(back);
    }

    /*
     * What the dialog answered. A modal dialog's whole output is this
     * one number, and a caller that gets the wrong one has no other way
     * to find out where it came from.
     */
    kprintf("dlg: answered %d\n", result);
    return result;
}

/*
 * **A DIALOG CANNOT OUTLIVE THE CODE THAT ANSWERS FOR IT EITHER**, and
 * that is not the statement window.c already makes.
 *
 * `win_task_ended` destroys every window whose CLASS procedure is
 * 16-bit, and its own comment says that "everything with a 16-bit
 * procedure is precisely the set" while one task runs at a time. A
 * MODELESS DIALOG IS THE COUNTER-EXAMPLE: its class is `#32770`, whose
 * window procedure is `DefDlgProc` and is ours, and the 16-bit code is
 * one level further in - the DIALOG procedure that DefDlgProc calls.
 * Nothing about the window says it belongs to a task.
 *
 * So PIFEDIT.EXE ended and left its whole PIF form standing: the
 * `#32770` window and all thirty-five of its controls, thirty-six of
 * the machine's ninety-six window slots, for ever. Four programs later
 * NOTEPAD.EXE called SetFocus, the focus change reached one of those
 * dead controls, its notification was sent to a dialog procedure in a
 * module that had been unloaded - and by then PIFEDIT's code selector
 * had been recycled to NOTEPAD's own first segment, so the call landed
 * in the middle of a live function with no prologue and divided by a
 * local variable that was never set. **A stale window did not fail; it
 * called somebody else's code at somebody else's offset.**
 *
 * It was also a fifth countdown, on the shape CLAUDE.md states flatly:
 * a dialog slot is never given back either, and DLG_MAX is eight.
 */
int dlg_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < DLG_MAX; i++) {
        struct dlg *d = &g_dlg[i];
        HWND h = d->hwnd;

        if (!d->in_use || !d->proc16 || d->task != task) continue;

        /*
         * A MODAL one keeps its slot, because its loop is still on the
         * kernel stack and owns it - `done` is how that loop is let
         * out, exactly as EndDialog lets it out. What both forms need
         * is that nothing calls the 16-bit procedure again.
         */
        d->done   = 1;
        d->proc16 = 0;
        if (h) DestroyWindow(h);        /* dlg_window_gone does the rest */
        else if (!d->modal) d->in_use = 0;
        n++;
    }

    return n;
}

/*
 * **A DIALOG IS ITS WINDOW, SO THE SLOT GOES WHEN THE WINDOW DOES.**
 *
 * This is the third `..._window_gone` DestroyWindow calls, after the
 * caret and the scroll state, and it is here for the reason CLAUDE.md
 * states flatly: a fixed-size table with nothing that frees a slot is a
 * countdown. There are eight.
 *
 * And a leaked slot is worse than a full table, because **dlg_of finds
 * a dialog BY ITS HANDLE**, and handles are reused. CALC.EXE's modeless
 * dialog is window 1 and left its slot behind; WINVER's dialog is also
 * window 1, so every lookup afterwards found CALC's dead slot first -
 * whose dialog procedure is NULL, which is legitimate for CALC and
 * meant WINVER's own procedure had not been called since. Nothing about
 * that is visible: the dialog is built, shown and answered, and only
 * the program's own code is silently missing.
 */
void dlg_window_gone(HWND h)
{
    struct dlg *d = dlg_of(h);

    if (!d) return;

    d->done   = 1;                  /* let a modal loop out */
    if (d->font) { DeleteObject(d->font); d->font = 0; }
    d->proc16 = 0;
    d->proc   = NULL;
    d->hwnd   = 0;                  /* found by handle, so unfind it */
    if (!d->modal) d->in_use = 0;
}

BOOL EndDialog(HWND dlg, int result)
{
    struct dlg *d = dlg_of(dlg);

    if (!d) return FALSE;

    d->result = result;
    d->done   = 1;

    /*
     * A MODELESS dialog has no loop waiting to notice, so EndDialog is
     * where it actually ends. A modal one is left alone: its loop owns
     * the window, and destroying it here would leave that loop pumping
     * messages for something that is gone.
     */
    if (!d->modal) {
        d->in_use = 0;
        DestroyWindow(dlg);
    }

    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Keyboard navigation                                                */
/* ------------------------------------------------------------------ */

static int cls_is(HWND h, const char *name)
{
    const char *c = win_class_of(h);
    int i;

    /* Without regard to case: a class name is an atom, and the classes
       are registered with Windows' own spelling - "Button" - where the
       callers here say BUTTON. */
    if (!c) return 0;
    for (i = 0; name[i]; i++) {
        int a = c[i], b = name[i];
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    return c[i] == 0;
}

/* The letter a control's text underlines, upper-cased, or 0. "&&" is a
   literal ampersand and underlines nothing. */
static int mnemonic_of(HWND h)
{
    char t[128];
    int i, n = GetWindowText(h, t, sizeof t);

    for (i = 0; i + 1 < n; i++) {
        if (t[i] != '&') continue;
        if (t[i + 1] == '&') { i++; continue; }
        return (t[i + 1] >= 'a' && t[i + 1] <= 'z') ? t[i + 1] - 32
                                                     : t[i + 1];
    }
    return 0;
}

/*
 * **THE UNDERLINED LETTERS IN A DIALOG, WHICH NOTHING COULD PRESS.**
 * 16.44 gave the MENUS their keyboard route and the dialogs were left
 * as they were, so every underlined letter in every dialog here was
 * drawn and did nothing - which Character Map found in 17.9, being the
 * first program written here whose controls are reached that way as a
 * matter of course: "&Font:", "Ch&aracters to Copy:", "&Select",
 * "&Copy" and "&Help".
 *
 * 3.x's rules, which are three:
 *
 *   - a LABEL - a static, or a group box - cannot take the focus, so
 *     its letter means the control that follows it, which is how a
 *     template ties a caption to an edit field or a combo;
 *   - a PUSH button is pressed, and keeps the focus where it was;
 *   - a CHECK BOX or RADIO BUTTON takes the focus and is clicked, which
 *     is what a person reaching for it with the mouse would have done.
 *
 * The press goes through the SPACE BAR's own path in control.c - a key
 * down and a key up - so the auto check, the radio group and the
 * BN_CLICKED are the ones a click makes rather than a second copy of
 * them. The search starts after the control with the focus and wraps,
 * so a letter two controls share moves between them.
 */
static BOOL dlg_mnemonic(HWND dlg, HWND focus, int key)
{
    HWND kids[DLG_ITEM_MAX];
    int n = win_children(dlg, kids, DLG_ITEM_MAX);
    int i, k, start = 0;

    for (i = 0; i < n; i++)
        if (focus && (kids[i] == focus || win_is_ancestor(kids[i], focus)))
            start = i + 1;

    for (k = 0; k < n; k++) {
        int at = (start + k) % n;
        HWND h = kids[at];
        struct window *w = win_get(h);
        int type;

        if (!w || !(w->style & WS_VISIBLE) || (w->style & WS_DISABLED))
            continue;
        if (mnemonic_of(h) != key) continue;

        type = (int)(w->style & 0x000F);
        if (cls_is(h, "STATIC") ||
            (cls_is(h, "BUTTON") && type == BS_GROUPBOX)) {
            /* the label's letter means the next control that can take
               the focus */
            for (i = at + 1; i < n; i++) {
                struct window *x = win_get(kids[i]);

                if (!x || !(x->style & WS_VISIBLE)
                    || (x->style & WS_DISABLED)) continue;
                if (cls_is(kids[i], "STATIC")) continue;
                if (cls_is(kids[i], "BUTTON")
                    && (x->style & 0x000F) == BS_GROUPBOX) continue;
                dlg_focus(kids[i]);
                break;
            }
            return TRUE;
        }
        if (cls_is(h, "BUTTON")) {
            if (type != BS_PUSHBUTTON && type != BS_DEFPUSHBUTTON)
                dlg_focus(h);
            SendMessage(h, WM_KEYDOWN, VK_SPACE, 0);
            SendMessage(h, WM_KEYUP, VK_SPACE, 0);
            return TRUE;
        }
        dlg_focus(h);
        return TRUE;
    }
    return FALSE;
}

BOOL IsDialogMessage(HWND dlg, MSG *msg)
{
    struct dlg *d = dlg_of(dlg);
    HWND focus;

    if (!d || !msg) return FALSE;

    /*
     * Alt and a letter is a mnemonic wherever the focus is; a letter on
     * its own is one only while a BUTTON has the focus, because every
     * other control here has a use for the letter itself - an edit
     * types it, a list box and a combo search with it, and a control a
     * program wrote may want it too.
     */
    if (msg->message == WM_SYSKEYDOWN || msg->message == WM_KEYDOWN) {
        int vk = (int)msg->wParam;
        int letter = (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9');

        if (letter && (msg->hwnd == dlg || win_is_ancestor(dlg, msg->hwnd))) {
            HWND f = GetFocus();

            if (msg->message == WM_SYSKEYDOWN)
                return dlg_mnemonic(dlg, f, vk);
            if (f && cls_is(f, "BUTTON") && dlg_mnemonic(dlg, f, vk))
                return TRUE;
        }
    }
    if (msg->message != WM_KEYDOWN) return FALSE;

    /*
     * Only this dialog's own keystrokes. A message going anywhere else -
     * to the shell behind it, say - must pass through untouched, or a
     * modal dialog's loop would eat every key in the system.
     */
    if (msg->hwnd != dlg && !win_is_ancestor(dlg, msg->hwnd))
        return FALSE;

    focus = GetFocus();

    switch (msg->wParam) {
    case VK_TAB: {
        /*
         * **AND BACKWARDS, AS OF 16.15.** This was forward only for four
         * milestones because Shift+Tab needs the shift state AT THE
         * MOMENT THE KEY WAS PRESSED, which the message does not carry -
         * and a live reading of the hardware is a different question
         * that happens to agree most of the time. `GetKeyState` answers
         * the right one: keyboard.c advances its array as each key
         * message leaves the queue, so this is the state Tab arrived
         * under rather than the state now.
         */
        int back = GetKeyState(VK_SHIFT) < 0;
        HWND next = GetNextDlgTabItem(dlg, focus, back);

        if (next) dlg_focus(next);
        return TRUE;
    }

    /*
     * **THE ARROW KEYS MOVE WITHIN A GROUP, AND ON A RADIO BUTTON THEY
     * CHOOSE.** `GetNextDlgGroupItem` has walked WS_GROUP since 16.8
     * and nothing had ever called it - Tab moves between TABSTOPS, and
     * a radio group is exactly the case where that is not enough: only
     * the first button of the group carries one, so Tab reaches the
     * group and the arrows pick which of its buttons is on.
     *
     * Program Manager's own New Program Object is the first dialog here
     * to be two radio buttons and nothing else, which is what found it.
     * Moving the focus CHECKS the button, because that is what an auto
     * radio button means and why 3.x needed no extra keystroke.
     *
     * **AN AUTO RADIO BUTTON AND NOTHING ELSE**, which is narrower than
     * 3.x and is deliberate. The arrows moved within any group there,
     * including one of push buttons; here they are the only way to
     * reach the second button of a radio group, and that is the case
     * that cannot be done otherwise. Widening it means deciding what an
     * arrow does to a check box or an edit field - both of which have
     * their own meaning for one - so it waits for a dialog that needs
     * it rather than being guessed at now.
     *
     * ~~A plain BS_RADIOBUTTON is left alone too: its selection is the
     * program's to set, which is the whole of what AUTO means.~~ **It is
     * reached as well, as of 17.9, and the difference is who checks
     * it.** A plain radio button reached from the keyboard tells its
     * parent BN_CLICKED and the PROGRAM checks it, which is how a dialog
     * of the era kept its own state - TERMINAL.EXE's eight settings
     * dialogs are every one plain radio buttons, and left alone their
     * second button could not be reached without the mouse. So the
     * focus moves either way and only an auto button is checked here.
     */
    case VK_UP:
    case VK_LEFT:
    case VK_DOWN:
    case VK_RIGHT: {
        BOOL back = (msg->wParam == VK_UP || msg->wParam == VK_LEFT);
        HWND next;
        struct window *w = win_get(focus);
        const char *cls = win_class_of(focus);
        int ci;

        if (!w || !cls) return FALSE;
        if ((w->style & 0x000F) != BS_AUTORADIOBUTTON
            && (w->style & 0x000F) != BS_RADIOBUTTON) return FALSE;
        /* The style's low bits are BS_ only on a BUTTON; a LISTBOX has
           its own meaning for them, so the class is what tells them
           apart - which is the trap 16.8 recorded for BS_ and 16.9 for
           SS_, arriving between two different classes. */
        (void)ci; (void)cls;
        if (!cls_is(focus, "BUTTON")) return FALSE;

        next = GetNextDlgGroupItem(dlg, focus, back);
        if (!next || next == focus) return TRUE;

        SetFocus(next);
        if ((w->style & 0x000F) == BS_AUTORADIOBUTTON) {
            SendMessage(next, BM_SETCHECK, 1, 0);
            SendMessage(focus, BM_SETCHECK, 0, 0);
        }
        SendMessage(dlg, WM_COMMAND, (WPARAM)GetDlgCtrlID(next),
                    (LPARAM)MAKELONG(next, BN_CLICKED));
        return TRUE;
    }

    case VK_RETURN: {
        /* A push button with the focus is the one Enter presses, which
           is 3.1's rule; otherwise the dialog's default. */
        HWND f = GetFocus();
        int id = d->defid;

        if (f && GetParent(f) == dlg && cls_is(f, "BUTTON")) {
            DWORD t = (DWORD)GetWindowLong(f, GWL_STYLE) & 0x000F;

            if (t == BS_PUSHBUTTON || t == BS_DEFPUSHBUTTON)
                id = GetDlgCtrlID(f);
        }
        SendMessage(dlg, WM_COMMAND, (WPARAM)id,
                    (LPARAM)MAKELONG(GetDlgItem(dlg, id), BN_CLICKED));
        return TRUE;
    }

    case VK_ESCAPE:
        SendMessage(dlg, WM_COMMAND, (WPARAM)IDCANCEL,
                    (LPARAM)MAKELONG(GetDlgItem(dlg, IDCANCEL),
                                     BN_CLICKED));
        return TRUE;
    }

    /*
     * **THE SPACE BAR IS NOT HANDLED HERE**, and that is what separating
     * the focus from the activation bought: the key is routed to
     * whichever control has the focus and the control does what the
     * mouse would have done. A dialog that intercepted it would have to
     * know what each class means by being pressed.
     */
    return FALSE;
}

/*
 * The dialog's own child that holds `ctl`: a combo box gives its focus to
 * the edit inside it, so GetFocus names a grandchild, and a walk over the
 * dialog's children has to start from the control the edit belongs to
 * (17.9).
 */
static HWND dlg_own_child(HWND dlg, HWND ctl)
{
    struct window *w = win_get(ctl);

    while (w && w->parent && w->parent != dlg) {
        ctl = w->parent;
        w = win_get(ctl);
    }
    return ctl;
}

HWND GetNextDlgTabItem(HWND dlg, HWND ctl, BOOL previous)
{
    HWND kids[DLG_ITEM_MAX];
    int  n = win_children(dlg, kids, DLG_ITEM_MAX);
    int  at = -1, i, step = previous ? -1 : 1;

    if (n <= 0) return 0;

    ctl = dlg_own_child(dlg, ctl);
    for (i = 0; i < n; i++) if (kids[i] == ctl) at = i;
    if (at < 0) at = previous ? 0 : n - 1;

    for (i = 0; i < n; i++) {
        struct window *w;
        int k = ((at + step * (i + 1)) % n + n) % n;

        w = win_get(kids[k]);
        if (!w) continue;
        if (w->style & WS_DISABLED) continue;
        if (!(w->style & WS_TABSTOP)) continue;
        return kids[k];
    }

    return 0;
}

HWND GetNextDlgGroupItem(HWND dlg, HWND ctl, BOOL previous)
{
    HWND kids[DLG_ITEM_MAX];
    int  n = win_children(dlg, kids, DLG_ITEM_MAX);
    int  at = -1, i, first = 0, last;

    ctl = dlg_own_child(dlg, ctl);
    for (i = 0; i < n; i++) if (kids[i] == ctl) at = i;
    if (at < 0) return 0;

    for (i = at; i >= 0; i--) {
        struct window *w = win_get(kids[i]);

        if (w && (w->style & WS_GROUP)) { first = i; break; }
    }
    for (last = first + 1; last < n; last++) {
        struct window *w = win_get(kids[last]);

        if (w && (w->style & WS_GROUP)) break;
    }

    if (last <= first) return 0;

    i = at + (previous ? -1 : 1);
    if (i < first) i = last - 1;
    if (i >= last) i = first;
    return kids[i];
}

/* ------------------------------------------------------------------ */
/* Reaching into a dialog                                             */
/* ------------------------------------------------------------------ */

HWND GetDlgItem(HWND dlg, int id)
{
    HWND kids[DLG_ITEM_MAX];
    int  n = win_children(dlg, kids, DLG_ITEM_MAX);
    int  i;

    for (i = 0; i < n; i++) {
        struct window *w = win_get(kids[i]);

        /*
         * **AN ID IS SIXTEEN BITS, COMPARED AS SIXTEEN BITS.** It arrives
         * here as a signed int and is stored unsigned, so 0xE900 - MFC's
         * AFX_IDW_PANE_FIRST, its view pane's id, and the range MFC keeps
         * every frame part in - was -5888 on one side and 59648 on the
         * other, and no control at or above 0x8000 could be found.
         * Acrobat Exchange asked for its document's view that way and
         * used what the nought it got back led to.
         */
        if (w && (WORD)w->id == (WORD)id) return kids[i];
    }

    return 0;
}

int GetDlgCtrlID(HWND ctl)
{
    struct window *w = win_get(ctl);

    return w ? (int)w->id : 0;
}

LRESULT SendDlgItemMessage(HWND dlg, int id, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND ctl = GetDlgItem(dlg, id);

    return ctl ? SendMessage(ctl, msg, wp, lp) : 0;
}

BOOL SetDlgItemText(HWND dlg, int id, const char *text)
{
    HWND ctl = GetDlgItem(dlg, id);

    return ctl ? SetWindowText(ctl, text) : FALSE;
}

int GetDlgItemText(HWND dlg, int id, char *buf, int max)
{
    HWND ctl = GetDlgItem(dlg, id);

    if (!ctl) { if (buf && max > 0) buf[0] = 0; return 0; }
    return GetWindowText(ctl, buf, max);
}

/*
 * A number into a control and back out again, which is how every dialog
 * of the era read a quantity: there is no numeric control, only text
 * that happens to be digits.
 */
BOOL SetDlgItemInt(HWND dlg, int id, UINT value, BOOL sign)
{
    char buf[16];
    int  n = 0, i;
    long v = sign ? (long)(int16_t)value : (long)value;
    int  neg = 0;

    if (v < 0) { neg = 1; v = -v; }

    do { buf[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < 12);
    if (neg && n < 12) buf[n++] = '-';

    /* Written least significant first and then reversed, because that is
       the order division produces and there is no sprintf here. */
    for (i = 0; i < n / 2; i++) {
        char c = buf[i];

        buf[i] = buf[n - 1 - i];
        buf[n - 1 - i] = c;
    }
    buf[n] = 0;

    return SetDlgItemText(dlg, id, buf);
}

UINT GetDlgItemInt(HWND dlg, int id, BOOL *translated, BOOL sign)
{
    char buf[16];
    int  i = 0, neg = 0, digits = 0;
    long v = 0;

    if (translated) *translated = FALSE;
    if (!GetDlgItemText(dlg, id, buf, (int)sizeof(buf))) return 0;

    while (buf[i] == ' ' || buf[i] == '\t') i++;
    if (sign && (buf[i] == '-' || buf[i] == '+')) neg = buf[i++] == '-';

    while (buf[i] >= '0' && buf[i] <= '9') {
        v = v * 10 + (buf[i++] - '0');
        digits++;
    }

    /*
     * **A REFUSAL, NOT A ZERO.** `translated` is the whole reason this
     * call exists rather than the caller reading the text: a field
     * containing nothing and a field containing "0" are different
     * answers, and a program that cannot tell them apart cannot validate
     * anything.
     */
    if (!digits || buf[i]) return 0;

    if (translated) *translated = TRUE;
    return (UINT)(neg ? -v : v);
}

BOOL CheckDlgButton(HWND dlg, int id, UINT check)
{
    HWND ctl = GetDlgItem(dlg, id);

    if (!ctl) return FALSE;
    SendMessage(ctl, BM_SETCHECK, (WPARAM)check, 0);
    return TRUE;
}

UINT IsDlgButtonChecked(HWND dlg, int id)
{
    HWND ctl = GetDlgItem(dlg, id);

    return ctl ? (UINT)SendMessage(ctl, BM_GETCHECK, 0, 0) : 0;
}

/*
 * **BY ID RANGE, NOT BY GROUP.** CheckRadioButton is given the first and
 * last id itself, so it needs none of the WS_GROUP walking an auto radio
 * button does - which is why a dialog can have a set of buttons that are
 * not adjacent in the template and still behave as one.
 */
BOOL CheckRadioButton(HWND dlg, int first, int last, int check)
{
    int id;

    if (first > last) return FALSE;

    for (id = first; id <= last; id++) {
        HWND ctl = GetDlgItem(dlg, id);

        if (!ctl) continue;
        SendMessage(ctl, BM_SETCHECK, (WPARAM)(id == check ? 1 : 0), 0);
    }

    return TRUE;
}

/* ------------------------------------------------------------------ */
/* A dialog the caller builds                                         */
/* ------------------------------------------------------------------ */


HWND dlg_open(const char *caption, int cw, int ch, HWND owner, DLGPROC proc)
{
    struct dlg *d;
    HWND dlg;
    int sx, sy;

    dlg_class();

    d = dlg_alloc();
    if (!d) return 0;
    d->modal = 1;
    d->proc = proc;
    d->owner = owner;

    /* Centred on the screen, which is where 3.x put a dialog with no
       position of its own. */
    sx = ((int)wm_metric(SM_CXSCREEN) - cw) / 2;
    sy = ((int)wm_metric(SM_CYSCREEN) - ch) / 2;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;

    dlg = CreateWindow("#32770", caption,
                       WS_POPUP | WS_CAPTION | WS_SYSMENU,
                       sx, sy, cw, ch, 0, 0, 0, NULL);
    if (!dlg) {
        d->in_use = 0;
        kprintf("dlg: no window for \"%s\"\n", caption ? caption : "");
        return 0;
    }

    d->hwnd = dlg;

    /*
     * **GROWN TO FIT, RATHER THAN GUESSED AT.** `cw` and `ch` are the
     * CLIENT size the contents need and CreateWindow takes the WINDOW
     * size, which differs by a caption and two borders that depend on
     * the style. Asking the window what client area it ended up with and
     * adding the shortfall takes the arithmetic from the code that draws
     * the frame rather than repeating its constants here - the same
     * reason GetSystemMetrics reads wm.c's own values.
     */
    {
        RECT cr;

        GetClientRect(dlg, &cr);
        MoveWindow(dlg, sx, sy,
                   cw + (cw - (cr.right - cr.left)),
                   ch + (ch - (cr.bottom - cr.top)), 0);
    }

    return dlg;
}


int dlg_run(HWND dlg, LPARAM param)
{
    struct dlg *d = dlg_of(dlg);
    HWND kids[DLG_ITEM_MAX];
    int n, i;

    if (!d) return -1;

    /*
     * **A HAND-BUILT DIALOG'S DEFAULT BUTTON IS THE ONE ITS CALLER MADE
     * BS_DEFPUSHBUTTON**, which `dlg_build` records from a template and
     * nothing recorded for one made with CreateWindow - so Enter sent
     * IDOK whatever the button said. Invisible while every hand-built
     * dialog's default WAS OK; File Manager's Confirm File Delete, whose
     * default is Yes, is the first that is not. MessageBox chooses its
     * own before calling this, and the scan only runs while the default
     * is still the IDOK `dlg_open` gave it.
     */
    if (d->defid == IDOK) {
        n = win_children(dlg, kids, DLG_ITEM_MAX);
        for (i = 0; i < n; i++) {
            struct window *k = win_get(kids[i]);

            if (k && cls_is(kids[i], "BUTTON")
                && (k->style & BS_TYPEMASK) == BS_DEFPUSHBUTTON) {
                d->defid = GetDlgCtrlID(kids[i]);
                break;
            }
        }
    }

    dlg_start(d, param, 1);
    return dlg_loop(d);
}

/* ------------------------------------------------------------------ */
/* The four entry points                                              */
/* ------------------------------------------------------------------ */

HWND CreateDialogParam(WORD inst, WORD id, const char *name, HWND owner,
                       DLGPROC proc, LPARAM param)
{
    return dlg_build(inst, id, name, owner, proc, 0, param, 0);
}

HWND dlg_create16(WORD inst, WORD id, const char *name, HWND owner,
                  DWORD proc16, LPARAM param)
{
    return dlg_build(inst, id, name, owner, NULL, proc16, param, 0);
}

int DialogBoxParam(WORD inst, WORD id, const char *name, HWND owner,
                   DLGPROC proc, LPARAM param)
{
    HWND dlg = dlg_build(inst, id, name, owner, proc, 0, param, 1);
    struct dlg *d = dlg_of(dlg);

    if (!d) return -1;
    return dlg_loop(d);
}

int dlg_box_mem(WORD inst, const uint8_t *tmpl, uint32_t len, HWND owner,
                DLGPROC proc, LPARAM param)
{
    HWND dlg;
    struct dlg *d;

    if (!tmpl || !len) return -1;
    g_mem_tmpl = tmpl;
    g_mem_len = len;
    dlg = dlg_build(inst, 0, NULL, owner, proc, 0, param, 1);
    g_mem_tmpl = NULL;
    d = dlg_of(dlg);
    if (!d) return -1;
    return dlg_loop(d);
}

int dlg_box16_mem(WORD inst, const uint8_t *tmpl, uint32_t len, HWND owner,
                  DWORD proc16, LPARAM param)
{
    HWND dlg;
    struct dlg *d;

    if (!tmpl || !len) return -1;
    g_mem_tmpl = tmpl;
    g_mem_len = len;
    dlg = dlg_build(inst, 0, NULL, owner, NULL, proc16, param, 1);
    g_mem_tmpl = NULL;
    d = dlg_of(dlg);
    if (!d) return -1;
    return dlg_loop(d);
}

HWND dlg_create16_mem(WORD inst, const uint8_t *tmpl, uint32_t len,
                      HWND owner, DWORD proc16, LPARAM param)
{
    HWND dlg;

    if (!tmpl || !len) return 0;
    g_mem_tmpl = tmpl;
    g_mem_len = len;
    dlg = dlg_build(inst, 0, NULL, owner, NULL, proc16, param, 0);
    g_mem_tmpl = NULL;
    return dlg;
}

int dlg_box16(WORD inst, WORD id, const char *name, HWND owner,
              DWORD proc16, LPARAM param)
{
    HWND dlg = dlg_build(inst, id, name, owner, NULL, proc16, param, 1);
    struct dlg *d = dlg_of(dlg);

    if (!d) return -1;
    return dlg_loop(d);
}

/* ------------------------------------------------------------------ */
/* MessageBox                                                         */
/* ------------------------------------------------------------------ */

#define MB_MARGIN    16
#define MB_BTN_W     64
#define MB_BTN_H     24
#define MB_BTN_GAP    8
#define MB_MIN_W    200
#define MB_MAX_W    400

/*
 * **A MESSAGE BOX ENDS ON ANY OF ITS OWN BUTTONS, AND DefDlgProc ONLY
 * KNOWS ABOUT TWO.** That rule is right where it is - IDOK and IDCANCEL
 * end a TEMPLATE dialog that did not say otherwise, and a template's
 * other control ids are the program's business and must not end
 * anything - and it is wrong for a box whose buttons are Yes and No.
 *
 * So a message box has a procedure of its own, which is what USER had
 * too. It ends on any of the ids a message box can contain, because a
 * message box contains nothing else.
 *
 * **NOTHING COULD HAVE NOTICED UNTIL 16.45.** Every MessageBox in this
 * project until then was MB_OK - 16.2's stub, Program Manager's "Cannot
 * find the file", CONTROL's missing .CPL, SOUNDREC's, Notepad's - and
 * IDOK is one of the two DefDlgProc knows. The first MB_YESNO was a
 * delete confirmation, and it could be dismissed by nothing at all:
 * not the mouse, not Enter, not Escape. A modal dialog that cannot be
 * answered is a machine that has stopped.
 */
static BOOL msgbox_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    if (msg == WM_COMMAND) {
        switch ((int)wp) {
        case IDOK: case IDCANCEL: case IDYES: case IDNO:
            EndDialog(dlg, (int)wp);
            return TRUE;
        }
    }
    return FALSE;
}

/*
 * A message box is a dialog whose template is arithmetic rather than a
 * resource, which is exactly what it was in 1993: USER built the window
 * and its buttons itself, because the size depends on the text and a
 * fixed template cannot express that.
 */
int MessageBox(HWND owner, const char *text, const char *caption, UINT style)
{
    struct dlg *d;
    HWND dlg;
    RECT measure;
    int text_w, text_h, w, h, bx, by, i;
    int nbuttons = 1;
    struct { const char *label; int id; int deflt; } b[3];

    if (!text) text = "";
    if (!caption) caption = "Error";

    dlg_class();

    /* ---- what the buttons are ---------------------------------- */

    /*
     * **THE LABELS ARE USER.EXE's OWN**, strings 84 to 90: "OK",
     * "Cancel", "&Abort", "&Retry", "&Ignore", "&Yes" and "&No". So Yes
     * and No carry mnemonics and OK and Cancel do not, which is what lets
     * a save prompt be answered with N - and what this lacked until 17.9,
     * when a harness typing N into Notepad's prompt found nothing there.
     */
    switch (style & 0x000F) {
    case MB_OKCANCEL:
        b[0].label = "OK";     b[0].id = IDOK;     b[0].deflt = 1;
        b[1].label = "Cancel"; b[1].id = IDCANCEL; b[1].deflt = 0;
        nbuttons = 2;
        break;
    case MB_YESNO:
        b[0].label = "&Yes";   b[0].id = IDYES;    b[0].deflt = 1;
        b[1].label = "&No";    b[1].id = IDNO;     b[1].deflt = 0;
        nbuttons = 2;
        break;
    /*
     * Three, which is what a "save your changes?" prompt is: the array
     * has been `b[3]` since this was written and the row is laid out
     * from `nbuttons`, so the only thing that was missing was the
     * case. Notepad's is the first caller - 17.2.
     */
    case MB_YESNOCANCEL:
        b[0].label = "&Yes";   b[0].id = IDYES;    b[0].deflt = 1;
        b[1].label = "&No";    b[1].id = IDNO;     b[1].deflt = 0;
        b[2].label = "Cancel"; b[2].id = IDCANCEL; b[2].deflt = 0;
        nbuttons = 3;
        break;
    default:
        b[0].label = "OK";     b[0].id = IDOK;     b[0].deflt = 1;
        nbuttons = 1;
        break;
    }

    /* ---- how large it has to be -------------------------------- */

    /*
     * MEASURED BEFORE IT IS BUILT, because the text decides the size and
     * the size decides where the buttons go. DT_CALCRECT is what that
     * call exists for, and it is why DrawText measures without drawing.
     */
    {
        HDC hdc = GetDC(0);

        measure.left = 0; measure.top = 0;
        measure.right = (int16_t)(MB_MAX_W - MB_MARGIN * 2);
        measure.bottom = 0;

        if (hdc) {
            DrawText(hdc, text, -1, &measure,
                     DT_CALCRECT | DT_WORDBREAK | DT_LEFT);
            ReleaseDC(0, hdc);
        }
    }

    text_w = measure.right - measure.left;
    text_h = measure.bottom - measure.top;
    if (text_h < FONT_HEIGHT) text_h = FONT_HEIGHT;

    w = text_w + MB_MARGIN * 2;
    {
        int need = nbuttons * MB_BTN_W + (nbuttons - 1) * MB_BTN_GAP
                 + MB_MARGIN * 2;

        if (w < need) w = need;
    }
    if (w < MB_MIN_W) w = MB_MIN_W;

    h = MB_MARGIN + text_h + MB_MARGIN + MB_BTN_H + MB_MARGIN;

    /* ---- build it ---------------------------------------------- */

    /*
     * The same two calls Program Manager's Run dialog uses. A message
     * box is a hand-built dialog and always was: USER laid it out
     * itself, because the size depends on the text and a fixed template
     * cannot express that.
     */
    dlg = dlg_open(caption, w, h, owner, msgbox_proc);
    if (!dlg) return IDCANCEL;

    d = dlg_of(dlg);
    if (!d) return IDCANCEL;
    d->defid = b[0].id;

    /* The text, as a STATIC across the top. */
    CreateWindow("STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                 MB_MARGIN, MB_MARGIN, w - MB_MARGIN * 2, text_h,
                 dlg, 0, 0, NULL);

    /* The buttons, centred as a row along the bottom. */
    bx = (w - (nbuttons * MB_BTN_W + (nbuttons - 1) * MB_BTN_GAP)) / 2;
    by = MB_MARGIN + text_h + MB_MARGIN;

    for (i = 0; i < nbuttons; i++) {
        CreateWindow("BUTTON", b[i].label,
                     WS_CHILD | WS_VISIBLE | WS_TABSTOP
                     | (b[i].deflt ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                     bx, by, MB_BTN_W, MB_BTN_H,
                     dlg, (HMENU)(UINT)b[i].id, 0, NULL);
        bx += MB_BTN_W + MB_BTN_GAP;
    }

    kprintf("dlg: MessageBox [%s] \"%s\"\n", caption, text);

    return dlg_run(dlg, 0);
}

/* ------------------------------------------------------------------ */
/* DlgDirList, and the selection out of it                             */
/* ------------------------------------------------------------------ */

/*
 * **THE COMMON FILE DIALOG OFFERED TO A PROGRAM THAT DRAWS ITS OWN.**
 * Four of the twenty-four call DlgDirList, and every one of them is an
 * application older than COMMDLG: SYSEDIT, TERMINAL, PBRUSH and WRITE
 * each have a File Open dialog of their own design, and this is the one
 * piece of it USER did for them - filling a list box with what is on the
 * disk.
 *
 * So it is 16.17's file dialog with the window taken away, and the two
 * share the wildcard rule rather than each having one: see
 * `vfs_match_dos`.
 *
 * **THE PATHSPEC IS MODIFIED IN PLACE, AND THAT IS THE CALL'S ONLY
 * OUTPUT.** A program passes "C:\\WIN311\\*.INI" and gets back "*.INI",
 * because the directory has been consumed - which is how it knows what
 * the list box is now showing without asking. A version that left the
 * string alone would work perfectly until the program used it again.
 */

#define DDL_READWRITE   0x0000
#define DDL_READONLY    0x0001
#define DDL_HIDDEN      0x0002
#define DDL_SYSTEM      0x0004
#define DDL_DIRECTORY   0x0010
#define DDL_ARCHIVE     0x0020
#define DDL_POSTMSGS    0x2000
#define DDL_DRIVES      0x4000
#define DDL_EXCLUSIVE   0x8000

static char dd_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int dd_len(const char *s)
{
    int n = 0;
    while (s && s[n]) n++;
    return n;
}

/*
 * Split a path specification into the directory part and the file part.
 * A drive letter counts as a separator, which is the same rule
 * `GetFileTitle` needed in 16.17 and is wrong by two characters if only
 * backslashes are looked for.
 */
static int dd_split(const char *spec, char *dir, int dirmax, char *file,
                    int filemax)
{
    int i, cut = -1;

    for (i = 0; spec[i]; i++)
        if (spec[i] == '\\' || spec[i] == '/' || spec[i] == ':') cut = i;

    if (cut < 0) {
        dir[0] = 0;
        for (i = 0; spec[i] && i < filemax - 1; i++) file[i] = spec[i];
        file[i] = 0;
        return 0;
    }

    for (i = 0; i <= cut && i < dirmax - 1; i++) dir[i] = spec[i];
    dir[i] = 0;
    for (i = 0; spec[cut + 1 + i] && i < filemax - 1; i++)
        file[i] = spec[cut + 1 + i];
    file[i] = 0;
    return 1;
}

int DlgDirList(HWND dlg, char *spec, int idList, int idPath, UINT filetype)
{
    char dir[VFS_MAX_PATH], file[VFS_NAME_LEN + 8];
    HWND list = idList ? GetDlgItem(dlg, (int)idList) : 0;
    struct vfs_dirent e;
    int index, i;

    if (!spec) return 0;

    if (dd_split(spec, dir, (int)sizeof(dir), file, (int)sizeof(file))) {
        /*
         * A directory in the specification is a change of directory, and
         * the call's caller expects it to STICK: the next DlgDirList
         * with a bare "*.*" lists the same place.
         */
        dos_set_curdir(dir);
    }
    if (!file[0]) { file[0] = '*'; file[1] = '.'; file[2] = '*'; file[3] = 0; }

    /* What comes back is the file specification alone. */
    for (i = 0; file[i]; i++) spec[i] = file[i];
    spec[i] = 0;

    if (idPath) SetDlgItemText(dlg, idPath, dos_curdir());
    if (!list) return 1;

    listbox_reset(list);

    for (index = 0; ; index++) {
        char entry[VFS_NAME_LEN + 4];
        int at = 0;

        if (vfs_readdir(dos_curdir(), index, &e) != 0) break;
        if (e.name[0] == '.' && e.name[1] == 0) continue;

        if (e.attr & VFS_ATTR_DIRECTORY) {
            if (!(filetype & DDL_DIRECTORY)) continue;
            /*
             * **A DIRECTORY IS BRACKETED AND A DRIVE IS BRACKETED WITH
             * DASHES**, which is not decoration: it is the only thing
             * that tells DlgDirSelect what it is looking at afterwards,
             * because by then the disk has not been asked again.
             */
            entry[at++] = '[';
            for (i = 0; e.name[i] && at < (int)sizeof(entry) - 2; i++)
                entry[at++] = dd_upper(e.name[i]);
            entry[at++] = ']';
            entry[at] = 0;
        } else {
            if (filetype & DDL_EXCLUSIVE) continue;
            if (!vfs_match_dos(file, e.name)) continue;
            for (i = 0; e.name[i] && at < (int)sizeof(entry) - 1; i++)
                entry[at++] = dd_upper(e.name[i]);
            entry[at] = 0;
        }
        listbox_add(list, entry);
    }

    if (filetype & DDL_DRIVES) {
        char letter;

        for (letter = 'A'; letter <= 'Z'; letter++) {
            char entry[8];

            if (!vfs_by_letter(letter)) continue;
            entry[0] = '[';  entry[1] = '-';
            entry[2] = (char)(letter + 32);
            entry[3] = '-';  entry[4] = ']';  entry[5] = 0;
            listbox_add(list, entry);
        }
    }

    kprintf("dlg: DlgDirList \"%s\" in %s, %d entries\n",
            file, dos_curdir(), listbox_count(list));
    return 1;
}

/*
 * **THE RETURN VALUE SAYS WHICH KIND OF THING WAS SELECTED, NOT WHETHER
 * IT WORKED**, which is the one thing about this call nobody guesses:
 * TRUE means a directory or a drive - and what is written out then ends
 * in a backslash or a colon, ready to be handed straight back to
 * DlgDirList - and FALSE means an ordinary filename.
 *
 * A program that reads it as success opens the directory it just
 * double-clicked as a file.
 */
BOOL DlgDirSelect(HWND dlg, char *out, int idList)
{
    HWND list = GetDlgItem(dlg, idList);
    char text[VFS_NAME_LEN + 8];
    int  sel, n, i, at = 0;

    if (!out || !list) return FALSE;
    out[0] = 0;

    sel = listbox_cursel(list);
    if (sel < 0) return FALSE;
    if (listbox_text(list, sel, text, (int)sizeof(text)) <= 0) return FALSE;

    n = dd_len(text);
    if (n >= 2 && text[0] == '[' && text[n - 1] == ']') {
        if (n >= 5 && text[1] == '-' && text[n - 2] == '-') {
            /* A drive: "[-c-]" becomes "c:". */
            out[at++] = text[2];
            out[at++] = ':';
        } else {
            for (i = 1; i < n - 1; i++) out[at++] = text[i];
            out[at++] = '\\';
        }
        out[at] = 0;
        return TRUE;
    }

    for (i = 0; i < n; i++) out[at++] = text[i];
    out[at] = 0;
    return FALSE;
}
