/*
 * taskman.c - THE TASK LIST, milestone 41.
 *
 * 3.1's Task List came up on Ctrl+Esc, on a double click on the desktop
 * and from Switch To on every system menu, and was TASKMAN.EXE: one
 * dialog, "Task List", 160 by 107 dialog units - the running programs in
 * a list, Switch To, End Task and Cancel under it, a rule, then Cascade,
 * Tile and Arrange Icons. That top half is here at TASKMAN.EXE's own
 * places, ids and styles, measured off its template; End Task asks the
 * program's window to close, as 3.1's did.
 *
 * **AND IT IS GROWN UNDERNEATH, BY DECISION.** The person whose project
 * this is chose in December 2026 to have one window rather than the
 * Task List and a monitor beside it, knowing it changes a measured
 * dialog: below the rule there is a graph of each processor's load over
 * the last minute, the programs and 64-bit processes with an End Process
 * for a process, and free memory. 3.1 showed none of that, and WfW's
 * WinMeter, the nearest thing it had, is not on the media to measure -
 * so the lower half's layout, colours and words are this project's.
 *
 * Program Manager opens it, in the shell's own context, when asked
 * through taskman_request - by DefWindowProc's SC_TASKLIST, which is
 * what Ctrl+Esc and Switch To send, and by a double click on the bare
 * desktop. Like a dialog of Program Manager's it is built by hand: there
 * is no resource here to keep a template in.
 */

#include "taskman.h"
#include "user.h"
#include "window.h"
#include "control.h"
#include "dialog.h"
#include "font.h"
#include "fb.h"
#include "gdi.h"
#include "icon.h"
#include "io.h"
#include "mem.h"
#include "serial.h"
#include "signal.h"
#include "smp.h"
#include "task.h"
#include "thread.h"
#include "wintimer.h"

/* TASKMAN.EXE's ids */
#define ID_LIST       100
#define ID_SWITCH     1
#define ID_ENDTASK    101
#define ID_CANCEL     2
#define ID_RULE       99
#define ID_CASCADE    102
#define ID_TILE       103
#define ID_ARRANGE    104
/* ours, below its rule */
#define ID_GRAPH      120
#define ID_LOADTEXT   121
#define ID_PROCLABEL  122
#define ID_PROCS      123
#define ID_ENDPROC    124
#define ID_MEMORY     125
#define ID_RULE2      130
#define ID_CPULABEL   131

#define TM_TIMER      1
#define HISTORY       60            /* seconds the graph shows */
#define CPUS          8             /* the most the graph draws */

/* snprintf's four conversions this file uses - %s, %d, %u and %% -
   since the kernel has no C library to give it the real one. Always
   terminated; the length written. */
static int tm_fmt(char *out, int max, const char *f, ...)
{
    __builtin_va_list ap;
    int n = 0;

    if (max <= 0) return 0;
    __builtin_va_start(ap, f);
    for (; *f && n < max - 1; f++) {
        char num[12];
        const char *s = num;
        unsigned v;
        int i = 0, neg = 0;

        if (*f != '%') { out[n++] = *f; continue; }
        f++;
        if (*f == 's') {
            s = __builtin_va_arg(ap, const char *);
            if (!s) s = "";
        } else if (*f == 'd' || *f == 'u') {
            if (*f == 'd') {
                int d = __builtin_va_arg(ap, int);
                neg = d < 0;
                v = neg ? (unsigned)-d : (unsigned)d;
            } else {
                v = __builtin_va_arg(ap, unsigned);
            }
            do { num[i++] = (char)('0' + v % 10); v /= 10; } while (v);
            if (neg) num[i++] = '-';
            while (i && n < max - 1) out[n++] = num[--i];
            continue;
        } else {
            out[n++] = *f ? *f : '%';
            if (!*f) break;
            continue;
        }
        while (*s && n < max - 1) out[n++] = *s++;
    }
    out[n] = 0;
    __builtin_va_end(ap);
    return n;
}

