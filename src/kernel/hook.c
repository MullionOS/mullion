/*
 * hook.c - the filter a program puts in front of something the system
 * does, and the chain the system walks to reach it.
 *
 * See hook.h for which hooks are here and why: the list was read off the
 * call sites in the shipped distribution rather than out of the SDK, and
 * it comes to one hook that matters.
 *
 * **THE CHAIN IS HELD HALF HERE AND HALF BY THE PROGRAM**, which is not
 * a shortcut - it is what the API's shape says. SetWindowsHook returns
 * the procedure that was installed BEFORE it; the program keeps that,
 * and passes its address to DefHookProc when it wants the rest of the
 * chain to run. So the system needs only the head of each chain to call
 * one, and the whole list only so that a hook in the middle can be
 * removed. Windows worked exactly this way, and it is why a program that
 * loses the value SetWindowsHook returned breaks everybody else's hook
 * rather than only its own.
 */

#include "seg.h"
#include "ldt.h"
#include "kalloc.h"
#include "task.h"
#include "hook.h"
#include "user.h"
#include "win16.h"
#include "serial.h"
#include "timer.h"

#define HOOK_FIRST  WH_MSGFILTER
#define HOOK_LAST   WH_SHELL
#define HOOK_COUNT  (HOOK_LAST - HOOK_FIRST + 1)
#define CHAIN_MAX   4           /* installed procedures per hook id */

static DWORD    g_chain[HOOK_COUNT][CHAIN_MAX];
static uint16_t g_owner[HOOK_COUNT][CHAIN_MAX];
static int      g_otask[HOOK_COUNT][CHAIN_MAX];   /* the task that installed it */
static int      g_depth[HOOK_COUNT];

static int slot_of(int id)
{
    if (id < HOOK_FIRST || id > HOOK_LAST) return -1;
    return id - HOOK_FIRST;
}

/*
 * **FOUR HOOKS ARE HERE AND FOUR ARE REFUSED BY NAME**, and the split is
 * the measurement in hook.h rather than a judgement.
 *
 * WH_MSGFILTER is what the desktop means by a hook. The other three
 * arrived in 16.40 because 16.19's reason for refusing them did not
 * survive: it was that the applications wanting them were 14 and 38
 * entry points from running, and both run now. They are also one piece
 * of work rather than three - the same procedure signature, the same
 * EVENTMSG, and one call site each in PeekMessage.
 *
 * What is still refused, with what each would cost:
 *
 *   WH_GETMESSAGE    wanted by DDEML, which is a non-goal.
 *
 * WH_CBT was refused here until Excel 5's Quick Preview, whose library
 * CBTLIB4.DLL learns that Excel has caught up with a lesson's played-back
 * input through HCBT_QS, and keeps Excel's windows where the lesson put
 * them through HCBT_MOVESIZE and HCBT_MINMAX. See hook_cbt.
 *
 * WH_MOUSE was refused here too until Office 4.2, whose Office Manager
 * installs one to know when the pointer is over its toolbar; see
 * hook_mouse. And WH_CALLWNDPROC until PowerPoint's Cue Cards, which is
 * MFC 2.0: its framework attaches a C++ object to a window by catching
 * the window's first message in one, so no MFC program can make a window
 * without it. See hook_callwndproc.
 *   WH_SHELL         wanted by SHELL.DLL, which nothing here loads.
 *
 * Zero is what SetWindowsHook answers when it cannot install, and a
 * program of the era checked it. That is what the refusal is FOR.
 */
static int supported(int id)
{
    return id == WH_MSGFILTER ||
           id == WH_JOURNALRECORD ||
           id == WH_JOURNALPLAYBACK ||
           id == WH_KEYBOARD ||
           id == WH_MOUSE ||
           id == WH_CALLWNDPROC ||
           id == WH_CBT;
}

static const char *hook_name(int id)
{
    switch (id) {
    case WH_MSGFILTER:       return "WH_MSGFILTER";
    case WH_JOURNALRECORD:   return "WH_JOURNALRECORD";
    case WH_JOURNALPLAYBACK: return "WH_JOURNALPLAYBACK";
    case WH_KEYBOARD:        return "WH_KEYBOARD";
    case WH_GETMESSAGE:      return "WH_GETMESSAGE";
    case WH_CALLWNDPROC:     return "WH_CALLWNDPROC";
    case WH_CBT:             return "WH_CBT";
    case WH_SYSMSGFILTER:    return "WH_SYSMSGFILTER";
    case WH_MOUSE:           return "WH_MOUSE";
    case WH_HARDWARE:        return "WH_HARDWARE";
    case WH_DEBUG:           return "WH_DEBUG";
    case WH_SHELL:           return "WH_SHELL";
    default:                 return "?";
    }
}

