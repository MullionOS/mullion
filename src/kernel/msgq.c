/*
 * msgq.c - the message loop: routing, posting, dispatch.
 *
 * Three sources feed PeekMessage, in priority order:
 *
 *   1. the posted queue, from PostMessage and TranslateMessage
 *   2. the raw input queue, which the PS/2 handlers fill
 *   3. WM_PAINT, synthesised for any window with an invalid area
 *
 * Paint comes last and is not queued, which is the part worth understanding.
 * A window that is invalidated ten times before the loop gets round to it
 * receives one WM_PAINT, not ten, because the request lives in the window's
 * update rectangle rather than in a queue. That is why a 3.x application
 * could invalidate freely in a tight loop without drowning.
 */

#include "taskman.h"
#include "winsock16.h"
#include "task.h"
#include "profile.h"
#include "mci.h"
#include "mmsys.h"
#include "comm.h"
#include "user.h"
#include "scroll.h"
#include "window.h"
#include "control.h"
#include "caret.h"
#include "win16.h"
#include "wintimer.h"
#include "timer.h"
#include "cursor.h"
#include "fb.h"

#include "event.h"
#include "hook.h"
#include "keyboard.h"
#include "ps2.h"
#include "io.h"
#include "thread.h"
#include "serial.h"
#include "screenlog.h"
#include "bootlog.h"
#include "usb.h"
#include "update.h"
#include "registry.h"
void mm_timer_deliver(void);
#include "sysexit.h"
#include "wifi_kern.h"
#include "smbsrv.h"
#include "netpub.h"

#define POST_QUEUE_LEN 64

static MSG      g_posted[POST_QUEUE_LEN];
static unsigned g_head, g_tail;

/*
 * **WHOSE QUEUE EACH POSTED MESSAGE IS IN.** 3.1 gave every task a
 * queue of its own, and one ring with the owner beside each entry is
 * the same thing: a task takes the first message that is its own and
 * leaves the rest where they are. See task.h. The quit is per queue as
 * well, which is what makes PostQuitMessage end one program rather than
 * every program.
 */
static int      g_post_ctx[POST_QUEUE_LEN];

#define g_quitting  (ctx_get(ctx_cur())->quit)
#define g_quit_code (ctx_get(ctx_cur())->quit_code)

/* The window the pointer was last over, so that leaving one and entering
   another can eventually generate the right messages. */
static HWND     g_last_mouse;

/* Where the pointer was when the last message was taken out of the raw
   queue, which is what GetMessagePos answers with. A message carries the
   position it was posted at; asking the hardware again would answer a
   different question. */
static POINT    g_last_pos;
static DWORD    g_last_time;    /* GetMessageTime, beside the position */

POINT msgq_last_pos(void)
{
    return g_last_pos;
}

DWORD msgq_last_time(void)
{
    return g_last_time;
}

/*
 * Double clicks. A class has to ask for them with CS_DBLCLKS; without it
 * a window is told about two ordinary presses, which is the documented
 * behaviour and not an oversight to paper over. The sequence 3.x sent is
 * down, up, double-click, up: the second press is promoted rather than an
 * extra message being invented.
 *
 * 500 ms is the documented default double-click time. The slop - how far
 * the pointer may travel between the two presses - was not documented for
 * 3.x and is a guess, recorded as such.
 */
#define DBLCLK_MS     500

/*
 * **500 IS THE DOCUMENTED DEFAULT AND IS ALREADY THE NUMBER THIS KERNEL
 * DOUBLE-CLICKS BY**, which is the whole reason this answers from
 * DBLCLK_MS rather than from a constant of its own: two copies of one
 * measurement is how the one nobody uses drifts, the rule
 * GetSystemMetrics has followed since 16.6.
 *
 * Setting it is accepted and is a real change, because a program that
 * offers the user a slider has to be able to move it - and the shell's
 * own hit test reads the same variable.
 */
static UINT g_dblclk_ms = DBLCLK_MS;

UINT GetDoubleClickTime(void)
{
    return g_dblclk_ms;
}

void SetDoubleClickTime(UINT ms)
{
    /* Zero means "put the default back", which is what the
       documentation says and what a Control Panel reset sends. */
    g_dblclk_ms = ms ? ms : DBLCLK_MS;
}
#define DBLCLK_SLOP     4

static DWORD    g_click_time;
static POINT    g_click_pt;
static HWND     g_click_hwnd;

static int near_enough(int a, int b)
{
    int d = a - b;
    return (d < 0 ? -d : d) <= DBLCLK_SLOP;
}


/*
 * **HWND_BROADCAST, 0xFFFF, IS EVERY TOP-LEVEL WINDOW**, which is how a
 * DDE client finds a server: it broadcasts WM_DDE_INITIATE naming the
 * application it wants and whoever is it answers. Office 4.2's setup
 * talks to Program Manager that way, and with nothing answering it
 * reported "Unable to start DDE communication with Program Manager".
 */
#define HWND_BROADCAST_ 0xFFFF

static BOOL post_to(int ctx, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

BOOL PostMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if ((WORD)hwnd == HWND_BROADCAST_) {
        HWND all[MAX_WINDOWS];
        int i, n = win_children(0, all, MAX_WINDOWS);

        for (i = 0; i < n; i++) PostMessage(all[i], msg, wp, lp);
        return TRUE;
    }
    return post_to(hwnd ? win_ctx(hwnd) : ctx_cur(), hwnd, msg, wp, lp);
}

/*
 * **PostAppMessage IS A POST WITH NO WINDOW, TO SOMEBODY ELSE'S QUEUE** -
 * which is what a window of zero already means for the poster's own
 * queue, so the only new thing is which queue. Excel's tutorial player
 * imports it to talk to the task that started it.
 */
BOOL msgq_post_app(int ctx, UINT msg, WPARAM wp, LPARAM lp)
{
    return post_to(ctx, 0, msg, wp, lp);
}

static BOOL post_to(int ctx, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    unsigned next = (g_head + 1) % POST_QUEUE_LEN;
    MSG *m;

    if (next == g_tail) {
        kprintf("usr: posted queue full, dropping 0x%04x\n", (uint32_t)msg);
        return FALSE;
    }

    m = &g_posted[g_head];
    m->hwnd    = hwnd;
    m->message = (WORD)msg;
    m->wParam  = wp;
    m->lParam  = lp;
    m->time    = 0;
    m->pt.x    = 0;
    m->pt.y    = 0;
    g_post_ctx[g_head] = ctx;

    g_head = next;
    return TRUE;
}

/*
 * **A MESSAGE POSTED TO A WINDOW DIES WITH THE WINDOW.** It did not:
 * the ring kept it, and handles are reused, so the next window to be
 * given the same number received it - a WM_CLOSE meant for a boot
 * module's window closing whatever window inherited the handle. Found
 * hunting the first boot on real silicon, where Program Manager closed
 * on the message loop's first pass with no input in the log. The ring
 * is compacted in order, so what survives keeps its sequence.
 */
