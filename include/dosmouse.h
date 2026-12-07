#ifndef DOSMOUSE_H
#define DOSMOUSE_H

#include "types.h"

/*
 * A Microsoft-compatible mouse driver, for a DOS program: INT 33h.
 *
 * Shared by both DOS paths on sb.c's terms. There is no CPU state in it:
 * the caller hands over the registers INT 33h reads and takes back the
 * ones it writes, and the motion arrives from the mouse interrupt through
 * dosmouse_motion whichever wire it came on - the same rule ps2.c's
 * keyboard follows for a full-screen program, which has the mouse as it
 * has the keys.
 *
 * What was measured before any of it was written, by a static scan of
 * the games set: Wolfenstein 3D asks for 03h (position and buttons), 04h
 * (set the position) and 0Bh (the motion counters), Commander Keen for
 * 03h and 04h, and the DOS/4GW programs go through one computed call
 * site each, so theirs are recorded at run time - the first time each
 * function is asked for, it says so.
 *
 * NOT DONE, and each is said when a program asks: the cursor is never
 * drawn, so 01h and 02h keep the count and nothing more; and the
 * alternate handlers of 18h are accepted and never called.
 *
 * **AN EVENT HANDLER IS CALLED (18.9).** SimCity 2000 installs one with
 * 0Ch and 14h and draws its own pointer from what it is told, so with the
 * handler never called its pointer never moved and the notebook had to be
 * switched off; Police Quest 3's interpreter installs one from real mode.
 * The driver keeps the handler and what it is owed, and whichever DOS
 * path the program runs on calls it - see dosmouse_event, dpmi.c and
 * dosrm.c.
 */

struct dosmouse_regs {
    uint16_t ax, bx, cx, dx, si, di;
    uint16_t es;                    /* a handler: 0Ch and 14h in and out */
    uint32_t off;                   /* its offset, all of EDX in pm      */
    int      pm;                    /* the caller is in protected mode   */
};

/* What an installed handler is owed, if anything, as the registers it is
   called with: AX the conditions, BX the buttons, CX and DX the position,
   SI and DI the mickeys, and ES:off the handler. Clears what it hands
   over. Non-zero when there is a handler to call; .pm says which kind. */
int  dosmouse_event(struct dosmouse_regs *r);

/* A program starts: the driver is installed but has not been reset. */
void dosmouse_start(void);

/* It ends: one line saying whether it used the mouse. */
void dosmouse_stop(void);

/* The video mode the program set, which is what the coordinate ranges
   after a reset follow. */
void dosmouse_mode(int mode);

/* From the mouse interrupt: a movement in mickeys, screen-down, and the
   buttons as bit 0 left, bit 1 right, bit 2 middle. */
void dosmouse_motion(int dx, int dy, int buttons);

/* INT 33h with these registers. */
void dosmouse_int33(struct dosmouse_regs *r);

void dosmouse_selftest(void);

#endif
