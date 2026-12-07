#ifndef WIN311_KEYBOARD_H
#define WIN311_KEYBOARD_H

#include "types.h"

/*
 * The keyboard state, and the KEYBOARD module built on it. See keyboard.c.
 *
 * **THERE ARE TWO STATES AND THE DIFFERENCE IS THE WHOLE POINT.**
 * `GetAsyncKeyState` answers about the keyboard NOW; `GetKeyState` answers
 * about the keyboard as it was when the message being handled was taken
 * out of the queue. A program asking "was Shift held when this Tab
 * arrived" wants the second, and gets a different answer from the first
 * whenever the user has let go since.
 */

/* Applied as a key message leaves the queue, which is what makes
   GetKeyState answer about the message rather than about the hardware. */
void kbd_sync_key(WORD vk, int down);

void kbd_init(void);
void kbd_selftest(void);

/*
 * The high bit is down, the low bit is toggled - and the toggle is only
 * meaningful for the three locking keys. The return is an int here and a
 * signed short in 1993, which is why a caller tests it for being negative
 * as often as it masks 0x8000.
 */
int  GetKeyState(int vk);
int  GetAsyncKeyState(int vk);
int  GetKeyboardState(uint8_t *out);
int  SetKeyboardState(const uint8_t *in);

/* The KEYBOARD module itself. */
int  OemToAnsi(const char *src, char *dst);
int  AnsiToOem(const char *src, char *dst);
int  OemToAnsiBuff(const char *src, char *dst, int len);
int  AnsiToOemBuff(const char *src, char *dst, int len);
int  VkKeyScan(int ch);
UINT MapVirtualKey(UINT code, UINT how);
int  GetKeyNameText(LONG lparam, char *buf, int max);

#endif