void msgq_window_gone(HWND h)
{
    unsigned i, out = g_tail, dropped = 0;
    WORD first = 0, last = 0;

    for (i = g_tail; i != g_head; i = (i + 1) % POST_QUEUE_LEN) {
        if (g_posted[i].hwnd == h && h) {
            if (!dropped) first = g_posted[i].message;
            last = g_posted[i].message;
            dropped++;
            continue;
        }
        if (out != i) {
            g_posted[out] = g_posted[i];
            g_post_ctx[out] = g_post_ctx[i];
        }
        out = (out + 1) % POST_QUEUE_LEN;
    }
    g_head = out;
    if (dropped)
        kprintf("usr: %u message(s) posted to window %u dropped with it, "
                "0x%04x .. 0x%04x\n", dropped, (uint32_t)h,
                (uint32_t)first, (uint32_t)last);
}

/* What is waiting, said once - when the shell's loop starts. */
void msgq_report(const char *when)
{
    unsigned i, n = 0;

    for (i = g_tail; i != g_head; i = (i + 1) % POST_QUEUE_LEN, n++)
        kprintf("usr: posted %s: window %u message 0x%04x wParam 0x%04x "
                "lParam 0x%08x\n", when, (uint32_t)g_posted[i].hwnd,
                (uint32_t)g_posted[i].message, (uint32_t)g_posted[i].wParam,
                (uint32_t)g_posted[i].lParam);
    kprintf("usr: %u message(s) posted %s, quit %s\n", n, when,
            g_quitting ? "pending" : "not pending");
}

void PostQuitMessage(int code)
{
    g_quitting = 1;
    g_quit_code = code;
}

/*
 * Take a pending quit back.
 *
 * The boot check posts one before running a 16-bit module so that a
 * program with a message loop finishes instead of owning the machine -
 * see main.c. A module that has no message loop never looks at it, so
 * the flag would still be set when the kernel's own loop started, and
 * the shell would quit before it drew anything.
 */
void msgq_clear_quit(void)
{
    g_quitting = 0;
    g_quit_code = 0;
}

/*
 * **HOW DEEP INSIDE SendMessage WE ARE**, which is the whole of what
 * InSendMessage answers - and it is a question a program asks in order
 * to decide whether it may do something slow or put up a dialog. In
 * 1993 the reason was that a SendMessage could arrive from ANOTHER
 * task, and blocking inside it stopped that task rather than this one;
 * here there is one task at a time, so what it distinguishes is a
 * window procedure entered because somebody sent a message from one
 * entered by DispatchMessage taking one off the queue.
 *
 * That distinction is real rather than vestigial, which is why the
 * counter is real: a program handling its own posted message is free
 * to do what it likes, and the same handler reached by SendMessage
 * from the middle of somebody else's call is not.
 */
#define g_send_depth (ctx_get(ctx_cur())->send_depth)

BOOL InSendMessage(void)
{
    return g_send_depth > 0;
}

LRESULT SendMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int c;

    if ((WORD)hwnd == HWND_BROADCAST_) {
        HWND all[MAX_WINDOWS];
        int i, n = win_children(0, all, MAX_WINDOWS);

        for (i = 0; i < n; i++)
            if (win_get(all[i])) SendMessage(all[i], msg, wp, lp);
        return 0;
    }
    if (!win_get(hwnd)) return 0;

    /*
     * **A WINDOW OF ANOTHER TASK IS ANSWERED ON THAT TASK'S STACK.** A
     * 1993 program assumes SS is its own DGROUP - every near pointer to a
     * local relies on it - so its procedure cannot run on the caller's
     * stack, and the caller hands the processor over and waits for the
     * answer, which is what 3.1's SendMessage did between tasks. See
     * ctx_send. A native procedure of another task's goes the same way,
     * because a dialog's DefDlgProc calls the task's own procedure.
     */
    c = win_ctx(hwnd);
    if (c != ctx_cur() && ctx_alive(c)) return ctx_send(c, hwnd, msg, wp, lp);
    return msgq_send_local(hwnd, msg, wp, lp);
}

LRESULT msgq_send_local(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct window *w;
    LRESULT r;

    w = win_get(hwnd);

    /*
     * Straight through to the window procedure, no queue. That is what
     * makes SendMessage synchronous and what makes it re-entrant: the
     * called procedure can send further messages, and often does.
     */
    if (!w) return 0;

    /*
     * A COUNT rather than a flag, because of that re-entrancy: a window
     * procedure reached by SendMessage may send another, and a flag
     * cleared by the inner call would tell the outer one it was no
     * longer inside itself.
     */
    g_send_depth++;

    /* A WH_CALLWNDPROC hook sees it first and may subclass the window,
       so the procedure is read from the window only afterwards. */
    hook_callwndproc(hwnd, &msg, &wp, &lp);

    /*
     * A 1993 program's window procedure is 16-bit code, not a function
     * pointer, so it is entered rather than called. The two are exclusive
     * and this one is checked first; see struct window.
     */
    if (w->proc16)     r = win16_wndproc(w->proc16, hwnd, msg, wp, lp);
    else if (!w->proc) r = 0;
    else               r = w->proc(hwnd, msg, wp, lp);

    g_send_depth--;
    return r;
}

LRESULT DispatchMessage(const MSG *m)
{
    struct window *w;

    if (!m) return 0;

    /*
     * **AN OPEN MENU'S MOUSE MESSAGES ARE THE MENU'S**, asked before the
     * window is even looked up, because a click on the bare desktop has
     * no window and still has to close the menu. See menu_mouse.
     */
    if (m->message >= WM_MOUSEMOVE && m->message <= WM_MBUTTONDBLCLK &&
        menu_mouse(m->message, m->pt.x, m->pt.y)) {
        msg_present();
        return 0;
    }
    if (m->message >= WM_NCMOUSEMOVE && m->message <= WM_NCLBUTTONDBLCLK &&
        menu_mouse(m->message, m->pt.x, m->pt.y)) {
        msg_present();
        return 0;
    }

    /*
     * **A TIMER WITH A PROCEDURE IS DISPATCHED TO THE PROCEDURE**, not to
     * the window, and may have no window at all - which is what
     * SetTimer's last argument is for. The procedure was recorded and
     * handed over in lParam from 16.6 on, and nothing called it: Office
     * 4.3's Setup shows MSCAH.DLL's "Updating multimedia system files"
     * box, whose procedure sets a 6.5 second timer with a TIMERPROC that
     * ends the dialog, and it stayed up for ever. A TIMERPROC has a
     * window procedure's shape - (HWND, UINT, UINT, DWORD time) - so it
     * is called the same way, and the timer was taken by its own task's
     * queue, so this is that task's stack.
     */
    if (m->message == WM_TIMER && m->lParam) {
        win16_wndproc((DWORD)m->lParam, (HANDLE16)m->hwnd, WM_TIMER,
                      (WORD)m->wParam, (LONG)timer_ms());
        msg_present();
        return 0;
    }

    w = win_get(m->hwnd);
    if (!w) return 0;

    /*
     * **THE FRAME IS PAINTED WITH THE CLIENT AREA, NOT BY THE LOOP.**
     * WM_NCPAINT is not something the queue produces: with one clipping
     * rectangle there is no way to invalidate the two independently, so
     * a window about to paint its inside repaints its outside first.
     *
     * Here rather than in the shell's loop, because every message loop
     * calls DispatchMessage and only one of them is ours. A 16-bit
     * program pumping its own messages gets frames for the same reason
     * the shell does.
     */
    if (m->message == WM_PAINT) {
        struct window *nw = win_get(m->hwnd);

        /* in_ncpaint is what keeps an UpdateWindow from inside the
           frame's paint from starting it again - see UpdateWindow. */
        if (nw && !nw->in_ncpaint) {
            nw->in_ncpaint = 1;
            SendMessage(m->hwnd, WM_NCPAINT, 0, 0);
            nw = win_get(m->hwnd);
            if (nw) nw->in_ncpaint = 0;
        }
        win_erase_now(m->hwnd);
    }

    {
        LRESULT r;
        UINT msg = m->message;
        WPARAM wp = m->wParam;

        /*
         * **AN ICON WHOSE CLASS NAMES ONE IS THE SYSTEM'S TO PAINT.** 3.1
         * sent such a window WM_PAINTICON rather than WM_PAINT, which a
         * program passes to DefWindowProc, and DefWindowProc drew the
         * class icon with the window's title under it. A class with no
         * icon gets WM_PAINT and draws its own picture, which is how the
         * Clock shows its face while minimised.
         *
         * The real ClipBook Viewer is what showed it: its MDI child's own
         * WM_PAINT draws the icon and nothing else when iconic, so with
         * WM_PAINT dispatched the Clipboard icon sat there with no name.
         */
        if (msg == WM_PAINT && (w->style & WS_MINIMIZE) &&
            win_class_word(m->hwnd, GCW_HICON)) {
            msg = WM_PAINTICON;
            wp = TRUE;
        }

        if (w->proc16)
            r = win16_wndproc(w->proc16, m->hwnd, msg, wp, m->lParam);
        else if (w->proc)
            r = w->proc(m->hwnd, msg, wp, m->lParam);
        else
            r = 0;

        /*
         * A present after every dispatched message, bounded by what
         * actually changed - it is the only thing that reaches the
         * panel, so it has to follow every path that can paint, which is
         * every message. Held back while more painting is due, which is
         * msg_present's whole job.
         */
        msg_present();
        return r;
    }
}

