/*
 * task.h - Win16 tasks, and the contexts they run on.
 *
 * **3.1 RAN SEVERAL PROGRAMS AT ONCE AND YIELDED BETWEEN THEM**, and
 * until the Office 4.2 work this kernel ran one: WinExec did not return
 * until the program it started had exited. That was enough for a
 * program somebody starts and closes, and not for Office Manager, whose
 * whole purpose is to start Word and then still be there.
 *
 * Two ideas, kept apart because they are different things:
 *
 *   A TASK is a running module and what it owns - its windows, its
 *   timers, its hooks, its menus. It is what the sweeps at exit are
 *   keyed by, and every Win16 module run gets one, a boot module
 *   included.
 *
 *   A CONTEXT is where a task's code runs: a kernel thread with its own
 *   kernel stack, its own 16/32 boundary state and its own place in
 *   the message queue. Context 0 is thread 0 - the shell, and every
 *   boot module, which still run one after another on it. A program
 *   started with WinExec gets a context of its own.
 *
 * **ONLY ONE CONTEXT RUNS AT A TIME**, which is the cooperative model
 * 3.1 had and the one a 1993 program was written against: the running
 * one hands over at GetMessage, WaitMessage, PeekMessage, Yield and
 * SendMessage to another task's window, and nowhere else. That is what
 * lets every global the 16-bit boundary keeps go on being a global - it
 * is saved and put back at the hand-over, which is the only place it
 * can change hands.
 */
#ifndef WIN311_TASK_H
#define WIN311_TASK_H

#include "types.h"
#include "win16.h"
#include "gdi.h"

#define TASK_MAX 16
#define CTX_MAX  16

/* The task whose code is running, or 0 for the system's own. */
int  task_cur(void);
int  task_alloc(const char *name);

/* Start a task's clock: WinExec's own start, and the disk's counters
   then. Reported the first time the task waits - see task.c. */
void task_time_from(int id, uint32_t t0, uint32_t cmds, uint32_t ms);
void task_free(int id);
int  task_set(int id);                  /* the previous one */
void task_set_instance(int id, WORD instance);
WORD task_instance(int id);
const char *task_name(int id);

/* The NE module's own name - "CCARD100" rather than "ccard200.exe" -
   which is what compat.c keys a program by. */
void task_set_module(int id, const char *module);
const char *task_module(int id);
int  task_count(void);
int  task_ctx(int id);                  /* the context it runs on, 0 if none */

/* ---- contexts --------------------------------------------------------- */

enum {
    CTX_FREE = 0,
    CTX_RUNNING,        /* holds the processor */
    CTX_READY,          /* wants it back whatever the queue says */
    CTX_IDLE,           /* in GetMessage: wants it when there is work */
    CTX_REPLY           /* in SendMessage: wants it for a reply or a send */
};

struct sendreq {
    struct sendreq *next;
    int      from;              /* the context waiting for the answer */
    HWND     hwnd;
    UINT     msg;
    WPARAM   wp;
    LPARAM   lp;
    LRESULT  result;
    volatile int done;
};

struct wctx {
    int      state;
    volatile int go;
    struct thread *thr;
    int      task;              /* the task running on it now */
    int      quit, quit_code;   /* PostQuitMessage's, per queue */
    int      send_depth;        /* InSendMessage's */
    /* The window and range its last PeekMessage or GetMessage asked for:
       whether it can be handed a WM_PAINT for one of its windows now. */
    HWND     flt_hwnd;
    UINT     flt_first, flt_last;
    struct sendreq *incoming;
    struct win16_state w16;
    char     curdir[128];
    char     cmdline[128];
    uint64_t dta;
    DWORD    dta_far;
    void   (*body)(void *);
    void    *arg;
};

int  ctx_cur(void);
struct wctx *ctx_get(int i);
int  ctx_alive(int i);
int  ctx_count(void);

/* A context of its own for `task`, which runs `body(arg)` the first time
   it is handed the processor. Returns its index, or -1. */
int  ctx_spawn(int task, const char *cmdline, void (*body)(void *), void *arg);

/* Hand the processor to `c` and wait to be given it back. */
void ctx_run(int c);

/* Nothing for this context: let another run, or idle if none can. */
void ctx_idle(void);

/* This one can go on, but another may have a turn first. */
void ctx_yield(void);

/* Ask the context that owns `hwnd` to call its procedure, and wait. */
LRESULT ctx_send(int c, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

/* The calling context is finished: hand over for the last time. */
void ctx_exit(void) __attribute__((noreturn));

/* Whether one context can paint now - see msgq.c's next_dirty. */
int  ctx_can_paint(int c);

#endif
