/*
 * event.c - the single input queue both PS/2 devices feed.
 *
 * One queue, not one per device, because the ordering between a click and
 * the keystroke next to it is information: Win16 applications rely on it.
 * Producers run in interrupt context and must never block, so a full queue
 * drops rather than waits, and says so.
 *
 * The queue holds one slot empty to distinguish full from empty without a
 * separate count that both sides would have to update atomically.
 */

#include "event.h"
#include "timer.h"
#include "io.h"
#include "serial.h"
#include "user.h"       /* WM_KEYDOWN, for the self-test at the end */

#define QUEUE_LEN 64

static MSG      g_queue[QUEUE_LEN];
static unsigned g_head;                 /* written by producers */
static unsigned g_tail;                 /* written by the consumer */
static uint32_t g_dropped;

/* Where the mouse was last seen, so keyboard messages carry a sane pt the
   way the real queue did. */
static POINT g_last_pt;

static void enqueue(const MSG *m)
{
    unsigned next = (g_head + 1) % QUEUE_LEN;

    if (next == g_tail) {
        /* Log the first drop and then every 64th, so a stuck consumer is
           visible in the log without the log itself becoming the problem. */
        if ((g_dropped % 64) == 0)
            kprintf("evt: queue full, dropping (total %u)\n", g_dropped + 1);
        g_dropped++;
        return;
    }

    g_queue[g_head] = *m;
    g_head = next;
}

void event_post(WORD message, WORD wParam, DWORD lParam)
{
    MSG m;

    m.hwnd    = 0;
    m.message = message;
    m.wParam  = wParam;
    m.lParam  = lParam;
    m.time    = timer_ms();
    m.pt      = g_last_pt;

    enqueue(&m);
}

/*
 * **A MOUSE MOVE THE SYSTEM OWES RATHER THAN ONE THE MOUSE MADE**, kept
 * beside the queue rather than in it: it is produced only when the queue
 * is otherwise empty, and a real move arriving first makes it unneeded.
 * ReleaseCapture is what owes one - see window.c. Kept out of the queue
 * so that nothing waiting there is mistaken for input somebody gave.
 */
static MSG g_synth;
static int g_synth_set;

void event_synth_move(WORD wParam, int x, int y)
{
    uint32_t flags = irq_save();

    g_synth.hwnd    = 0;
    g_synth.message = WM_MOUSEMOVE;
    g_synth.wParam  = wParam;
    g_synth.lParam  = MAKELONG(x, y);
    g_synth.time    = timer_ms();
    g_synth.pt.x    = (int16_t)x;
    g_synth.pt.y    = (int16_t)y;
    g_synth_set     = 1;
    irq_restore(flags);
}

void event_post_mouse(WORD message, WORD wParam, int x, int y)
{
    MSG m;

    if (message == WM_MOUSEMOVE) g_synth_set = 0;

    g_last_pt.x = (int16_t)x;
    g_last_pt.y = (int16_t)y;

    m.hwnd    = 0;
    m.message = message;
    m.wParam  = wParam;
    m.lParam  = MAKELONG(x, y);
    m.time    = timer_ms();
    m.pt      = g_last_pt;

    enqueue(&m);
}

int event_empty(void)
{
    return g_head == g_tail;
}

/*
 * Interrupts are held off only for the copy. Producers touch g_head and the
 * slot they own; the consumer touches g_tail. The window where both could
 * disagree is this handful of instructions.
 */
int event_get(MSG *out)
{
    uint32_t flags = irq_save();
    int got = 0;

    if (g_head != g_tail) {
        *out  = g_queue[g_tail];
        g_tail = (g_tail + 1) % QUEUE_LEN;
        got = 1;
    } else if (g_synth_set) {
        *out = g_synth;
        g_synth_set = 0;
        got = 1;
    }

    irq_restore(flags);
    return got;
}

/*
 * **THE SAME READ WITHOUT THE REMOVE**, which is what `PM_NOREMOVE`
 * means and which PeekMessage had no way to do until 16.49: it took the
 * event off this queue whatever the caller asked for, so a program that
 * peeked to see whether a key was waiting CONSUMED it and then found
 * nothing when it looked for real.
 *
 * It is a separate entry point rather than a flag on `event_get`
 * because the two have different hazards: a get is the only thing that
 * may advance the tail, and a peek must be unable to.
 */