/*
 * TranslateMessage turns a keystroke into a character. The tables and the
 * shift state live in ps2.c because that is where the hardware is; the
 * decision to do it at all lives here, because in Win16 an application that
 * does not call TranslateMessage does not get WM_CHAR, and that is a
 * behaviour worth reproducing rather than papering over.
 */
BOOL TranslateMessage(const MSG *m)
{
    char ch;

    if (!m) return FALSE;
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return FALSE;

    if (!ps2_translate_key(m->wParam, m->lParam, &ch)) return FALSE;

    return PostMessage(m->hwnd,
                       m->message == WM_KEYDOWN ? WM_CHAR : WM_CHAR,
                       (WPARAM)(uint8_t)ch, m->lParam);
}

/* ------------------------------------------------------------------ */

/* Turn a raw input event into a message aimed at a particular window. */
/*
 * **WHAT THE POINTER SHOULD LOOK LIKE IS A QUESTION PUT TO THE WINDOW,
 * NOT A PROPERTY THE SYSTEM READS.** That is what WM_SETCURSOR is, and
 * it is sent before EVERY mouse message rather than only when the window
 * under the pointer changes - because a program is entitled to vary the
 * shape within its own client area and a version that only asked on a
 * change would be making a claim about callers, which this file has had
 * to correct six times.
 *
 * It lives here, beside `cursor_move`, for 16.7's reason: anything the
 * system must do on every message has to be inside the calls every
 * message loop makes, because the application's loop is the only one
 * running while the application is.
 *
 * `route` has already decided the target and the hit test, so the two
 * are recorded rather than computed a second time - two answers to one
 * question is how the one nobody reads drifts.
 */
static HWND g_cur_hwnd;
static int  g_cur_ht;

static void ask_for_cursor(const MSG *m)
{
    int mouse = (m->message >= WM_MOUSEMOVE
                 && m->message <= WM_MBUTTONDBLCLK)
             || (m->message >= WM_NCMOUSEMOVE
                 && m->message <= WM_NCLBUTTONDBLCLK);

    if (!mouse) return;

    /*
     * **OVER THE BARE DESKTOP THE POINTER IS THE ARROW**, which is the
     * desktop window's class cursor in 3.1. With no window there was
     * nothing to ask, so the last shape stayed - a sizing arrow from
     * the border it had just crossed, carried out across the desktop.
     */
    if (!g_cur_hwnd) {
        if (!GetCapture()) cursor_set(cursor_arrow());
        return;
    }

    SendMessage(g_cur_hwnd, WM_SETCURSOR, (WPARAM)g_cur_hwnd,
                (LPARAM)MAKELONG(g_cur_ht, m->message));
}

/*
 * **A PRESS IN A WINDOW THAT IS NOT ACTIVE ACTIVATES IT**, which is
 * what 3.1 did for every window and what this did only where a window
 * procedure happened to: a frame click went through DefWindowProc, a
 * control that took the focus moved the activation with it, and a click
 * anywhere else in a program behind another one did nothing at all. The
 * window clicked is asked first with WM_MOUSEACTIVATE, which
 * DefWindowProc hands up to the top-level window, and its answer can
 * refuse the activation or eat the press. Not while the mouse is
 * captured or a menu is down, and never for a combo box's dropped list.
 * Returns whether the press is eaten.
 */
static int mouse_activate(const MSG *m)
{
    UINT msg = m->message;
    HWND top = m->hwnd, act = GetActiveWindow();
    struct window *t;
    WORD ht = HTCLIENT;
    LRESULT r;

    if (msg == WM_NCLBUTTONDOWN || msg == WM_NCLBUTTONDBLCLK) {
        ht = (WORD)m->wParam;
        msg = msg == WM_NCLBUTTONDOWN ? WM_LBUTTONDOWN : WM_LBUTTONDBLCLK;
    } else if (msg != WM_LBUTTONDOWN && msg != WM_LBUTTONDBLCLK &&
               msg != WM_RBUTTONDOWN && msg != WM_MBUTTONDOWN) {
        return 0;
    }
    if (!top || GetCapture() || menu_tracking()) return 0;

    while ((t = win_get(top)) && (t->style & WS_CHILD) && t->parent)
        top = t->parent;
    if (!win_get(top) || top == act || (act && win_is_ancestor(top, act))
        || combo_is_list(top))
        return 0;

    r = SendMessage(m->hwnd, WM_MOUSEACTIVATE, (WPARAM)top,
                    (LPARAM)MAKELONG(ht, msg));
    if (r == MA_NOACTIVATE) return 0;
    if (r == MA_NOACTIVATEANDEAT) return 1;
    SetActiveWindow(top);
    return r == MA_ACTIVATEANDEAT;
}

