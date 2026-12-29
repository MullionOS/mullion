#ifndef PS2_H
#define PS2_H

#include "types.h"
#include "gdi.h"

int  ps2_init(void);
void ps2_poll(void);   /* from the timer: see ps2.c */

/* Key state as the input layer sees it, for the MK_ bits on mouse messages
   and for GetKeyState later. Indexed by virtual key code. */
int  ps2_key_down(int vk);
int  ps2_key_pressed_since(int vk);   /* and clears it */

/* The layout, asked rather than copied: see ps2.c. */
int  ps2_vk_of(int sc);
void ps2_chars_of(int sc, char *plain, char *shifted);

/* Where the pointer currently is, so the cursor can start in the same place
   the driver thinks the mouse is. */
void ps2_mouse_pos(int *x, int *y);

/* And setting it, for a warp: the driver's position as well as the
   drawn pointer, or the next packet moves it back. */
void ps2_set_mouse_pos(int x, int y);
void ps2_post_mouse_here(void);

/*
 * **ClipCursor, AND IT BELONGS HERE.** This is the one place a pointer
 * position is produced, so a confinement applied anywhere else is one a
 * program could slip out of between two packets. NULL releases it.
 */
void ps2_clip_cursor(const RECT *r);
void ps2_get_clip_cursor(RECT *r);

/*
 * What TranslateMessage calls to turn a key-down into a character. Returns
 * 0 when the key produces none, which is most of them. The scancode and the
 * extended flag are read back out of lParam, where the SDK puts them.
 */
int  ps2_translate_key(WORD vk, DWORD lparam, char *out);

/* A key or a pointer movement from another wire - USB - fed through the
   same state as the 8042's. `sc` is the set 1 scancode the key would
   have sent; `dy` is screen-down. Called from interrupt context. */
void input_key(uint8_t sc, int extended, int up);
void input_mouse(int dx, int dy, int buttons);

/* A wheel's or a touchpad's scroll, in lines: > 0 down or right, < 0
   up or left, 0 the end of it - as WM_VSCROLL or WM_HSCROLL to the
   window under the pointer that has that bar. See msgq.c's route(). */
void input_scroll(int vertical, int lines);

/* Left and right, exchanged. Read where the buttons are turned into a
   message rather than where the packet arrives - see ps2.c. */
BOOL SwapMouseButton(BOOL swap);

#endif