/*
 * **THE FIRST HOOK IN A CHAIN IS NOT ANSWERED WITH ZERO**, which this
 * file did until 17.9: in 3.1 SetWindowsHook hands back a value for
 * DefHookProc rather than an address to call, and it is never zero on
 * success - so a program may test it, and CLIPBRD.EXE does, quitting
 * when it reads zero. With nothing below it the answer is this: a far
 * pointer whose selector is zero, which no procedure can be, and which
 * hook_def reads as the end of the chain.
 */
#define HOOK_CHAIN_END 0x00000001ul

DWORD hook_set(int id, DWORD proc16)
{
    int s = slot_of(id);
    struct win16_ctx c;
    DWORD prev;

    if (s < 0 || !proc16) return 0;

    if (!supported(id)) {
        kprintf("usr: SetWindowsHook(%s) - not here, the caller will "
                "do without\n", hook_name(id));
        return 0;
    }

    if (g_depth[s] >= CHAIN_MAX) {
        kprintf("usr: %s chain is full at %d\n", hook_name(id), CHAIN_MAX);
        return 0;
    }

    prev = g_depth[s] ? g_chain[s][g_depth[s] - 1] : 0;

    g_chain[s][g_depth[s]] = proc16;
    g_owner[s][g_depth[s]] = win16_context(&c) ? c.ds : 0;
    g_otask[s][g_depth[s]] = task_cur();
    g_depth[s]++;

    kprintf("usr: %s hooked at 0x%08x, %d deep\n",
            hook_name(id), proc16, g_depth[s]);
    return prev ? prev : HOOK_CHAIN_END;
}

BOOL hook_unset(int id, DWORD proc16)
{
    int s = slot_of(id);
    int i, j;

    if (s < 0) return FALSE;

    for (i = 0; i < g_depth[s]; i++) {
        if (g_chain[s][i] != proc16) continue;

        for (j = i; j + 1 < g_depth[s]; j++) {
            g_chain[s][j] = g_chain[s][j + 1];
            g_owner[s][j] = g_owner[s][j + 1];
            g_otask[s][j] = g_otask[s][j + 1];
        }
        g_depth[s]--;
        return TRUE;
    }
    return FALSE;
}

/*
 * A filter procedure takes (code, wParam, lParam) and returns a LONG.
 * Four words, PASCAL order, with the long's high half pushed first -
 * the convention win16_wndproc uses for an lParam and the one 16.15 found
 * LineDDA had backwards.
 *
 * **ON THE CALLER'S STACK AND WITH THE CALLER'S DS**, which is not a
 * detail: a filter procedure is ordinary compiled code and its first
 * statement is usually a write to a static, so a call made on the
 * kernel's scratch stack with a null DS faults inside the program at an
 * address that has nothing to do with hooks. That is what happened the
 * first time this ran, and it is the rule win16_dispatch states for
 * window procedures - the stack to use is the one the caller is
 * standing on.
 */
static LONG call_proc(DWORD proc16, int code, WORD wp, LONG lp)
{
    struct win16_ctx c;
    WORD args[4];

    if (!win16_context(&c)) return 0;

    args[0] = (WORD)code;
    args[1] = wp;
    args[2] = (WORD)(((DWORD)lp >> 16) & 0xFFFF);
    args[3] = (WORD)((DWORD)lp & 0xFFFF);

    return (LONG)win16_call_on(proc16, c.ss, c.sp, c.ds, args, 4);
}

/*
 * **WHERE IN A CHAIN THE CALL IS, KEPT BY THE SYSTEM AND NOT BY THE
 * PROGRAM.** DefHookProc is handed the program's own variable, and this
 * file followed it: the procedure installed before. Excel's tutorial
 * library installs the SAME procedure twice, so its variable holds that
 * procedure, and passing the message on called it again and again until
 * the boundary refused to nest any deeper. 3.1 passed a hook on from
 * where the chain was being walked, so that is what is kept here: each
 * call into a chain records its entry, per context, and "the next hook"
 * is the entry below the one running.
 */
