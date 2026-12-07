/*
 * recdll.c - Recorder's companion library, written here. Milestone 17.9.
 *
 * **WHY RECORDER IS TWO FILES, WHICH IS THE ARCHITECTURE RATHER THAN A
 * CHOICE**: the real RECORDER.EXE has no SetWindowsHook call site at
 * all and RECORDER.DLL has four (16.40), and the reason is the data
 * segment. A hook procedure is called while SOME task is asking for a
 * message - the recorder's own loop, or a program the person started
 * while recording - and an exported function of an application runs
 * with its caller's DS. A SINGLEDATA library's exported function has
 * its prologue rewritten by the loader to load the library's own
 * (16.33), so the event buffer is reachable from whoever is running.
 *
 * So the three hooks live here and nothing else does: recording into a
 * buffer, playing a buffer back, and watching for the shortcut keys.
 * The macro list, the file and every dialog are recorder.c's.
 *
 * ----------------------------------------------------------------------
 * AN EVENT, AS THE FILE HOLDS IT
 * ----------------------------------------------------------------------
 * Ten bytes, read out of files the real one saved here (17.9):
 *
 *      +0  message      +2 paramL      +4 paramH
 *      +6  delay, in 55 ms ticks, rounded to nearest
 *      +8  offset, in the block, of the window it went to
 *
 * Slot 0 of a block is not an event: its first word is the macro's
 * flags, its second the slot count including itself. The window names
 * follow the last slot, each "MODULE!Class" and a NUL, and only the
 * ones some event uses - which is what STOPRECORD's own pass over its
 * list does.
 *
 * **A JOURNAL IS NOT HANDED A KEY RELEASE** (16.40), and a file the
 * real one saved here has a release after every key that is not Shift,
 * Ctrl or Alt, at the same moment as the press. So a release is written
 * here beside each press; a modifier's is written when the next key
 * shows the modifier no longer down, and playback lets go of any still
 * held at the end.
 */
#include <windows.h>
#include <string.h>

#define RECDLL_EXPORT _export
#include "recdll.h"

/* ---- recording ----------------------------------------------------- */

#define NAME_MAX    32          /* distinct windows in one macro */
#define NAME_LEN    64

static HWND     g_notify;               /* told about a Ctrl+Break */
static BOOL     g_rec;
static BOOL     g_paused;
static HGLOBAL  g_buf;
static WORD     g_slots;                /* used, slot 0 included */
static WORD     g_cap;
static DWORD    g_last;
static BOOL     g_first;
static BYTE     g_mouse;                /* REC_MOUSE_... */
static BOOL     g_window_rel;
static BYTE     g_buttons;              /* buttons down, for drags */
static BOOL     g_any_mouse;
static BYTE     g_mods;                 /* modifiers recorded as down */
static HOOKPROC g_next_jr;

static char     g_names[NAME_MAX][NAME_LEN];
static int      g_nnames;

/* ---- playback, which may nest: a shortcut inside a macro ------------ */

#define PLAY_DEPTH  5           /* "Too many nested macros. The limit is five." */

struct play {
    HGLOBAL block;
    WORD    slots;
    WORD    at;                 /* the slot being played */
    WORD    flags;              /* the macro's REC_F_... */
    HWND    target;             /* its window, for Same Application */
    int     ox, oy;             /* what a window-relative point adds */
};

static struct play g_play[PLAY_DEPTH];
static int      g_depth;
static BOOL     g_have;                 /* the current event is prepared */
static EVENTMSG g_ev;
static DWORD    g_due;
static BYTE     g_held;                 /* modifiers playback holds down */
static BYTE     g_pre;                  /* modifiers to let go of first */
static BOOL     g_extra;                /* the prepared event is not a slot */
static BOOL     g_breakcheck = TRUE;
static int      g_result;               /* why playback ended */
static HOOKPROC g_next_jp;

/* ---- shortcut keys -------------------------------------------------- */

#define HOT_MAX     64

static WORD     g_hot_key[HOT_MAX];     /* vk | modifiers << 8 */
static WORD     g_hot_id[HOT_MAX];
static int      g_nhot;
static BOOL     g_hot_on;
static HOOKPROC g_next_kb;

/* ------------------------------------------------------------------ */

