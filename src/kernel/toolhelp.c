/*
 * toolhelp.c - the notification pair, milestone 16.36.
 *
 * See toolhelp.h for what these are and which of the fourteen
 * notifications are real here. This file is the table, the delivery and
 * the one difference from 1993 that is worth stating out loud.
 */

#include "task.h"
#include "toolhelp.h"
#include "win16.h"
#include "win16kernel.h"
#include "serial.h"

/*
 * **FOUR, AND THE SWEEP IS BESIDE THE TABLE RATHER THAN AFTER THE BUG**,
 * which 16.23 settled as the way to add one of these. Nothing in the
 * distribution registers more than one notification; four is room for a
 * program that registers, forgets and registers again.
 */
#define NOTIFY_MAX 4

struct notify {
    int      in_use;
    int      task;
    WORD     htask;             /* whose registration this is */
    WORD     ds;                /* and the DGROUP its callback needs */
    DWORD    fn;
    WORD     flags;
};

static struct notify g_notify[NOTIFY_MAX];

/*
 * Delivery is not re-entrant: a callback that started a program would
 * otherwise be told about its own child from inside itself. Windows had
 * the same guard and for the same reason.
 */
static int g_in_notify;

static struct notify *find(WORD htask)
{
    int i;

    for (i = 0; i < NOTIFY_MAX; i++)
        if (g_notify[i].in_use && g_notify[i].htask == htask)
            return &g_notify[i];
    return NULL;
}

BOOL toolhelp_notify_register(WORD htask, DWORD lpfn, WORD flags)
{
    struct win16_ctx c;
    struct notify *n;
    int i;

    if (!lpfn) return FALSE;
    if (!win16_context(&c) || !c.ds) return FALSE;

    /* Zero is the calling task, which is what every caller passes. */
    if (!htask) htask = W16GetCurrentTask();
    if (!htask) return FALSE;

    /*
     * **NF_TASKSWITCH AND NF_RIP ARE ACCEPTED AND ADD NOTHING**, and
     * saying so once is better than pretending. The first asks for
     * NFY_TASKIN and NFY_TASKOUT on every switch between tasks, and this
     * kernel runs one Win16 task at a time so there are no switches to
     * report; the second asks for NFY_RIP, which is a fatal-error
     * notification the kernel raises on its way down, and 16.7 ends a
     * faulting task rather than reporting it to another one.
     */
    if (flags & ~(WORD)(NF_TASKSWITCH | NF_RIP)) {
        kprintf("thlp: NotifyRegister flags 0x%04x, only the low two are "
                "defined\n", (unsigned)flags);
    } else if (flags) {
        static int said;

        if (!said) {
            said = 1;
            kprintf("thlp: NotifyRegister asked for task switches or RIP; "
                    "one task runs at a time here and a fault ends it, so "
                    "neither has anything to report\n");
        }
    }

    /* Registering twice replaces, which is what a program that forgot to
       unregister would otherwise leak a slot to. */
    n = find(htask);
    if (!n) {
        for (i = 0; i < NOTIFY_MAX; i++)
            if (!g_notify[i].in_use) { n = &g_notify[i]; break; }
    }
    if (!n) {
        kprintf("thlp: no room to record another notification, %d in use\n",
                NOTIFY_MAX);
        return FALSE;
    }

    n->in_use = 1;
    n->task   = task_cur();
    n->htask  = htask;
    n->ds     = c.ds;
    n->fn     = lpfn;
    n->flags  = flags;
    return TRUE;
}

BOOL toolhelp_notify_unregister(WORD htask)
{
    struct notify *n;

    if (!htask) htask = W16GetCurrentTask();
    n = find(htask);
    if (!n) return FALSE;

    n->in_use = 0;
    n->fn     = 0;
    return TRUE;
}

/*
 * **THE CALLBACK RUNS ON THE REGISTRANT'S OWN LIVE CONTEXT**, which is
 * 16.19's rule for the sixth time: a 16-bit callback's first statement is
 * usually a write to a static, a static is an offset into DS, and one
 * entered with anybody else's data segment faults two instructions in.
 *
 * **AND THE REGISTRANT IS THE CURRENT TASK AT BOTH MOMENTS, WHICH IS WHY
 * THIS WORKS AT ALL.** The two notifications fire from inside WinExec -
 * one before the child's entry point is entered and one after its run has
 * returned - and at both of those the live 16-bit context is still the
 * caller's, because the child has not started or has already stopped. So
 * `win16_context` gives a stack that is genuinely available, rather than
 * a stack pointer captured at registration time with the registrant's own
 * frames now standing above it.
 *
 * The data segment recorded at registration is therefore a CHECK rather
 * than a source: if the task about to be notified is not the one running,
 * the callback is skipped and said so. Calling it anyway would be a far
 * call onto a stack somebody else is using.
 *
 * **ONE STATED DIFFERENCE FROM 1993.** In Windows a notification fired
 * with the task it was ABOUT current, so a callback could ask
 * GetCurrentTask and learn which task had started or exited. Here it
 * necessarily runs on the registrant's context, so GetCurrentTask inside
 * one answers the REGISTRANT. What a program can rely on either way is
 * `dwData`, which carries what the documentation says it carries.
 */