#define WALK_MAX 32
static struct { int ctx, slot, index; } g_walk[WALK_MAX];
static int g_walk_n;

static LONG call_at(int s, int i, int code, WORD wp, LONG lp)
{
    LONG r;
    int pushed = 0;

    if (g_walk_n < WALK_MAX) {
        g_walk[g_walk_n].ctx = ctx_cur();
        g_walk[g_walk_n].slot = s;
        g_walk[g_walk_n].index = i;
        g_walk_n++;
        pushed = 1;
    }
    r = call_proc(g_chain[s][i], code, wp, lp);
    if (pushed) {
        int k;

        /* Remove this call's own record, which is the newest of this
           context's even if another context pushed above it meanwhile. */
        for (k = g_walk_n - 1; k >= 0; k--)
            if (g_walk[k].ctx == ctx_cur()) break;
        if (k >= 0) {
            for (; k + 1 < g_walk_n; k++) g_walk[k] = g_walk[k + 1];
            g_walk_n--;
        }
    }
    return r;
}

/* The entry this context is running in, or -1. */
static int walking(int *s, int *i)
{
    int k;

    for (k = g_walk_n - 1; k >= 0; k--)
        if (g_walk[k].ctx == ctx_cur()) {
            *s = g_walk[k].slot;
            *i = g_walk[k].index;
            return 1;
        }
    return 0;
}

LONG hook_call(int id, int code, WORD wp, LONG lp)
{
    int s = slot_of(id);

    if (s < 0 || !g_depth[s]) return 0;
    return call_at(s, g_depth[s] - 1, code, wp, lp);
}

int hook_any(int id)
{
    int s = slot_of(id);

    return s >= 0 && g_depth[s] > 0;
}

/*
 * ---- the three hooks that are about input ---------------------------
 *
 * All three are consulted from PeekMessage and nowhere else, which is
 * not a shortcut: PeekMessage is the one place an input event stops
 * being hardware and becomes a message, and that is the moment every one
 * of these is defined in terms of.
 */

/*
 * **WH_MOUSE, FOR THE MESSAGES OF THE TASK THAT INSTALLED IT.** A hook
 * whose procedure is in an application rather than a library is the
 * task's own in 3.1 - only a library's code can be called on another
 * task's stack - and Office Manager's is in MSOFFICE.EXE. So it is asked
 * only about mouse messages its own queue takes, on its own stack, and
 * a non-zero answer discards the message. lParam is a MOUSEHOOKSTRUCT -
 * the point, the window, the hit test code and a DWORD of extra
 * information - in a block of Win16 memory kept for it.
 */
static uint16_t g_mhs_sel;
static uint8_t *g_mhs;

int hook_mouse(WORD message, HWND hwnd, WORD ht, int x, int y)
{
    int s = slot_of(WH_MOUSE), top;

    if (s < 0 || !g_depth[s]) return 0;
    top = g_depth[s] - 1;
    if (task_ctx(g_otask[s][top]) != ctx_cur()) return 0;

    if (!g_mhs) {
        g_mhs = (uint8_t *)kalloc_low(16);
        if (!g_mhs) return 0;
        g_mhs_sel = ldt_alloc(seg_linear(g_mhs), 16, 0);
        if (!g_mhs_sel) { g_mhs = NULL; return 0; }
    }
    g_mhs[0] = (uint8_t)x;  g_mhs[1] = (uint8_t)(x >> 8);
    g_mhs[2] = (uint8_t)y;  g_mhs[3] = (uint8_t)(y >> 8);
    g_mhs[4] = (uint8_t)hwnd; g_mhs[5] = (uint8_t)(hwnd >> 8);
    g_mhs[6] = (uint8_t)ht; g_mhs[7] = (uint8_t)(ht >> 8);
    g_mhs[8] = g_mhs[9] = g_mhs[10] = g_mhs[11] = 0;

    return call_at(s, top, HC_ACTION, message,
                   (LONG)((DWORD)g_mhs_sel << 16)) != 0;
}

