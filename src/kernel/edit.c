/*
 * edit.c - the EDIT control.
 *
 * Milestone 16.9. 16.8 said plainly why this was not in it: "an edit
 * control is a text editor, not a label that accepts keys". That is
 * still the honest description, and it is what this file is.
 *
 * **THE TEXT OF AN EDIT CONTROL IS ITS WINDOW TEXT.** Not a buffer the
 * control keeps beside one - the same `WM_SETTEXT` and `WM_GETTEXT` that
 * set a window's caption set the contents of an edit, which is why
 * `SetDlgItemText` and `GetDlgItemText` work on one without knowing what
 * it is. That is not a shortcut taken here: it is the whole reason a
 * dialog can read its fields through a general call.
 *
 * What is here: caret, selection, insertion, deletion, keyboard
 * navigation, mouse click and drag, horizontal scrolling, a character
 * limit, read-only and passwords - **on one line, on many, or on many
 * BROKEN TO THE WINDOW.**
 *
 * The last two arrived later and the paragraph that stood here was
 * stale for both of them, which is worth leaving a mark for: it said
 * "what is here is a single line" through 16.20, which made the control
 * multi-line, and through 16.49, which made it wrap.
 *
 * **AND THE LINES ARE COMPUTED RATHER THAN KEPT**, which is 16.20's
 * decision and the one everything else follows from. A line table has
 * to be rebuilt on every change and can then disagree with the text;
 * scanning for a break is a few thousand comparisons on a text this
 * control can hold, which is nothing per keystroke and never stale.
 *
 * It is also why wrapping is one function rather than the **second line
 * model** 16.9, 16.20 and the gotchas all said it would need - one list
 * for the text and one for what is displayed, with every position
 * message answering in the first. That is what a control needs IF IT
 * KEEPS A TABLE. With nothing kept there is nothing to have two of:
 * `ed_wrap_line` answers where a display line ends and where the next
 * begins, the four line functions walk it, and a wrapped control and an
 * unwrapped one are the same code with a different answer from it.
 *
 * **ES_AUTOHSCROLL IS WORD WRAP SWITCHED OFF**, which is what NOTEPAD
 * asks for and 16.20 measured - so the application this gap was always
 * attributed to is the one that does not want it. CARDFILE is the one
 * control on this desktop that does.
 */

#include "user.h"
#include "window.h"
#include "cursor.h"
#include "gdi.h"
#include "gdiobj.h"
#include "font.h"
#include "caret.h"
#include "control.h"
#include "vk.h"
#include "ps2.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "clipboard.h"
#include "kalloc.h"
#include "serial.h"

#define CR_WINDOW   wm_syscolor(COLOR_WINDOW)
#define CR_TEXT     wm_syscolor(COLOR_WINDOWTEXT)
#define CR_SEL      wm_syscolor(COLOR_HIGHLIGHT)
#define CR_SELTEXT  wm_syscolor(COLOR_HIGHLIGHTTEXT)
#define CR_GREYTEXT wm_syscolor(COLOR_GRAYTEXT)

/*
 * The margin between the border and the first character. **Chosen, not
 * measured**: there is no capture of a 3.11 edit control to check it
 * against, and it belongs under "Fidelity: still unverified" with the
 * rest of the dialog metrics until one settles them.
 */
#define ED_MARGIN 2

/* What a multi-line control can hold. Sixteen-bit positions are what
   Win16 made them and are what bound this; see ed_replace. */
#define ED_MAX_ML 32000

/*
 * Window words. The index is a BYTE offset, which is the SDK's own
 * spelling and cost a run in 16.8 when it was read as a word number.
 */
#define EDW_CARET   0           /* where the insertion point is */
#define EDW_ANCHOR  2           /* the other end of the selection */
#define EDW_SCROLL  4           /* first character drawn, single line */
#define EDW_FLAGS   6
#define EDW_TOPLINE 8           /* first line drawn, multi-line */
#define EDW_LEFTPX 10           /* and how far left it is scrolled, in
                                   PIXELS - a proportional font has no
                                   column to count in */

#define EDF_MODIFIED  0x0001
#define EDF_READONLY  0x0002
#define EDF_TOLDYOU   0x0004    /* the multi-line note has been logged */

static int ed_len(struct window *w)
{
    int n = 0;

    if (!w) return 0;
    while (w->text[n]) n++;
    return n;
}

static int ed_get(HWND h, int index)
{
    return (int)GetWindowWord(h, index);
}

static void ed_set(HWND h, int index, int v)
{
    SetWindowWord(h, index, (WORD)(v < 0 ? 0 : v));
}

static int ed_readonly(HWND h, struct window *w)
{
    return (ed_get(h, EDW_FLAGS) & EDF_READONLY)
        || (w && (w->style & WS_DISABLED));
}

/*
 * **THE TEXT CAN CHANGE WITHOUT THIS CONTROL BEING TOLD.**
 *
 * `SetWindowText` stores straight into the window and invalidates it, so
 * `SetDlgItemText` on an edit replaces its contents without any message
 * reaching `edit_proc` - and the caret, the anchor and the scroll are
 * all indexes into text that is no longer there. Windows sent WM_SETTEXT
 * and let DefWindowProc store it; here it is the other way round, and
 * a handler for WM_SETTEXT would simply never run for a native caller.
 *
 * So nothing here trusts a stored index. They are brought back inside
 * the text at the top of every message, which costs three comparisons
 * and cannot be forgotten at one call site the way a notification can.
 */
static void ed_clamp(HWND h, struct window *w)
{
    int len = ed_len(w);

    if (ed_get(h, EDW_CARET) > len)  ed_set(h, EDW_CARET, len);
    if (ed_get(h, EDW_ANCHOR) > len) ed_set(h, EDW_ANCHOR, len);
    if (ed_get(h, EDW_SCROLL) > len) ed_set(h, EDW_SCROLL, len);
}

/* ------------------------------------------------------------------ */
/* Lines, which a single-line control has exactly one of               */
/* ------------------------------------------------------------------ */

/*
 * **THE LINES ARE COMPUTED, NOT KEPT.** A line table would have to be
 * rebuilt on every change and could then disagree with the text, which
 * is the failure a separately-maintained scroll offset already taught
 * this file - see ed_scroll_into_view, whose comment says the same
 * thing about one number. Scanning a buffer for newlines is a few
 * thousand comparisons on a file this control can hold, which is
 * nothing per keystroke and cannot be stale.
 *
 * **A SINGLE-LINE CONTROL IS ONE LINE WHATEVER ITS TEXT CONTAINS.**
 * Everything below is written in terms of lines so that there is one
 * painting path and one hit test rather than two of each, and the
 * single-line case falls out of it: one line, centred vertically, which
 * is what it always did.
 *
 * **AND A CARRIAGE RETURN IS NOT DRAWN.** A DOS text file is CRLF, and
 * the edit control keeps what it was given - a program reading the text
 * back expects its file - so the CR stays in the buffer and is skipped
 * everywhere the text is measured or drawn. Leaving it in would put a
 * missing-character box at the end of every line, which is exactly what
 * the font does with a byte outside its range.
 */
static int ed_is_ml(struct window *w)
{
    return w && (w->style & ES_MULTILINE) ? 1 : 0;
}

/*
 * **WORD WRAP IS NOT A SECOND LINE MODEL, AND THESE FOUR FUNCTIONS ARE
 * WHY.** 16.9, 16.20 and CLAUDE.md's gotchas all said it would be one -
 * "one list for the text and one for what is displayed, with every
 * position message answering in the first" - and that is what a control
 * needs IF IT KEEPS A LINE TABLE. This one does not: see above, where
 * the lines are computed rather than kept.
 *
 * So there is nothing to have two of. A DISPLAY line is already what
 * these four answer about, and wrapping only changes where one ends.
 * Nothing above them - the painting, the hit test, the caret, the arrow
 * keys, the scroll - had to learn anything, because all of it was
 * already written in terms of these.
 *
 * **A CONTROL WRAPS WHEN IT IS MULTI-LINE AND DOES NOT ASK FOR
 * ES_AUTOHSCROLL**, which is Word Wrap switched off and is what NOTEPAD
 * sets. Measured: of the twenty-four, exactly ONE control in a whole
 * boot asks for wrapping - CARDFILE's card text, which without it runs
 * off the right of the card and cannot be read.
 */