void toolhelp_notify(WORD id, DWORD data)
{
    struct win16_ctx c;
    int i;

    if (g_in_notify) return;
    if (!win16_context(&c) || !c.ds) return;

    for (i = 0; i < NOTIFY_MAX; i++) {
        struct notify *n = &g_notify[i];
        WORD args[3];

        if (!n->in_use || !n->fn) continue;

        if (n->ds != c.ds) {
            kprintf("thlp: notification %u not delivered to task 0x%04x, "
                    "which is not the one running\n",
                    (unsigned)id, (unsigned)n->htask);
            continue;
        }

        /*
         * PASCAL, left to right: the id then the DWORD, whose HIGH word
         * goes first so its low half lands at the lower address. That is
         * the convention 16.15's LineDDA got backwards, in this same
         * kernel, a week after it had been written down.
         */
        args[0] = id;
        args[1] = (WORD)(data >> 16);
        args[2] = (WORD)(data & 0xFFFF);

        g_in_notify = 1;
        win16_call_on(n->fn, c.ss, c.sp, c.ds, args, 3);
        g_in_notify = 0;
    }
}

void toolhelp_task_ended(int task)
{
    int i;

    for (i = 0; i < NOTIFY_MAX; i++)
        if (g_notify[i].in_use && g_notify[i].task == task) {
            g_notify[i].in_use = 0;
            g_notify[i].fn     = 0;
        }
}

/*
 * The table and the lifetime, checked without a 16-bit module - which is
 * what makes it checkable at all: a registration whose callback would be
 * ENTERED needs a program, and what can be asserted from here is the
 * bookkeeping around it. `apitest.exe`'s own pass is the other half.
 *
 * Six bits, and the fourth is the one that matters: a task that ends
 * takes its registration with it, because a callback that outlives its
 * module is a far call into reissued selectors.
 */
int toolhelp_selftest(void)
{
    int score = 0;
    struct notify saved[NOTIFY_MAX];
    int i;

    /* The table belongs to whatever is running; put it back afterwards,
       because a boot check that clears it would unregister a program's
       notification on its way past. */
    for (i = 0; i < NOTIFY_MAX; i++) saved[i] = g_notify[i];
    for (i = 0; i < NOTIFY_MAX; i++) g_notify[i].in_use = 0;

    /* A registration with no callback is refused rather than recorded. */
    if (!toolhelp_notify_register(0x1234, 0, NF_NORMAL)) score |= 1;

    /* One that names a task explicitly needs no 16-bit context for the
       task handle, only for the data segment - so this is the half the
       kernel can reach. */
    g_notify[0].in_use = 1;
    g_notify[0].htask  = 0x1234;
    g_notify[0].ds     = 0x00AF;
    g_notify[0].fn     = 0x000F0100ul;
    g_notify[0].task   = 15;
    if (find(0x1234) == &g_notify[0]) score |= 2;
    if (!find(0x5678))               score |= 4;

    toolhelp_task_ended(15);
    if (!find(0x1234)) score |= 8;

    /* And unregistering something nobody registered is FALSE rather than
       a silent success, which is what a program checks. */
    if (!toolhelp_notify_unregister(0x1234)) score |= 16;

    /* Delivery with an empty table reaches nothing and does not fault,
       which is the ordinary case on a machine where nothing registered. */
    toolhelp_notify(NFY_EXITTASK, 0);
    score |= 32;

    for (i = 0; i < NOTIFY_MAX; i++) g_notify[i] = saved[i];

    kprintf("thlp: selftest %s, %d of 63\n",
            score == 63 ? "OK" : "WRONG", score);
    return score;
}

/* ------------------------------------------------------------------ */
/* The two entry points                                               */
/* ------------------------------------------------------------------ */

/*
 * **THE CALLBACK ARRIVES AS A FAR POINTER AND STAYS ONE.** It is not
 * marshalled and must not be: what is recorded is the address 16-bit
 * code will be entered at, and converting it to something this kernel
 * can dereference would be converting the one value that is never
 * dereferenced here. That is the same reasoning `hook.c` records for
 * DefHookProc.
 */
BOOL W16NotifyRegister(WORD htask, DWORD lpfn, WORD flags)
{
    return toolhelp_notify_register(htask, lpfn, flags);
}

BOOL W16NotifyUnregister(WORD htask)
{
    return toolhelp_notify_unregister(htask);
}
