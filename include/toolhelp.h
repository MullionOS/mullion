/*
 * toolhelp.h - TOOLHELP's notification pair, milestone 16.36.
 *
 * Two entry points, and PACKAGER.EXE is the only binary in the 245 the
 * distribution ships that imports either - which is what the far end of
 * "What a whole desktop wants" looks like. TOOLHELP is a debugger's
 * library: 38 entry points for walking the global heap, the module list,
 * the task list and a stack. **Nothing on the desktop uses any of the
 * other 36**, so this is the pair rather than the library.
 *
 * **AND IT IS THE OPPOSITE OF 16.31's OLE SERVER.** That milestone
 * accepted a registration and delivered nothing, on the grounds that the
 * event it promised could not happen here - no OLE client in the
 * distribution could run, so a registered server would never be asked
 * for anything. These two are the other way round: a Win16 task really
 * does start and really does exit on every WinExec, so the notifications
 * are real events with real moments, and refusing to deliver them would
 * be the false answer rather than the safe one.
 *
 * **WHAT PACKAGER WANTS THEM FOR** was read out of its own callback
 * rather than guessed: the procedure tests `wID` against 4 and 5 and
 * nothing else - `sub ax,4; jne` then `dec ax; jne` - which is
 * NFY_STARTTASK and NFY_EXITTASK. On the first it records a handle and
 * on the second it compares one, which is how an OLE container notices
 * the server it launched going away. It returns FALSE, meaning "pass it
 * on", which is what a well-behaved callback does.
 */
#ifndef WIN311_TOOLHELP_H
#define WIN311_TOOLHELP_H

#include "types.h"

/*
 * The notification ids, all fourteen, from the vendor's own toolhelp.h -
 * compiled with an assertion on every one rather than transcribed. Only
 * the two marked below are delivered; the rest are here because they are
 * the interface, and because a callback switching on `wID` needs the
 * numbering to be right whether or not we ever send that number.
 */
#define NFY_UNKNOWN         0
#define NFY_LOADSEG         1
#define NFY_FREESEG         2
#define NFY_STARTDLL        3
#define NFY_STARTTASK       4       /* delivered */
#define NFY_EXITTASK        5       /* delivered */
#define NFY_DELMODULE       6
#define NFY_RIP             7
#define NFY_TASKIN          8
#define NFY_TASKOUT         9
#define NFY_INCHAR         10
#define NFY_OUTSTR         11
#define NFY_LOGERROR       12
#define NFY_LOGPARAMERROR  13

/* What a registration asks to see. PACKAGER passes NF_NORMAL. */
#define NF_NORMAL           0
#define NF_TASKSWITCH       1
#define NF_RIP              2

/*
 * `hTask` of zero means the calling task, which is what every caller
 * passes. `lpfn` is a far pointer to a `BOOL FAR PASCAL (WORD, DWORD)`.
 */
BOOL toolhelp_notify_register(WORD htask, DWORD lpfn, WORD flags);
BOOL toolhelp_notify_unregister(WORD htask);

/*
 * The two moments. `data` is what the documentation says each carries:
 * the starting task's CS:IP, and the exiting task's return code in the
 * low byte - **neither of which is a task handle**, which is worth
 * knowing before reading the note below.
 */
void toolhelp_notify(WORD id, DWORD data);

/*
 * **A NOTIFICATION CALLBACK CANNOT OUTLIVE THE CODE THAT ANSWERS IT**,
 * which is 16.4's rule for the sixth time - after windows, dialog
 * procedures, hooks, menus and accelerator tables. A registration left
 * behind by a task that has ended is a far call into a module whose
 * selectors have been reissued, which is the 16.18 fault exactly: it does
 * not fail, it lands in the middle of somebody else's live function.
 */
void toolhelp_task_ended(int task);

int  toolhelp_selftest(void);

/* The two entry points. See the note in toolhelp.c about why the
   callback arrives as a far pointer and stays one. */
BOOL W16NotifyRegister(WORD htask, DWORD lpfn, WORD flags);
BOOL W16NotifyUnregister(WORD htask);

/* MemManInfo(LPMEMMANINFO): the memory a Win16 program can have. */
BOOL W16MemManInfo(DWORD lpinfo);

#endif