static BYTE mods_now(void)
{
    BYTE m = 0;

    if (GetKeyState(VK_SHIFT) < 0)   m |= REC_SHIFT;
    if (GetKeyState(VK_CONTROL) < 0) m |= REC_CTRL;
    if (GetKeyState(VK_MENU) < 0)    m |= REC_ALT;
    return m;
}

static BYTE mod_bit(WORD vk)
{
    switch (vk) {
    case VK_SHIFT:   return REC_SHIFT;
    case VK_CONTROL: return REC_CTRL;
    case VK_MENU:    return REC_ALT;
    }
    return 0;
}

static WORD mod_vk(BYTE bit)
{
    return bit == REC_SHIFT ? VK_SHIFT : bit == REC_CTRL ? VK_CONTROL
                                                          : VK_MENU;
}

/* The window a program would say an event went to, as the real one
   names it: the top-level window, not a child of it. */
static HWND top_of(HWND h)
{
    while (h && (GetWindowLong(h, GWL_STYLE) & WS_CHILD))
        h = GetParent(h);
    return h;
}

/* "MODULE!Class": the module's file name without its directory and its
   extension, then the class. The desktop is one carriage return, which
   is what the real one writes for it. */
void FAR PASCAL _export RecWindowName(HWND h, LPSTR out, int max)
{
    char path[128];
    char cls[64];
    int n, i, s, e;

    out[0] = 0;
    if (max < 4) return;
    if (!h || h == GetDesktopWindow()) {
        out[0] = '\r';
        out[1] = 0;
        return;
    }

    n = GetModuleFileName((HINSTANCE)GetWindowWord(h, GWW_HINSTANCE),
                          path, sizeof(path));
    if (n < 0) n = 0;
    path[n] = 0;
    s = 0;
    for (i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == '/' || path[i] == ':') s = i + 1;
    e = lstrlen(path);
    for (i = s; path[i]; i++)
        if (path[i] == '.') { e = i; break; }

    n = 0;
    for (i = s; i < e && n < max - 2; i++) out[n++] = path[i];
    out[n++] = '!';
    out[n] = 0;
    GetClassName(h, cls, sizeof(cls));
    for (i = 0; cls[i] && n < max - 1; i++) out[n++] = cls[i];
    out[n] = 0;
}

static WORD name_index(HWND h)
{
    char nm[NAME_LEN];
    int i;

    RecWindowName(h, nm, sizeof(nm));
    for (i = 0; i < g_nnames; i++)
        if (!lstrcmp(g_names[i], nm)) return (WORD)(i + 1);
    if (g_nnames == NAME_MAX) return (WORD)g_nnames;
    lstrcpy(g_names[g_nnames], nm);
    return (WORD)++g_nnames;
}

static BOOL append(WORD msg, WORD l, WORD h, WORD delay, WORD name)
{
    WORD FAR *p;

    if (g_slots >= g_cap) {
        HGLOBAL n;

        if (g_cap >= 6400) return FALSE;            /* 64K of events */
        n = GlobalReAlloc(g_buf, (DWORD)(g_cap + 256) * 10, GMEM_MOVEABLE);
        if (!n) return FALSE;
        g_buf = n;
        g_cap += 256;
    }
    p = (WORD FAR *)GlobalLock(g_buf) + g_slots * 5;
    p[0] = msg;
    p[1] = l;
    p[2] = h;
    p[3] = delay;
    p[4] = name;
    GlobalUnlock(g_buf);
    g_slots++;
    return TRUE;
}

static WORD ticks_since(DWORD t)
{
    DWORD d;

    if (g_first) { g_first = FALSE; g_last = t; return 0; }
    d = t - g_last;
    g_last = t;
    return (WORD)(d / 55 + (d % 55 > 27 ? 1 : 0));
}