static HWND g_dlg;
static int  g_action;               /* what to do once the dialog is gone */
static HWND g_target;

/* ---- the load ----------------------------------------------------- */

static int      g_ncpu;
static uint32_t g_last_total[CPUS], g_last_idle[CPUS];
static int8_t   g_hist[CPUS][HISTORY];  /* per cent, -1 nothing yet */
static int      g_now[CPUS];

static void load_reset(void)
{
    int c, i;
    uint32_t t, id;

    g_ncpu = 0;
    for (c = 0; c < CPUS; c++) {
        for (i = 0; i < HISTORY; i++) g_hist[c][i] = -1;
        g_now[c] = 0;
        if (cpuload_read(c, &t, &id)) {
            g_last_total[c] = t;
            g_last_idle[c] = id;
            g_ncpu = c + 1;
        }
    }
}

static void load_sample(void)
{
    int c, i;
    uint32_t t, id;

    for (c = 0; c < g_ncpu; c++) {
        uint32_t dt, di;
        int pc = 0;

        if (!cpuload_read(c, &t, &id)) continue;
        dt = t - g_last_total[c];
        di = id - g_last_idle[c];
        g_last_total[c] = t;
        g_last_idle[c] = id;
        if (dt) pc = 100 - (int)((uint64_t)di * 100 / dt);
        if (pc < 0) pc = 0;
        if (pc > 100) pc = 100;
        g_now[c] = pc;
        for (i = 0; i < HISTORY - 1; i++) g_hist[c][i] = g_hist[c][i + 1];
        g_hist[c][HISTORY - 1] = (int8_t)pc;
    }
}

/* One colour a processor, out of the sixteen. */
static const COLORREF CPU_COLOUR[CPUS] = {
    RGB(0, 0, 255), RGB(255, 0, 0), RGB(0, 128, 0), RGB(255, 0, 255),
    RGB(0, 128, 128), RGB(128, 128, 0), RGB(128, 0, 128), RGB(128, 0, 0),
};

static void ctl_rect(HWND dlg, int id, RECT *r)
{
    POINT a, b;

    GetWindowRect(GetDlgItem(dlg, id), r);
    a.x = r->left;  a.y = r->top;
    b.x = r->right; b.y = r->bottom;
    ScreenToClient(dlg, &a);
    ScreenToClient(dlg, &b);
    r->left = a.x;  r->top = a.y;
    r->right = b.x; r->bottom = b.y;
}

/* The graph inside the frame the static draws: white, a grey line at
   half, and a line per processor from oldest on the left to now. */
static void paint_graph(HWND dlg)
{
    RECT r, in;
    HDC dc;
    HPEN grey, old;
    int c, i, w, h;

    if (!GetDlgItem(dlg, ID_GRAPH)) return;
    ctl_rect(dlg, ID_GRAPH, &r);
    in = r;
    in.left++; in.top++; in.right--; in.bottom--;
    w = in.right - in.left;
    h = in.bottom - in.top;
    if (w < 2 || h < 2) return;

    dc = GetDC(dlg);
    FillRect(dc, &in, (HBRUSH)GetStockObject(WHITE_BRUSH));
    grey = CreatePen(PS_SOLID, 1, RGB(192, 192, 192));
    old = SelectObject(dc, grey);
    MoveTo(dc, in.left, in.top + h / 2);
    LineTo(dc, in.right, in.top + h / 2);
    SelectObject(dc, old);
    DeleteObject(grey);

    for (c = g_ncpu - 1; c >= 0; c--) {
        HPEN p = CreatePen(PS_SOLID, 1, CPU_COLOUR[c]);
        int started = 0;

        old = SelectObject(dc, p);
        for (i = 0; i < HISTORY; i++) {
            int x, y;

            if (g_hist[c][i] < 0) continue;
            x = in.left + i * (w - 1) / (HISTORY - 1);
            y = in.bottom - 1 - g_hist[c][i] * (h - 1) / 100;
            if (!started) { MoveTo(dc, x, y); started = 1; }
            else LineTo(dc, x, y);
        }
        SelectObject(dc, old);
        DeleteObject(p);
    }
    ReleaseDC(dlg, dc);
}