/*
 * **WH_CALLWNDPROC, JUST BEFORE SendMessage ENTERS A WINDOW PROCEDURE**,
 * on the stack of the task whose window it is - which is the task that
 * installed the hook, on WH_MOUSE's rule. lParam is a CWPSTRUCT in Win16
 * memory: lParam, wParam, message and hwnd, ten bytes in that order; and
 * wParam says whether the sender is the receiving task, which it always
 * is once the send has crossed to the receiver's context.
 *
 * **IT IS ASKED BEFORE THE PROCEDURE IS CHOSEN**, because the reason MFC
 * installs one is to SUBCLASS the window from inside it: AfxWndProc goes
 * in on WM_NCCREATE, and the message has to reach the procedure the hook
 * left rather than the one it found. And the fields are read back,
 * because a 3.1 hook could change them.
 *
 * A block per nesting level, since a hook may send a message of its own
 * and a nested call must not overwrite the fields the outer one has not
 * read back yet.
 */
#define CWP_LEVELS 8
static uint16_t g_cwp_sel;
static uint8_t *g_cwp;
static int      g_cwp_depth;

void hook_callwndproc(HWND hwnd, UINT *msg, WPARAM *wp, LPARAM *lp)
{
    int s = slot_of(WH_CALLWNDPROC), top;
    uint8_t *b;
    DWORD l;

    if (s < 0 || !g_depth[s] || g_cwp_depth >= CWP_LEVELS) return;
    top = g_depth[s] - 1;
    if (task_ctx(g_otask[s][top]) != ctx_cur()) return;

    if (!g_cwp) {
        g_cwp = (uint8_t *)kalloc_low(CWP_LEVELS * 16);
        if (!g_cwp) return;
        g_cwp_sel = ldt_alloc(seg_linear(g_cwp), CWP_LEVELS * 16, 0);
        if (!g_cwp_sel) { g_cwp = NULL; return; }
    }

    b = g_cwp + g_cwp_depth * 16;
    l = (DWORD)*lp;
    b[0] = (uint8_t)l;          b[1] = (uint8_t)(l >> 8);
    b[2] = (uint8_t)(l >> 16);  b[3] = (uint8_t)(l >> 24);
    b[4] = (uint8_t)*wp;        b[5] = (uint8_t)(*wp >> 8);
    b[6] = (uint8_t)*msg;       b[7] = (uint8_t)(*msg >> 8);
    b[8] = (uint8_t)hwnd;       b[9] = (uint8_t)(hwnd >> 8);

    g_cwp_depth++;
    call_at(s, top, HC_ACTION, 1,
            (LONG)(((DWORD)g_cwp_sel << 16) | (DWORD)((b - g_cwp))));
    g_cwp_depth--;

    *lp  = (LPARAM)((DWORD)b[0] | ((DWORD)b[1] << 8)
                    | ((DWORD)b[2] << 16) | ((DWORD)b[3] << 24));
    *wp  = (WPARAM)(b[4] | (b[5] << 8));
    *msg = (UINT)(b[6] | (b[7] << 8));
}

/*
 * **WH_CBT, FOR THE CODES A LESSON ACTS ON.** Measured off CBTLIB4.DLL's
 * own procedure, which handles HCBT_MOVESIZE, HCBT_MINMAX and HCBT_QS
 * and passes everything else on, and WINTUTOR's, which acts only on
 * HCBT_SYSCOMMAND - so those four are sent, at the moments the vendor's
 * header names, and the other six are not. A CBT hook is the system's
 * rather than one task's, so it is called on the stack of whoever is
 * doing the thing it is asked about, which is why the procedure is
 * always a library's.
 */
LONG hook_cbt(int code, WORD wp, LONG lp)
{
    if (!hook_any(WH_CBT)) return 0;
    return hook_call(WH_CBT, code, wp, lp);
}

static uint16_t g_cbt_sel;
static uint8_t *g_cbt;

int hook_cbt_movesize(HWND hwnd, int l, int t, int r, int b)
{
    if (!hook_any(WH_CBT)) return 0;
    if (!g_cbt) {
        g_cbt = (uint8_t *)kalloc_low(16);
        if (!g_cbt) return 0;
        g_cbt_sel = ldt_alloc(seg_linear(g_cbt), 16, 0);
        if (!g_cbt_sel) { g_cbt = NULL; return 0; }
    }
    g_cbt[0] = (uint8_t)l; g_cbt[1] = (uint8_t)(l >> 8);
    g_cbt[2] = (uint8_t)t; g_cbt[3] = (uint8_t)(t >> 8);
    g_cbt[4] = (uint8_t)r; g_cbt[5] = (uint8_t)(r >> 8);
    g_cbt[6] = (uint8_t)b; g_cbt[7] = (uint8_t)(b >> 8);
    return hook_call(WH_CBT, HCBT_MOVESIZE, (WORD)hwnd,
                     (LONG)((DWORD)g_cbt_sel << 16)) != 0;
}

