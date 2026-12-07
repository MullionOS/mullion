#ifndef EVENT_H
#define EVENT_H

#include "types.h"
#include "user.h"

/*
 * The raw input queue: what the two PS/2 handlers put hardware events into,
 * before anything knows which window they belong to.
 *
 * This is the system queue, not an application's. Routing a mouse event to
 * the window under the pointer and a keystroke to the active window happens
 * in PeekMessage, which is where 3.x did it too, and is why hwnd is left
 * zero here.
 */

void event_init(void);

/* Posted from interrupt context. Both stamp time and pt themselves. */
void event_post(WORD message, WORD wParam, DWORD lParam);
void event_post_mouse(WORD message, WORD wParam, int x, int y);
void event_synth_move(WORD wParam, int x, int y);   /* owed, not queued */

int  event_get(MSG *out);

/*
 * The same read without the remove, which is what PM_NOREMOVE means.
 * PeekMessage had no way to do it until 16.49 and took the event off
 * the queue whatever the caller asked for - so a program that peeked to
 * see whether a key was waiting CONSUMED it.
 */
int  event_peek(MSG *out);

/*
 * Checks `event_peek` against a queue of its own making - and names, in
 * event.c, the thing it deliberately cannot reach: whether PeekMessage
 * calls it, which is the bug CARDFILE had and which a photograph is the
 * only check for.
 */
void event_peek_selftest(void);

int  event_empty(void);
uint32_t event_dropped(void);

#endif