int event_peek(MSG *out)
{
    uint32_t flags = irq_save();
    int got = 0;

    if (g_head != g_tail) {
        *out = g_queue[g_tail];
        got = 1;
    } else if (g_synth_set) {
        *out = g_synth;
        got = 1;
    }

    irq_restore(flags);
    return got;
}

uint32_t event_dropped(void)
{
    return g_dropped;
}

/*
 * **WHAT THIS CHECKS AND WHAT IT DELIBERATELY CANNOT.**
 *
 * It checks `event_peek`: that a look reports the head, that two looks
 * in a row report the same event, that a `event_get` afterwards still
 * finds it, and that a look at an empty queue answers FALSE without
 * touching the caller's structure.
 *
 * **IT CANNOT CHECK THAT PeekMessage CALLS IT**, which is the bug
 * CARDFILE actually had - its own `PeekMessage(..., PM_NOREMOVE)`
 * consumed every keystroke before its loop could ask for one. Reaching
 * that from here would mean calling `PeekMessage` at init time, and
 * that function paints the desktop, blinks the caret, moves the pointer
 * and drains three drivers before it looks at a queue.
 *
 * `apitest.exe` cannot reach it either, and the reason is sharper: its
 * input pass runs with a WH_JOURNALPLAYBACK hook installed, and a
 * playback hook SUPPRESSES THE REAL QUEUE ENTIRELY - which is the
 * hook's whole purpose. So its PM_NOREMOVE bit exercises the hook's own
 * `remove_it`, not this. That was found by running the fault: making
 * PeekMessage consume again cost neither check a single bit.
 *
 * **So the queue path's look is checked by a photograph**, on exactly
 * the terms 16.47 recorded for `wm_drag_hittest`: the fault run is how
 * you find out that it is the only check there is.
 */
void event_peek_selftest(void)
{
    MSG a, b, c;
    int score = 0, owed;
    uint32_t flags;

    /*
     * The queue is the machine's own and a self-test must give it back
     * exactly as it found it, so this runs only on an empty one and
     * drains what it posted. At init that is the ordinary case; if
     * something has already typed, the check says so and does nothing
     * rather than eating somebody's keystroke.
     */
    flags = irq_save();
    if (!event_empty()) {
        irq_restore(flags);
        kprintf("evt: peek selftest skipped, the queue is not empty\n");
        return;
    }
    irq_restore(flags);

    /* An owed mouse move is not the queue's, and bit 0 asks about an
       empty QUEUE - so it is set aside for the check and put back. */
    owed = g_synth_set;
    g_synth_set = 0;

    /*
     * Everything the bits below read is given a value the queue cannot
     * produce, so a peek that answers FALSE and writes nothing leaves
     * them exactly as they are - which is bit 0, and is also what stops
     * a later bit reading a field nobody wrote.
     */
    a.message = b.message = 0xBEEF;
    a.wParam  = b.wParam = c.wParam = 0xBEEF;

    /* 0. A look at an empty queue answers FALSE and writes nothing. */
    if (!event_peek(&a) && a.message == 0xBEEF) score |= 1 << 0;

    event_post(WM_KEYDOWN, 'Q', 0x00100001L);
    event_post(WM_KEYDOWN, 'Z', 0x00200001L);

    /* 1-2. It reports the HEAD, which is the first of the two. */
    if (event_peek(&a) && a.message == WM_KEYDOWN) score |= 1 << 1;
    if (a.wParam == 'Q') score |= 1 << 2;

    /* 3. And twice in a row is the same event, which is the whole of
          what "without the remove" means. */
    if (event_peek(&b) && b.message == a.message && b.wParam == a.wParam)
        score |= 1 << 3;

    /* 4-5. So the get still finds it, and then finds the SECOND one -
            a peek that advanced would leave 'Z' here instead. */
    if (event_get(&c) && c.wParam == 'Q') score |= 1 << 4;
    if (event_get(&c) && c.wParam == 'Z' && event_empty()) score |= 1 << 5;
    g_synth_set = owed;

    if (score == 63)
        kprintf("evt: peek selftest OK, %d of 63\n", score);
    else
        kprintf("evt: PEEK SELFTEST WRONG, %d of 63\n", score);
}

void event_init(void)
{
    g_head = g_tail = 0;
    g_dropped = 0;
    g_last_pt.x = 0;
    g_last_pt.y = 0;
    kprintf("evt: queue ready, %u slots\n", (uint32_t)QUEUE_LEN);
}
