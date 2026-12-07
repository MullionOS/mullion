#ifndef WIN311_HOOK_H
#define WIN311_HOOK_H

#include "types.h"

/*
 * Hooks: a filter a program puts in front of something the system does.
 *
 * **WHICH HOOKS THIS IMPLEMENTS WAS MEASURED, NOT CHOSEN.** The first
 * argument of SetWindowsHook is the hook id and it is pushed as an
 * immediate at the call site, so the shipped distribution can be asked
 * which hooks it installs rather than the SDK being asked which hooks
 * exist. `tools/hookscan.py` is that question.
 *
 * 16.19 asked it of the .EXE files and got thirteen sites and four hook
 * types. **16.40 asked it of the companion LIBRARIES as well and the
 * answer changed**, because a static import is resolved by the loader
 * rather than by a call a program makes - so a library is part of a
 * program whether or not anything says its name, which is what 16.24 had
 * to teach neimports.py for exactly this reason:
 *
 *     WH_MSGFILTER (-1)      CLIPBRD MPLAYER SOUNDREC, and CONTROL
 *                            PROGMAN PRINTMAN WINFILE, whose sites
 *                            compute the id rather than pushing one
 *     WH_JOURNALPLAYBACK (1) WINTUTOR x2, RECORDER.DLL x2
 *     WH_JOURNALRECORD  (0)  RECORDER.DLL
 *     WH_KEYBOARD       (2)  RECORDER.DLL
 *     WH_CALLWNDPROC    (4)  MSHEARTS, DDEML.DLL
 *     WH_GETMESSAGE     (3)  DDEML.DLL
 *     WH_CBT            (5)  WINTUTOR
 *     WH_SHELL         (10)  SHELL.DLL
 *
 * **WH_MSGFILTER is still what the desktop means by a hook**, and it is a
 * narrow thing: the system calls it while a MODAL loop is running - a
 * dialog, a menu, a scroll bar drag - so that a program can answer F1
 * inside a dialog whose loop it did not write.
 *
 * **AND THIS KERNEL HAS EXACTLY ONE MODAL LOOP**, which is the dialog's:
 * menus and drags are tracked with the mouse captured inside the
 * ordinary message loop rather than by re-entering GetMessage - see
 * move.c, whose own comment says so. So MSGF_DIALOGBOX is the only code
 * there is anything to pass, and the other MSGF_ values are listed here
 * because they are the interface rather than because they are reachable.
 *
 * **The three journal and keyboard hooks are here as of 16.40**, and what
 * put them here is that 16.19's reason for refusing them was that the
 * applications wanting them could not run. RECORDER runs and WINTUTOR
 * runs, and between them they install all three - a macro recorder IS
 * these hooks and nothing else, which is why it had an empty list and no
 * way to fill it.
 *
 * WH_GETMESSAGE and WH_SHELL are still refused with a line in the log
 * rather than half-answered; see supported() in hook.c, where each
 * refusal carries what it would cost. WH_CBT is here as of November 2026,
 * for Excel 5's Quick Preview; see hook_cbt.
 */

#define WH_MSGFILTER       (-1)
#define WH_JOURNALRECORD    0
#define WH_JOURNALPLAYBACK  1
#define WH_KEYBOARD         2
#define WH_GETMESSAGE       3
#define WH_CALLWNDPROC      4
#define WH_CBT              5
#define WH_SYSMSGFILTER     6
#define WH_MOUSE            7
#define WH_HARDWARE         8
#define WH_DEBUG            9
#define WH_SHELL           10

/* What a WH_MSGFILTER filter is told it is filtering. */
#define MSGF_DIALOGBOX   0
#define MSGF_MENU        2
#define MSGF_MOVE        3
#define MSGF_SIZE        4
#define MSGF_SCROLLBAR   5
#define MSGF_NEXTWINDOW  6
#define MSGF_MAINLOOP    8

/*
 * What a hook is told it is being consulted ABOUT. Six codes, and every
 * one of them was checked against Open Watcom's own header rather than
 * remembered - RECORDER.DLL's playback procedure tests nCode against 1,
 * 2, 4 and 5, so getting one of these wrong would send a whole path of a
 * shipped library somewhere plausible.
 *
 * HC_ACTION      something happened; the message is being removed.
 * HC_GETNEXT     a playback hook is being ASKED for the next event, and
 *                answers by filling in the EVENTMSG it was handed and
 *                returning how many ticks to wait before using it.
 * HC_SKIP        a playback hook should advance to its next event; the
 *                one it last supplied has been consumed.
 * HC_NOREMOVE    the message is being PEEKED at rather than removed, so
 *                a recorder must not record it twice.
 * HC_SYSMODALON  a system-modal dialog went up: stop.
 * HC_SYSMODALOFF and came down: it is safe to resume.
 */
#define HC_ACTION        0
#define HC_GETNEXT       1
#define HC_SKIP          2
#define HC_NOREMOVE      3
#define HC_SYSMODALON    4
#define HC_SYSMODALOFF   5

/* The API, as USER exports it. A procedure is a 16-bit far address. */
DWORD hook_set(int id, DWORD proc16);
BOOL  hook_unset(int id, DWORD proc16);
LONG  hook_def(int code, WORD wp, LONG lp, DWORD next);

