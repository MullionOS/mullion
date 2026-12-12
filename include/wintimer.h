#ifndef WIN311_WINTIMER_H
#define WIN311_WINTIMER_H

#include "types.h"
#include "user.h"

/*
 * Win16 timers. See wintimer.c: WM_TIMER is synthesised by the message
 * loop rather than posted by the tick, so a timer that fell behind
 * produces one message rather than a burst.
 */
UINT win_set_timer(HWND hwnd, UINT id, UINT ms, DWORD proc);
BOOL win_kill_timer(HWND hwnd, UINT id);
void win_kill_timers_of(HWND hwnd);
int  win_timer_due(MSG *m, HWND filter, int take);
int  win_timer_pending(int ctx);
void win_kill_timers_of_task(int task);
void win_timer_selftest(void);

#endif
