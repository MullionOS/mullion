/*
 * task.c - Win16 tasks, and handing the processor between them.
 *
 * See task.h for the two ideas, a task and a context. This file is the
 * table of each and the one operation that matters: handing over.
 *
 * **THE HAND-OVER IS A BATON, NOT A SCHEDULER.** Each context is a
 * kernel thread, and every one but the holder is blocked waiting for its
 * `go` flag. The holder decides who is next - the context whose queue has
 * something for it, a sender waiting for its answer, a task that asked
 * to be given a turn - sets that one's flag, wakes it, and blocks on its
 * own. Kernel threads are still preempted by the timer, and that does
 * not matter: the only threads that run Win16 code are these, and only
 * one of them is ever unblocked.
 *
 * What is saved at a hand-over is everything the 16/32 boundary keeps in
 * globals (see win16_state), the current directory and the DTA, which
 * DOS kept per process, and which task is running. TSS.RSP0 is per
 * thread already and the scheduler restores it.
 */

#include "task.h"
#include "thread.h"
#include "serial.h"
#include "blk.h"
#include "timer.h"
#include "dosfs.h"
#include "dosint.h"
#include "win16kernel.h"
#include "user.h"

/* ---- tasks ------------------------------------------------------------ */

struct task {
    int  in_use;
    int  ctx;
    WORD instance;
    char name[16];
    char module[16];            /* the NE module's own name, for compat.c */

    /* When WinExec began on it, and the disk's count then - reported
       once, the first time the task waits for a message. */
    uint32_t t0, cmds0, ms0;
    int      timed;
};

static struct task g_tasks[TASK_MAX];