static void show_load(HWND dlg)
{
    char line[160];
    int c, n = 0;

    n += tm_fmt(line + n, sizeof line - n, "%d processor%s:",
                  g_ncpu, g_ncpu == 1 ? "" : "s");
    for (c = 0; c < g_ncpu && n < (int)sizeof line - 12; c++)
        n += tm_fmt(line + n, sizeof line - n, "%s %d%%",
                      c ? "," : "", g_now[c]);
    SetDlgItemText(dlg, ID_LOADTEXT, line);
}

static void show_memory(HWND dlg)
{
    char line[80];

    tm_fmt(line, sizeof line, "Memory: %u MB free of %u MB",
             (unsigned)(mem_free() >> 20), (unsigned)(mem_total() >> 20));
    SetDlgItemText(dlg, ID_MEMORY, line);
}

/* ---- the lists ---------------------------------------------------- */

/* A program's window, as 3.1's Task List chose them: top-level, visible,
   owned by nobody, with a caption - and not the Task List itself. */
static int is_task_window(HWND h)
{
    char t[2];

    if (!h || h == g_dlg || !IsWindowVisible(h)) return 0;
    if (GetWindowLong(h, GWL_STYLE) & WS_CHILD) return 0;
    if (GetWindow(h, GW_OWNER)) return 0;
    return GetWindowText(h, t, sizeof t) > 0;
}

static int g_list_sig, g_proc_sig;

static void fill_windows(HWND dlg, int force)
{
    HWND all[MAX_WINDOWS], lb = GetDlgItem(dlg, ID_LIST);
    int i, n = win_children(0, all, MAX_WINDOWS), sig = 0, sel;
    HWND was = 0;

    for (i = 0; i < n; i++)
        if (is_task_window(all[i])) sig = sig * 31 + (int)all[i];
    if (!force && sig == g_list_sig) return;
    g_list_sig = sig;

    sel = listbox_cursel(lb);
    if (sel >= 0) was = (HWND)SendMessage(lb, LB_GETITEMDATA, sel, 0);
    listbox_reset(lb);
    for (i = 0; i < n; i++) {
        char t[128];
        int at;

        if (!is_task_window(all[i])) continue;
        GetWindowText(all[i], t, sizeof t);
        at = listbox_add(lb, t);
        if (at >= 0) {
            SendMessage(lb, LB_SETITEMDATA, at, (LPARAM)all[i]);
            if (all[i] == was || (!was && at == 0)) listbox_select(lb, at);
        }
    }
}

#define K_TASK  1
#define K_PROC  2

static void fill_processes(HWND dlg, int force)
{
    HWND lb = GetDlgItem(dlg, ID_PROCS);
    int i, sig = 0, sel;
    LPARAM was = 0;

    for (i = 1; i < TASK_MAX; i++)
        if (task_ctx(i) && task_name(i) && task_name(i)[0]) sig = sig * 31 + i;
    for (i = 1; i < THREAD_MAX; i++) {
        struct process *p = proc_at(i);

        if (p && p->in_use) sig = sig * 37 + p->id * 7 + p->threads;
    }
    if (!force && sig == g_proc_sig) return;
    g_proc_sig = sig;

    sel = listbox_cursel(lb);
    if (sel >= 0) was = SendMessage(lb, LB_GETITEMDATA, sel, 0);
    listbox_reset(lb);

    for (i = 1; i < TASK_MAX; i++) {
        char t[96];
        int at;

        if (!task_ctx(i) || !task_name(i) || !task_name(i)[0]) continue;
        tm_fmt(t, sizeof t, "%s - a 16-bit program", task_name(i));
        at = listbox_add(lb, t);
        if (at >= 0)
            SendMessage(lb, LB_SETITEMDATA, at, (LPARAM)(K_TASK << 16 | i));
    }
    for (i = 1; i < THREAD_MAX; i++) {
        struct process *p = proc_at(i);
        char t[96];
        int at;

        if (!p || !p->in_use) continue;
        tm_fmt(t, sizeof t, "%s - a 64-bit process, %d thread%s",
                 p->name, p->threads, p->threads == 1 ? "" : "s");
        at = listbox_add(lb, t);
        if (at >= 0)
            SendMessage(lb, LB_SETITEMDATA, at, (LPARAM)(K_PROC << 16 | i));
    }
    for (i = 0; i < listbox_count(lb); i++)
        if (SendMessage(lb, LB_GETITEMDATA, i, 0) == was) {
            listbox_select(lb, i);
            break;
        }
}