static void record(LPEVENTMSG e)
{
    WORD msg = e->message;
    WORD l = e->paramL, h = e->paramH;
    HWND w;
    WORD delay, name;

    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        WORD vk = l & 0xFF;
        BYTE now = mods_now(), bit = mod_bit(vk), b;

        /* Ctrl+Break is the way out, and is not part of the macro: nor
           is the Ctrl pressed to make it. */
        if (vk == VK_CANCEL) {
            WORD FAR *p;

            while (g_slots > 1) {
                p = (WORD FAR *)GlobalLock(g_buf) + (g_slots - 1) * 5;
                b = (p[0] == WM_KEYDOWN || p[0] == WM_SYSKEYDOWN)
                    && (p[1] & 0xFF) == VK_CONTROL;
                GlobalUnlock(g_buf);
                if (!b) break;
                g_slots--;
            }
            g_mods &= ~REC_CTRL;
            g_paused = TRUE;
            if (g_notify) PostMessage(g_notify, RM_BREAK, 0, 0L);
            return;
        }

        w = top_of(GetActiveWindow());
        name = name_index(w);
        delay = ticks_since(e->time);

        /*
         * A modifier recorded as down that is no longer down was let go -
         * asked when the next ORDINARY key arrives, which is what the real
         * one's files show: Shift+F4 and then Ctrl+Break saves Shift's
         * press and no release, a Ctrl arriving being no reason to look.
         */
        for (b = 1; b <= REC_ALT && !bit; b <<= 1)
            if ((g_mods & b) && !(now & b)) {
                append(b == REC_ALT ? WM_SYSKEYUP
                                                     : WM_KEYUP,
                       mod_vk(b), 0, delay, name);
                g_mods &= ~b;
                delay = 0;
            }

        if (bit) {
            if (g_mods & bit) return;           /* its auto repeat */
            g_mods |= bit;
            append(msg, l, h, delay, name);
            return;
        }
        append(msg, l, h, delay, name);
        append(msg == WM_SYSKEYDOWN ? WM_SYSKEYUP : WM_KEYUP,
               l, h, 0, name);
        return;
    }

    if (msg >= WM_MOUSEMOVE && msg <= WM_MBUTTONDBLCLK) {
        POINT pt;
        RECT r;
        int x = (int)l, y = (int)h;

        if (g_mouse == REC_MOUSE_IGNORE) return;
        switch (msg) {
        case WM_LBUTTONDOWN: g_buttons |= 1; break;
        case WM_LBUTTONUP:   g_buttons &= ~1; break;
        case WM_RBUTTONDOWN: g_buttons |= 2; break;
        case WM_RBUTTONUP:   g_buttons &= ~2; break;
        case WM_MBUTTONDOWN: g_buttons |= 4; break;
        case WM_MBUTTONUP:   g_buttons &= ~4; break;
        }
        if (msg == WM_MOUSEMOVE && g_mouse == REC_MOUSE_CLICKS
            && !g_buttons)
            return;

        pt.x = x;
        pt.y = y;
        w = top_of(WindowFromPoint(pt));
        name = name_index(w);
        if (g_window_rel && w) {
            GetWindowRect(w, &r);
            x -= r.left;
            y -= r.top;
        }
        g_any_mouse = TRUE;
        delay = ticks_since(e->time);
        append(msg, (WORD)x, (WORD)y, delay, name);
    }
}

LRESULT FAR PASCAL _export JRHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && g_rec && !g_paused && lp)
        record((LPEVENTMSG)lp);
    return DefHookProc(code, wp, lp, &g_next_jr);
}

BOOL FAR PASCAL _export RecStart(HWND notify, WORD mouse, BOOL window_rel)
{
    if (g_rec || g_depth) return FALSE;

    g_buf = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 256L * 10);
    if (!g_buf) return FALSE;
    g_cap = 256;
    g_slots = 1;
    g_first = TRUE;
    g_mouse = (BYTE)mouse;
    g_window_rel = window_rel;
    g_buttons = 0;
    g_any_mouse = FALSE;
    g_mods = 0;
    g_nnames = 0;
    g_notify = notify;
    g_paused = FALSE;
    g_rec = TRUE;
    g_next_jr = SetWindowsHook(WH_JOURNALRECORD, (HOOKPROC)JRHook);
    return TRUE;
}

/* Resume after the Suspended dialog chose Resume Recording. */
void FAR PASCAL _export RecResume(void)
{
    g_first = TRUE;
    g_paused = FALSE;
}

/*
 * Stop, and if `keep` hand back the macro's block: slot 0, the events,
 * and the names - with every event's name index turned into the
 * offset of its string in the block, which is what the file carries.
 */