static void copy(char *d, const char *s, int max)
{
    int i = 0;

    if (s) for (; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static struct wctx g_ctx[CTX_MAX];
static int         g_cur;          /* the context holding the processor */
static int         g_started;      /* context 0 recorded */

static void ctx0(void)
{
    if (g_started) return;
    g_started = 1;
    g_ctx[0].state = CTX_RUNNING;
    g_ctx[0].thr = thread_current();
    g_cur = 0;
}

int task_alloc(const char *name)
{
    int i;

    ctx0();
    for (i = 0; i < TASK_MAX; i++) {
        if (g_tasks[i].in_use) continue;
        g_tasks[i].in_use = 1;
        g_tasks[i].ctx = g_cur;
        g_tasks[i].instance = 0;
        g_tasks[i].module[0] = 0;
        g_tasks[i].timed = 0;
        copy(g_tasks[i].name, name, (int)sizeof(g_tasks[i].name));
        return i + 1;
    }
    kprintf("task: no free task slot for \"%s\", %d are running\n",
            name ? name : "?", TASK_MAX);
    return 0;
}

void task_free(int id)
{
    if (id < 1 || id > TASK_MAX) return;
    g_tasks[id - 1].in_use = 0;
}

int task_count(void)
{
    int i, n = 0;

    for (i = 0; i < TASK_MAX; i++) if (g_tasks[i].in_use) n++;
    return n;
}

int task_cur(void)
{
    return g_started ? g_ctx[g_cur].task : 0;
}

int task_set(int id)
{
    int old;

    ctx0();
    old = g_ctx[g_cur].task;
    g_ctx[g_cur].task = id;
    return old;
}

void task_set_instance(int id, WORD instance)
{
    if (id >= 1 && id <= TASK_MAX) g_tasks[id - 1].instance = instance;
}

WORD task_instance(int id)
{
    return id >= 1 && id <= TASK_MAX && g_tasks[id - 1].in_use
           ? g_tasks[id - 1].instance : 0;
}

void task_set_module(int id, const char *module)
{
    if (id >= 1 && id <= TASK_MAX)
        copy(g_tasks[id - 1].module, module, (int)sizeof(g_tasks[0].module));
}

const char *task_module(int id)
{
    return id >= 1 && id <= TASK_MAX && g_tasks[id - 1].in_use
           ? g_tasks[id - 1].module : "";
}

const char *task_name(int id)
{
    return id >= 1 && id <= TASK_MAX && g_tasks[id - 1].in_use
           ? g_tasks[id - 1].name : "";
}

int task_ctx(int id)
{
    if (id < 1 || id > TASK_MAX || !g_tasks[id - 1].in_use) return 0;
    return g_tasks[id - 1].ctx;
}

/* ---- contexts --------------------------------------------------------- */

int ctx_cur(void)
{
    return g_started ? g_cur : 0;
}

struct wctx *ctx_get(int i)
{
    ctx0();
    if (i < 0 || i >= CTX_MAX) return NULL;
    return &g_ctx[i];
}

int ctx_alive(int i)
{
    return i >= 0 && i < CTX_MAX && (i == 0 || g_ctx[i].state != CTX_FREE);
}

int ctx_count(void)
{
    int i, n = 0;

    for (i = 0; i < CTX_MAX; i++) if (ctx_alive(i)) n++;
    return n;
}

/*
 * **A CONTEXT THAT IS WAITING FOR A REPLY CANNOT PAINT**, and that is
 * the whole of this question. Painting is back to front with one
 * clipping rectangle, so a window must not paint while one behind it is
 * still dirty - but a dirty window whose task is blocked in SendMessage
 * would then hold up every window in front of it until that task's
 * answer came, which may itself be waiting on one of them.
 */
int ctx_can_paint(int c)
{
    if (!ctx_alive(c)) return 0;
    return g_ctx[c].state != CTX_REPLY;
}

/* Save what the boundary keeps for `c`, or put it back. */
static void save(struct wctx *c)
{
    const char *d = dos_curdir();

    win16_state_save(&c->w16);
    copy(c->curdir, d, (int)sizeof(c->curdir));
    dos_dta_get(&c->dta, &c->dta_far);
}

static void load(struct wctx *c)
{
    win16_state_load(&c->w16);
    dos_set_curdir(c->curdir);
    dos_dta_set(c->dta, c->dta_far);
    if (c != &g_ctx[0] || c->task) w16_set_cmdline(c->cmdline);
}

static void service(void);

/*
 * The hand-over. Saved BEFORE the other is woken, because once it is
 * awake it may run - the timer can preempt this thread between the wake
 * and the block - and it puts its own state into the same globals.
 */
static void handover(int n)
{
    struct wctx *me = &g_ctx[g_cur], *to = &g_ctx[n];

    /* The holder records its own thread, which is what gives context 0
       one: it was set up before the scheduler had a thread to name. */
    me->thr = thread_current();
    save(me);
    me->go = 0;
    g_cur = n;
    to->go = 1;
    thread_unblock(to->thr);
    while (!me->go) thread_block_unless(&me->go);

    /* Given back: whoever did it set g_cur to us first. */
    load(me);
    me->state = CTX_RUNNING;
    service();
}

/*
 * Does `c` want the processor? Asked of every context but the holder, in
 * passes: a sender whose answer is in (pick does that one), a context
 * with a send to answer, one that asked for a turn, and one whose queue
 * has something for it.
 */
static int wants(int c, int pass)
{
    struct wctx *x = &g_ctx[c];

    if (!ctx_alive(c) || c == g_cur) return 0;
    /*
     * **A CONTEXT WITH SOMETHING TO DO COMES BEFORE ONE THAT ONLY
     * YIELDED**, as 3.1's scheduler ran a task with events ahead of one
     * whose event count was nought. The other order starved a waiting
     * context while two polling ones handed the processor back and forth:
     * Office 4.3's ACMSETUP and its bootstrap both poll, so Program
     * Manager, idle with ACMSETUP's DDE request posted to it, ran 8.3
     * seconds later - after ACMSETUP had timed out, freed its command
     * block and reported it could not make a group.
     */
    switch (pass) {
    case 1:                 /* a send waiting to be answered */
        return x->incoming != NULL;
    case 2:
        return x->state == CTX_IDLE && msgq_ctx_has_work(c);
    case 3:
        return x->state == CTX_READY;
    }
    return 0;
}

/* The replies a context is waiting for: one per context, on its stack. */
static struct sendreq *g_waiting[CTX_MAX];

static int pick(void)
{
    int pass, k;

    for (pass = 0; pass < 4; pass++) {
        for (k = 1; k <= CTX_MAX; k++) {
            int c = (g_cur + k) % CTX_MAX;

            if (!ctx_alive(c) || c == g_cur) continue;
            if (pass == 0) {
                if (g_ctx[c].state == CTX_REPLY && g_waiting[c]
                    && g_waiting[c]->done)
                    return c;
                continue;
            }
            if (wants(c, pass)) return c;
        }
    }
    return -1;
}

void ctx_run(int c)
{
    ctx0();
    if (!ctx_alive(c) || c == g_cur) return;
    g_ctx[g_cur].state = CTX_READY;
    handover(c);
}

void task_time_from(int id, uint32_t t0, uint32_t cmds, uint32_t ms)
{
    if (id < 1 || id > TASK_MAX) return;
    g_tasks[id - 1].t0 = t0;
    g_tasks[id - 1].cmds0 = cmds;
    g_tasks[id - 1].ms0 = ms;
    g_tasks[id - 1].timed = 1;
}

/*
 * **HOW LONG A PROGRAM TOOK TO START, AND HOW MUCH OF IT WAS THE DISK**,
 * said once per task at the moment it first has nothing to do. The first
 * real notebook took four to five seconds to start Office Manager and
 * the log had no clock in it; this is the line that says whether the
 * next such number is the stick, the program, or us.
 */
static void task_say_ready(int id)
{
    struct task *t;
    uint32_t cmds, sec, ms;

    if (id < 1 || id > TASK_MAX) return;
    t = &g_tasks[id - 1];
    if (!t->in_use || t->timed != 1) return;
    t->timed = 2;
    blk_stats(&cmds, &sec, &ms);
    kprintf("task: \"%s\" ready after %u ms, of which %u in %u disk "
            "commands\n", t->name, (uint32_t)(timer_ms() - t->t0),
            ms - t->ms0, cmds - t->cmds0);
}

void ctx_idle(void)
{
    int n;

    if (!g_started) { thread_yield(); return; }
    task_say_ready(g_ctx[g_cur].task);
    service();
    n = pick();
    if (n < 0) { thread_yield(); return; }
    g_ctx[g_cur].state = CTX_IDLE;
    handover(n);
}

void ctx_yield(void)
{
    int n;

    if (!g_started) return;
    service();
    n = pick();
    if (n < 0) return;
    g_ctx[g_cur].state = CTX_READY;
    handover(n);
}

/*
 * **THE SENDS ADDRESSED TO THIS CONTEXT, ANSWERED.** Called whenever it
 * is given the processor, which is the only moment it can be: a context
 * that is not running is blocked inside a hand-over, and this is the
 * first thing it does on the way out of one. The window procedure runs
 * on this context's own stack, which is the point - a Win16 program's
 * near pointers assume SS is its own DGROUP.
 *
 * The sender is handed the processor straight back once its answer is
 * in, which is what 3.1 did: SendMessage returns when the reply exists,
 * not when the receiver next happens to yield.
 */
static void service(void)
{
    struct wctx *me = &g_ctx[g_cur];
    struct sendreq *r;

    while ((r = me->incoming) != NULL) {
        me->incoming = r->next;
        me->send_depth++;
        r->result = msgq_send_local(r->hwnd, r->msg, r->wp, r->lp);
        me->send_depth--;
        r->done = 1;
        if (ctx_alive(r->from) && g_ctx[r->from].state == CTX_REPLY) {
            me->state = CTX_READY;
            handover(r->from);
        }
    }
}

LRESULT ctx_send(int c, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct sendreq r, **tail;
    int me;

    ctx0();
    me = g_cur;
    if (!ctx_alive(c) || c == me)
        return msgq_send_local(hwnd, msg, wp, lp);

    r.next = NULL;
    r.from = me;
    r.hwnd = hwnd;
    r.msg = msg;
    r.wp = wp;
    r.lp = lp;
    r.result = 0;
    r.done = 0;

    for (tail = &g_ctx[c].incoming; *tail; tail = &(*tail)->next) {}
    *tail = &r;

    g_waiting[me] = &r;
    while (!r.done) {
        int n;

        g_ctx[me].state = CTX_REPLY;
        n = pick();
        if (n < 0) {
            /* The receiver went away with the request still queued. */
            if (!ctx_alive(c)) break;
            thread_yield();
            continue;
        }
        handover(n);
    }
    g_waiting[me] = NULL;
    g_ctx[me].state = CTX_RUNNING;

    /* A receiver that ended without answering leaves it on no list. */
    if (!r.done && ctx_alive(c)) {
        for (tail = &g_ctx[c].incoming; *tail; tail = &(*tail)->next)
            if (*tail == &r) { *tail = r.next; break; }
    }
    return r.result;
}

/* ---- starting and ending ---------------------------------------------- */

static void entry(void *arg)
{
    struct wctx *me = (struct wctx *)arg;

    /* Created runnable; wait to be handed the processor like anybody. */
    while (!me->go) thread_block_unless(&me->go);
    load(me);
    me->state = CTX_RUNNING;
    me->body(me->arg);
    ctx_exit();
}

int ctx_spawn(int task, const char *cmdline, void (*body)(void *), void *arg)
{
    int i;

    ctx0();
    for (i = 1; i < CTX_MAX; i++) {
        struct wctx *c = &g_ctx[i];

        if (c->state != CTX_FREE) continue;
        c->go = 0;
        c->task = task;
        c->quit = c->quit_code = 0;
        c->send_depth = 0;
        c->flt_hwnd = 0;
        c->flt_first = c->flt_last = 0;
        c->incoming = NULL;
        c->body = body;
        c->arg = arg;
        copy(c->cmdline, cmdline, (int)sizeof(c->cmdline));
        copy(c->curdir, dos_curdir(), (int)sizeof(c->curdir));
        c->dta = 0;
        c->dta_far = 0;
        if (!win16_state_fresh(&c->w16)) {
            kprintf("task: no scratch stack for a new context\n");
            return -1;
        }
        /* A program's call chain goes thirty-two levels deep; twice the
           shell's stack is room for that and an interrupt at the bottom. */
        c->thr = thread_create("win16 task", entry, c, 131072);
        if (!c->thr) {
            win16_state_release(&c->w16);
            return -1;
        }
        c->state = CTX_READY;
        if (task >= 1 && task <= TASK_MAX) g_tasks[task - 1].ctx = i;
        kprintf("task: context %d for task %d \"%s\"\n", i, task,
                task_name(task));
        return i;
    }
    kprintf("task: no free context, %d are running\n", CTX_MAX);
    return -1;
}

void ctx_exit(void)
{
    struct wctx *me = &g_ctx[g_cur];
    struct sendreq *r;
    int n, mine = g_cur;

    /* Anything still addressed to it is answered with nothing. */
    while ((r = me->incoming) != NULL) {
        me->incoming = r->next;
        r->result = 0;
        r->done = 1;
    }
    win16_state_release(&me->w16);
    me->state = CTX_FREE;

    n = pick();
    if (n < 0) n = 0;
    kprintf("task: context %d finished, handing over to %d\n", mine, n);
    {
        struct wctx *to = &g_ctx[n];

        g_cur = n;
        to->go = 1;
        thread_unblock(to->thr);
    }
    thread_exit();
    for (;;) {}
}