int hook_keyboard(WORD message, WORD vk, LONG lp, int remove)
{
    if (!hook_any(WH_KEYBOARD)) return 0;

    if (message != WM_KEYDOWN && message != WM_KEYUP &&
        message != WM_SYSKEYDOWN && message != WM_SYSKEYUP)
        return 0;

    /*
     * **wParam IS THE VIRTUAL KEY AND lParam IS THE KEY MESSAGE'S OWN
     * lParam**, bits 30 and 31 included - RECORDER.DLL's procedure tests
     * exactly those two (`test BYTE PTR [bp+0x9],0xc0`) to tell a fresh
     * press from a repeat or a release. A hook handed a zero lParam
     * would see every key as a first press.
     */
    return hook_call(WH_KEYBOARD, remove ? HC_ACTION : HC_NOREMOVE,
                     vk, lp) != 0;
}

/*
 * **WHICH MESSAGES A JOURNAL RECORDS IS MEASURED, NOT CHOSEN.**
 * RECORDER.DLL's own record procedure reads the message out of the
 * EVENTMSG and dispatches on it: WM_KEYDOWN, WM_SYSKEYDOWN, WM_MOUSEMOVE
 * and the three buttons' down and up. Nine messages, and anything else
 * falls off the end of its chain into a return - so handing it a
 * WM_CHAR or a WM_KEYUP would cost nothing and mean nothing.
 *
 * WM_KEYUP is the interesting absence and it is deliberate on 1993's
 * part rather than ours: a played-back key-down synthesises its own
 * release, so recording both would double every keystroke.
 */
static int journalled(WORD message)
{
    switch (message) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        return 1;
    default:
        return 0;
    }
}

/*
 * **AND WHAT GOES IN paramL AND paramH DEPENDS ON THE MESSAGE**, which
 * is why the fields are not named after their contents. For a key it is
 * the virtual key and the lParam's high word - the scan code and the
 * flags - and for a mouse message it is x and y.
 *
 * Read out of the recorder rather than the SDK: its keyboard path takes
 * `es:[bx+2]` as a BYTE and compares it against VK_SHIFT, VK_CONTROL and
 * VK_MENU, so paramL's low byte is the virtual key; and it stores
 * `es:[bx+4]` whole, which is the half a key message carries its scan
 * code in.
 */
static void fill_event(EVENTMSG *e, const MSG *m)
{
    e->message = m->message;
    e->time    = m->time;

    switch (m->message) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_KEYUP:   case WM_SYSKEYUP:
        e->paramL = (WORD)m->wParam;
        e->paramH = (WORD)(((DWORD)m->lParam >> 16) & 0xFFFF);
        break;
    default:
        e->paramL = (WORD)m->pt.x;
        e->paramH = (WORD)m->pt.y;
        break;
    }
}

void hook_journal_record(const MSG *m)
{
    EVENTMSG e;
    DWORD far_ev;

    if (!m || !hook_any(WH_JOURNALRECORD)) return;
    if (!journalled(m->message)) return;

    fill_event(&e, m);

    far_ev = w16_eventmsg_far(&e);
    if (!far_ev) return;

    hook_call(WH_JOURNALRECORD, HC_ACTION, 0, (LONG)far_ev);
}

/*
 * A playback hook is the only one of the four that the system asks a
 * QUESTION of rather than telling something to.
 *
 * **HC_GETNEXT means "what is next, and how long should I wait", and the
 * hook answers both at once**: it fills in the EVENTMSG and returns the
 * delay in ticks. Zero means now. **HC_SKIP then says the event has been
 * used**, which is a separate call because the hook must not advance
 * while the system is still waiting out the delay - a hook that advanced
 * on HC_GETNEXT would lose every event whose delay had not expired.
 *
 * The delay is honoured here rather than being handed to a caller,
 * because the caller is a program's message loop and there is nothing it
 * could usefully do with it: PeekMessage simply answers "no message yet",
 * which is what the loop is already built to handle.
 */
static DWORD g_play_due;        /* tick the pending event is due at */
static int   g_play_have;       /* and whether one has been fetched */
static EVENTMSG g_play_ev;