HGLOBAL FAR PASCAL _export RecStop(BOOL keep, WORD FAR *len, BOOL FAR *mouse)
{
    HGLOBAL out = 0;
    WORD off[NAME_MAX];
    BOOL used[NAME_MAX];
    WORD size, i;
    WORD FAR *ev;
    LPSTR p;

    if (!g_rec) return 0;
    UnhookWindowsHook(WH_JOURNALRECORD, (HOOKPROC)JRHook);
    g_rec = FALSE;

    if (keep && g_slots > 1) {
        ev = (WORD FAR *)GlobalLock(g_buf);

        /*
         * What a macro ends on is not part of it, which the real one's
         * stop decides by stripping from the end while the last event is
         * a mouse move, Alt, Alt+Tab, Alt+Esc in either direction, Ctrl
         * or Shift - read off RECORDER.DLL's own pass (17.9). They are
         * the keys a person reaches for to get back to Recorder.
         */
        while (g_slots > 1) {
            WORD FAR *t = ev + (g_slots - 1) * 5;
            WORD vk = t[1] & 0xFF;
            BOOL strip = t[0] == WM_MOUSEMOVE
                || (t[0] == WM_SYSKEYDOWN
                    && (vk == VK_MENU || vk == VK_TAB || vk == VK_ESCAPE))
                || (t[0] == WM_SYSKEYUP && vk == VK_ESCAPE)
                || (t[0] == WM_KEYDOWN
                    && (vk == VK_CONTROL || vk == VK_SHIFT));

            if (!strip) break;
            g_slots--;
        }

        /* and whether it has mouse events is a question about what is
           left, which decides the screen size its entry carries */
        g_any_mouse = FALSE;
        for (i = 1; i < g_slots; i++)
            if (ev[i * 5] >= WM_MOUSEMOVE && ev[i * 5] <= WM_MBUTTONDBLCLK)
                g_any_mouse = TRUE;
        GlobalUnlock(g_buf);
    }
    if (keep && g_slots > 1) {
        ev = (WORD FAR *)GlobalLock(g_buf);
        for (i = 0; i < NAME_MAX; i++) used[i] = FALSE;
        for (i = 1; i < g_slots; i++)
            if (ev[i * 5 + 4]) used[ev[i * 5 + 4] - 1] = TRUE;

        size = g_slots * 10;
        for (i = 0; i < (WORD)g_nnames; i++)
            if (used[i]) {
                off[i] = size;
                size += lstrlen(g_names[i]) + 1;
            }

        out = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (DWORD)size);
        if (out) {
            p = (LPSTR)GlobalLock(out);
            _fmemcpy(p, ev, g_slots * 10);
            ((WORD FAR *)p)[1] = g_slots;
            for (i = 1; i < g_slots; i++) {
                WORD FAR *s = (WORD FAR *)(p + i * 10);

                s[4] = s[4] ? off[s[4] - 1] : 0;
            }
            for (i = 0; i < (WORD)g_nnames; i++)
                if (used[i]) lstrcpy(p + off[i], g_names[i]);
            GlobalUnlock(out);
            if (len) *len = size;
        }
        GlobalUnlock(g_buf);
    }
    if (mouse) *mouse = g_any_mouse;
    GlobalFree(g_buf);
    g_buf = 0;
    return out;
}

BOOL FAR PASCAL _export RecRecording(void)
{
    return g_rec;
}

/* ---- playback ------------------------------------------------------ */

/* Find the top-level window an event's name names, for Same
   Application: walk the desktop's children in Z order. */
static HWND find_named(LPCSTR want)
{
    char nm[NAME_LEN];
    HWND h = GetWindow(GetDesktopWindow(), GW_CHILD);

    if (!want || !want[0]) return 0;
    if (want[0] == '\r') return GetDesktopWindow();
    for (; h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h)) continue;
        RecWindowName(h, nm, sizeof(nm));
        if (!lstrcmp(nm, want)) return h;
    }
    return 0;
}

static void finish(int result)
{
    g_result = result;
    if (g_notify) PostMessage(g_notify, RM_PLAYED, (WPARAM)result, 0L);
}

static void stop_all(void)
{
    g_depth = 0;
    g_have = FALSE;
    UnhookWindowsHook(WH_JOURNALPLAYBACK, (HOOKPROC)JPHook);
}