/* End Process is for a 64-bit process alone: a 16-bit program is ended
   by End Task, which asks its window. The interface never says Windows
   (milestone 22), in a list as anywhere else. */
static void update_endproc(HWND dlg)
{
    HWND lb = GetDlgItem(dlg, ID_PROCS);
    int sel = listbox_cursel(lb);
    LPARAM d = sel >= 0 ? SendMessage(lb, LB_GETITEMDATA, sel, 0) : 0;

    EnableWindow(GetDlgItem(dlg, ID_ENDPROC), (d >> 16) == K_PROC);
}

static void end_process(HWND dlg)
{
    HWND lb = GetDlgItem(dlg, ID_PROCS);
    int sel = listbox_cursel(lb);
    LPARAM d = sel >= 0 ? SendMessage(lb, LB_GETITEMDATA, sel, 0) : 0;
    struct process *p;
    char q[128];

    if ((d >> 16) != K_PROC) return;
    p = proc_at((int)(d & 0xFFFF));
    if (!p || !p->in_use) return;
    tm_fmt(q, sizeof q, "End %s? Anything it has not saved is lost.",
             p->name);
    if (MessageBox(dlg, q, "Task List", MB_YESNO) != IDYES) return;
    kprintf("tasklist: ending process %d \"%s\"\n", p->id, p->name);
    sig_post_process(p, SIGKILL);
    fill_processes(dlg, 1);
}

/* ---- Cascade and Tile, over the desktop --------------------------- */

static int arrangeable(HWND h)
{
    DWORD st = GetWindowLong(h, GWL_STYLE);

    return is_task_window(h) && !(st & WS_MINIMIZE) && (st & WS_THICKFRAME);
}

static void cascade(void)
{
    HWND all[MAX_WINDOWS];
    int i, k = 0, n = win_children(0, all, MAX_WINDOWS);
    int step = font_height() + 10;
    int sw = (int)fb_width(), sh = (int)fb_height();

    for (i = n - 1; i >= 0; i--) {
        if (!arrangeable(all[i])) continue;
        if (IsZoomed(all[i])) ShowWindow(all[i], SW_RESTORE);
        MoveWindow(all[i], k * step, k * step, sw * 2 / 3, sh * 2 / 3, TRUE);
        k++;
    }
}

static void tile(void)
{
    HWND all[MAX_WINDOWS], w[MAX_WINDOWS];
    int i, k = 0, n = win_children(0, all, MAX_WINDOWS), cols, rows, c, r;
    int sw = (int)fb_width(), sh = (int)fb_height() - icon_item_height();

    for (i = 0; i < n; i++)
        if (arrangeable(all[i])) w[k++] = all[i];
    if (!k) return;
    for (cols = 1; cols * cols < k; cols++) ;
    rows = (k + cols - 1) / cols;
    for (i = 0; i < k; i++) {
        c = i % cols;
        r = i / cols;
        if (IsZoomed(w[i])) ShowWindow(w[i], SW_RESTORE);
        MoveWindow(w[i], c * sw / cols, r * sh / rows, sw / cols, sh / rows,
                   TRUE);
    }
}

/* ---- the dialog --------------------------------------------------- */

#define DUX(x) ((x) * font_avg_width() / 4)
#define DUY(y) ((y) * font_height() / 8)