static int ed_wraps(struct window *w)
{
    return ed_is_ml(w) && !(w->style & ES_AUTOHSCROLL);
}

/*
 * The pixel width a wrapped line may use: the client area less the
 * margin at each end.
 *
 * **IT NEVER GOES BELOW ONE CHARACTER'S WORTH**, and that is not
 * defensive tidiness - it is what stops a control narrower than its own
 * margins producing a display line that advances by nothing, which is a
 * line count that does not terminate. A control is routinely created at
 * 0x0 and sized afterwards, which the boot log shows four times.
 */
static int ed_wrap_px(struct window *w)
{
    int cx = w->client.right - w->client.left - ED_MARGIN * 2;

    return cx > font_max_width() ? cx : font_max_width();
}

/*
 * Where the display line starting at `at` ends, and where the next one
 * begins. They are different numbers, which is the whole subtlety:
 *
 *   - a HARD break ends the line before the CR or the LF and the next
 *     line starts after the LF, so the break itself is drawn nowhere;
 *   - a WRAP at a space ends the line before the space and starts the
 *     next one after it, so the space is drawn nowhere either - which
 *     is what stops a wrapped line beginning with a blank;
 *   - and a word LONGER THAN THE LINE is broken mid-word, where end and
 *     next are the same index, because the alternative is a line that
 *     cannot be drawn at all.
 *
 * `end` is what the painter draws to and `next` is what the walk
 * continues from. A version with one number gets the space wrong in one
 * direction or the other.
 */
static void ed_wrap_line(struct window *w, int at, int *end, int *next)
{
    int px = ed_wrap_px(w);
    int x = 0, i = at, space = -1;

    for (;;) {
        char c = w->text[i];

        if (!c) { *end = *next = i; return; }
        if (c == '\n') { *end = i; *next = i + 1; return; }
        if (c == '\r' && w->text[i + 1] == '\n') {
            *end = i; *next = i + 2; return;
        }
        if (c == '\r') { *end = i; *next = i + 1; return; }

        /*
         * **THE SPACE IS REMEMBERED BEFORE THE WIDTH IS TESTED**, and
         * that order is the whole rule rather than a detail: the
         * character that overflows is very often the space AFTER a word
         * that fitted exactly, and a version testing the width first
         * breaks at the PREVIOUS space - so "xxx xxx" on a line seven
         * wide comes out as "xxx" with the rest pushed down. Measured
         * rather than reasoned about: the check below answered 1987 of
         * 2047 until this moved, and the four bits it lost were exactly
         * the four about a wrap at a space.
         */
        if (c == ' ') space = i;
        x += font_char_width(c);
        if (x > px && i > at) {
            if (space >= 0) { *end = space; *next = space + 1; }
            else            { *end = *next = i; }
            return;
        }
        i++;
    }
}

static int ed_line_count(struct window *w)
{
    int n = 1, i;

    if (!ed_is_ml(w)) return 1;

    if (ed_wraps(w)) {
        int at = 0, end, next;

        if (!w->text[0]) return 1;
        n = 0;
        while (w->text[at]) {
            ed_wrap_line(w, at, &end, &next);
            n++;
            if (next <= at) break;      /* cannot advance; see ed_wrap_px */
            at = next;
        }
        /* A text that ends in a break has one more, empty, line after
           it - which is where the caret goes when you press Enter at
           the end. */
        if (at > 0 && (w->text[at - 1] == '\n')) n++;
        return n ? n : 1;
    }

    for (i = 0; w->text[i]; i++)
        if (w->text[i] == '\n') n++;
    return n;
}

/* The index the line begins at. A line past the last one is the end of
   the text, which is what makes clicking below the text work. */
static int ed_line_start(struct window *w, int line)
{
    int i = 0, n = 0;

    if (!ed_is_ml(w) || line <= 0) return 0;

    if (ed_wraps(w)) {
        int at = 0, end, next;

        while (w->text[at] && n < line) {
            ed_wrap_line(w, at, &end, &next);
            if (next <= at) break;
            at = next;
            n++;
        }
        return at;
    }

    for (; w->text[i]; i++)
        if (w->text[i] == '\n' && ++n == line) return i + 1;
    return i;
}

/* And where it ends for the purpose of drawing: before the CR or the
   LF, whichever comes first - or before the wrap. */
static int ed_line_end(struct window *w, int line)
{
    int i = ed_line_start(w, line);

    if (!ed_is_ml(w)) return ed_len(w);

    if (ed_wraps(w)) {
        int end, next;

        if (!w->text[i]) return i;
        ed_wrap_line(w, i, &end, &next);
        return end;
    }

    while (w->text[i] && w->text[i] != '\n' && w->text[i] != '\r') i++;
    return i;
}

static int ed_line_of(struct window *w, int pos)
{
    int i, n = 0;

    if (!ed_is_ml(w)) return 0;

    if (ed_wraps(w)) {
        int at = 0, end, next, last;

        while (w->text[at] && at < pos) {
            ed_wrap_line(w, at, &end, &next);
            if (next <= at) break;
            if (next > pos) break;
            at = next;
            n++;
        }
        /*
         * **AND IT CANNOT BE PAST THE LAST LINE**, which is not
         * defensive tidiness: a text that exactly FILLS its line ends at
         * the same index the next line would start at, so the walk above
         * steps onto a line that does not exist and the caret is drawn a
         * row below the text. 16.49 found that by photographing a card
         * whose sentence happened to fit, and the clamp is against
         * `ed_line_count` rather than a rule of its own so that the two
         * cannot disagree about where the end is.
         */
        last = ed_line_count(w) - 1;
        return n > last ? last : n;
    }

    for (i = 0; i < pos && w->text[i]; i++)
        if (w->text[i] == '\n') n++;
    return n;
}

/* How many whole lines fit in the client area. At least one, because a
   control shorter than the font still shows the line the caret is on. */
static int ed_visible_lines(HWND h)
{
    RECT r;
    int n;

    GetClientRect(h, &r);
    n = (r.bottom - ED_MARGIN * 2) / FONT_HEIGHT;
    return n > 0 ? n : 1;
}

/* The selection, always low to high whichever way it was dragged. */
static void ed_sel(HWND h, int *lo, int *hi)
{
    int a = ed_get(h, EDW_ANCHOR), c = ed_get(h, EDW_CARET);

    *lo = a < c ? a : c;
    *hi = a < c ? c : a;
}

/*
 * How wide the first `n` characters are, in the form they are DRAWN. A
 * password field measures its asterisks rather than its text, and a
 * caret placed by the text's width would sit somewhere else entirely.
 */
static int ed_width(struct window *w, int from, int n, int password)
{
    int i, total = 0;

    if (n <= 0) return 0;

    if (password) return n * font_char_width('*');

    for (i = 0; i < n; i++) total += font_char_width(w->text[from + i]);
    return total;
}

/* Which character a click at client x lands on. */
/*
 * Where in the text a point is. For a single line this is what it
 * always was; for several, the y picks the line first and the x then
 * walks it - which is why both start from the same place rather than
 * being two functions.
 */
static int ed_hit(HWND h, struct window *w, int x, int y, int password)
{
    int ml = ed_is_ml(w);
    int line = 0, at, end, run;

    if (ml) {
        int top = ed_get(h, EDW_TOPLINE);
        int count = ed_line_count(w);

        line = top + (y - ED_MARGIN) / FONT_HEIGHT;
        if ((y - ED_MARGIN) < 0) line = top;
        if (line < 0) line = 0;
        if (line > count - 1) line = count - 1;
        at = ed_line_start(w, line);
        end = ed_line_end(w, line);
        run = ED_MARGIN - ed_get(h, EDW_LEFTPX);
    } else {
        at = ed_get(h, EDW_SCROLL);
        end = ed_len(w);
        run = ED_MARGIN;
    }

    while (at < end) {
        int cw = password ? font_char_width('*')
                          : font_char_width(w->text[at]);

        /*
         * Half a character in is where the caret moves to the other
         * side, which is what makes clicking "between" two letters land
         * where the eye expects.
         */
        if (x < run + cw / 2) break;
        run += cw;
        at++;
    }

    return at;
}

/* ------------------------------------------------------------------ */
/* Scrolling, and putting the caret where the text says it is          */
/* ------------------------------------------------------------------ */

