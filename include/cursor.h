#ifndef CURSOR_H
#define CURSOR_H

#include "types.h"

/*
 * **THE SHAPE AND THE POINTER INITIALISE AT DIFFERENT TIMES**, and the
 * order is not interchangeable. A program loads its cursors while it
 * registers its classes, which is as its module starts; the pointer is
 * placed last on purpose, so that it sits on a finished screen. So the
 * arrow is built beside `icon_init` - and after it, because the two
 * drawn icons have fixed handles and are only the first two objects if
 * nothing allocates ahead of them.
 */
void cursor_shapes_init(void);
void cursor_init(int x, int y);

/*
 * The pixels under the shape are saved on show and put back on hide, so the
 * pointer moves without repainting what it passed over. There is no damage
 * tracking yet, so anything that repaints under a visible pointer must hide
 * it first or the saved pixels go stale.
 */
void cursor_show(void);
void cursor_hide(void);
void cursor_move(int x, int y);

/*
 * Take the pointer off the screen for the duration of a paint and put it
 * back afterwards. Nestable, because painting nests: a window's WM_PAINT
 * can send messages that paint something else. Without this the save-under
 * restores whatever the arrow was over on top of the fresh paint, which
 * looks like a rectangular smear that follows the mouse.
 */
/* Where the pointer is, in screen coordinates - which is the only kind
   there is here, since there is one surface. */
void GetCursorPos(POINT *pt);

void cursor_suspend(void);
void cursor_resume(void);
void cursor_exclude(const RECT *r);  /* a program draws there through GetDC */
void cursor_unexclude(void);         /* and has finished: at the present */

/*
 * **THE SHAPE IS A HANDLE SINCE 16.34**, and it is an ordinary icon
 * object: a cursor read out of a program's resources and the arrow
 * drawn here are the same kind of thing, so there is one painter and
 * every cursor gets the three pixel states rather than two. `cursor_set`
 * answers with what it replaced, which is how SetCursor's caller puts
 * back what it found; a null shape means the arrow.
 */
HCURSOR cursor_set(HCURSOR shape);
HCURSOR cursor_get(void);
HCURSOR cursor_arrow(void);

/*
 * **THE ELEVEN PREDEFINED CURSORS ARE THE DISPLAY DRIVER'S**, which
 * 16.47 measured out of VGA.DRV and five of its siblings: USER.EXE
 * carries two cursors and each driver carries eleven, which is exactly
 * the number of IDC_ constants the 3.1 SDK documents. A cursor was
 * device-dependent, so the shapes shipped with the device.
 *
 * The numbers are the SDK's. Seven are drawn here, to the sizes and
 * hotspots that measurement gives; the four at the end are measured and
 * not drawn, because nothing running here asks for one.
 */
#define IDC_ARROW       32512
#define IDC_IBEAM       32513
#define IDC_WAIT        32514
#define IDC_SIZENWSE    32642
#define IDC_SIZENESW    32643
#define IDC_SIZEWE      32644
#define IDC_SIZENS      32645

#define IDC_CROSS       32515   /* 19x19, a one-pixel cross   */
#define IDC_UPARROW     32516   /* 14x28                      */
#define IDC_SIZE        32640   /* 24x24, the four-way        */
#define IDC_ICON        32641   /* 18x13, a solid block       */

/*
 * One of those numbers, or zero for a number that is none of the eleven.
 * LoadCursor asks here rather than keeping its own list of which are
 * drawn, which is what stops its log saying one is missing after
 * somebody has drawn it.
 */
HCURSOR cursor_predefined(WORD id);

/* File Manager's drag cursor: a page, or two, with the arrow; and a plus
   for a copy. Built once each. */
HCURSOR cursor_drag(int multi, int copy);

/*
 * The double arrow for a sizing hit code, HTLEFT to HTBOTTOMRIGHT, or
 * zero for anything else. One table, because the border's WM_SETCURSOR
 * and the keyboard size both ask, and two copies of it is the one that
 * drifts.
 */
HCURSOR cursor_for_hit(int ht);

/*
 * ShowCursor's count, which is a COUNT and not a flag: a program that
 * hides twice must show twice. It starts at zero, because there is a
 * pointer on the screen before anybody has asked for one. Separate from
 * `cursor_suspend`, which asks a different question - that one is
 * "something is painting here", this one is "the program does not want
 * a pointer at all".
 */
int  cursor_display(BOOL show);

/*
 * The four states a pair of planes means, checked by counting pixels -
 * because three of the four put something on the screen and a shape
 * that got one wrong still draws a cursor. What `apitest.exe` cannot
 * see, which is the same division 16.26 drew for the serial port.
 */
/*
 * The rectangle a shape would occupy with its hotspot at x,y. A
 * function rather than three lines inside the painter, so that the
 * check can ask the question the painter asks: the first version
 * asserted only that the hotspot was STORED, and ignoring it in the
 * painter cost neither half of this milestone's checks a single bit.
 */
BOOL cursor_box(HCURSOR shape, int x, int y, RECT *r);

void cursor_selftest(void);

#endif
