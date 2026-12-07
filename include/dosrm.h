#ifndef WIN311_DOSRM_H
#define WIN311_DOSRM_H

#include "types.h"
#include "dpmi.h"

/*
 * A real-mode DOS program, interpreted - milestone 18.4. See dosrm.c.
 *
 * The machine of 1990 a game expected, around x86.c and vga.c: a
 * megabyte of memory with DOS's arena chain in it, the BIOS and DOS as
 * stubs in that memory, the 8259, the 8254, the keyboard controller and
 * the PC speaker. It runs on the calling thread and does not return until
 * the program exits - WinExec's rule, and dpmi_run's.
 */

/*
 * Run `path` with command tail `args` from `cwd`. Returns the program's
 * exit code, or -1 if it could not be started, with the reason written
 * to `out`.
 */
int dosrm_run(const char *path, const char *args, const char *cwd,
              dpmi_out_fn out, void *ctx);

extern volatile uint8_t g_dosrm_active;

/* A key, from the keyboard interrupt, as an 8042 would have sent it. */
void dosrm_key(uint8_t sc, int extended, int up);

/* Ctrl+Alt+Del's way out: end the program at its next instruction. */
void dosrm_end(void);

/* Whether the program has the screen, which is what Ctrl+Alt+Del asks,
   and the way to have it painted whole again when that screen goes. */
int  dosrm_full_screen(void);
int  dosrm_endable(void);     /* not while an extender child of it runs */
void dosrm_repaint(void);

#endif