int hook_journal_playback(MSG *out, int remove_it)
{
    DWORD far_ev;
    LONG delay;

    if (!out || !hook_any(WH_JOURNALPLAYBACK)) {
        g_play_have = 0;
        return 0;
    }

    if (!g_play_have) {
        far_ev = w16_eventmsg_far(NULL);
        if (!far_ev) return 0;

        delay = hook_call(WH_JOURNALPLAYBACK, HC_GETNEXT, 0, (LONG)far_ev);
        if (!w16_eventmsg_read(far_ev, &g_play_ev)) return 0;

        /* A hook with nothing to say answers with a message of zero,
           which is not a message any queue can carry - so it is the one
           value that can mean "nothing" without a second convention. */
        if (!g_play_ev.message) return 0;

        /*
         * **THE DELAY IS IN CLOCK TICKS, FIFTY-FIVE MILLISECONDS EACH**,
         * which the SDK calls "clock ticks" and Win32 later read as
         * milliseconds. RECORDER.DLL's playback procedure settles which
         * 3.1 meant: it divides a millisecond count by 0x37 before it
         * returns one (17.9), so a hook's 18 is a second here as it was
         * there - where this file waited eighteen milliseconds.
         */
        g_play_have = 1;
        g_play_due  = timer_ms() + (delay < 0 ? 0 : (DWORD)delay * 55);
    }

    if ((int32_t)(timer_ms() - g_play_due) < 0) return 0;

    out->hwnd    = 0;
    out->message = g_play_ev.message;
    out->time    = g_play_ev.time;

    switch (g_play_ev.message) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_KEYUP:   case WM_SYSKEYUP:
    /*
     * **A PLAYBACK MAY HAND OVER CHARACTERS AS WELL AS KEYS**, and Excel
     * 5's Quick Preview does: it types the name of the workbook a lesson
     * opens as WM_CHAR events, the character in paramL. Read as a mouse
     * event, each arrived as character nought, so the lesson asked Excel
     * to open a file with no name and its sheet stayed empty.
     */
    case WM_CHAR:    case WM_SYSCHAR:
    case WM_DEADCHAR: case WM_SYSDEADCHAR:
        /*
         * **TWO SPELLINGS OF ONE KEY.** The SDK's is the virtual key in
         * paramL's low byte, the scan code in its high byte and a repeat
         * count in paramH with the extended bit at 15 - which is what
         * Excel 5's lesson data carries, Enter as 0x1C0D. This kernel's
         * recorder writes the key alone in paramL and the lParam's high
         * word in paramH (see fill_event), and its files are measured
         * against the real Recorder's on this kernel, so both are read:
         * a scan code in paramL says which. Taken whole, 0x1C0D was a
         * virtual key nothing knows, and the lesson's Enter did nothing.
         *
         * **And the position is the pointer's CURRENT one rather than
         * zero**: a key event carries where the mouse was, which is what
         * event.c fills in for a real one, and a played-back key that
         * said 0,0 would move every GetMessagePos answer to the corner.
         */
        out->wParam = g_play_ev.paramL & 0xFF;
        if (g_play_ev.paramL >> 8) {
            WORD hi = (WORD)((g_play_ev.paramL >> 8)
                             | ((g_play_ev.paramH & 0x8000) ? 0x0100 : 0));
            WORD rep = (WORD)(g_play_ev.paramH & 0x7FFF);

            if (g_play_ev.message == WM_KEYUP || g_play_ev.message == WM_SYSKEYUP)
                hi |= 0xC000;
            out->lParam = MAKELONG(rep ? rep : 1, hi);
        } else {
            out->lParam = MAKELONG(1, g_play_ev.paramH);
        }
        out->pt     = msgq_last_pos();
        break;
    default:
        out->wParam = 0;
        out->lParam = MAKELONG(g_play_ev.paramL, g_play_ev.paramH);
        out->pt.x   = (int)(int16_t)g_play_ev.paramL;
        out->pt.y   = (int)(int16_t)g_play_ev.paramH;
        break;
    }

    /*
     * **AND THE HOOK ONLY ADVANCES WHEN THE EVENT IS ACTUALLY TAKEN.**
     * HC_SKIP is what tells it to move on, and 16.40 already recorded
     * why it is a separate call from HC_GETNEXT - a hook that advanced
     * when asked what was next would lose every event whose delay had
     * not expired. The same argument applies one level up: a
     * `PeekMessage` with **PM_NOREMOVE** is a LOOK, and a look that
     * skips is a keystroke the caller never receives.
     *
     * `g_play_have` stays set on a look, so the next call reuses the
     * event rather than asking HC_GETNEXT a second time - which would
     * be the same bug wearing the other hat.
     */
    if (remove_it) {
        g_play_have = 0;
        hook_call(WH_JOURNALPLAYBACK, HC_SKIP, 0, 0);
    }
    return 1;
}

