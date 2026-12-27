#ifndef WIN311_TASKMAN_H
#define WIN311_TASKMAN_H

/*
 * taskman.h - the Task List, milestone 41: 3.1's TASKMAN.EXE dialog,
 * grown underneath with each processor's load, the programs and
 * processes, and memory. See taskman.c.
 */

/* Open it and do what it was asked when it closes. Called by Program
   Manager in its own context; a second call while it is up does
   nothing. */
void taskman_open(void);
int  taskman_is_open(void);

/* Ask for it from anywhere - DefWindowProc's SC_TASKLIST, a double click
   on the desktop: Program Manager is posted a command and opens it.
   In progman.c, which owns the window it is posted to. */
void taskman_request(void);

/* The arithmetic a boot can check: how a tick is counted, and the
   formatter (see taskman.c). */
void taskman_selftest(void);

#endif
