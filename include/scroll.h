#ifndef SCROLL_H
#define SCROLL_H

#include "types.h"
#include "gdi.h"

/*
 * Scroll bars, and there are TWO KINDS OF THEM.
 *
 * A WINDOW scroll bar is the one WS_VSCROLL and WS_HSCROLL ask for: it
 * belongs to the frame, sits inside the sizing border, and shrinks the
 * client area. The reference capture shows Program Manager and every
 * group window with that kind, which is why it was built first, and it
 * is what File Manager's panes use.
 *
 * A SCROLLBAR CONTROL is a child window an application places, exactly
 * as it places a BUTTON - and 16.16 counted it as the last of the three
 * classes it found and did not write. It is the same bar drawn in a
 * rectangle of the program's choosing, and a program reaches it by
 * passing SB_CTL where it would pass SB_VERT.
 *
 * **The two are one piece of code here, and that is the point rather
 * than a convenience.** The bevel, the arrow glyph, the thumb arithmetic
 * and the tracking are all the same; two copies of them is how the one
 * nobody looks at drifts, which is the rule `GetSystemMetrics` has
 * followed since 16.6. `bar_rect` is the only thing that knows which
 * kind it has, and everything else works in screen coordinates.
 *
 * Metrics: the bar is 16 wide, of which 15 is face and one is the black
 * rule that separates it from the client area. That is measured from the
 * capture. The arrow buttons are square and the glyph inside is 7 across
 * and 4 tall, the same triangle the caption buttons use, which is
 * measured; the button being exactly square is the part chosen rather
 * than measured.
 *
 * **A CONTROL HAS NO BLACK RULE**, and that is reasoning rather than a
 * measurement: the rule is what separates a bar from a CLIENT AREA, and
 * a control standing in a dialog has none beside it. No capture of a
 * 3.11 scroll bar control is on hand, so it is in "Fidelity: still
 * unverified" with the rest of the dialog.
 */

#define SB_HORZ   0
#define SB_VERT   1
#define SB_CTL    2       /* the hwnd IS a SCROLLBAR control */
#define SB_BOTH   3

/* The notification codes a scroll bar sends in wParam. */
#define SB_LINEUP        0
#define SB_LINELEFT      0
#define SB_LINEDOWN      1
#define SB_LINERIGHT     1
#define SB_PAGEUP        2
#define SB_PAGELEFT      2
#define SB_PAGEDOWN      3
#define SB_PAGERIGHT     3
#define SB_THUMBPOSITION 4
#define SB_THUMBTRACK    5
#define SB_TOP           6
#define SB_BOTTOM        7
#define SB_ENDSCROLL     8

/*
 * The control's own styles, read out of Open Watcom's `win16.h` rather
 * than remembered. **The alignment pair is a TYPE-like overload rather
 * than two flags**: 2 and 4 mean top and bottom on a horizontal bar,
 * left and right on a vertical one, and the two corners of a size box -
 * which is why the header spells six names over three values.
 */
#define SBS_HORZ                    0x0000L
#define SBS_VERT                    0x0001L
#define SBS_TOPALIGN                0x0002L
#define SBS_LEFTALIGN               0x0002L
#define SBS_BOTTOMALIGN             0x0004L
#define SBS_RIGHTALIGN              0x0004L
#define SBS_SIZEBOXTOPLEFTALIGN     0x0002L
#define SBS_SIZEBOXBOTTOMRIGHTALIGN 0x0004L
#define SBS_SIZEBOX                 0x0008L

#define SCROLL_SIZE  16

void scroll_init(void);

/* The SCROLLBAR window class, registered by USER before any program
   runs - which is what 16.8 recorded about BUTTON and STATIC and is no
   less true of this one. Called from control_init. */
void scrollbar_init(void);

/* The SDK's spelling. `bar` is SB_HORZ, SB_VERT or SB_CTL, and SB_CTL
   is what says the handle is a control rather than a window with one.
   redraw repaints the bar immediately. */
int  SetScrollRange(HWND hwnd, int bar, int min, int max, BOOL redraw);

/* SetScrollRange, with `keep` saying a window bar stays on the screen
   when its range collapses - which is what LBS_DISABLENOSCROLL asks of a
   list box. SetScrollRange itself is this with keep FALSE. */
int  scroll_set_range(HWND hwnd, int bar, int min, int max, BOOL redraw,
                      int keep);
int  SetScrollPos(HWND hwnd, int bar, int pos, BOOL redraw);
int  GetScrollPos(HWND hwnd, int bar);
void GetScrollRange(HWND hwnd, int bar, int *min, int *max);

/* How many pixels of the window each bar takes, 0 when the style is
   absent. wm_client_rect subtracts these. */
int  scroll_width(HWND hwnd);       /* a vertical bar's width  */
int  scroll_height(HWND hwnd);      /* a horizontal bar's height */

/* Paint both window bars into the frame. Called from wm_paint_nonclient,
   which has already hidden the pointer. */
void scroll_paint(HDC hdc, HWND hwnd);

/* Which part of which bar a point is in, or 0 for neither. */
int  scroll_hit(HWND hwnd, int x, int y);
int  scroll_corner(HWND hwnd, int x, int y);   /* where the two bars would cross */

/* What DestroyWindow calls so that a window's scroll state does not
   outlive it - see scroll.c, and the countdown rule in CLAUDE.md. */
void sb_window_gone(HWND hwnd);

/*
 * Showing or hiding a window's own bar, which is CHANGING ITS STYLE:
 * WS_VSCROLL is what `wm_client_rect` reads, so taking a bar away gives
 * the client area sixteen pixels back and the window has to be told.
 * SB_CTL hides or shows the control itself, which is ShowWindow.
 */
BOOL ShowScrollBar(HWND hwnd, int bar, BOOL show);

/* Either arrow of a bar made one that cannot be pressed, drawn as the
   display driver's inactive arrow; TRUE when anything changed. */
BOOL EnableScrollBar(HWND hwnd, int which, int arrows);

/* A press on a window bar: works out what it means and sends WM_VSCROLL
   or WM_HSCROLL. Screen coordinates, as the non-client messages carry. */
void scroll_press(HWND hwnd, int ht, int x, int y);

/*
 * **THE THUMB DRAG**, which 9.6 named as missing and left: it needs
 * capture and a tracking loop, which is the machinery window moving
 * uses. DefWindowProc drives these from WM_MOUSEMOVE and WM_LBUTTONUP
 * beside `wm_move_track`, and the control's own procedure drives the
 * same three from its own client messages - one tracker for both kinds.
 *
 * `scroll_tracking` takes the window the message arrived at, because a
 * press whose release was never seen must not be ended by somebody
 * else's: there is one tracker, and it names the window it belongs to.
 */
int  scroll_tracking(HWND hwnd);
void scroll_track(int sx, int sy);
void scroll_release(void);

/* The thumb arithmetic, checked at boot because it is the one part of
   this that is neither drawn nor sent and therefore has nothing else to
   answer for it. */
void scroll_selftest(void);

#endif
