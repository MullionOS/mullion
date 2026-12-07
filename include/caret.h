#ifndef WIN311_CARET_H
#define WIN311_CARET_H

#include "types.h"
#include "user.h"

/*
 * The caret - the blinking insertion point, which is NOT the mouse
 * pointer and is a different thing from it in every way that matters.
 *
 * There is exactly one in the system, it belongs to whichever window has
 * the FOCUS, and it is drawn by inverting a rectangle rather than by
 * painting one: that is how 3.x did it, and it is why a caret sitting on
 * black text shows up white without anybody deciding what colour it is.
 *
 * See caret.c for the two disciplines it shares with the pointer -
 * suspending around a paint, and blinking inside the message loop rather
 * than beside it.
 */

void caret_init(void);

/* Blink if it is time to. Called from PeekMessage, where the rest of the
   system's per-message work lives. */
void caret_blink(void);

/*
 * Off the screen for the duration of a paint and back afterwards.
 * Nestable, for the reason the pointer's is: painting nests.
 *
 * **CALLERS DO NOT USE THESE.** They use `overlay_suspend` below, which
 * takes off everything that is drawn onto the screen without belonging
 * to a window. Only caret.c itself, and the pointer, know there are two.
 */
void caret_suspend(void);
void caret_resume(void);

/*
 * **THE BRACKET EVERY PAINTING ENTRY POINT USES.**
 *
 * The pointer and the caret are the two things on this screen that no
 * window owns: one is a saved-and-restored block of pixels and the other
 * is an inversion, and both go stale if something paints underneath
 * them. USER has had the rule "if it paints, it brackets" since
 * milestone 5 - and when the caret arrived in 16.9, that rule meant
 * finding ten call sites and adding a second call beside each.
 *
 * A rule everybody has to remember is not a rule, which is what
 * `ldt_alloc` granting at the chokepoint already settled for selectors.
 * So there is ONE name for it, and what an overlay is became one file's
 * business rather than ten.
 */
void overlay_suspend(void);
void overlay_resume(void);

/* A window losing the focus, or being destroyed, takes the caret with
   it. Called by USER rather than by the application. */
void caret_window_gone(HWND hwnd);

BOOL CreateCaret(HWND hwnd, HBITMAP bitmap, int width, int height);
BOOL DestroyCaret(void);
BOOL ShowCaret(HWND hwnd);
BOOL HideCaret(HWND hwnd);
BOOL SetCaretPos(int x, int y);
BOOL GetCaretPos(POINT *pt);
void SetCaretBlinkTime(UINT ms);
UINT GetCaretBlinkTime(void);

#endif