/* Prepare the event at the top of the stack; FALSE when there is
   nothing more to play at any depth. */
static BOOL prepare(void)
{
    struct play *pl;
    WORD FAR *s;
    LPSTR base;
    WORD msg;

    /*
     * **WHAT STARTED IT IS STILL HELD.** A shortcut is Ctrl+T, so the
     * playback begins with Ctrl logically down - and the release is in a
     * queue the macro now owns, so the first Shift+F4 played back would
     * arrive as Ctrl+Shift+F4. So any modifier down at the start is let
     * go of first; the person's own release arrives afterwards and is a
     * release of a key already up. Chosen here: no file says what the
     * real one did.
     */
    if (g_pre) {
        BYTE b;

        for (b = 1; b <= REC_ALT; b <<= 1)
            if (g_pre & b) {
                g_ev.message = b == REC_ALT ? WM_SYSKEYUP : WM_KEYUP;
                g_ev.paramL = mod_vk(b);
                g_ev.paramH = 0;
                g_pre &= ~b;
                g_due = GetTickCount();
                g_extra = TRUE;
                return TRUE;
            }
    }

    g_extra = FALSE;
    for (;;) {
        if (!g_depth) {
            /* let go of anything still held, one release a call */
            BYTE b;

            for (b = 1; b <= REC_ALT; b <<= 1)
                if (g_held & b) {
                    g_ev.message = b == REC_ALT ? WM_SYSKEYUP : WM_KEYUP;
                    g_ev.paramL = mod_vk(b);
                    g_ev.paramH = 0;
                    g_held &= ~b;
                    g_due = GetTickCount();
                    return TRUE;
                }
            return FALSE;
        }
        pl = &g_play[g_depth - 1];
        if (pl->at < pl->slots) break;
        if (pl->flags & REC_F_LOOP) { pl->at = 1; continue; }
        GlobalUnlock(pl->block);
        g_depth--;
    }

    base = (LPSTR)GlobalLock(pl->block);
    GlobalUnlock(pl->block);
    s = (WORD FAR *)(base + pl->at * 10);
    msg = s[0] & 0x3FFF;

    g_ev.message = msg;
    g_ev.paramL = s[1];
    g_ev.paramH = s[2];

    if (pl->flags & REC_F_SAME) {
        HWND t = s[4] ? find_named(base + s[4]) : 0;

        if (t) pl->target = t;
    }
    if (msg >= WM_MOUSEMOVE && msg <= WM_MBUTTONDBLCLK
        && (pl->flags & REC_F_WINDOW)) {
        RECT r;
        HWND t = (pl->flags & REC_F_SAME) ? pl->target
                                          : top_of(GetActiveWindow());

        if (t) {
            GetWindowRect(t, &r);
            g_ev.paramL = (WORD)((int)g_ev.paramL + r.left);
            g_ev.paramH = (WORD)((int)g_ev.paramH + r.top);
        }
    }
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)
        g_held |= mod_bit(g_ev.paramL & 0xFF);
    if (msg == WM_KEYUP || msg == WM_SYSKEYUP)
        g_held &= ~mod_bit(g_ev.paramL & 0xFF);

    g_due = GetTickCount();
    if (pl->flags & REC_F_RECSPEED)
        g_due += (DWORD)s[3] * 55;
    return TRUE;
}

LRESULT FAR PASCAL _export JPHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_GETNEXT && lp) {
        LPEVENTMSG e = (LPEVENTMSG)lp;
        DWORD now = GetTickCount();

        /* Ctrl+Break stops it, when the Options menu says so; the key
           is asked of the hardware, the queue being the macro's now. */
        if (g_breakcheck && (GetAsyncKeyState(VK_CANCEL) & 1)) {
            while (g_depth) GlobalUnlock(g_play[--g_depth].block);
            g_have = FALSE;
            g_result = RP_BREAK;
        }
        if (!g_have) {
            if (!prepare()) {
                e->message = 0;
                stop_all();
                finish(g_result);
                return 0;
            }
            g_have = TRUE;
        }
        *e = g_ev;
        e->time = now;
        if ((long)(g_due - now) > 0)
            return (LRESULT)((g_due - now + 54) / 55);
        return 0;
    }
    if (code == HC_SKIP) {
        if (g_have) {
            g_have = FALSE;
            if (g_depth && !g_extra) g_play[g_depth - 1].at++;
        }
        return 0;
    }
    return DefHookProc(code, wp, lp, &g_next_jp);
}

