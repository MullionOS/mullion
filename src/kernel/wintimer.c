/*
 * wintimer.c - SetTimer and KillTimer, and the WM_TIMER they produce.
 *
 * Milestone 16.6. CLOCK.EXE is the reason this exists and it is a fair
 * representative: a Win16 program that has to do something periodically
 * asks for a timer and then does nothing until it is told, because there
 * is nowhere else for time to come from. A cooperatively scheduled
 * application cannot poll - it is not running between messages.
 *
 * **WM_TIMER IS SYNTHESISED, NOT QUEUED**, which is the same decision
 * WM_PAINT got in milestone 5 and for the same reason. A timer that fell
 * behind - because the program was busy, which under cooperative
 * scheduling means it was not asking for messages - would otherwise
 * queue up every tick it missed and deliver a burst of them afterwards.
 * Windows collapsed them into one and so does this: a timer that is due
 * produces a single WM_TIMER however long it has been due for.
 *
 * That is why the message loop asks rather than the interrupt posting.
 * `timer_ms()` ticks at 100Hz from the PIT and nothing here runs in
 * interrupt context.
 */

#include "user.h"
#include "window.h"
#include "wintimer.h"
#include "timer.h"
#include "serial.h"
#include "task.h"
#include "window.h"

/* Sixteen for as long as one program ran; Office runs several. */
#define TIMER_MAX 64

struct wtimer {
    int      in_use;
    HWND     hwnd;
    UINT     id;
    UINT     period;        /* milliseconds */
    uint32_t due;
    DWORD    proc;          /* a 16-bit TIMERPROC, or zero for WM_TIMER */
    int      ctx;           /* whose queue a windowless one is delivered to */
    int      task;          /* and which task it dies with */
};

static struct wtimer g_timers[TIMER_MAX];

/*
 * A timer is identified by its window AND its id, not by either alone: a
 * program with three timers on one window uses three ids, and two
 * windows may each have a timer 1. Matching on the id alone is how one
 * window's SetTimer silently replaces another's.
 */
static struct wtimer *find(HWND hwnd, UINT id)
{
    int i;

    for (i = 0; i < TIMER_MAX; i++)
        if (g_timers[i].in_use && g_timers[i].hwnd == hwnd
            && g_timers[i].id == id)
            return &g_timers[i];
    return NULL;
}

UINT win_set_timer(HWND hwnd, UINT id, UINT ms, DWORD proc)
{
    struct wtimer *t = find(hwnd, id);
    int i;

    /*
     * Zero is not a period, it is "as often as possible", and the
     * shortest this clock can tell is one tick.
     */
    if (ms < 10) ms = 10;

    /* Resetting an existing timer is what a second SetTimer means. */
    if (t) {
        t->period = ms;
        t->due    = timer_ms() + ms;
        t->proc   = proc;
        return id;
    }

    for (i = 0; i < TIMER_MAX; i++) {
        if (g_timers[i].in_use) continue;

        /*
         * A NULL window means the id is ours to choose, which is how a
         * program that has no window still gets a timer. The slot index
         * is as good an id as any and cannot collide with a program's
         * own, because a program with no window has no other timers.
         */
        if (!hwnd && !id) id = (UINT)(i + 1);

        g_timers[i].in_use = 1;
        g_timers[i].hwnd   = hwnd;
        g_timers[i].id     = id;
        g_timers[i].period = ms;
        g_timers[i].due    = timer_ms() + ms;
        g_timers[i].proc   = proc;
        g_timers[i].ctx    = ctx_cur();
        g_timers[i].task   = task_cur();
        return id;
    }

    kprintf("usr: all %d timers are in use\n", TIMER_MAX);
    return 0;
}

BOOL win_kill_timer(HWND hwnd, UINT id)
{
    struct wtimer *t = find(hwnd, id);

    if (!t) return 0;
    t->in_use = 0;
    return 1;
}

/*
 * Everything a task owned goes when the task does, exactly as its
 * windows and classes do - a timer outliving its window would post
 * WM_TIMER to a handle nobody answers for.
 */
void win_kill_timers_of(HWND hwnd)
{
    int i;

    for (i = 0; i < TIMER_MAX; i++)
        if (g_timers[i].in_use && g_timers[i].hwnd == hwnd)
            g_timers[i].in_use = 0;
}

/*
 * Asked by the message loop. Returns 1 and fills in the message when a
 * timer is due, which is what makes WM_TIMER a synthesised message
 * rather than a queued one.
 */