static int route(MSG *m, int look)
{
    g_cur_hwnd = 0;

    /*
     * **A SCROLL FROM A TOUCHPAD'S TWO FINGERS**, which 3.1 had no
     * message for - there was no wheel. The era's wheel drivers turned a
     * notch into the scroll bar's own message, and so does this: the
     * input queue carries WM_VSCROLL or WM_HSCROLL with no window, and
     * it goes to the window under the pointer or the nearest ancestor
     * that has that bar, as a line up, a line down or the end of a
     * scroll. A window whose bar SetScrollRange has taken away has lost
     * the style with it, so an empty list scrolls nothing. Nothing while
     * a drag or a menu holds the mouse, and nothing for a window behind
     * a modal dialog.
     */
    if ((m->message == WM_VSCROLL || m->message == WM_HSCROLL) && !m->hwnd) {
        DWORD need = m->message == WM_VSCROLL ? WS_VSCROLL : WS_HSCROLL;
        HWND h = (GetCapture() || menu_tracking()) ? 0 : WindowFromPoint(m->pt);
        struct window *w = win_get(h), *a;

        while (w && !(w->style & need))
            w = (w->style & WS_CHILD) ? win_get(w->parent) : NULL;
        for (a = w; a && a->parent; a = win_get(a->parent)) ;
        m->hwnd = (w && !(a && (a->style & WS_DISABLED))) ? w->handle : 0;
        m->lParam = 0;
        if (!look) {
            static int said;

            if (said < 4 && m->wParam != SB_ENDSCROLL) {
                said++;
                kprintf("msg: a scroll %s to window %d\n",
                        m->hwnd ? "goes" : "has nowhere to go",
                        (int)m->hwnd);
            }
        }
        return 1;
    }

    if (m->message >= WM_MOUSEMOVE && m->message <= WM_MBUTTONDBLCLK) {
        struct window *w;
        HWND target;
        int ht;

        /*
         * Capture wins over position. This is what lets a drag continue
         * once the pointer has left the caption it started on, and what
         * makes the button-up that ends the drag arrive at the window that
         * started it rather than at whatever is under the mouse.
         */
        target = GetCapture();
        if (!target) target = WindowFromPoint(m->pt);

        m->hwnd = target;
        if (!target) {
            /* the desktop gets it, unhandled - except that a double
               click on it is the Task List, as in 3.1 (41) */
            if (!look && m->message == WM_LBUTTONDOWN) {
                static DWORD t0;
                static POINT p0;

                if (m->time - t0 <= g_dblclk_ms && near_enough(m->pt.x, p0.x)
                    && near_enough(m->pt.y, p0.y)) {
                    t0 = 0;
                    taskman_request();
                } else {
                    t0 = m->time;
                    p0 = m->pt;
                }
            }
            return 1;
        }

        w = win_get(target);
        if (!w) return 1;

        /*
         * **A DISABLED WINDOW HEARS NO BUTTON**, which is what makes a
         * modal dialog modal: its owner is disabled for as long as it is
         * up, and a click on the owner must not activate it, move it or
         * open its menu. WindowFromPoint already answers a disabled
         * CHILD's parent, so what reaches here disabled is a top-level
         * window. The press goes nowhere, as 3.x's did. 17.9, found by a
         * harness clicking Notepad's caption with its save prompt up.
         */
        if (m->message != WM_MOUSEMOVE && !GetCapture()) {
            struct window *a = w;

            while (a && a->parent) a = win_get(a->parent);
            if (a && (a->style & WS_DISABLED)) {
                m->hwnd = 0;
                return 1;
            }
        }
        g_last_mouse = target;

        /*
         * Promote the second of two quick presses on the same window. The
         * state is cleared afterwards so that a third press starts a fresh
         * pair rather than chaining into another double click.
         */
        if (m->message == WM_LBUTTONDOWN) {
            if (g_click_hwnd == target &&
                m->time - g_click_time <= g_dblclk_ms &&
                near_enough(m->pt.x, g_click_pt.x) &&
                near_enough(m->pt.y, g_click_pt.y)) {
                /*
                 * **A NON-CLIENT DOUBLE CLICK NEEDS NO CS_DBLCLKS**, which
                 * is the SDK's own wording for WM_NCLBUTTONDBLCLK and was
                 * not true here: so a double click on any caption, any
                 * system menu box and any application's ICON was two
                 * single clicks unless the class had asked for client
                 * double clicks. 17.9 found it restoring Recorder, whose
                 * class does not ask.
                 */
                if ((win_class_style(target) & CS_DBLCLKS) ||
                    (GetCapture() != target &&
                     wm_hit_test(target, m->pt.x, m->pt.y) != HTCLIENT))
                    m->message = WM_LBUTTONDBLCLK;
                if (!look) g_click_hwnd = 0;
            } else if (!look) {
                g_click_hwnd = target;
                g_click_time = m->time;
                g_click_pt   = m->pt;
            }
        }

        /*
         * A window holding capture gets client messages wherever the
         * pointer is, including outside itself, so the coordinates go
         * negative rather than the message changing kind. A drag that
         * turned into a non-client message the moment the pointer left the
         * caption would stop tracking halfway through.
         */
        ht = GetCapture() == target
             ? HTCLIENT : wm_hit_test(target, m->pt.x, m->pt.y);

        /* What `ask_for_cursor` asks about, recorded here because this is
           where it was worked out. */
        g_cur_hwnd = target;
        g_cur_ht   = ht;

        if (ht == HTCLIENT) {
            /* Client messages carry client-relative coordinates. */
            m->lParam = (LPARAM)MAKELONG(m->pt.x - w->client.left,
                                         m->pt.y - w->client.top);
            return 1;
        }

        /*
         * Non-client messages carry screen coordinates and the hit test
         * code in wParam, not the mouse button flags. Getting that the
         * wrong way round is a classic way to make title bars unclickable.
         */
        switch (m->message) {
        case WM_MOUSEMOVE:     m->message = WM_NCMOUSEMOVE;     break;
        case WM_LBUTTONDOWN:   m->message = WM_NCLBUTTONDOWN;   break;
        case WM_LBUTTONUP:     m->message = WM_NCLBUTTONUP;     break;
        case WM_LBUTTONDBLCLK: m->message = WM_NCLBUTTONDBLCLK; break;
        default: break;
        }
        m->wParam = (WPARAM)ht;
        m->lParam = (LPARAM)MAKELONG(m->pt.x, m->pt.y);
        return 1;
    }

    /*
     * **KEYSTROKES GO TO THE FOCUS, NOT TO THE ACTIVE WINDOW.** They are
     * the same handle almost always, and the exception is exactly the
     * case this routing exists for: a dialog holds the activation and
     * one of its controls holds the focus.
     *
     * The active window is the fallback rather than the answer, because
     * a keystroke arriving while nothing has the focus still belongs
     * somewhere.
     */
    m->hwnd = GetFocus();
    if (!m->hwnd) m->hwnd = GetActiveWindow();
    return 1;
}

/*
 * **WHICH QUEUE THE NEXT INPUT EVENT BELONGS TO**, which is the queue
 * of the window it will be routed to. Input is taken in order, so an
 * event for another task stops this one taking any behind it - 3.1's
 * system queue had the same rule, for the same reason: a keystroke and
 * the click after it must arrive in the order they were made.
 */
static int input_owner(void)
{
    MSG look;

    if (!event_peek(&look)) return -1;
    route(&look, 1);
    return look.hwnd ? win_ctx(look.hwnd) : 0;
}

/* The window furthest back that still needs painting. */
/*
 * **WHETHER CONTEXT `c` CAN BE HANDED A WM_PAINT FOR `h` NOW**, by the
 * window and range its last PeekMessage or GetMessage asked for. A task
 * waiting with a filter that excludes WM_PAINT is not going to paint,
 * any more than one waiting for a reply is - and a dirty window it owns
 * held up every window in front of it for as long as it waited. Excel
 * 5 waits in GetMessage(0, 0x3F0, 0x3FF) while its tutorial runs, with
 * its own main window dirty behind the tutorial's, so the tutorial's
 * full-screen window was never painted and Program Manager showed
 * through. 3.1 painted each window inside its own visible region and
 * never had to choose an order; one clip rectangle here does, and this
 * is the window the order has to step past.
 */