/*
 * Call the head of a chain, or answer zero when there is none. `lp` is
 * whatever the hook's own documentation says it is - for WH_MSGFILTER a
 * far pointer to the MSG, which is why the caller supplies it rather
 * than this building one.
 */
LONG hook_call(int id, int code, WORD wp, LONG lp);

/* Is anybody listening? The modal loops ask before building a MSG in
   Win16 memory for a hook that is not there. */
int  hook_any(int id);

/*
 * The three hooks that are about INPUT rather than about a modal loop,
 * and the three calls PeekMessage has to make - two of them in one place,
 * because a record hook and a keyboard filter see the same event and the
 * ORDER between them is a decision rather than a detail.
 *
 * **They are wrapped rather than left to hook_call, because each one
 * carries a structure and the shape of the call is the part worth
 * getting right once.** A caller that built its own EVENTMSG would be
 * the second place that decides what one contains.
 */

/*
 * A key message is about to be handed to a program. Answers non-zero if
 * a WH_KEYBOARD filter SWALLOWED it, which is what a non-zero return
 * from such a filter means - the message is discarded and the program
 * never learns it existed.
 *
 * `remove` is whether the caller asked for the message to be removed, so
 * that a filter is told HC_ACTION or HC_NOREMOVE. RECORDER.DLL's own
 * keyboard procedure handles both and does different things: on
 * HC_NOREMOVE it only remembers the key. A kernel that always said
 * HC_ACTION would have it record every keystroke twice.
 */
int  hook_keyboard(WORD message, WORD vk, LONG lp, int remove);
int  hook_mouse(WORD message, HWND hwnd, WORD ht, int x, int y);

/* A message SendMessage is about to deliver, shown to a WH_CALLWNDPROC
   hook of the receiving task first; the hook may change the fields. */
void hook_callwndproc(HWND hwnd, UINT *msg, WPARAM *wp, LPARAM *lp);

/*
 * An input event has been taken off the queue. A WH_JOURNALRECORD filter
 * is handed it as an EVENTMSG that THIS SIDE fills in, which is the
 * direction that makes it a record hook: the system says what happened
 * and the hook writes it down. There is nothing to return.
 */
struct tagMSG;
void hook_journal_record(const struct tagMSG *m);

/*
 * There is a WH_JOURNALPLAYBACK filter installed, so ask it for the next
 * event rather than the hardware. Answers non-zero when it supplied one,
 * with `out` filled in.
 *
 * **ZERO DOES NOT MEAN "READ THE QUEUE INSTEAD".** While one of these is
 * installed the real hardware queue is not read at all, whatever this
 * answers - which is the hook's whole purpose rather than a
 * simplification: a macro playing back has to be the only thing moving
 * the pointer, or the person watching fights it. So zero means there is
 * no message this time round, and PeekMessage goes on to the timers and
 * the paint exactly as it does when nothing has happened.
 *
 * It is also why a playback hook left installed by a program that has
 * gone would take the keyboard with it - which is what `hook_task_ended`
 * is for, and what a stuck playback did to a real 3.x machine.
 */
/*
 * `remove_it` is what PM_NOREMOVE means one level up: a PeekMessage
 * that only LOOKS must not send HC_SKIP, or the keystroke it reported
 * is one the caller never receives. 16.40 made HC_SKIP a separate call
 * from HC_GETNEXT for the same reason inside the hook.
 */
int  hook_journal_playback(struct tagMSG *out, int remove_it);

/*
 * **A HOOK CANNOT OUTLIVE THE CODE THAT ANSWERS FOR IT**, which is the
 * rule 16.4 wrote for windows and 16.18 had to write again for dialogs. A
 * filter procedure left installed by a task that has ended is called on
 * every message of every modal loop afterwards, in a module that is no
 * longer there.
 */
int  hook_task_ended(int task);

/* SetWindowsHookEx, UnhookWindowsHookEx and CallNextHookEx: the HHOOK is
   the procedure, and the next one is whatever was installed before it. */
DWORD hook_set_ex(int id, DWORD proc16);
BOOL  hook_unset_ex(DWORD hhook);
LONG  hook_next_ex(DWORD hhook, int code, WORD wp, LONG lp);

/* Every hook still installed, with its owner, in the log. */
void hook_report(const char *when);

/*
 * WH_CBT, the computer-based-training hook: asked before the system does
 * something a lesson may want to stop or to know about. The codes, from
 * the vendor's header; four are sent here.
 */
#define HCBT_MOVESIZE     0     /* wParam window, lParam far RECT; non-zero refuses */
#define HCBT_MINMAX       1     /* wParam window, lParam the SW_ command; non-zero refuses */
#define HCBT_QS           2     /* a WM_QUEUESYNC came off the queue */
#define HCBT_CREATEWND    3
#define HCBT_DESTROYWND   4
#define HCBT_ACTIVATE     5
#define HCBT_CLICKSKIPPED 6
#define HCBT_KEYSKIPPED   7
#define HCBT_SYSCOMMAND   8     /* wParam the SC_ command; non-zero refuses */
#define HCBT_SETFOCUS     9

#define WM_QUEUESYNC      0x0023

/* The chain's answer, or 0 when nobody installed one. */
LONG  hook_cbt(int code, WORD wp, LONG lp);

/* HCBT_MOVESIZE, with the new rectangle in a block the hook can read. */
int   hook_cbt_movesize(HWND hwnd, int l, int t, int r, int b);

#endif