/*
 * **A TIMER IS DELIVERED BY ITS OWN TASK'S QUEUE**, which is the
 * window's when it has one and the creator's when it has none. A
 * WM_TIMER taken by another task's loop is a 16-bit procedure called on
 * the wrong stack.
 */
static int timer_ctx(const struct wtimer *t)
{
    return t->hwnd ? win_ctx(t->hwnd) : t->ctx;
}

/* What a task left behind when it had no window to tie a timer to. */
void win_kill_timers_of_task(int task)
{
    int i;

    for (i = 0; i < TIMER_MAX; i++)
        if (g_timers[i].in_use && !g_timers[i].hwnd
            && g_timers[i].task == task)
            g_timers[i].in_use = 0;
}

/* Whether one is due for context `c`, without taking it. */
int win_timer_pending(int c)
{
    uint32_t now = timer_ms();
    int i;

    for (i = 0; i < TIMER_MAX; i++) {
        struct wtimer *t = &g_timers[i];

        if (!t->in_use || (int32_t)(now - t->due) < 0) continue;
        if (timer_ctx(t) == c) return 1;
    }
    return 0;
}

/*
 * **A LOOK DOES NOT TAKE A TIMER.** `take` is PM_REMOVE: only a message
 * that leaves the queue moves the next one a period on. WaitMessage
 * waits with a PM_NOREMOVE look, and when a look took the tick the
 * program's own PeekMessage right after found nothing - every tick, for
 * ever. The Multimedia Catalog on the Office 4.3 disc, a Visual Basic 3
 * program, waited on its splash for a Timer event it was never given.
 */
int win_timer_due(MSG *m, HWND filter, int take)
{
    uint32_t now = timer_ms();
    int i;

    for (i = 0; i < TIMER_MAX; i++) {
        struct wtimer *t = &g_timers[i];

        if (!t->in_use) continue;
        if ((int32_t)(now - t->due) < 0) continue;
        if (filter && t->hwnd != filter) continue;
        if (timer_ctx(t) != ctx_cur()) continue;

        /*
         * The next one is due a period from NOW rather than a period
         * from when this one was due. Scheduling from the old deadline
         * is how a timer that fell behind catches up in a burst - which
         * is precisely what collapsing exists to prevent.
         */
        if (take) t->due = now + t->period;

        m->hwnd    = t->hwnd;
        m->message = WM_TIMER;
        m->wParam  = (WPARAM)t->id;
        m->lParam  = (LPARAM)t->proc;
        m->time    = now;
        m->pt.x    = 0;
        m->pt.y    = 0;
        return 1;
    }

    return 0;
}

/*
 * The check: a windowless timer of this context, made due by hand, with
 * every other timer set aside for the length of it so that what comes
 * back can only be this one. Each bit is a promise PeekMessage leans on.
 */
void win_timer_selftest(void)
{
    static struct wtimer saved[TIMER_MAX];   /* static: 2K off the stack */
    int i, score = 0;
    UINT id;
    MSG m;
    struct wtimer *t;

    for (i = 0; i < TIMER_MAX; i++) {
        saved[i] = g_timers[i];
        g_timers[i].in_use = 0;
    }

    id = win_set_timer(0, 0, 1000, 0);
    t = id ? find(0, id) : NULL;
    if (t) {
        /* 1. Not due yet: nothing, looked at or taken. */
        if (!win_timer_due(&m, 0, 0) && !win_timer_due(&m, 0, 1))
            score |= 1;

        t->due = timer_ms() - 1;
        /* 2. Due: a look sees it, as WM_TIMER with its id. */
        if (win_timer_due(&m, 0, 0) && m.message == WM_TIMER
            && m.wParam == id && m.hwnd == 0)
            score |= 2;
        /* 3. And a second look still does - the bit the Multimedia
              Catalog lost every tick of. */
        if (win_timer_due(&m, 0, 0) && m.wParam == id) score |= 4;
        /* 4. Taking it answers it too... */
        if (win_timer_due(&m, 0, 1) && m.wParam == id) score |= 8;
        /* 5. ...and moves it a period on, so the next look is empty. */
        if (!win_timer_due(&m, 0, 0)) score |= 16;
        /* 6. A filter naming another window does not see a due one. */
        t->due = timer_ms() - 1;
        if (!win_timer_due(&m, (HWND)0x7FF0, 1) && win_timer_due(&m, 0, 0))
            score |= 32;
        win_kill_timer(0, id);
    }

    for (i = 0; i < TIMER_MAX; i++) g_timers[i] = saved[i];

    kprintf("timer: WM_TIMER selftest %s, %d of 63\n",
            score == 63 ? "OK" : "WRONG", score);
}