static int ctx_takes_paint(int c, HWND h)
{
    struct wctx *x = ctx_get(c);

    if (!x) return 1;
    if (x->flt_hwnd && x->flt_hwnd != h) return 0;
    if (x->flt_first || x->flt_last)
        return WM_PAINT >= x->flt_first && WM_PAINT <= x->flt_last;
    return 1;
}

static HWND next_dirty(void)
{
    int i;

    /*
     * MAX_WINDOWS, not 32. The literal was correct when it was written
     * and silently wrong from 16.8, where a dialog became a window per
     * control and the count doubled - a window past the thirty-second in
     * paint order was never looked at, so it was never found dirty, so
     * it never received a WM_PAINT at all. 16.12 recorded this as fixed
     * and only half of the fix landed: MAX_WINDOWS moved into the header
     * and this line was left behind.
     */
    HWND order[MAX_WINDOWS];
    int n;

    /*
     * **THE DESKTOP IS PAINTED HERE, WHERE A PAINT IS HANDED OUT**,
     * rather than at the top of PeekMessage where 16.7 put it - and
     * that is the same correction 16.14 made to the invalidate-above
     * rule, for the same reason. The desktop is BEHIND everything, so
     * "paint it first" is a property of handing out a paint rather than
     * of one caller remembering to; with it at one caller, a pump that
     * is not that caller paints a window and then lets the desktop
     * erase it on the next pass.
     *
     * What that looked like: Program Manager's frame painted, the
     * desktop painted over it, and its three group windows painted back
     * on top - a shell with no caption, no menu bar and no workspace,
     * with its groups floating on the desktop. It happened every time a
     * dialog closed and nothing had ever photographed one closing.
     */
    /*
     * **AND NOTHING PAINTS OVER AN OPEN DROP-DOWN**, which is the menu's
     * question rather than this file's: see menu_popup_covers. The
     * desktop covers everything and waits by itself, and once it is
     * waiting every window has to wait with it - painting one now would
     * be erased when the desktop's turn comes, which is the bug the
     * paragraph above is about.
     */
    wm_paint_desktop_if_dirty();
    if (g_desktop_dirty) return 0;

    n = win_paint_order(order, MAX_WINDOWS);

    /* Back to front, so a parent is repainted before the children that sit
       on top of it and not after, which would erase them. */
    for (i = 0; i < n; i++) {
        struct window *w = win_get(order[i]);

        if (w && w->needs_paint && !menu_popup_covers(&w->rect)) {
            int o = task_ctx(w->task);

            /*
             * **ANOTHER TASK'S WINDOW IS THAT TASK'S TO PAINT**, on its
             * own stack - and while it is dirty nothing in front of it
             * may paint, or its paint would erase what was drawn over
             * it. Unless that task is waiting for a reply and cannot
             * paint at all: then it is passed over, and the windows in
             * front are repainted again when it does.
             */
            if (o != ctx_cur()) {
                if (ctx_can_paint(o) && ctx_takes_paint(o, w->handle))
                    return 0;
                continue;
            }
            /* Our own, but not what this call asked for: passed over, so
               the windows in front of it are not held up by it. */
            if (!ctx_takes_paint(o, w->handle)) continue;
            /*
             * Painting is clipped to one rectangle and cannot avoid what
             * is in front of it, so everything above this window that
             * overlaps has to be repainted afterwards - and the z order
             * that decides "above" is this one, now, rather than the one
             * that stood when somebody asked for the repaint. See
             * win_invalidate_above.
             */
            win_invalidate_above(w->handle);
            return w->handle;
        }
    }
    return 0;
}

/*
 * **THE DESKTOP IS CLEAN AFTER A PAINT IS HANDED OUT**, which is the
 * whole of what 16.51 had to fix and is a property nothing else can
 * check. It is an ORDERING rather than a value: the pixels are right
 * either way for one frame, and what goes wrong is that the desktop
 * paints over a window that painted first - so a check that looked at
 * the screen would have to look at it between two paints.
 *
 * Both cases are here because the bug is in only one of them. With
 * nothing dirty, `next_dirty` returns zero and must STILL have painted
 * the desktop - which is the case a version that painted the desktop
 * only when it had a window to hand out would fail, and which is the
 * case that actually arises: the frame was handed out by a pump whose
 * caller had not painted it.
 */
void msg_paint_selftest(void)
{
    int bits = 0, i, n;
    HWND order[MAX_WINDOWS];

    g_desktop_dirty = 1;
    (void)next_dirty();
    if (!g_desktop_dirty) bits |= 1;

    /* And again with a window asking to be painted, which is the path
       that hands one out rather than answering zero. */
    n = win_paint_order(order, MAX_WINDOWS);
    for (i = 0; i < n; i++) {
        struct window *w = win_get(order[i]);

        if (w) w->needs_paint = 1;
    }
    g_desktop_dirty = 1;
    if (n && next_dirty()) bits |= 2;
    if (!g_desktop_dirty) bits |= 4;

    /* Leave the screen as it was found: everything marked above is
       repainted by the ordinary loop, and the desktop under it. */
    g_desktop_dirty = 1;

    kprintf("msg: paint order selftest %s, %d of 7\n",
            bits == 7 ? "OK" : "WRONG", bits);
}

/*
 * **THE SCREEN IS UPDATED WHEN THE PAINTING HAS FINISHED, NOT AFTER
 * EVERY MESSAGE.** Bringing a window to the front invalidates the whole
 * desktop, which is painted first and then every window over it, one
 * WM_PAINT per window - and a present after each of those put the
 * half-done screen on the panel each time. Under an emulator that is
 * too quick to see; on the first real machine it was the whole screen
 * flashing grey, every time a window was clicked.
 *
 * So a present waits while `next_dirty` would still hand out a paint,
 * and asks the same question it does - a paint held back by an open
 * drop-down is not waiting, it is deferred. A program that invalidates
 * faster than it paints must still not freeze the screen, which is what
 * the tenth of a second is for: the pointer moves within it whatever is
 * going on underneath.
 */
#define PRESENT_MAX_MS 100

static int paint_pending(void)
{
    HWND order[MAX_WINDOWS];
    int n, i;

    if (g_desktop_dirty) return !menu_popup_covers(NULL);

    n = win_paint_order(order, MAX_WINDOWS);
    for (i = 0; i < n; i++) {
        struct window *w = win_get(order[i]);

        if (w && w->needs_paint && !menu_popup_covers(&w->rect)) return 1;
    }
    return 0;
}

static DWORD g_presented, g_dirty_since;

void msg_present(void)
{
    DWORD now = timer_ms();

    /* A pointer a program's drawing took off the screen comes back now
       that the drawing has finished - see cursor_exclude. */
    cursor_unexclude();

    if (paint_pending() && now - g_presented < PRESENT_MAX_MS) return;
    fb_present();
    g_presented = now;
    g_dirty_since = 0;
}