/*
 * **THE SCROLL POSITION IS DERIVED, NOT REMEMBERED.** It is recomputed
 * from the caret and the width every time anything moves, so there is no
 * way for it to disagree with what is on screen - which is the failure a
 * separately-maintained scroll offset produces, and it looks like text
 * that drifts sideways as you type.
 *
 * A multi-line control keeps two of them and they work the same way: the
 * first visible LINE follows the caret's line, and the horizontal offset
 * follows the caret's x within that line. The horizontal one is in
 * PIXELS rather than characters, because a proportional font has no
 * column to count in and a scroll measured in average characters puts
 * the caret somewhere else on a line of capitals.
 */
static void ed_scroll_into_view(HWND h, struct window *w, int password)
{
    RECT r;
    int caret = ed_get(h, EDW_CARET);
    int avail;

    GetClientRect(h, &r);
    avail = r.right - ED_MARGIN * 2;
    if (avail < 1) avail = 1;

    if (ed_is_ml(w)) {
        int top = ed_get(h, EDW_TOPLINE);
        int line = ed_line_of(w, caret);
        int rows = ed_visible_lines(h);
        int count = ed_line_count(w);
        int left = ed_get(h, EDW_LEFTPX);
        int start = ed_line_start(w, line);
        int cx = ed_width(w, start, caret - start, password);

        if (top > count - 1) top = count - 1;
        if (line < top) top = line;
        if (line > top + rows - 1) top = line - rows + 1;
        if (top < 0) top = 0;
        ed_set(h, EDW_TOPLINE, top);

        if (cx - left < 0) left = cx;
        if (cx - left > avail) left = cx - avail;
        if (left < 0) left = 0;
        ed_set(h, EDW_LEFTPX, left);
        return;
    }

    {
        int scroll = ed_get(h, EDW_SCROLL);

        if (caret < scroll) scroll = caret;

        while (scroll < caret
               && ed_width(w, scroll, caret - scroll, password) > avail)
            scroll++;

        /*
         * And back the other way: after a deletion the text may now fit,
         * and an edit still scrolled left of its first character shows a
         * blank field with the text off to the right.
         */
        while (scroll > 0
               && ed_width(w, scroll - 1, ed_len(w) - scroll + 1, password)
                  <= avail)
            scroll--;

        ed_set(h, EDW_SCROLL, scroll);
    }
}

static void ed_place_caret(HWND h, struct window *w, int password)
{
    RECT r;
    int caret = ed_get(h, EDW_CARET);
    int x, y;

    if (GetFocus() != h) return;

    GetClientRect(h, &r);

    if (ed_is_ml(w)) {
        int line = ed_line_of(w, caret);
        int start = ed_line_start(w, line);

        x = ED_MARGIN - ed_get(h, EDW_LEFTPX)
          + ed_width(w, start, caret - start, password);
        y = ED_MARGIN + (line - ed_get(h, EDW_TOPLINE)) * FONT_HEIGHT;
    } else {
        int scroll = ed_get(h, EDW_SCROLL);

        x = ED_MARGIN + ed_width(w, scroll, caret - scroll, password);
        y = (r.bottom - FONT_HEIGHT) / 2;
        if (y < 0) y = 0;
    }

    SetCaretPos(x, y);
}

/*
 * **ONE PLACE LEFT OR RIGHT, WITH CRLF COUNTING AS ONE.** A DOS line
 * break is two characters and is one thing to the person pressing the
 * arrow: a caret that stopped between the CR and the LF would appear
 * not to move, and a Delete that removed one of them would leave the
 * other behind as a stray byte in the middle of the text.
 */
static int ed_step(struct window *w, int at, int dir)
{
    int len = ed_len(w);

    if (dir > 0) {
        if (at < len && w->text[at] == '\r' && w->text[at + 1] == '\n')
            return at + 2;
        return at + 1;
    }

    if (at >= 2 && w->text[at - 2] == '\r' && w->text[at - 1] == '\n')
        return at - 2;
    return at - 1;
}

/*
 * Up or down `by` lines, keeping the caret at the same x. Measuring the
 * x and searching for it is the only way that is right in a
 * proportional font - see the note at the call site.
 */
static int ed_vertical(HWND h, struct window *w, int at, int by,
                       int password)
{
    int line = ed_line_of(w, at);
    int start = ed_line_start(w, line);
    int want = ed_width(w, start, at - start, password);
    int to = line + by;
    int count = ed_line_count(w);
    int p, end, run = 0;

    (void)h;

    if (to < 0) to = 0;
    if (to > count - 1) to = count - 1;
    if (to == line) return at;

    p = ed_line_start(w, to);
    end = ed_line_end(w, to);

    while (p < end) {
        int cw = password ? font_char_width('*') : font_char_width(w->text[p]);

        if (run + cw / 2 > want) break;
        run += cw;
        p++;
    }
    return p;
}

/* ------------------------------------------------------------------ */
/* Changing the text                                                   */
/* ------------------------------------------------------------------ */

static void ed_notify(HWND h, struct window *w, int code)
{
    if (!w || !w->parent) return;
    SendMessage(w->parent, WM_COMMAND,
                (WPARAM)GetWindowWord(h, GWW_ID),
                (LPARAM)MAKELONG(h, code));
}

static void ed_changed(HWND h, struct window *w, int password)
{
    ed_set(h, EDW_FLAGS, ed_get(h, EDW_FLAGS) | EDF_MODIFIED);
    ed_scroll_into_view(h, w, password);
    InvalidateRect(h, NULL, 0);
    ed_place_caret(h, w, password);
    ed_notify(h, w, EN_CHANGE);
}

/*
 * Replace the selection with `s`. Everything that changes the text goes
 * through here - typing, deleting, EM_REPLACESEL - so the caret, the
 * selection and the limit are handled once rather than at each caller.
 */
/*
 * **ONE LEVEL OF UNDO, WHICH IS WHAT 3.x HAD**, and one record rather
 * than one per control.
 *
 * In Windows each edit control carries its own, and a fixed table of
 * them would be the ninth countdown in this file's history - 16.14's
 * local heaps, 16.15's menus, 16.17's scroll state and the rest. A
 * single record naming the control it belongs to costs nothing and
 * is honest: `EM_CANUNDO` on any other control answers FALSE, which
 * is a true statement about what can be undone rather than a promise
 * that cannot be kept. Nobody types in two controls at once.
 *
 * What is recorded is what `ed_replace` is about to do: where, the
 * text it removes, and how much it inserts. Undoing is the same
 * operation with the two swapped, which is why undo is itself
 * undoable - redo for free, and what 3.x's Notepad did.
 */
static HWND  g_undo_for;
static char *g_undo_text;           /* what was removed */
static int   g_undo_at;             /* where it was removed from */
static int   g_undo_added;          /* how much went in instead */

static void ed_undo_forget(void)
{
    if (g_undo_text) kfree(g_undo_text);
    g_undo_text = NULL;
    g_undo_for = 0;
    g_undo_at = g_undo_added = 0;
}

void ed_window_gone(HWND h)
{
    if (h && h == g_undo_for) ed_undo_forget();
}

/* Remember the [lo,hi) about to be replaced by `add` characters. */
static void ed_undo_note(HWND h, struct window *w, int lo, int hi, int add)
{
    int n = hi - lo, i;

    ed_undo_forget();
    if (n < 0) n = 0;
    g_undo_text = (char *)kalloc((size_t)n + 1);
    if (!g_undo_text) return;       /* no undo rather than a wrong one */
    for (i = 0; i < n; i++) g_undo_text[i] = w->text[lo + i];
    g_undo_text[n] = '\0';
    g_undo_for = h;
    g_undo_at = lo;
    g_undo_added = add;
}