/*
 * **DefHookProc IS THE PROGRAM PASSING THE MESSAGE ON**, and the
 * procedure it passes it to is one the program is holding rather than
 * one this file knows: `next` is what SetWindowsHook handed back when
 * the caller installed itself. Zero means it was the first, so there is
 * nothing below it and the default answer is "not handled".
 */
LONG hook_def(int code, WORD wp, LONG lp, DWORD next)
{
    int s, i;

    /* Inside a hook call, the next is the entry below the one running -
       whatever the program's variable says. */
    if (walking(&s, &i)) {
        if (i <= 0 || i > g_depth[s]) return 0;
        return call_at(s, i - 1, code, wp, lp);
    }
    if (!(next >> 16)) return 0;            /* nothing, or the chain's end */
    return call_proc(next, code, wp, lp);
}

/*
 * Everything a 16-bit task installed, removed.
 *
 * **One task runs at a time, so "everything with an owner" is precisely
 * the set** - the same reasoning win_task_ended states for windows and
 * the same one 16.18 had to extend to dialogs. The owner selector is kept
 * rather than a flag because it is what the test becomes the moment two
 * tasks can run, and because it is one word.
 *
 * It is called BEFORE the task's windows go, on purpose: destroying a
 * window sends messages, and a message reaching a filter procedure in a
 * module that has stopped is exactly what this exists to prevent.
 */
int hook_task_ended(int task)
{
    int s, i, n = 0;

    for (s = 0; s < HOOK_COUNT; s++) {
        for (i = g_depth[s] - 1; i >= 0; i--) {
            if (!g_owner[s][i] || g_otask[s][i] != task) continue;
            hook_unset(s + HOOK_FIRST, g_chain[s][i]);
            n++;
        }
    }
    return n;
}

/*
 * Every hook still installed, and whose - asked when the shell's message
 * loop starts, because a hook outliving the boot module that set it
 * would feed the shell input nobody typed. Added after the first boot
 * on real silicon, where Program Manager closed on the loop's first
 * pass with no keystroke in the log.
 */
void hook_report(const char *when)
{
    int s, k, n = 0;

    for (s = 0; s < HOOK_COUNT; s++)
        for (k = 0; k < g_depth[s]; k++) {
            kprintf("hook: %s installed %s, procedure %04x:%04x, owner %04x\n",
                    hook_name(s + HOOK_FIRST), when,
                    (uint32_t)(g_chain[s][k] >> 16),
                    (uint32_t)(g_chain[s][k] & 0xFFFF),
                    (uint32_t)g_owner[s][k]);
            n++;
        }
    if (!n) kprintf("hook: none installed %s\n", when);
}

/*
 * **THE 3.1 FORMS, SetWindowsHookEx AND ITS TWO PARTNERS**, over the same
 * chains. An HHOOK is the procedure's own far address, which is unique
 * while it is installed; CallNextHookEx finds it in its chain and calls
 * the one installed before it, which is what DefHookProc's variable held
 * in the older form. ODBCINST.DLL - Office 4.2's ODBC installer - is the
 * first library here that uses them. The instance and task arguments
 * say which program owns the hook, and this kernel already records that.
 */
static int find_hhook(DWORD hhook, int *slot, int *index)
{
    int s, i;

    for (s = 0; s < HOOK_COUNT; s++)
        for (i = 0; i < g_depth[s]; i++)
            if (g_chain[s][i] == hhook) { *slot = s; *index = i; return 1; }
    return 0;
}

DWORD hook_set_ex(int id, DWORD proc16)
{
    return hook_set(id, proc16) ? proc16 : 0;
}

BOOL hook_unset_ex(DWORD hhook)
{
    int s, i;

    if (!find_hhook(hhook, &s, &i)) return FALSE;
    return hook_unset(s + HOOK_FIRST, hhook);
}

LONG hook_next_ex(DWORD hhook, int code, WORD wp, LONG lp)
{
    int s, i;

    if (!(walking(&s, &i) && i < g_depth[s] && g_chain[s][i] == hhook)
        && !find_hhook(hhook, &s, &i)) return 0;
    if (i <= 0) return 0;
    return call_at(s, i - 1, code, wp, lp);
}