/*
 * **A PROGRAM THAT IS BUSY NEVER REACHES THE PRESENT ABOVE**, which only
 * follows a dispatched message - so Office Manager's logo and Word's,
 * each painted by UpdateWindow and then shown for seconds of startup
 * while the program dispatched nothing, were drawn into the backbuffer
 * and never reached the panel. 3.1 drew on the screen itself, so a
 * splash was visible the moment it was painted.
 *
 * The clock starts when drawing is first SEEN here rather than at the
 * last present, because a desktop idle for a minute would otherwise
 * present the first fill of the next repaint - the grey flash
 * msg_present exists to prevent.
 */
void msg_present_due(void)
{
    DWORD now;

    if (!fb_dirty()) { g_dirty_since = 0; return; }
    now = timer_ms();
    if (!g_dirty_since) { g_dirty_since = now | 1; return; }
    if (now - g_dirty_since < PRESENT_MAX_MS) return;
    fb_present();
    g_presented = now;
    g_dirty_since = 0;
}

static int in_range(const MSG *m, UINT first, UINT last)
{
    if (first == 0 && last == 0) return 1;
    return m->message >= first && m->message <= last;
}

BOOL PeekMessage(MSG *m, HWND hwnd, UINT first, UINT last, UINT flags)
{
    HWND dirty;

    if (!m) return FALSE;

    /* What this context will take, which decides whether a window of
       its can be painted while it waits - see ctx_takes_paint. */
    {
        struct wctx *x = ctx_get(ctx_cur());

        if (x) { x->flt_hwnd = hwnd; x->flt_first = first; x->flt_last = last; }
    }

    /* Somebody is pumping messages, which is what the stall watchdog
       means by alive - an idle desktop asks a hundred times a second. */
    screenlog_progress();
    screenlog_poll();
    sys_poll();
    bootlog_tick();
    usb_hotplug();
    wk_file_tick();
    smbsrv_tick();
    netpub_tick();
    update_tick();
    winsock_tick();
    reg_tick();
    profile_tick();

    /*
     * THE DESKTOP IS BEHIND EVERYTHING, so it is repainted before any
     * window is asked to paint over it.
     *
     * This used to sit in the kernel's own message loop, along with the
     * WM_NCPAINT below and the present in DispatchMessage - and that was
     * a design mistake rather than a placement one. **A Win16 program's
     * message loop is three calls and nothing else**: GetMessage,
     * TranslateMessage, DispatchMessage. So the moment a program ran and
     * pumped its own messages, everything the shell's loop had been
     * doing on the system's behalf simply stopped happening: no frames,
     * no desktop, no pointer.
     *
     * Windows did none of this in the application either. Whatever
     * belongs to the SYSTEM belongs in the three calls every loop makes.
     */
    wm_paint_desktop_if_dirty();

    /*
     * The caret blinks here, beside the desktop paint and the pointer
     * move, for the reason they are here: it is the system's work and it
     * has to happen inside the calls every message loop makes rather
     * than beside them. An application that stops pumping messages stops
     * blinking, which is exactly what 3.x looked like when something was
     * busy.
     */
    caret_blink();

    /*
     * And a serial port's notification, for the same reason and one
     * more: PostMessage touches this queue, and a Win16 task is never
     * preempted - so raising one from the driver's interrupt would be
     * appending to a queue the program may be walking. See comm_tick.
     */
    comm_tick();

    /* And a finished waveform buffer, which the timer decided about
       and could not announce. Same reason as comm_tick, one step
       further on: this one also writes WHDR_DONE back into the
       program's own memory through the program's own selector. */
    wave_deliver();

    /* And a multimedia timer that is due - see win16misc.c. */
    mm_timer_deliver();

    /* And a finished PLAY, one level up: MCI asks the wave device
       whether its queue has run out rather than being told, because a
       native write has no WAVEHDR for wave_deliver to mark and nobody
       for it to post to. See mci_deliver. */
    mci_deliver();

    if (g_quitting) {
        m->hwnd    = 0;
        m->message = WM_QUIT;
        m->wParam  = (WPARAM)g_quit_code;
        m->lParam  = 0;
        if (flags & PM_REMOVE) g_quitting = 0;
        return TRUE;
    }

    /*
     * 1. Posted messages - the first that is this queue's and that the
     *    caller asked for. Taking one from the middle closes the gap, so
     *    what is left keeps its order.
     */
    {
        unsigned i, me = (unsigned)ctx_cur();

        for (i = g_tail; i != g_head; i = (i + 1) % POST_QUEUE_LEN) {
            MSG candidate = g_posted[i];

            if ((unsigned)g_post_ctx[i] != me) continue;
            if (hwnd && candidate.hwnd != hwnd) continue;
            if (!in_range(&candidate, first, last)) continue;

            *m = candidate;
            if (flags & PM_REMOVE) {
                unsigned k = i, nx;

                for (;;) {
                    nx = (k + 1) % POST_QUEUE_LEN;
                    if (nx == g_head) break;
                    g_posted[k] = g_posted[nx];
                    g_post_ctx[k] = g_post_ctx[nx];
                    k = nx;
                }
                g_head = k;
            }
            return TRUE;
        }
    }

    /*
     * 2. Hardware input - or a journal playback hook, which is a SOURCE
     *    of input rather than a filter on it.
     *
     * **It comes first and it suppresses the real queue entirely**,
     * which is the hook's purpose rather than a shortcut: a macro
     * playing back has to be the only thing moving the pointer, or the
     * person watching fights it. Windows did the same, and it is why a
     * playback that gets stuck used to lock a machine out of its own
     * keyboard.
     *
     * The event it supplies is routed, sync-keyed and cursor-moved by
     * exactly the code below, because a played-back event that skipped
     * any of that would be a message no window could receive.
     */
    {
        MSG raw;
        int got, eaten = 0;

        /*
         * **PM_NOREMOVE IS A LOOK, AND IT USED NOT TO BE.** This took
         * the event off the queue whatever the caller asked for, so a
         * program peeking to see whether a key was waiting CONSUMED it -
         * and then found nothing when it asked for real. CARDFILE does
         * exactly that, once per pass of its own loop:
         *
         *     PeekMessage(&m, card, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE)
         *
         * so not one keystroke had ever reached its card. 16.49 found it
         * by trying to photograph word wrap and getting an empty card
         * with sixty-three keystrokes in the log.
         *
         * A look does the ROUTING, because the caller's window filter
         * cannot be applied without knowing which window the event is
         * for - and none of the once-only work below, which is why that
         * is guarded rather than this branch simply returning early: a
         * journal must not record a keystroke twice, the synchronous key
         * state must not advance twice, and a filter must not be offered
         * the same key twice.
         */
        if (hook_any(WH_JOURNALPLAYBACK))
            got = hook_journal_playback(&raw, (flags & PM_REMOVE) != 0);
        else if (input_owner() != ctx_cur())
            got = 0;            /* another task's: it waits for that loop */
        else if (!(flags & PM_REMOVE))
            got = event_peek(&raw);
        else
            got = event_get(&raw);

        /*
         * **A WM_QUEUESYNC IS FOR THE CBT HOOK, NOT FOR A PROGRAM.** A
         * lesson's playback puts one after the input it fed Excel, and
         * what taking it off the queue means is "everything before this
         * has been handled" - which the system says to the CBT hook as
         * HCBT_QS. CBTLIB4.DLL turns that into the message that moves
         * Excel's Quick Preview on to its next step. A look leaves it
         * where it is, for the removal that follows.
         */
        if (got && raw.message == WM_QUEUESYNC) {
            if (flags & PM_REMOVE) hook_cbt(HCBT_QS, 0, 0);
            got = 0;
        }

        if (got && !(flags & PM_REMOVE)) {
            /*
             * A look: route a COPY and answer, leaving the event where
             * it is. `route` decides the target and the hit test, which
             * is what the filter needs, and is told it is a look so that
             * it does not RECORD the press as the first of a pair.
             *
             * **A PRESS PEEKED AND THEN REMOVED IS ONE PRESS.** The look
             * used to record it, so the removal found a press on the same
             * window at the same instant and place and promoted it to
             * WM_LBUTTONDBLCLK. Excel 5 peeks every mouse message before
             * taking it, so every click on a cell was a double click and
             * opened the active cell for editing.
             */
            MSG look = raw;

            route(&look, 1);
            if ((!hwnd || look.hwnd == hwnd) && in_range(&look, first, last)) {
                *m = look;
                return TRUE;
            }
            got = 0;        /* not this caller's; leave it queued */
        }

        if (got) {
            /*
             * **THE SYNCHRONOUS KEY STATE ADVANCES HERE**, as the message
             * leaves the queue, which is what makes `GetKeyState` answer
             * about the keystroke being handled rather than about the
             * keyboard now. `GetAsyncKeyState` is the other question and
             * reads `ps2.c`'s live array. See keyboard.c.
             */
            g_last_pos = raw.pt;
            g_last_time = raw.time;

            /*
             * **AND FOR EVERY KEY THAT LEAVES THE QUEUE, EATEN OR NOT.**
             * This stood below the filter and the menu, behind `!eaten`,
             * so a key either of them took never reached it - and the
             * menu takes the ALT RELEASE after an Alt+letter, so Alt read
             * as held until some later release got through. 17.9 found it
             * through PIF Editor's shortcut-key field, which asks
             * GetKeyState for Alt and Ctrl on every key: Ctrl+Z after an
             * Alt+Z was recorded as Alt+Ctrl+Z, by Microsoft's binary and
             * ours alike, which is what said it was this kernel. A key
             * that something consumed was still pressed and released.
             */
            if (raw.message == WM_KEYDOWN || raw.message == WM_SYSKEYDOWN)
                kbd_sync_key((WORD)raw.wParam, 1);
            else if (raw.message == WM_KEYUP || raw.message == WM_SYSKEYUP)
                kbd_sync_key((WORD)raw.wParam, 0);

            /*
             * **A JOURNAL RECORDS BEFORE ANYTHING ELSE HAPPENS TO THE
             * EVENT**, which is what makes a recording portable: an
             * event written down before routing belongs to no window, so
             * a macro played back into a different arrangement of windows
             * lands wherever the pointer now is. That is the whole reason
             * the structure it is handed is an EVENTMSG rather than a MSG.
             */
            hook_journal_record(&raw);

            /*
             * And a keyboard filter, which may SWALLOW it: a non-zero
             * return means the program never learns the key existed. It
             * is consulted AFTER the recorder on purpose - a key a filter
             * discards still happened, and a macro that dropped it would
             * not reproduce what the person did.
             *
             * A swallowed key is not an error and is not a message: the
             * event is gone, so this falls through to the timers and the
             * paint below and the caller's loop asks again. Answering by
             * calling PeekMessage again would recurse once per swallowed
             * key, which is bounded by the queue and is still the wrong
             * shape for something a filter may do to every keystroke.
             */
            eaten = hook_keyboard(raw.message, (WORD)raw.wParam, raw.lParam,
                                  (flags & PM_REMOVE) != 0);

            /*
             * **AND A MENU THAT IS DOWN OWNS THE KEYBOARD**, exactly as
             * it owns the mouse through the capture - so its keys are
             * taken here rather than routed to the focus, which is what
             * the same non-zero return already means one line above.
             *
             * It is consulted AFTER the filter because a hook is a
             * program's own, and a program that installed one to watch
             * every keystroke has to see the ones a menu eats too; and
             * after the recorder for the reason that paragraph gives.
             *
             * It is also what turns Alt, F10 and Alt+letter INTO a menu,
             * which is the other half: 922 of the 1178 menu items the
             * shipped desktop carries have had an underlined letter
             * drawn on this screen since 9.2 with nothing behind it. See
             * menu_key.
             */
            if (!eaten)
                eaten = wm_move_key(raw.message, (WORD)raw.wParam);
            if (!eaten)
                eaten = menu_key(raw.message, (WORD)raw.wParam);
        }

        if (got && !eaten) {
            route(&raw, 0);

            /*
             * The pointer follows the mouse whoever is pumping, which is
             * why it moves here rather than in a loop. A program that
             * never looked at WM_MOUSEMOVE would otherwise freeze the
             * cursor while it ran.
             */
            if (raw.message == WM_MOUSEMOVE || raw.message == WM_NCMOUSEMOVE) {
                cursor_move(raw.pt.x, raw.pt.y);
                /*
                 * **AND PRESENTED HERE, FOR THE SAME REASON.** The
                 * present after DispatchMessage only follows a message
                 * that HAS a window, and a move over the bare desktop has
                 * none - so the pointer froze where it left the last
                 * window, everywhere the logical surface is not the panel.
                 * 2x and 3x had this since scaling arrived and nothing
                 * photographed the empty desktop there; virtio-gpu, which
                 * shows nothing it is not told about, found it in 14.5.
                 */
                msg_present();
            }

            ask_for_cursor(&raw);

            /* And a mouse hook, which may discard it - see hook_mouse. */
            if (((raw.message >= WM_MOUSEMOVE && raw.message <= WM_MBUTTONDBLCLK)
                 || (raw.message >= WM_NCMOUSEMOVE
                     && raw.message <= WM_NCLBUTTONDBLCLK))
                && hook_mouse(raw.message, raw.hwnd,
                              raw.message >= WM_MOUSEMOVE ? HTCLIENT
                                                          : (WORD)raw.wParam,
                              raw.pt.x, raw.pt.y)) {
                /* discarded: the program never sees it */
            } else if (mouse_activate(&raw)) {
                /* activated, and the window asked for the press eaten */
            } else if ((!hwnd || raw.hwnd == hwnd) && in_range(&raw, first, last)) {
                *m = raw;
                return TRUE;
            } else {
                /* Not wanted by this caller: it has already left the raw
                   queue, so it goes into the posted queue rather than
                   being lost. */
                PostMessage(raw.hwnd, raw.message, raw.wParam, raw.lParam);
            }
        }
    }

    /*
     * 3. Timers, synthesised rather than queued, and BEFORE paint.
     *
     * Before, because a program that repaints on its timer - which is
     * what CLOCK does - would otherwise never see the timer: the paint
     * it caused last time is always waiting, and a paint that is always
     * available starves everything after it.
     *
     * Synthesised for the same reason paint is. A timer that fell behind
     * because the program was busy - and under cooperative scheduling
     * "busy" means "not asking for messages" - would queue one message
     * per missed tick and deliver them in a burst. Windows collapsed
     * them into one; see wintimer.c.
     */
    {
        MSG t;

        /* Asked about the range BEFORE taking: a timer handed to a
           filter that then refuses it is a tick nobody gets. */
        t.message = WM_TIMER;
        if (in_range(&t, first, last)
            && win_timer_due(&t, hwnd, (flags & PM_REMOVE) != 0)) {
            *m = t;
            return TRUE;
        }
    }

    /* 4. Paint, synthesised rather than queued. */
    dirty = next_dirty();
    if (dirty && (!hwnd || dirty == hwnd)) {
        m->hwnd    = dirty;
        m->message = WM_PAINT;
        m->wParam  = 0;
        m->lParam  = 0;
        m->time    = 0;
        if (in_range(m, first, last)) return TRUE;
    }

    /*
     * **NOTHING WAITING IS WHEN AN IDLE LOOP DRAWS, SO IT IS PRESENTED
     * HERE TOO.** The present after DispatchMessage follows every
     * message, and a program that draws while its queue is EMPTY does it
     * between messages: Excel 5 updates its name box in exactly that gap,
     * between a PeekMessage that finds nothing and the WaitMessage that
     * follows, so "A1" was drawn into the backbuffer and stayed there
     * until the next click put something else on the panel.
     */
    msg_present();
    return FALSE;
}