static void ed_replace(HWND h, struct window *w, const char *s, int password)
{
    int lo, hi, len = ed_len(w);
    int add = 0, room, i;
    int limit;

    if (!w) return;
    if (ed_readonly(h, w)) return;

    ed_sel(h, &lo, &hi);
    if (lo > len) lo = len;
    if (hi > len) hi = len;

    while (s && s[add]) add++;

    /*
     * **A MULTI-LINE CONTROL GROWS TO HOLD WHAT IT IS GIVEN.** Its text
     * is a FILE, and no allocation chosen here is right for both a
     * caption and NOTEPAD's buffer - so the window's text is
     * reallocated, which is what win_set_text is for.
     *
     * **THE CEILING IS 32000 AND IT IS THE WINDOW WORDS' DOING**: the
     * caret, the anchor and every EM_ position are sixteen bits, which
     * is what Win16 made them, so a longer text has places in it this
     * control could not name. A refusal at the limit with EN_MAXTEXT is
     * what a program of the era handled; silently keeping half a file
     * is not.
     */
    if (ed_is_ml(w) && len - (hi - lo) + add + 1 > w->text_max) {
        int want = len - (hi - lo) + add + 1;

        if (want < w->text_max * 2) want = w->text_max * 2;
        if (want > ED_MAX_ML) want = ED_MAX_ML;
        win_grow_text(w, want);
    }

    limit = (ed_is_ml(w) ? w->text_max : (int)WIN_TEXT_MIN) - 1;
    if (limit > ED_MAX_ML - 1) limit = ED_MAX_ML - 1;

    room = limit - (len - (hi - lo));
    if (add > room) {
        /*
         * **EN_MAXTEXT IS THE ANSWER, NOT A BEEP.** A program that cares
         * - one validating a field - is told, and one that does not is
         * unaffected. Truncating silently is what makes a field look
         * like it accepted something it did not.
         */
        add = room > 0 ? room : 0;
        ed_notify(h, w, EN_MAXTEXT);
    }

    /*
     * **AFTER THE CLAMP AND BEFORE THE TEXT MOVES**, which is the only
     * point where both halves are true: `add` is what will actually go
     * in rather than what was asked for, and the old text is still
     * there to be copied out. Recording it at the top of the function
     * would remember an insertion that EN_MAXTEXT then refused.
     */
    ed_undo_note(h, w, lo, hi, add);

    /* Close the gap, then open one the right size. Backwards when the
       text grows, or a move overwrites what it has not read yet. */
    if (add > hi - lo) {
        for (i = len; i >= hi; i--)
            w->text[i + add - (hi - lo)] = w->text[i];
    } else {
        for (i = hi; i <= len; i++)
            w->text[i + add - (hi - lo)] = w->text[i];
    }

    for (i = 0; i < add; i++) w->text[lo + i] = s[i];

    ed_set(h, EDW_CARET, lo + add);
    ed_set(h, EDW_ANCHOR, lo + add);
    ed_changed(h, w, password);
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

static void ed_paint(HWND h, HDC hdc, struct window *w, int password)
{
    RECT r;
    int lo, hi, line, first, last;
    int focused = (GetFocus() == h);
    /*
     * **A READ-ONLY EDIT IS WHITE, AS EVERY 3.1 EDIT WAS.** The grey field
     * for ES_READONLY is Windows 95's, and it went in here in 16.9
     * unmeasured - the sixth grey-for-white substitution this project has
     * had. 3.1's edit control asked for the window colour whatever its
     * style; only a DISABLED one greys, and then its text alone.
     */
    int grey = w && (w->style & WS_DISABLED);
    int ml = ed_is_ml(w);
    char shown[2];

    /*
     * Recomputed here as well as on every change, because the text may
     * have been replaced from outside - see ed_clamp.
     */
    ed_scroll_into_view(h, w, password);

    GetClientRect(h, &r);

    {
        HBRUSH b = CreateSolidBrush(CR_WINDOW);

        if (b) { FillRect(hdc, &r, b); DeleteObject(b); }
    }

    ed_sel(h, &lo, &hi);
    if (!focused) lo = hi = 0;          /* no selection without the focus */

    SetBkMode(hdc, OPAQUE);
    shown[1] = 0;

    first = ml ? ed_get(h, EDW_TOPLINE) : 0;
    last = ml ? first + ed_visible_lines(h) : 0;
    if (ml && last > ed_line_count(w) - 1) last = ed_line_count(w) - 1;

    /*
     * Drawn a character at a time rather than as runs. It is slower and
     * it is right: the selection can start and end anywhere, a password
     * shows an asterisk for whatever is there, and one loop that handles
     * both cannot disagree with the measurement `ed_width` does.
     */
    for (line = first; line <= last; line++) {
        int from = ml ? ed_line_start(w, line) : ed_get(h, EDW_SCROLL);
        int to   = ml ? ed_line_end(w, line)   : ed_len(w);
        int x, y, i;

        if (ml) {
            x = ED_MARGIN - ed_get(h, EDW_LEFTPX);
            y = ED_MARGIN + (line - first) * FONT_HEIGHT;
        } else {
            x = ED_MARGIN;
            y = (r.bottom - FONT_HEIGHT) / 2;
            if (y < 0) y = 0;
        }

        for (i = from; i < to; i++) {
            int selected = (i >= lo && i < hi);
            int cw;

            shown[0] = password ? '*' : w->text[i];
            cw = font_char_width(shown[0]);

            if (x >= r.right - ED_MARGIN) break;

            /* Off the left edge of a scrolled line: measured, not
               drawn, or the text creeps right as it scrolls. */
            if (x + cw > ED_MARGIN) {
                SetBkColor(hdc, selected ? CR_SEL : CR_WINDOW);
                SetTextColor(hdc, selected ? CR_SELTEXT
                                           : (grey ? CR_GREYTEXT : CR_TEXT));
                TextOut(hdc, x, y, shown, 1);
            }
            x += cw;
        }

        /*
         * **A SELECTION THAT SPANS A LINE BREAK COVERS THE BREAK**, so
         * the end of a selected line is filled rather than left white -
         * which is what says the newline is inside the selection and is
         * what every editor of the era drew.
         */
        if (ml && hi > to && lo <= to && x < r.right - ED_MARGIN) {
            RECT tail;
            HBRUSH b = CreateSolidBrush(CR_SEL);

            tail.left = (int16_t)(x < ED_MARGIN ? ED_MARGIN : x);
            tail.top = (int16_t)y;
            tail.right = (int16_t)(tail.left + font_char_width(' '));
            tail.bottom = (int16_t)(y + FONT_HEIGHT);
            if (b) { FillRect(hdc, &tail, b); DeleteObject(b); }
        }
    }
}

/* ------------------------------------------------------------------ */
/* The procedure                                                       */
/* ------------------------------------------------------------------ */

static void ed_move_caret(HWND h, struct window *w, int to, int extend,
                          int password)
{
    int len = ed_len(w);

    if (to < 0) to = 0;
    if (to > len) to = len;

    ed_set(h, EDW_CARET, to);
    if (!extend) ed_set(h, EDW_ANCHOR, to);

    ed_scroll_into_view(h, w, password);
    InvalidateRect(h, NULL, 0);
    ed_place_caret(h, w, password);
}

static LRESULT edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct window *w = win_get(hwnd);
    int password = w && (w->style & ES_PASSWORD);

    ed_clamp(hwnd, w);

    switch (msg) {
    case WM_CREATE:
        if (w && (w->style & ES_READONLY))
            ed_set(hwnd, EDW_FLAGS, EDF_READONLY);
        /*
         * **WORD WRAP WAS THE ONE THING A MULTI-LINE CONTROL HERE DID
         * NOT DO**, and 16.49 did it: a control WITHOUT ES_AUTOHSCROLL
         * asks for its lines to be broken to the width of the window,
         * which is what `ed_wraps` and the four line functions answer
         * now. NOTEPAD sets ES_AUTOHSCROLL, which is Word Wrap switched
         * off, so both shapes are here.
         *
         * It is still SAID, because which of the two a control got is
         * worth knowing from the log rather than from the screen - and
         * because the one that wraps is a path only CARDFILE takes.
         */
        if (ed_wraps(w)
            && !(ed_get(hwnd, EDW_FLAGS) & EDF_TOLDYOU)) {
            ed_set(hwnd, EDW_FLAGS,
                   ed_get(hwnd, EDW_FLAGS) | EDF_TOLDYOU);
            kprintf("usr: EDIT %d wraps its lines to the window\n",
                    (int)GetWindowWord(hwnd, GWW_ID));
        }
        return 0;

    case WM_GETDLGCODE:
        /*
         * **WITHOUT THIS A DIALOG EATS EVERY KEYSTROKE.** It is how a
         * control says which keys are its own, and an edit wants the
         * characters and the arrows. It does NOT want Tab, Enter or
         * Escape, which is what leaves them to the dialog.
         *
         * **A MULTI-LINE CONTROL WANTS RETURN AS WELL**, because in one
         * it is a line break rather than the default button - which is
         * the whole reason DLGC_WANTALLKEYS exists and is why a dialog
         * with a multi-line field does not close when somebody presses
         * Enter in it.
         */
        if (ed_is_ml(w))
            return DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_HASSETSEL
                 | DLGC_WANTALLKEYS;
        return DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_HASSETSEL;

    case WM_SETFOCUS:
        CreateCaret(hwnd, 0, 1, FONT_HEIGHT);
        ed_place_caret(hwnd, w, password);
        ShowCaret(hwnd);
        InvalidateRect(hwnd, NULL, 0);
        ed_notify(hwnd, w, EN_SETFOCUS);
        return 0;

    case WM_KILLFOCUS:
        DestroyCaret();
        /* The selection stops being drawn, so the field has to repaint -
           otherwise it keeps a navy block nobody can remove. */
        InvalidateRect(hwnd, NULL, 0);
        ed_notify(hwnd, w, EN_KILLFOCUS);

        /*
         * **AN EDIT THAT IS PART OF A COMBO BOX PASSES ITS LOSS OF FOCUS
         * TO THE COMBO**, which is how the combo learns that the user has
         * gone elsewhere: the combo's own WM_KILLFOCUS asks whether the
         * window now holding the focus is one of its children and, if
         * not, closes up and tells its parent CBN_KILLFOCUS. The mark is
         * ES_COMBO, 0x200, a style bit the 3.1 SDK leaves unnamed - and
         * Excel 5, whose toolbar boxes are a combo box of its own built
         * the same way, puts it on their edit fields. Without it the
         * toolbar was never told, Excel stayed in its "editing a toolbar
         * box" mode, and every key typed afterwards went to the size box.
         */
        if ((w->style & ES_COMBO) && w->parent && (HWND)wp != w->parent)
            SendMessage(w->parent, WM_KILLFOCUS, wp, 0);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        ed_paint(hwnd, hdc, w, password);
        EndPaint(hwnd, &ps);
        ed_place_caret(hwnd, w, password);
        return 0;
    }

    case WM_CHAR: {
        char s[2];

        if (!w) return 0;

        if (wp == '\b') {
            int lo, hi;

            ed_sel(hwnd, &lo, &hi);
            if (lo == hi && lo > 0)
                ed_set(hwnd, EDW_ANCHOR, ed_step(w, lo, -1));
            ed_replace(hwnd, w, "", password);
            return 0;
        }

        /*
         * **RETURN IN A MULTI-LINE CONTROL IS A LINE BREAK, AND THE
         * BREAK IS CRLF.** That is what the control gives back to a
         * program that reads its text and saves it, so a file written
         * from here is a DOS text file rather than something only this
         * system can read. Splitting on the LF and never drawing the CR
         * is the other half of the same decision - see ed_line_end.
         */
        if (wp == '\r' && ed_is_ml(w)) {
            ed_replace(hwnd, w, "\r\n", password);
            return 0;
        }

        /* Tab, Return and Escape belong to the dialog, and arrive here
           only when there is no dialog to take them. */
        if (wp < ' ' || wp > 0x7E) return 0;

        s[0] = (char)wp;
        if (w->style & ES_UPPERCASE && s[0] >= 'a' && s[0] <= 'z')
            s[0] = (char)(s[0] - 'a' + 'A');
        if (w->style & ES_LOWERCASE && s[0] >= 'A' && s[0] <= 'Z')
            s[0] = (char)(s[0] - 'A' + 'a');
        s[1] = 0;

        ed_replace(hwnd, w, s, password);
        return 0;
    }

    case WM_KEYDOWN: {
        /*
         * **THE SHIFT STATE IS THE LIVE ONE, NOT THE ONE THE MESSAGE WAS
         * SENT WITH.** Windows recorded it per message, which is the
         * difference between GetKeyState and GetAsyncKeyState; there is
         * only the second here. It matters for a program replaying
         * messages faster than they were typed, and for nothing anybody
         * does with a keyboard.
         */
        int extend = ps2_key_down(VK_SHIFT);
        int caret = ed_get(hwnd, EDW_CARET);
        int lo, hi;

        if (!w) return 0;

        switch (wp) {
        case VK_LEFT:
            ed_move_caret(hwnd, w, ed_step(w, caret, -1), extend, password);
            return 0;
        case VK_RIGHT:
            ed_move_caret(hwnd, w, ed_step(w, caret, 1), extend, password);
            return 0;

        /*
         * **UP AND DOWN KEEP THE COLUMN, NOT THE INDEX.** Moving by a
         * line's length would land somewhere different on every line,
         * and moving by a fixed number of characters is the same
         * mistake in a proportional font - so the caret's x is measured
         * and the nearest character on the other line is found at that
         * x. It is what the eye expects and what every editor does.
         */
        case VK_UP:
        case VK_DOWN:
            if (!ed_is_ml(w)) return 0;
            ed_move_caret(hwnd, w,
                          ed_vertical(hwnd, w, caret,
                                      wp == VK_UP ? -1 : 1, password),
                          extend, password);
            return 0;

        case VK_PRIOR:
        case VK_NEXT:
            if (!ed_is_ml(w)) return 0;
            ed_move_caret(hwnd, w,
                          ed_vertical(hwnd, w, caret,
                                      (wp == VK_PRIOR ? -1 : 1)
                                      * ed_visible_lines(hwnd), password),
                          extend, password);
            return 0;

        case VK_HOME:
            ed_move_caret(hwnd, w,
                          ed_is_ml(w)
                          ? ed_line_start(w, ed_line_of(w, caret)) : 0,
                          extend, password);
            return 0;
        case VK_END:
            ed_move_caret(hwnd, w,
                          ed_is_ml(w)
                          ? ed_line_end(w, ed_line_of(w, caret)) : ed_len(w),
                          extend, password);
            return 0;

        case VK_DELETE:
            ed_sel(hwnd, &lo, &hi);
            if (lo == hi && lo < ed_len(w))
                ed_set(hwnd, EDW_ANCHOR, ed_step(w, lo, 1));
            ed_replace(hwnd, w, "", password);
            return 0;
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int at;

        if (!w) return 0;
        SetFocus(hwnd);
        at = ed_hit(hwnd, w, (int)(int16_t)LOWORD(lp),
                       (int)(int16_t)HIWORD(lp), password);
        ed_set(hwnd, EDW_ANCHOR, at);
        SetCapture(hwnd);
        ed_move_caret(hwnd, w, at, 1, password);
        return 0;
    }

    case WM_MOUSEMOVE:
        if (w && GetCapture() == hwnd) {
            int at = ed_hit(hwnd, w, (int)(int16_t)LOWORD(lp),
                       (int)(int16_t)HIWORD(lp), password);

            ed_move_caret(hwnd, w, at, 1, password);
        }
        return 0;

    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;

    /* ---- the EM_ family -------------------------------------- */

    case EM_GETSEL: {
        int lo, hi;

        ed_sel(hwnd, &lo, &hi);
        return (LRESULT)MAKELONG(lo, hi);
    }

    case EM_SETSEL: {
        /*
         * lParam carries both ends, and **a start of -1 means "no
         * selection"** while an end of -1 means "to the end" - two
         * different meanings for the same value in the same argument,
         * which is the SDK's and not a mistake here.
         */
        int lo = (int)(int16_t)LOWORD(lp);
        int hi = (int)(int16_t)HIWORD(lp);
        int len = ed_len(w);

        if (lo < 0) { lo = len; hi = len; }
        if (hi < 0 || hi > len) hi = len;
        if (lo > len) lo = len;
        if (hi < lo) hi = lo;

        ed_set(hwnd, EDW_ANCHOR, lo);
        ed_move_caret(hwnd, w, hi, 1, password);
        return TRUE;
    }

    case EM_REPLACESEL:
        /*
         * **lParam IS A FAR POINTER, NOT A FLAT ONE.** An LPARAM is
         * thirty-two bits and a pointer here is sixty-four, so what
         * crosses a message is selector and offset - squeezing a flat
         * pointer through is the bug milestone 10 had to undo in three
         * places, and this is where it would have come back.
         *

         * **A POINTER IN AN lParam IS selector:offset, AND seg_pointer
         * TAKES A FLAT ADDRESS.** The two are different conversions and
         * `w16_ptr` is the one that starts from a far pointer - it looks
         * the selector up in the LDT first. Handing it to `seg_pointer`
         * instead reads whatever is at 0x004F0123 when the program meant
         * offset 0x0123 in selector 0x004F, which is a plausible address
         * in somebody else's memory rather than a refusal.
         */
        ed_replace(hwnd, w, (const char *)w16_ptr((DWORD)lp), password);
        return 0;

    /*
     * **THE FOUR CLIPBOARD MESSAGES, AND NOTEPAD'S EDIT MENU IS LITERALLY
     * THESE NUMBERS.** Measured in 17.2 out of NOTEPAD.EXE's own menu
     * resource: its Cut, Copy, Paste and Delete items carry ids 768,
     * 769, 770 and 771, which ARE WM_CUT, WM_COPY, WM_PASTE and
     * WM_CLEAR. So a program of the era did not implement them - it
     * forwarded the id to the control as a message and the control did
     * the work. A kernel whose EDIT ignores them gives every such
     * program an Edit menu that silently does nothing, which is what
     * this one did.
     *
     * **WHAT GOES ON THE CLIPBOARD IS A WIN16 GLOBAL BLOCK**, because
     * that is what a HANDLE16 in the clipboard table means and what
     * any 16-bit program pasting from it will lock. The memory belongs
     * to the system once it is there, which 16.10 settled.
     */
    case WM_COPY:
    case WM_CUT: {
        int lo, hi, i;
        WORD hmem;
        char *p;

        ed_sel(hwnd, &lo, &hi);
        if (hi <= lo) return 0;                 /* nothing selected */
        if (!OpenClipboard(hwnd)) return 0;
        EmptyClipboard();

        /*
         * Flags of zero - a fixed block. 16.5 settled that a global
         * handle here IS its selector, so moveable buys nothing and
         * the clipboard holds the handle rather than a pointer into
         * it. And **w16_ptr, not seg_pointer**: GlobalLock answers a
         * FAR pointer and the two conversions start from different
         * things, which is the trap EM_REPLACESEL records ten lines
         * below.
         */
        hmem = W16GlobalAlloc(0, (DWORD)(hi - lo + 1));
        p = hmem ? (char *)w16_ptr(W16GlobalLock(hmem)) : NULL;
        if (p) {
            for (i = lo; i < hi; i++) p[i - lo] = w->text[i];
            p[hi - lo] = '\0';
            SetClipboardData(CF_TEXT, hmem);
        } else if (hmem) {
            W16GlobalFree(hmem);
        }
        CloseClipboard();

        if (msg == WM_CUT) ed_replace(hwnd, w, "", password);
        return 0;
    }

    case WM_CLEAR: {
        int lo, hi;

        ed_sel(hwnd, &lo, &hi);
        if (hi > lo) ed_replace(hwnd, w, "", password);
        return 0;
    }

    case WM_PASTE: {
        WORD hmem;
        const char *p;

        if (!OpenClipboard(hwnd)) return 0;
        hmem = GetClipboardData(CF_TEXT);
        p = hmem ? (const char *)w16_ptr(W16GlobalLock(hmem)) : NULL;
        /*
         * Replaced while the clipboard is OPEN, which is safe because
         * nothing here can run between the two - a Win16 task is never
         * preempted and this is the kernel's own control. The copy is
         * made by ed_replace before CloseClipboard can matter.
         */
        if (p) ed_replace(hwnd, w, p, password);
        CloseClipboard();
        return 0;
    }

    /*
     * Undo, and **undoing an undo is a redo**, which costs nothing
     * because the record is symmetric: `ed_replace` notes what it is
     * about to do, so the undo's own replacement overwrites the record
     * with the reverse of itself.
     */
    case EM_CANUNDO:
        return (hwnd == g_undo_for && g_undo_text) ? TRUE : FALSE;

    case EM_EMPTYUNDOBUFFER:
        if (hwnd == g_undo_for) ed_undo_forget();
        return 0;

    case EM_UNDO: {
        char *was;
        int at, added;

        if (hwnd != g_undo_for || !g_undo_text) return FALSE;
        if (ed_readonly(hwnd, w)) return FALSE;

        /* Take the record before ed_replace writes a new one over it. */
        was = g_undo_text;
        at = g_undo_at;
        added = g_undo_added;
        g_undo_text = NULL;
        ed_undo_forget();

        ed_set(hwnd, EDW_ANCHOR, at);
        ed_set(hwnd, EDW_CARET, at + added);
        ed_replace(hwnd, w, was, password);
        kfree(was);
        return TRUE;
    }

    case EM_GETMODIFY:
        return (LRESULT)((ed_get(hwnd, EDW_FLAGS) & EDF_MODIFIED) ? 1 : 0);

    case EM_SETMODIFY:
        ed_set(hwnd, EDW_FLAGS,
               wp ? (ed_get(hwnd, EDW_FLAGS) | EDF_MODIFIED)
                  : (ed_get(hwnd, EDW_FLAGS) & ~EDF_MODIFIED));
        return 0;

    case EM_SETREADONLY:
        ed_set(hwnd, EDW_FLAGS,
               wp ? (ed_get(hwnd, EDW_FLAGS) | EDF_READONLY)
                  : (ed_get(hwnd, EDW_FLAGS) & ~EDF_READONLY));
        InvalidateRect(hwnd, NULL, 0);
        return TRUE;

    case EM_LIMITTEXT:
        /*
         * Accepted and not enforced, because the real limit is the
         * window's own text buffer and it is smaller than anything a
         * program would set. Enforcing a larger one would be a promise
         * this cannot keep; see EN_MAXTEXT in ed_replace, which is what
         * a caller actually finds out from.
         */
        return 0;

    /* ---- the line messages, milestone 16.20 ------------------------- */

    case EM_GETLINECOUNT:
        return (LRESULT)ed_line_count(w);

    /*
     * **MINUS ONE MEANS THE LINE THE CARET IS ON**, which is how a
     * program asks about "here" without first asking where here is.
     * Both of these take it and it is the commonest way they are used.
     */
    case EM_LINEINDEX: {
        int line = (int)(int16_t)wp;

        if (line < 0) line = ed_line_of(w, ed_get(hwnd, EDW_CARET));
        if (line >= ed_line_count(w)) return (LRESULT)-1;
        return (LRESULT)ed_line_start(w, line);
    }

    case EM_LINELENGTH: {
        int at = (int)(int16_t)wp;
        int line;

        if (!ed_is_ml(w)) return (LRESULT)ed_len(w);
        line = at < 0 ? ed_line_of(w, ed_get(hwnd, EDW_CARET))
                      : ed_line_of(w, at);
        return (LRESULT)(ed_line_end(w, line) - ed_line_start(w, line));
    }

    case EM_LINEFROMCHAR: {
        int at = (int)(int16_t)wp;

        if (at < 0) at = ed_get(hwnd, EDW_CARET);
        return (LRESULT)ed_line_of(w, at);
    }

    case EM_GETFIRSTVISIBLELINE:
        return (LRESULT)(ed_is_ml(w) ? ed_get(hwnd, EDW_TOPLINE) : 0);

    /*
     * **THE FIRST WORD OF THE BUFFER IS HOW MUCH ROOM THERE IS.** That
     * is the one thing about EM_GETLINE nobody guesses right: the
     * caller does not pass a length, it writes one into the first two
     * bytes of the buffer it hands over, and what comes back is not
     * NUL-terminated. A version that terminated it would write one byte
     * past a full buffer, every time.
     */
    case EM_GETLINE: {
        char *buf = (char *)w16_ptr((DWORD)lp);
        int line = (int)(int16_t)wp;
        int from, to, room, i;

        if (!buf) return 0;
        if (line < 0) line = ed_line_of(w, ed_get(hwnd, EDW_CARET));
        if (line >= ed_line_count(w)) return 0;

        room = (int)((unsigned char)buf[0] | ((unsigned char)buf[1] << 8));
        from = ed_line_start(w, line);
        to = ed_line_end(w, line);

        for (i = 0; i < to - from && i < room; i++) buf[i] = w->text[from + i];
        return (LRESULT)i;
    }

    case EM_LINESCROLL: {
        int by = (int)(int16_t)lp;          /* lines; the LOWORD is chars */
        int top = ed_get(hwnd, EDW_TOPLINE) + by;
        int count = ed_line_count(w);

        if (!ed_is_ml(w)) return 0;
        if (top > count - 1) top = count - 1;
        if (top < 0) top = 0;
        ed_set(hwnd, EDW_TOPLINE, top);
        InvalidateRect(hwnd, NULL, 0);
        ed_place_caret(hwnd, w, password);
        return (LRESULT)1;
    }

    /*
     * **THE BUFFER IS NOT IN A LOCAL HEAP A PROGRAM CAN REACH**, so
     * these answer nothing and say so. In Windows the text of an edit
     * control lived in USER's own data segment, and EM_GETHANDLE was
     * only meaningful for a dialog created with DS_LOCALEDIT - where
     * the buffer was moved into the APPLICATION's heap so that it could
     * be handed back. Here the text is a window's text, in kernel
     * memory a 16-bit program has no selector for.
     *
     * NOTEPAD.EXE asks this during its own startup and carries on
     * without it, which is what a zero is for.
     */
    /*
     * **THE HANDLE HAS TO BE ONE THE PROGRAM CAN LOCK**, which is the
     * whole of what these two are for and why they cannot be answered
     * with a pointer into kernel memory: a local handle is an offset
     * into whichever segment DS names, so the block lives in the
     * PROGRAM's own automatic data segment. See w16_local_dup.
     *
     * NOTEPAD.EXE is what asks. Its File Open reads a file into a block
     * of its own and hands it over with EM_SETHANDLE; its File Save
     * asks for one with EM_GETHANDLE and writes what is in it.
     *
     * **A FRESH COPY EACH TIME, RATHER THAN THE CONTROL'S OWN BUFFER.**
     * Windows handed over the real thing and the program was expected
     * to give it back; here the text belongs to the window - 16.9's rule,
     * and what makes GetDlgItemText work on any control - so what a
     * program gets is a snapshot of it. The difference is visible only
     * to a program that keeps the handle and expects later typing to
     * appear in it, which is a thing the documentation told nobody to
     * do.
     */
    case EM_GETHANDLE:
        return (LRESULT)w16_local_dup(w->text, ed_len(w));

    case EM_SETHANDLE: {
        const char *s = w16_local_ptr((WORD)wp);

        if (!s) return 0;
        win_set_text(w, s);
        ed_set(hwnd, EDW_CARET, 0);
        ed_set(hwnd, EDW_ANCHOR, 0);
        ed_set(hwnd, EDW_TOPLINE, 0);
        ed_set(hwnd, EDW_LEFTPX, 0);
        ed_set(hwnd, EDW_SCROLL, 0);
        InvalidateRect(hwnd, NULL, 1);
        ed_place_caret(hwnd, w, password);
        return 0;
    }

    /* Accepted and ignored: there is one font at one size, so a tab
       stop in dialog units is the same for every caller. */
    case EM_SETTABSTOPS:
        return 1;

    /*
     * **THE FORMATTING RECTANGLE IS HOW A PROGRAM MEASURES TEXT WITH AN
     * EDIT CONTROL**, and PowerPoint 4 does exactly that: it makes a
     * hidden word-wrapping EDIT the width of a label, puts the label's
     * text in it, and sizes the label from EM_GETRECT and the line
     * count. Refused, the RECT kept whatever was on its stack and the
     * Welcome dialog came out 31460 pixels tall. It is the client area
     * inset by the margin every line here is drawn at.
     */
    case EM_GETRECT: {
        RECT *out = (RECT *)w16_ptr((DWORD)lp);

        if (!out) return 0;
        out->left   = (int16_t)ED_MARGIN;
        out->top    = (int16_t)ED_MARGIN;
        out->right  = (int16_t)(w->client.right - w->client.left - ED_MARGIN);
        out->bottom = (int16_t)(w->client.bottom - w->client.top - ED_MARGIN);
        if (out->right < out->left) out->right = out->left;
        if (out->bottom < out->top) out->bottom = out->top;
        return 0;
    }

    /* A rectangle of the caller's own is accepted and not honoured: the
       lines here are laid out against the client area, and nothing that
       runs here sets one that differs from it by more than a margin. */
    case EM_SETRECT:
    case EM_SETRECTNP:
        return 0;
    }

    /*
     * **NAME WHAT A PROGRAM ASKED THIS CONTROL FOR AND DID NOT GET.**
     * An EM_ message it does not know is a feature the caller is using
     * and will not see the effect of, which is the one thing a silence
     * here cannot say - the sysname.c idiom, on a control rather than a
     * system call. Said once per message number.
     */
    if (msg >= 0x0400 && msg < 0x0440) {
        static uint8_t told[0x40];
        int i = (int)(msg - 0x0400);

        if (!told[i]) {
            told[i] = 1;
            kprintf("usr: EDIT asked EM_%d, which is not here\n", i);
        }
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------ */

void edit_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = edit_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 12;      /* caret, anchor, scroll, flags,
                                   and the two a multi-line
                                   control scrolls with */
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    /*
     * **AN EDIT CONTROL SHOWS AN I-BEAM**, which 3.x did and which this
     * could not until 16.47 drew one: the shape is 7 by 17 and every
     * pixel of it INVERTS, so it is the one cursor that stays visible
     * over black text and white paper alike. That is a property of the
     * artwork rather than of this class, and it is why the third pixel
     * state 16.27 kept on an argument matters here.
     *
     * It is the CLASS's rather than something WM_SETCURSOR special-cases,
     * because that is the route 16.34 found every shipped application
     * uses - PBRUSH names its cursors between two RegisterClass calls
     * and calls SetCursor not once.
     */
    wc.hCursor       = cursor_predefined(IDC_IBEAM);
    wc.hbrBackground = 0;       /* WM_PAINT fills it; see ed_paint */
    wc.lpszMenuName  = 0;
    wc.lpszClassName = "Edit";
    RegisterClass(&wc);
}

/*
 * **WORD WRAP, CHECKED ON PAPER.** Where a line breaks is arithmetic
 * over a buffer and a width, and the four functions above read nothing
 * but the window - so a `struct window` on the stack with a text pointer
 * and a client rectangle is the whole fixture, which is what
 * `wm_size_selftest` does with `frame_hit`.
 *
 * **THE WIDTH IS SET IN CHARACTERS RATHER THAN PIXELS**, because the
 * font is proportional and 'x' is the only thing that makes the sums
 * independent of it: a line of seven 'x' is seven times one width, and
 * every expected break below is a character index somebody can count.
 * A check written against a pixel number would be measuring the font.
 *
 * Twelve bits, 4095 when every one holds.
 */
void ed_wrap_selftest(void)
{
    struct window w;
    int score = 0, cw = font_char_width('x'), sp = font_char_width(' ');
    int end, next;

    /*
     * **THE WIDTH IS SET PER CASE, FROM THE STRING IT HAS TO FIT**, and
     * that is what keeps every expected break a number somebody can
     * count. The first version used one width of seven 'x' for all of
     * them and lost four bits, because A SPACE IS NOT THE WIDTH OF AN
     * 'x': "xxx xxx" is six letters and a space rather than seven
     * letters, so a width in 'x' alone is a width that measures the
     * font. Each fixture below names the string that defines it.
     */
    w.style = ES_MULTILINE;
    w.client.left = 0;
    w.client.top = 0;
    w.client.bottom = 200;
    w.client.right = (int16_t)(cw * 6 + sp + ED_MARGIN * 2);

    /* 1. A control with ES_AUTOHSCROLL does NOT wrap, which is Word
          Wrap switched off and is what NOTEPAD asks for. */
    w.style = ES_MULTILINE | ES_AUTOHSCROLL;
    w.text = (char *)"xxxxxxxxxxxxxxxxxxxx";
    if (!ed_wraps(&w) && ed_line_count(&w) == 1) score |= 1 << 0;

    w.style = ES_MULTILINE;
    if (ed_wraps(&w)) score |= 1 << 1;

    /*
     * 2-5. **A WRAP AT A SPACE CONSUMES THE SPACE.** "xxx xxx xxx xxx"
     *      is four words of three at indices 0,4,8,12, and with seven
     *      characters to a line it breaks at the space at 7 - so the
     *      first line is [0,7) and the second starts at 8, which is
     *      what stops a wrapped line beginning with a blank.
     */
    w.text = (char *)"xxx xxx xxx xxx";   /* fits "xxx xxx" exactly */
    ed_wrap_line(&w, 0, &end, &next);
    if (end == 7 && next == 8) score |= 1 << 2;
    if (ed_line_count(&w) == 2) score |= 1 << 3;
    if (ed_line_start(&w, 1) == 8 && ed_line_end(&w, 1) == 15)
        score |= 1 << 4;
    /* And a position in the second line reports the second line. */
    if (ed_line_of(&w, 8) == 1 && ed_line_of(&w, 7) == 0)
        score |= 1 << 5;

    /*
     * 6-7. **A WORD LONGER THAN THE LINE IS BROKEN MID-WORD**, where
     *      the end and the next are the same index - because the
     *      alternative is a line that cannot be drawn at all.
     */
    w.client.right = (int16_t)(cw * 7 + ED_MARGIN * 2);   /* "xxxxxxx" */
    w.text = (char *)"xxxxxxxxxx";
    ed_wrap_line(&w, 0, &end, &next);
    if (end == 7 && next == 7) score |= 1 << 6;
    if (ed_line_count(&w) == 2 && ed_line_start(&w, 1) == 7)
        score |= 1 << 7;

    /*
     * 8-9. **A HARD BREAK IS CRLF AND COUNTS AS ONE**, which is the
     *      rule 16.20 settled for the line model and 16.45 met again in
     *      DrawText: the line ends before the CR and the next starts
     *      after the LF, so neither is drawn.
     */
    w.text = (char *)"xx\r\nyy";
    ed_wrap_line(&w, 0, &end, &next);
    if (end == 2 && next == 4) score |= 1 << 8;
    if (ed_line_count(&w) == 2 && ed_line_start(&w, 1) == 4)
        score |= 1 << 9;

    /*
     * 10. **A TEXT THAT ENDS IN A BREAK HAS AN EMPTY LINE AFTER IT**,
     *     which is where the caret goes when Enter is pressed at the
     *     end - and an empty text is one line rather than none, because
     *     a caret has to have somewhere to be.
     */
    if (ed_line_count(&w) == 2) {
        w.text = (char *)"xx\r\n";
        if (ed_line_count(&w) == 2) {
            w.text = (char *)"";
            if (ed_line_count(&w) == 1) score |= 1 << 10;
        }
    }

    /*
     * 11. **A TEXT THAT EXACTLY FILLS ITS LINE IS STILL ONE LINE**, and
     *     the position at its end is on that line rather than on a line
     *     after it. The walk steps to `next` when `next <= pos`, and for
     *     a full line those are the same index - so without the clamp
     *     the caret is drawn a row below the text, which is what a
     *     photograph of a Cardfile card showed when the sentence typed
     *     into it happened to fit.
     */
    w.client.right = (int16_t)(cw * 6 + sp + ED_MARGIN * 2);
    w.text = (char *)"xxx xxx";
    if (ed_line_count(&w) == 1 && ed_line_of(&w, 7) == 0
        && ed_line_start(&w, 0) == 0 && ed_line_end(&w, 0) == 7)
        score |= 1 << 11;

    if (score == 4095)
        kprintf("ed: wrap selftest OK, %d of 4095\n", score);
    else
        kprintf("ed: WRAP SELFTEST WRONG, %d of 4095\n", score);
}

/*
 * **THE CLIPBOARD AND UNDO, ON A REAL CONTROL**, because they cannot be
 * checked on a `struct window` the way the wrapping is: every one of
 * them goes through the window words for the selection, through
 * `ed_replace` for the text and through the clipboard table, and a
 * fixture with no handle has none of those.
 *
 * The control is created WITHOUT WS_VISIBLE and destroyed at the end,
 * so it never paints and the screen is as it was found - which is the
 * care `msg_paint_selftest` takes for the same reason.
 *
 * Each bit is a statement about the TEXT afterwards rather than about
 * a return value, because a cut that answers zero and removes nothing
 * is the failure worth catching.
 */
static int ed_same(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

int ed_clip_selftest(void)
{
    HWND h;
    struct window *w;
    int score = 0;

    h = CreateWindow("EDIT", "", ES_MULTILINE, 0, 0, 100, 60,
                     0, 0, 0, NULL);
    if (!h) {
        kprintf("ed: CLIP SELFTEST WRONG, no control\n");
        return 0;
    }
    w = win_get(h);

    win_set_text(w, "hello world");

    /* 1. Copy leaves the text alone. */
    SendMessage(h, EM_SETSEL, 0, MAKELONG(0, 5));
    SendMessage(h, WM_COPY, 0, 0);
    if (w->text && ed_same(w->text, "hello world")) score |= 1 << 0;

    /* 2. And puts what was selected on the clipboard, which is read
          back through the same door a program would use. */
    if (IsClipboardFormatAvailable(CF_TEXT)) score |= 1 << 1;

    /* 3. Paste at the end appends it. */
    SendMessage(h, EM_SETSEL, 0, MAKELONG(11, 11));
    SendMessage(h, WM_PASTE, 0, 0);
    if (w->text && ed_same(w->text, "hello worldhello")) score |= 1 << 2;

    /* 4-5. Undo puts it back, and says it could. */
    if (SendMessage(h, EM_CANUNDO, 0, 0)) score |= 1 << 3;
    SendMessage(h, EM_UNDO, 0, 0);
    if (w->text && ed_same(w->text, "hello world")) score |= 1 << 4;

    /* 6. **AND UNDOING THE UNDO IS A REDO**, which is free because the
          record is symmetric - the undo's own replacement wrote the
          reverse of itself over it. */
    SendMessage(h, EM_UNDO, 0, 0);
    if (w->text && ed_same(w->text, "hello worldhello")) score |= 1 << 5;

    /* 7. Cut removes the selection. */
    win_set_text(w, "hello world");
    SendMessage(h, EM_SETSEL, 0, MAKELONG(0, 6));
    SendMessage(h, WM_CUT, 0, 0);
    if (w->text && ed_same(w->text, "world")) score |= 1 << 6;

    /* 8. And undo brings it back. */
    SendMessage(h, EM_UNDO, 0, 0);
    if (w->text && ed_same(w->text, "hello world")) score |= 1 << 7;

    /* 9. Clear removes without going near the clipboard: the text that
          is on it is still the one CUT put there. */
    SendMessage(h, EM_SETSEL, 0, MAKELONG(0, 6));
    SendMessage(h, WM_CLEAR, 0, 0);
    if (w->text && ed_same(w->text, "world")) score |= 1 << 8;

    /*
     * 10. An empty selection copies NOTHING rather than clearing the
     *     clipboard - so what is on it is still what Cut put there,
     *     which is "hello " from case 7.
     *
     *     **AND THE CONTENT IS WHAT HAS TO BE COMPARED.** The first
     *     version asked `IsClipboardFormatAvailable` and could not
     *     fail: a copy that wrongly proceeds on an empty selection
     *     still SETS CF_TEXT, to an empty string, so the format is
     *     available either way. Twenty-sixth instance of the failing
     *     thing being the check, found by the wrong-direction run
     *     scoring full marks.
     */
    SendMessage(h, EM_SETSEL, 0, MAKELONG(2, 2));
    SendMessage(h, WM_COPY, 0, 0);
    if (OpenClipboard(h)) {
        WORD hm = GetClipboardData(CF_TEXT);
        const char *p = hm ? (const char *)w16_ptr(W16GlobalLock(hm)) : NULL;

        if (p && ed_same(p, "hello ")) score |= 1 << 9;
        CloseClipboard();
    }

    /*
     * 11. And the record is given up with the control.
     *
     *     **ASKED OF A SECOND CONTROL RATHER THAN OF THE DEAD ONE**,
     *     which is the whole hazard: a handle is REUSED, so a record
     *     left behind would offer the next control somebody else's
     *     text to put back. Sending EM_CANUNDO to the destroyed window
     *     tested that a dead handle answers zero - true, and nothing
     *     to do with the record, which is why that version could not
     *     fail either.
     */
    DestroyWindow(h);
    {
        HWND h2 = CreateWindow("EDIT", "", ES_MULTILINE, 0, 0, 100, 60,
                               0, 0, 0, NULL);

        if (h2 && !SendMessage(h2, EM_CANUNDO, 0, 0)) score |= 1 << 10;
        if (h2) DestroyWindow(h2);
    }

    if (score == 2047)
        kprintf("ed: clipboard selftest OK, %d of 2047\n", score);
    else
        kprintf("ed: CLIPBOARD SELFTEST WRONG, %d of 2047\n", score);
    return score;
}