struct tmctl {
    const char *cls;
    DWORD       style;
    const char *text;
    int         x, y, w, h;         /* dialog units */
    int         id;
};

static const struct tmctl CTLS[] = {
    /* TASKMAN.EXE's own, measured */
    { "LISTBOX", 0x00A10001, "",               3,   3, 154,  63, ID_LIST },
    { "BUTTON",  0x00010001, "&Switch To",     1,  70,  45,  14, ID_SWITCH },
    { "BUTTON",  0x00010000, "&End Task",     52,  70,  45,  14, ID_ENDTASK },
    { "BUTTON",  0x00010000, "Cancel",       103,  70,  55,  14, ID_CANCEL },
    { "STATIC",  0x00000004, "",               0,  87, 160,   1, ID_RULE },
    { "BUTTON",  0x00010000, "&Cascade",       1,  90,  45,  14, ID_CASCADE },
    { "BUTTON",  0x00010000, "&Tile",         52,  90,  45,  14, ID_TILE },
    { "BUTTON",  0x00010000, "&Arrange Icons",103, 90,  55,  14, ID_ARRANGE },
    /* ours, below a second rule */
    { "STATIC",  0x00000004, "",               0, 107, 160,   1, ID_RULE2 },
    { "STATIC",  0x00000000, "Processors",     3, 111,  80,   8, ID_CPULABEL },
    { "STATIC",  0x00000007, "",               3, 121, 154,  36, ID_GRAPH },
    { "STATIC",  0x00000000, "",               3, 159, 154,   8, ID_LOADTEXT },
    { "STATIC",  0x00000000, "Programs and processes",
                                               3, 172, 100,   8, ID_PROCLABEL },
    { "LISTBOX", 0x00A10001, "",               3, 184, 154,  44, ID_PROCS },
    { "BUTTON",  0x00010000, "End &Process", 103, 168,  55,  14, ID_ENDPROC },
    { "STATIC",  0x00000000, "",               3, 231, 154,   8, ID_MEMORY },
};
#define NCTLS ((int)(sizeof CTLS / sizeof CTLS[0]))
#define TM_W  160
#define TM_H  242

static void refresh(HWND dlg, int force)
{
    load_sample();
    paint_graph(dlg);
    show_load(dlg);
    show_memory(dlg);
    fill_windows(dlg, force);
    fill_processes(dlg, force);
    update_endproc(dlg);
}

static void done(HWND dlg, int action)
{
    HWND lb = GetDlgItem(dlg, ID_LIST);
    int sel = listbox_cursel(lb);

    g_action = action;
    g_target = sel >= 0 ? (HWND)SendMessage(lb, LB_GETITEMDATA, sel, 0) : 0;
    win_kill_timer(dlg, TM_TIMER);
    EndDialog(dlg, action);
}

static BOOL tm_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        g_dlg = dlg;
        g_list_sig = g_proc_sig = -1;
        load_reset();
        refresh(dlg, 1);
        win_set_timer(dlg, TM_TIMER, 1000, 0);
        SetFocus(GetDlgItem(dlg, ID_LIST));
        return FALSE;

    case WM_PAINT: {
        PAINTSTRUCT ps;

        BeginPaint(dlg, &ps);
        EndPaint(dlg, &ps);
        paint_graph(dlg);
        return FALSE;
    }

    case WM_TIMER:
        refresh(dlg, 0);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_LIST:
            if (HIWORD(lp) == LBN_DBLCLK) done(dlg, ID_SWITCH);
            return TRUE;
        case ID_PROCS:
            if (HIWORD(lp) == LBN_SELCHANGE) update_endproc(dlg);
            return TRUE;
        case ID_SWITCH:
        case ID_ENDTASK:
        case ID_CASCADE:
        case ID_TILE:
        case ID_ARRANGE:
            done(dlg, (int)LOWORD(wp));
            return TRUE;
        case ID_CANCEL:
            done(dlg, 0);
            return TRUE;
        case ID_ENDPROC:
            end_process(dlg);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static int g_open;