/*
 * **EVERYTHING DIRTY, PAINTED NOW.**
 *
 * A drop-down menu is not a window: it is painted straight onto the
 * screen over whatever is there and put back from a save-under, which
 * is what lets it appear over another application - see menu.c. The
 * price is that ANY repaint serviced while one is open lands on top of
 * it, and a repaint asked for before the menu opened is exactly such a
 * repaint.
 *
 * 16.9 found one instance of this - a redundant BringWindowToTop
 * queueing a full repaint microseconds before a menu was drawn - and
 * fixed the instance. **The general statement is the one that matters:
 * the save-under has to be taken from a screen that is FINISHED**, or
 * it holds stale pixels and the outstanding paints wipe the menu.
 *
 * SYSEDIT.EXE is what showed that. It puts up two message boxes during
 * startup, each of which invalidates everything when it is destroyed;
 * opening its Window menu a moment later drew the whole drop-down and
 * then had the bottom third of it painted over by an edit control that
 * had been waiting to repaint since before the menu existed. The menu
 * looked TRUNCATED rather than overpainted, which is why the first
 * three theories were all about the menu's own measurements - and the
 * rectangle turned out to be exactly right.
 *
 * The bound is there because a window procedure may invalidate
 * something while painting; without it a program that invalidates
 * itself on every WM_PAINT would never let the menu open.
 */