/*
 * Play a macro's block. A macro started while another plays is pushed
 * on top of it, which is what a shortcut key inside a macro does, and
 * the depth is five because the real one says so.
 */
int FAR PASCAL _export PlayStart(HWND notify, HGLOBAL block, WORD flags)
{
    struct play *pl;
    LPSTR base;

    if (g_rec) return RP_BUSY;
    if (g_depth >= PLAY_DEPTH) return RP_NESTED;
    base = (LPSTR)GlobalLock(block);
    if (!base) return RP_BAD;

    pl = &g_play[g_depth];
    pl->block = block;
    pl->slots = ((WORD FAR *)base)[1];
    pl->at = 1;
    pl->flags = flags;
    pl->target = 0;
    if (pl->slots < 2) { GlobalUnlock(block); return RP_BAD; }

    if (!g_depth) {
        g_notify = notify;
        g_have = FALSE;
        g_held = 0;
        g_pre = mods_now();
        g_result = RP_DONE;
        GetAsyncKeyState(VK_CANCEL);        /* forget an old press */
        g_depth = 1;
        g_next_jp = SetWindowsHook(WH_JOURNALPLAYBACK, (HOOKPROC)JPHook);
    } else {
        g_depth++;
    }
    return RP_DONE;
}

void FAR PASCAL _export PlayStop(void)
{
    if (!g_depth) return;
    while (g_depth) GlobalUnlock(g_play[--g_depth].block);
    stop_all();
}

BOOL FAR PASCAL _export PlayPlaying(void)
{
    return g_depth > 0;
}

void FAR PASCAL _export PlayBreakCheck(BOOL on)
{
    g_breakcheck = on;
}

/* ---- shortcut keys ------------------------------------------------- */

LRESULT FAR PASCAL _export KHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && g_hot_on && !g_rec
        && !(HIWORD(lp) & 0xC000)) {
        WORD key = (WORD)((wp & 0xFF) | ((WORD)mods_now() << 8));
        int i;

        /* a macro being played may start another only if it says so */
        if (g_depth && !(g_play[g_depth - 1].flags & REC_F_SHORTCUTS))
            return DefHookProc(code, wp, lp, &g_next_kb);

        for (i = 0; i < g_nhot; i++)
            if (g_hot_key[i] == key) {
                if (g_notify) PostMessage(g_notify, RM_HOTKEY,
                                          g_hot_id[i], 0L);
                return 1;
            }
    }
    return DefHookProc(code, wp, lp, &g_next_kb);
}

/* The table: each key is a virtual key and REC_SHIFT/CTRL/ALT in the
   high byte, each id what RM_HOTKEY carries back. */
void FAR PASCAL _export HotSet(HWND notify, WORD FAR *keys, WORD FAR *ids,
                               int n)
{
    int i;

    if (n > HOT_MAX) n = HOT_MAX;
    for (i = 0; i < n; i++) {
        g_hot_key[i] = keys[i];
        g_hot_id[i] = ids[i];
    }
    g_nhot = n;
    g_notify = notify;
}

void FAR PASCAL _export HotEnable(BOOL on)
{
    if (on && !g_hot_on)
        g_next_kb = SetWindowsHook(WH_KEYBOARD, (HOOKPROC)KHook);
    else if (!on && g_hot_on)
        UnhookWindowsHook(WH_KEYBOARD, (HOOKPROC)KHook);
    g_hot_on = on;
}

/* ---- the library itself -------------------------------------------- */

int FAR PASCAL LibMain(HINSTANCE h, WORD ds, WORD heap, LPSTR cmd)
{
    (void)h; (void)ds; (void)heap; (void)cmd;
    return 1;
}

int FAR PASCAL _export WEP(int n)
{
    (void)n;
    if (g_rec) RecStop(FALSE, NULL, NULL);
    if (g_depth) PlayStop();
    if (g_hot_on) HotEnable(FALSE);
    return 1;
}
