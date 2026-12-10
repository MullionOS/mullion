#ifndef WIN311_SYSEXIT_H
#define WIN311_SYSEXIT_H

#include "types.h"

/*
 * sysexit.h - ending the session: Exit Windows, and Ctrl+Alt+Del.
 * See sysexit.c.
 */

/* USER.7. Asks every top-level window with WM_QUERYENDSESSION, tells
   them with WM_ENDSESSION, then switches the machine off - or restarts
   it for EW_RESTARTWINDOWS and EW_REBOOTSYSTEM. Returns FALSE only when
   a window refused. */
BOOL ExitWindows(LONG code, WORD reserved);

/* USER.246: the session ended, a DOS program run, then a restart. */
BOOL W16ExitWindowsExec(DWORD exe, DWORD params);

/* The keyboard's say in it, from ps2.c with the key state already
   updated: non-zero means the key was Ctrl+Alt+Del's and is swallowed. */
int  sys_cad_key(uint8_t vk, int up, int ctrl_alt);

/* From PeekMessage: a repaint the interrupt could only ask for, when
   there was no backbuffer to put back. */
void sys_poll(void);

/* Whether the Ctrl+Alt+Del screen is up: a DOS program that has the
   panel must not present over it. */
int  sys_cad_showing(void);

#endif