void taskman_open(void)
{
    HWND dlg;
    int i;

    if (g_open) return;             /* the one that is up is the answer */
    g_open = 1;
    g_action = 0;
    g_target = 0;
    dlg = dlg_open("Task List", DUX(TM_W), DUY(TM_H), 0, tm_proc);
    if (!dlg) { g_open = 0; return; }
    for (i = 0; i < NCTLS; i++)
        CreateWindow(CTLS[i].cls, CTLS[i].text,
                     CTLS[i].style | WS_CHILD | WS_VISIBLE,
                     DUX(CTLS[i].x), DUY(CTLS[i].y),
                     DUX(CTLS[i].w), DUY(CTLS[i].h) > 0 ? DUY(CTLS[i].h) : 1,
                     dlg, (HMENU)(UINT)CTLS[i].id, 0, NULL);
    dlg_run(dlg, 0);
    g_dlg = 0;
    g_open = 0;

    switch (g_action) {
    case ID_SWITCH:
        if (g_target && IsWindow(g_target)) {
            if (IsIconic(g_target)) ShowWindow(g_target, SW_RESTORE);
            SetActiveWindow(g_target);
            kprintf("tasklist: switched to window %u\n", (uint32_t)g_target);
        }
        break;
    case ID_ENDTASK:
        if (g_target && IsWindow(g_target)) {
            kprintf("tasklist: asking window %u to close\n",
                    (uint32_t)g_target);
            PostMessage(g_target, WM_CLOSE, 0, 0);
        }
        break;
    case ID_CASCADE: cascade(); break;
    case ID_TILE:    tile();    break;
    case ID_ARRANGE: win_arrange_desktop_icons(); break;
    }
}

int taskman_is_open(void) { return g_open; }

/*
 * The self-check: the parts a boot can ask without a person - how a tick
 * is counted, and the formatter. Six bits: a frame whose RIP follows a
 * HLT counts idle; one after any other byte counts busy; a ring 3 frame
 * counts busy without reading the program's memory; a processor that is
 * not running is refused; a line comes out exactly; and a short buffer
 * is filled and terminated, not overrun.
 */
static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

void taskman_selftest(void)
{
    static const uint8_t code[3] = { 0x90, 0xF4, 0x90 };   /* nop hlt nop */
    uint64_t after_hlt[2] = { (uint64_t)&code[2], 0x08 };
    uint64_t after_nop[2] = { (uint64_t)&code[1], 0x08 };
    uint64_t user[2]      = { 0x1000, 0x0F };              /* ring 3 */
    uint32_t t0, i0, t1, i1, t, id;
    unsigned bits = 0;
    char buf[40], small[6];
    uint64_t fl;

    fl = irq_save();                /* no real tick between the readings */
    cpuload_read(0, &t0, &i0);
    cpuload_tick(0, after_hlt);
    cpuload_read(0, &t1, &i1);
    if (t1 - t0 == 1 && i1 - i0 == 1) bits |= 1u << 0;
    cpuload_tick(0, after_nop);
    cpuload_read(0, &t0, &i0);
    if (t0 - t1 == 1 && i0 == i1) bits |= 1u << 1;
    cpuload_tick(0, user);
    cpuload_read(0, &t1, &i1);
    if (t1 - t0 == 1 && i1 == i0) bits |= 1u << 2;
    irq_restore(fl);

    if (!cpuload_read(smp_started() ? smp_started() : 1, &t, &id))
        bits |= 1u << 3;
    tm_fmt(buf, sizeof buf, "%d processor%s: %d%%, %u", 4, "s", 12, 7u);
    if (same(buf, "4 processors: 12%, 7")) bits |= 1u << 4;
    tm_fmt(small, sizeof small, "%s", "Program Manager");
    if (same(small, "Progr")) bits |= 1u << 5;

    kprintf("tasklist: selftest %s, %u of 63\n", bits == 63 ? "OK" : "WRONG",
            bits);
}