/* Is the first dirty window, back to front, another context's that it
   can paint now? That is exactly where next_dirty gives up. */
static int msg_paint_owed_elsewhere(void)
{
    HWND order[MAX_WINDOWS];
    int i, n;

    if (g_desktop_dirty) return 0;
    n = win_paint_order(order, MAX_WINDOWS);
    for (i = 0; i < n; i++) {
        struct window *w = win_get(order[i]);
        int o;

        if (!w || !w->needs_paint || menu_popup_covers(&w->rect)) continue;
        o = task_ctx(w->task);
        if (o == ctx_cur()) return 0;
        if (ctx_can_paint(o) && ctx_takes_paint(o, w->handle)) return 1;
    }
    return 0;
}

void msg_flush_paints(void)
{
    int i;


    int yields = 0;

    for (i = 0; i < MAX_WINDOWS * 2; i++) {
        HWND dirty = next_dirty();
        MSG  m;

        /*
         * **NOTHING THIS CONTEXT MAY PAINT IS NOT THE SAME AS NOTHING
         * DIRTY.** next_dirty stops at another task's window, behind
         * which nothing may paint first - so a Word raised by the click
         * that opened its File menu, with Program Manager dirty behind
         * it, flushed nothing: the desktop was painted grey over Word's
         * frame and toolbars, and the open drop-down then held every
         * repaint until it closed. The other task is handed the
         * processor to paint its windows, and the flush goes on.
         */
        if (!dirty) {
            if (yields < 8 && msg_paint_owed_elsewhere()) {
                yields++;
                ctx_yield();
                continue;
            }
            return;
        }

        m.hwnd = dirty;
        m.message = WM_PAINT;
        m.wParam = 0;
        m.lParam = 0;
        m.time = 0;
        m.pt.x = m.pt.y = 0;
        DispatchMessage(&m);
    }

    kprintf("msg: a repaint would not settle before a menu opened\n");
}

BOOL GetMessage(MSG *m, HWND hwnd, UINT first, UINT last)
{
    for (;;) {
        /* A task ending from inside a callback leaves the kernel's own
           modal loops - a dialog's, a menu's - to be told to stop too,
           because nothing in that task will answer them again. */
        if (win16_task_ending()) {
            m->hwnd = 0;
            m->wParam = 0;
            m->lParam = 0;
            m->message = WM_QUIT;
            return FALSE;
        }
        if (PeekMessage(m, hwnd, first, last, PM_REMOVE))
            return m->message != WM_QUIT;

        /*
         * Nothing to do. STI does not take effect until after the following
         * instruction, which makes this pair atomic: an interrupt arriving
         * between the check and the halt cannot be missed.
         */
        /*
         * Nothing to do, so give the processor away. This is the yield
         * point Windows 3.x had and the only one it had: a Win16 task
         * runs until it asks for a message, and that is exactly the
         * contract applications were written against.
         *
         * The idle thread does the halting now. Halting here instead
         * would stop a machine that has other threads ready to run.
         */
        ctx_idle();
    }
}

/*
 * **WHETHER CONTEXT `c` HAS ANYTHING TO DO**, asked by the context that
 * holds the processor when it has nothing itself - see task.c. The same
 * four sources PeekMessage reads, in the same terms, and nothing is
 * taken: a posted message, the next input event, a due timer, and the
 * window furthest back that needs painting.
 */
int msgq_ctx_has_work(int c)
{
    struct wctx *x = ctx_get(c);
    unsigned i;
    HWND order[MAX_WINDOWS];
    int n;

    if (!x) return 0;
    if (x->quit || x->incoming) return 1;

    for (i = g_tail; i != g_head; i = (i + 1) % POST_QUEUE_LEN)
        if (g_post_ctx[i] == c) return 1;

    if (!hook_any(WH_JOURNALPLAYBACK) && input_owner() == c) return 1;

    if (win_timer_pending(c)) return 1;

    if (g_desktop_dirty) return 0;
    n = win_paint_order(order, MAX_WINDOWS);
    for (i = 0; i < (unsigned)n; i++) {
        struct window *w = win_get(order[i]);
        int o;

        if (!w || !w->needs_paint || menu_popup_covers(&w->rect)) continue;
        o = task_ctx(w->task);
        if (o == c) {
            if (ctx_takes_paint(c, w->handle)) return 1;
            continue;
        }
        if (ctx_can_paint(o) && ctx_takes_paint(o, w->handle)) return 0;
    }
    return 0;
}

void msgq_init(void)
{
    g_head = g_tail = 0;
    g_quitting = 0;
    g_last_mouse = 0;
    g_click_hwnd = 0;
    kprintf("usr: message queue ready, %u posted slots\n",
            (uint32_t)POST_QUEUE_LEN);
}
