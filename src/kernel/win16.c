/*
 * win16.c - the 16 to 32 bit boundary.
 *
 * Two directions, and they are not symmetric.
 *
 * Going up, 16 to 32, is cheap: the thunk executes INT 30h, the processor
 * switches to the ring 0 stack out of the TSS and pushes the ring 3 SS:ESP,
 * and the handler reads the arguments straight out of the caller's 16-bit
 * stack. Nothing is copied.
 *
 * Going down, 32 to 16, is the awkward one. A far jump cannot lower the
 * privilege level, so the only way in is IRET, and the only way back is for
 * the 16-bit code to far-return into a stub that interrupts back. That
 * makes the return path an unwind rather than a return, which is why
 * win16_enter stashes the kernel stack pointer before it goes.
 */

#include "win32.h"
#include "errrep.h"
#include "task.h"
#include "timer.h"
#include "win16.h"
#include "win16name.h"
#include "ldt.h"
#include "neload.h"
#include "seg.h"
#include "kalloc.h"
#include "thread.h"
#include "types.h"
#include "serial.h"
#include "user.h"
#include "window.h"
#include "wing.h"

extern char thunk16_base[];
extern char thunk16_end[];
extern char thunk16_return[];

extern char test16_base[];
extern char test16_end[];
extern char test16_entry[];
extern char test16_fix_version[];
extern char test16_fix_add[];
extern char test16_fix_string[];

/*
 * Where isr49 puts the kernel stack back. Written by win16_enter in asm.
 *
 * ONE GLOBAL, AND THEREFORE ONE LEVEL, which held for as long as nothing
 * ever nested - and nothing did until 16.1, when a window procedure became
 * reachable. See win16_call_on for the save and restore that makes it
 * re-entrant, and the gotchas for what it looked like when it was not.
 */
uint64_t g_call16_sp;

/* The 16-bit SP the return interrupt was taken at, written by isr49. */
uint64_t g_call16_ret_sp;

uint32_t win16_enter(uint16_t cs, uint16_t ip, uint16_t ss, uint16_t sp,
                     uint16_t ds);

/*
 * **THE FLIGHT RECORDER.** The last calls across the boundary in both
 * directions, kept in memory and printed only when something has gone
 * wrong - a 16-bit fault, or a callee that came back with its stack
 * somewhere other than where the call began.
 *
 * It exists because 17.7 saw one fault in thirteen starts whose
 * registers said a task had run briefly on a context not its own, and
 * a trace of every call is slow enough on a serial line to change the
 * timing it would be looking for - CLAUDE.md has recorded that twice,
 * in the direction that blames and in the direction that hides. An
 * array costs a few stores per call and says nothing until asked.
 */
#define FR_N 48

struct fr_entry {
    char     kind;              /* D dispatch, d its return, C call, c return */
    uint8_t  depth;
    uint16_t a, b, c, d;
};

static struct fr_entry g_fr[FR_N];
static unsigned        g_fr_n;

static void fr(char kind, uint16_t a, uint16_t b, uint16_t c, uint16_t d)
{
    struct fr_entry *e = &g_fr[g_fr_n++ % FR_N];

    e->kind = kind;
    e->a = a; e->b = b; e->c = c; e->d = d;
}

static void fr_dump(const char *why);

/* Set by win16_fault, because a callee unwound to the return stub by a
   fault comes back with SP wherever the fault left it. */
static int g_fault_unwind;

/*
 * **A TASK THAT ENDS INSIDE A CALLBACK HAS TO END AT EVERY LEVEL.**
 * The return stub unwinds ONE call into 16-bit code, which is the
 * task's own when the exit is made from WinMain's level. Excel 5 makes
 * its DOS Exit from inside a window procedure, during the WM_DESTROY of
 * its frame: unwinding that one level handed a zero back to the
 * PeekMessage that sent the message, and Excel went on running its
 * idle loop over state its exit had already freed - a fault at
 * 0x110b, reading a document pointer that was null.
 *
 * So `g_task_base` is the depth of the task's own entry, set by
 * ne_run, and an end made deeper than that sets `g_ending`: no further
 * call into the task's code is made, and every return to it is pointed
 * at the stub too, until the task's own entry has unwound.
 */
static int      g_task_base;
static int      g_ending;
static uint16_t g_end_code;

int win16_task_base(int base)
{
    int old = g_task_base;

    g_task_base = base;
    return old;
}

int win16_task_ending(void)
{
    return g_ending;
}

void win16_end_code(uint16_t code)
{
    g_end_code = code;
}

/*
 * Called on the way back to 16-bit code from anything the kernel
 * answers: a task that is ending unwinds instead of resuming.
 */
void win16_ending_redirect(struct regs *r)
{
    DWORD ret;

    if (!g_ending || (r->cs & 3) != 3) return;
    ret = win16_return_thunk();
    r->rax = g_end_code;
    r->rdx = 0;
    r->cs  = (ret >> 16) & 0xFFFF;
    r->rip = ret & 0xFFFF;
}

#define CALL16_STACK  16384     /* 512 bytes for each of CALL16_DEPTH_MAX levels */

static uint16_t g_thunk_sel;
uint16_t g_thunk_sel16;      /* the same, for isr49 to compare against */
static uint16_t g_stack_sel;
static uint16_t g_stack_sel_boot;   /* context 0's, which is never given back */
static uint8_t *g_stack_mem;
static uint16_t g_stack_top;
static int      g_depth;

/* How many calls into 16-bit code are open - Throw compares it. */
int win16_depth(void) { return g_depth; }

/*
 * Where the 16-bit caller was when it trapped in. See win16_dispatch for
 * why a callback needs the LIVE stack rather than the module's initial
 * one, and win16_context() for who asks.
 */
static struct win16_ctx g_ctx;

/*
 * Name every API call as it is dispatched.
 *
 * Off by default and set by hand while chasing something. It is kept
 * rather than deleted because it is what found the two hardest bugs in
 * milestone 16: a program that resolves every import and still does
 * nothing tells you where it stopped only if you can see what it asked
 * for, and the last call before silence has been the answer every time.
 * Three lines, in the idiom sysname.c set for system calls.
 */
int g_trace;

/*
 * WHICH module to trace, because the question is always about one
 * program and a whole traced boot is tens of thousands of lines. Put a
 * name here while investigating - a prefix is enough and case does not
 * matter - and `ne_run` arms the trace around that module's run.
 *
 * **IT MUST BE COMMITTED EMPTY**, which is why it is a variable and not
 * a `#define`: an edited one is a visible line in a diff.
 */
char g_trace_module[16] = "";

/*
 * **AND A QUIET FORM OF IT**, which prints only the calls that answered
 * the shape of a failure - nought, -1, 0xFFFF or 0x8000 - with their
 * caller, as "w16zero:" lines. The full trace is slow enough on serial
 * to change what a program does, and the question being asked is
 * nearly always "which call failed". Debug flag: nought when committing.
 */
int g_trace_quiet = 0;

/*
 * **AND WHICH CALLS**, December 2026: a comma-separated list of entry
 * point names - `tracecalls=SELECTOBJECT,BITBLT` on the boot line or
 * opt/mullion/tracecalls through QEMU - and the full trace prints only
 * those. Three lines a call at 38400 baud is about twenty-five calls a
 * second, which is a program slowed past the point where a Visual Basic
 * form had painted, and the question was about two calls among
 * thousands. Empty is every call.
 */
char g_trace_calls[96] = "";

int trace_call_wanted(const char *name)
{
    const char *p = g_trace_calls;

    if (!p[0]) return 1;
    while (*p) {
        int i = 0;

        while (p[i] && p[i] != ',' && name[i] && p[i] == name[i]) i++;
        if ((p[i] == ',' || p[i] == 0) && name[i] == 0) return 1;
        while (*p && *p != ',') p++;
        if (*p == ',') p++;
    }
    return 0;
}

/*
 * Does this module's name begin with what `g_trace_module` names? A
 * prefix rather than the whole name, because a module's own name and its
 * file's need not agree - RECORDER.EXE calls itself `Recmain` - and a
 * prefix of the one in the header is what a person investigating has to
 * hand.
 */
static int name_prefix(const char *pat, const char *name, int cap)
{
    int i;

    if (!pat[0] || !name) return 0;

    for (i = 0; pat[i] && i < cap; i++) {
        char a = pat[i], b = name[i];

        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

/*
 * Entry points whose zero is an ordinary answer, kept out of the quiet
 * trace: Office 4.3's ACMSETUP asks IsDBCSLeadByte eighty thousand times
 * before its first dialog, and PeekMessage's empty queue and a string
 * compare's "equal" say nothing about why a program stopped.
 */
static int str_eq(const char *a, const char *b);

static int trace_zero_is_normal(const char *name)
{
    static const char *const normal[] = {
        "ISDBCSLEADBYTE", "PEEKMESSAGE", "LSTRCMP", "LSTRCMPI", "LSTRLEN",
        "GETPROP", "CALLWINDOWPROC", "DISPATCHMESSAGE", "TRANSLATEMESSAGE",
        "SENDMESSAGE", "ISDIALOGMESSAGE", "SETTEXTCOLOR", "SETBKCOLOR",
        "DEFWINDOWPROC", "DEFDLGPROC", "SETERRORMODE", "GETKEYSTATE",
        "GETASYNCKEYSTATE", "ISWINDOWVISIBLE", "ISICONIC", "ISZOOMED",
        "GETPARENT", "SETBKMODE", "SELECTOBJECT",
    };
    unsigned i;

    for (i = 0; i < sizeof normal / sizeof normal[0]; i++)
        if (str_eq(normal[i], name)) return 1;
    return 0;
}

int w16_trace_wanted(const char *module_name)
{
    return name_prefix(g_trace_module, module_name,
                       (int)sizeof g_trace_module);
}

/*
 * **THE DATA WATCHPOINT, WHICH NAMES THE INSTRUCTION RATHER THAN THE
 * CALL.** The trace answers "which of the program's calls was that"; this
 * answers the question that follows when nothing it asked for was wrong -
 * WHO WROTE THIS WORD. 16.38 armed DR0 by hand to find the `rep stosw`
 * that was memsetting Write's static data, the PBRUSH fault after it
 * wanted the same thing, and a third investigation asked again; three
 * times is where a probe becomes a facility.
 *
 * **It works in 16-bit compatibility mode under plain TCG**, which was
 * not certain beforehand - almost nobody exercises that mode and the
 * debug registers are one more lightly-used path.
 *
 * `g_watch_module` names the module and `g_watch_off` the DGROUP offset,
 * so a word of any program's own data is two edits. Both are committed
 * empty and zero, for the reason `g_trace_module` is.
 */
char g_watch_module[16] = "";
WORD g_watch_off;

static int g_watch_armed, g_watch_hits;
static uint32_t g_watch_linear;

void w16_watch_arm(uint16_t ds_sel)
{
    uint32_t linear;

    linear = ldt_flat(ds_sel, g_watch_off);
    if (!linear) {
        kprintf("w16watch: %04x:%04x is not memory a selector describes\n",
                (uint32_t)ds_sel, (uint32_t)g_watch_off);
        return;
    }

    /*
     * DR7 = L0, RW0 = write, LEN0 = two bytes. A word is what a Win16
     * program stores in its own data, and a byte-wide watch would miss a
     * `rep stosw` that steps over the low half.
     */
    g_watch_linear = linear;
    g_watch_hits = 0;
    __asm__ volatile("mov %0, %%dr0" :: "r"((uint64_t)linear));
    __asm__ volatile("mov %0, %%dr7" :: "r"((uint64_t)0x00050101));
    g_watch_armed = 1;

    kprintf("w16watch: watching %04x:%04x at linear 0x%x for a word write\n",
            (uint32_t)ds_sel, (uint32_t)g_watch_off, linear);
}

/* A linear address rather than a DGROUP word: memory a program
   allocated, watched from the boot onwards. `watch=*:ADDRESS`. */
void w16_watch_linear(uint32_t linear)
{
    g_watch_linear = linear;
    g_watch_hits = 0;
    __asm__ volatile("mov %0, %%dr0" :: "r"((uint64_t)linear));
    __asm__ volatile("mov %0, %%dr7" :: "r"((uint64_t)0x00050101));
    g_watch_armed = 1;
    kprintf("w16watch: watching linear 0x%x for a word write\n", linear);
}

/* The kernel wrote the watched word - an allocation zeroing it, a read
   into a buffer. Named by its kernel address, and the watch stays. */
int w16_watch_kernel(struct regs *r)
{
    uint64_t dr6;
    const uint8_t *w;

    if (!g_watch_armed) return 0;
    __asm__ volatile("mov %%dr6, %0" : "=r"(dr6));
    if (!(dr6 & 1)) return 0;
    __asm__ volatile("mov %0, %%dr6" :: "r"((uint64_t)0));
    w = (const uint8_t *)seg_pointer(g_watch_linear);
    if (++g_watch_hits <= 64)
        kprintf("w16watch: kernel write %d from 0x%lx leaves 0x%04x\n",
                g_watch_hits, (unsigned long)r->rip,
                (uint32_t)(w ? (w[0] | (w[1] << 8)) : 0));
    return 1;
}

void w16_watch_disarm(void)
{
    if (!g_watch_armed) return;
    __asm__ volatile("mov %0, %%dr7" :: "r"((uint64_t)0));
    __asm__ volatile("mov %0, %%dr6" :: "r"((uint64_t)0));
    g_watch_armed = 0;
}

int w16_watch_wanted(const char *module_name)
{
    return g_watch_off
        && name_prefix(g_watch_module, module_name,
                       (int)sizeof g_watch_module);
}

static DWORD g_deadline;
static DWORD g_boot_ms;

/*
 * How long a boot-check task may run before it is ended. Zero is off,
 * which is what every path but the boot loop leaves it at - a program
 * somebody started from Program Manager runs until it is closed, which
 * is the whole point of 16.7.
 */
void win16_deadline(DWORD ms)
{
    g_boot_ms  = ms;
    g_deadline = ms ? timer_ms() + ms : 0;
}


static int str_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

uint16_t win16_thunk_selector(void)
{
    return g_thunk_sel;
}

static DWORD far_ptr(uint16_t sel, uint32_t offset)
{
    return ((DWORD)sel << 16) | (offset & 0xFFFF);
}

/*
 * The far address of the stub 16-bit code returns through. Anything that
 * needs a task to STOP rather than to return - DOS Exit is the one - can
 * point the program at this and let the ordinary unwind happen, instead
 * of inventing a second way out of ring 3.
 */
DWORD win16_return_thunk(void)
{
    /* Everybody who asks is about to unwind a task with SP wherever it
       happens to be, which the balance check in win16_call_on excuses. */
    g_fault_unwind = 1;
    if (g_task_base && g_depth > g_task_base && !g_ending) {
        kprintf("w16: the task ended %d calls deep, unwinding them all\n",
                g_depth - g_task_base);
        g_ending = 1;
        g_end_code = 0;
    }
    return far_ptr(g_thunk_sel, (uint32_t)(thunk16_return - thunk16_base));
}

/*
 * A thunk for an import, or zero.
 *
 * NO LONGER LOGS THE MISS. It printed one line per unresolved import,
 * which was right when a module had five of them and is noise when it
 * has twenty-six - and the caller now records what was missing and
 * reports the distinct set once, by name. See win16name.h.
 */
/*
 * EXPORTED DATA, WHICH IS NOT A FUNCTION AND MUST NOT GET A THUNK.
 *
 * Almost everything a module imports is code, and the fixup wants the
 * far address of a thunk. A few entries are CONSTANTS - `__WinFlags`,
 * `__AHINCR`, `__0040H` and their kind, which 3.1 kept in segment 0xFE -
 * and a program importing one gets an OFFSET relocation whose sixteen
 * bits are the value itself: it reads `(WORD)&__AHINCR`, not something
 * to call. So the DWORD recorded here is what the fixup writes, its low
 * word being the value.
 *
 * Resolving one to a thunk would write the address of executable code
 * where a program expects a number, and it would not crash: it would
 * read the first bytes of a `mov ax, n / int 30h` stub as data.
 *
 * **WHAT THIS CANNOT GUARANTEE, stated because it is a real limit.** An
 * OFFSET fixup writes sixteen bits, so the program supplies the segment
 * from somewhere this kernel does not control. If it uses one that is
 * not the segment below, it reads the wrong memory - and the value it
 * gets is plausible rather than absent. The only program measured that
 * imports a data export has exactly one such site.
 */
/* Twenty-odd in 3.1's KERNEL; eight was full once the installers wanted
   the real-mode selectors, and the ninth was dropped with nothing said. */
#define EXPDATA_MAX 32

static struct {
    const char *module;
    int         ordinal;
    const char *name;
    DWORD       addr;
} g_expdata[EXPDATA_MAX];

static int g_nexpdata;

void win16_export_data(const char *module, int ordinal, const char *name,
                       DWORD addr)
{
    if (g_nexpdata >= EXPDATA_MAX) {
        kprintf("w16: no room to export %s.%s, all %d data exports in use\n",
                module, name, EXPDATA_MAX);
        return;
    }

    g_expdata[g_nexpdata].module  = module;
    g_expdata[g_nexpdata].ordinal = ordinal;
    g_expdata[g_nexpdata].name    = name;
    g_expdata[g_nexpdata].addr    = addr;
    g_nexpdata++;
}

/*
 * A generated stub was called - see tools/mkstubs.py. Said once per
 * entry point, with the task that asked, because the line is the list of
 * what to implement next; said every time, it would bury the log.
 */
void w16_stub_hit(const char *module, const char *name, uint8_t *seen)
{
    if (*seen) return;
    *seen = 1;
    kprintf("w16: %s.%s called by \"%s\" - a stub with nothing behind it, "
            "answering 0\n", module, name, task_name(task_cur()));
}

static DWORD expdata_find(const char *module, int ordinal, const char *name)
{
    int i;

    for (i = 0; i < g_nexpdata; i++) {
        if (!str_eq(g_expdata[i].module, module)) continue;
        if (ordinal && g_expdata[i].ordinal == ordinal)
            return g_expdata[i].addr;
        if (name && str_eq(g_expdata[i].name, name))
            return g_expdata[i].addr;
    }
    return 0;
}

DWORD win16_thunk_by_ordinal(const char *module, int ordinal)
{
    int i;
    DWORD data = expdata_find(module, ordinal, NULL);

    if (data) return data;

    for (i = 0; i < g_win16_count; i++) {
        const struct win16_entry *e = &g_win16_entries[i];
        if (e->ordinal == ordinal && str_eq(e->module, module))
            return far_ptr(g_thunk_sel, (uint32_t)(e->stub - thunk16_base));
    }
    return 0;
}

DWORD win16_thunk_by_name(const char *module, const char *name)
{
    int i;
    DWORD data = expdata_find(module, 0, name);

    if (data) return data;

    for (i = 0; i < g_win16_count; i++) {
        const struct win16_entry *e = &g_win16_entries[i];
        if (str_eq(e->name, name) && str_eq(e->module, module))
            return far_ptr(g_thunk_sel, (uint32_t)(e->stub - thunk16_base));
    }
    return 0;
}

/*
 * Does this kernel provide a module of that name at all?
 *
 * Asked by LoadLibrary and GetModuleHandle, and answered out of the
 * generated entry table rather than from a second list of module names -
 * which is the same rule that keeps GetSystemMetrics reading wm.c's own
 * values. A module exists here exactly when something exports from it.
 */
int win16_module_exists(const char *module)
{
    int i;

    for (i = 0; i < g_win16_count; i++)
        if (str_eq(g_win16_entries[i].module, module)) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */

void win16_dispatch(struct regs *r)
{
    int index = (int)(r->rax & 0xFFFF);
    const struct win16_entry *e;
    uint16_t ss, sp;
    uint32_t args;
    DWORD result;

    if (index < 0 || index >= g_win16_count) {
        kprintf("w16: call to unknown thunk index %d from 0x%04x:0x%04x\n",
                index, (uint32_t)(r->cs & 0xFFFF), (uint32_t)(r->rip & 0xFFFF));
        r->rax = 0;
        return;
    }
    e = &g_win16_entries[index];

    /*
     * The arguments are still on the caller's stack, which only exists if
     * the call really came from ring 3. Anything else is a bug in us.
     */
    if ((r->cs & 3) != 3) {
        kprintf("w16: %s.%s called from ring %d, no 16-bit stack\n",
                e->module, e->name, (int)(r->cs & 3));
        r->rax = 0;
        return;
    }

    /* A program drawing without pumping messages still reaches the
       panel - see msg_present_due. */
    msg_present_due();

    /*
     * **A `regs` THUNK PUSHED THE CALLER'S AX, AND IT IS PUT BACK HERE**,
     * before anything reads the stack. Every thunk carries its index in
     * AX, which is how this function knows what was called - and for a
     * register-convention entry that destroyed the one register the
     * caller meant: DOS3Call's AH is the DOS function, so every program
     * that called it asked for function 00 and was told it worked.
     * CARDFILE.EXE writes its cards through it, which is how 17.9 found
     * that nothing had ever written a byte that way. The thunk cannot
     * restore AX itself, because the obvious `add sp, 2` after the
     * interrupt destroys the carry flag a DOS call returns its errors
     * in - so the word comes off here, in the frame, and the IRET hands
     * back SP exactly where the caller left it.
     */
    if (e->ret == W16_RET_REGS) {
        const uint8_t *top = (const uint8_t *)seg_pointer(
            ldt_flat((uint16_t)r->ss3, (uint16_t)r->rsp3));

        if (top) {
            r->rax  = (r->rax & ~0xFFFFull) | (uint64_t)(top[0] | (top[1] << 8));
            r->rsp3 = (r->rsp3 & ~0xFFFFull)
                    | (uint64_t)(uint16_t)((uint16_t)r->rsp3 + 2);
        }
    }

    ss = (uint16_t)r->ss3;
    sp = (uint16_t)r->rsp3;

    /* Past the return address the far call pushed: offset then segment. */
    args = ldt_flat(ss, (uint16_t)(sp + 4));
    if (!args && e->argbytes) {
        kprintf("w16: %s.%s has no reachable stack at 0x%04x:0x%04x\n",
                e->module, e->name, (uint32_t)ss, (uint32_t)sp);
        r->rax = 0;
        return;
    }

    /*
     * **THE POINTER LEAVES WHERE A PROGRAM DRAWS**, checked here because
     * this is the one place every drawing call passes. PASCAL pushes the
     * first argument first, so it is the highest word of the frame - the
     * HDC, for GDI's drawing calls and USER's (DrawText, FillRect,
     * DrawIcon). See cursor_exclude.
     */
    if (args && e->argbytes >= 2
        && ((e->module[0] == 'G' && e->module[1] == 'D')
            || (e->module[0] == 'U' && e->module[1] == 'S'))) {
        const uint8_t *a = (const uint8_t *)seg_pointer(args);

        if (a) w16_exclude_first_arg((WORD)(a[e->argbytes - 2]
                                            | (a[e->argbytes - 1] << 8)));
    }

    /*
     * Remember where the caller was, because some of these calls go back
     * the other way: DispatchMessage reaches a window procedure, which is
     * 16-bit code that has to run on a 16-bit stack with a 16-bit DS.
     *
     * **The stack to use is the one the caller is standing on, not the
     * module's initial one.** A far call from this point would push below
     * the current SP, so that is what a callback does; starting again at
     * the top of the module's stack would write over every frame the
     * program is in the middle of - and it would work perfectly whenever
     * the program happened to call from shallow enough.
     *
     * Saved and restored around the call rather than simply assigned,
     * because a window procedure may call back in, and the context that
     * has to be restored afterwards is the outer one.
     */
    /*
     * **THE BOOT CHECK'S DEADLINE, AND WHY THE POSTED QUIT IS NOT
     * ENOUGH ON ITS OWN.**
     *
     * The boot loop runs every module to prove the loader, and posts a
     * quit first so that a program with a message loop does not own the
     * machine. That works for a program which BLOCKS in GetMessage:
     * it asks for a message, is told to stop, and returns.
     *
     * TERMINAL.EXE is the first program here that does not. It polls
     * with PeekMessage in an idle loop - GetCurrentTime, PeekMessage,
     * ReadComm, GetCommError, round again - because that is what a
     * terminal does, and its loop ends when its WINDOW closes rather
     * than on WM_QUIT. A quit posted at it is dispatched and ignored,
     * and the boot never reaches the shell.
     *
     * So the quit is a request and this is not. Past the deadline the
     * task is ended the same way a fault ends one, at the next API call
     * it makes - which is the only moment there is, because a Win16
     * task is never preempted. The check is here rather than in
     * PeekMessage because a program that polled without asking for a
     * message would be just as stuck and just as invisible.
     *
     * It is the HARNESS rather than the system: nothing sets a deadline
     * except the boot loop, and `win16_deadline(0)` is the ordinary
     * state.
     */
    if (g_deadline && timer_ms() > g_deadline) {
        DWORD ret;

        kprintf("w16: the boot check's %u ms are up and the task has not "
                "returned - ending it\n", (uint32_t)g_boot_ms);
        g_deadline = 0;
        ret = win16_return_thunk();
        r->rax = 0;
        r->rdx = 0;
        r->cs  = (ret >> 16) & 0xFFFF;
        r->rip = ret & 0xFFFF;
        return;
    }

    /*
     * **THE CALLER, NOT THE THUNK.** `r->cs:r->rip` is the generated
     * stub, which is the same address for every call to one entry
     * point and says nothing about who made it - and the question a
     * trace is read to answer is always "which of the program's call
     * sites was that". The far return address is at the top of the
     * 16-bit stack, because a PASCAL entry point is FAR-CALLED and the
     * INT that follows pushes its own frame on the ring 0 stack rather
     * than this one.
     */
    if (g_trace == 1 && trace_call_wanted(e->name)) {
        const uint8_t *st = (const uint8_t *)seg_pointer(ldt_flat(ss, sp));
        uint32_t off = st ? (uint32_t)(st[0] | (st[1] << 8)) : 0;
        uint32_t seg = st ? (uint32_t)(st[2] | (st[3] << 8)) : 0;

        kprintf("w16trace: %s.%s from %04x:%04x sp=%04x bp=%04x\n",
                e->module, e->name, seg, off, (uint32_t)sp,
                (uint32_t)(r->rbp & 0xFFFF));

        /*
         * **AND WHAT WITH**, which is the half the trace did not have
         * and the half an investigation asks for next: a call that
         * answered zero is only half a fact until you know what it was
         * asked. Printed as RAW WORDS, top of the caller's stack first,
         * because that is the order PASCAL pushed them in reverse - the
         * LAST declared argument is nearest the top, so a two-word far
         * pointer reads offset then selector. Naming them would need a
         * type per entry point, and the spec file's argument BYTES are
         * the one thing every entry already carries.
         */
        if (e->argbytes) {
            const uint8_t *a = (const uint8_t *)seg_pointer(args);
            int w, nw = e->argbytes / 2;

            if (a) {
                kprintf("w16trace:   args");
                for (w = 0; w < nw && w < 8; w++)
                    kprintf(" %04x", (uint32_t)(a[w * 2] | (a[w * 2 + 1] << 8)));
                if (nw > 8) kprintf(" ...");
                kprintf("\n");
            }
        }
    }

    {
        struct win16_ctx saved = g_ctx;
        const uint8_t *ra = (const uint8_t *)seg_pointer(ldt_flat(ss, sp));

        /* index, the caller's offset and selector, and its SP */
        fr('D', (uint16_t)index,
           ra ? (uint16_t)(ra[0] | (ra[1] << 8)) : 0,
           ra ? (uint16_t)(ra[2] | (ra[3] << 8)) : 0, sp);
        g_fr[(g_fr_n - 1) % FR_N].depth = (uint8_t)g_depth;

        g_ctx.ss    = ss;
        g_ctx.sp    = sp;
        g_ctx.ds    = (uint16_t)r->ds;
        g_ctx.valid = 1;

        result = e->forward(r, (const uint8_t *)seg_pointer(args));
        wing_after_call();

        g_ctx = saved;
        fr('d', (uint16_t)index, (uint16_t)(r->rsp3 & 0xFFFF),
           (uint16_t)(r->ss3 & 0xFFFF), (uint16_t)result);
        g_fr[(g_fr_n - 1) % FR_N].depth = (uint8_t)g_depth;

        /*
         * **AND WHAT IT ANSWERED, WHICH IS THE HALF 16.33 NEEDED.** A
         * program stops because a call came back zero, and which call
         * that was is the one line worth having - CLAUDE.md has recorded
         * that this prints the result since that milestone, and it did
         * not. A note is not a test, for the fourth time.
         *
         * A `regs` handler has written its own registers and has no one
         * result to name, so it says so rather than printing a zero that
         * means nothing.
         */
        if (g_trace == 2 && e->ret != W16_RET_REGS
            && (result == 0 || result == 0xFFFFFFFFu || result == 0xFFFFu
                || result == 0x8000u || result == 0x80000000u)
            && !trace_zero_is_normal(e->name))
            kprintf("w16zero: %s.%s from %04x:%04x\n", e->module, e->name,
                    ra ? (uint32_t)(ra[2] | (ra[3] << 8)) : 0,
                    ra ? (uint32_t)(ra[0] | (ra[1] << 8)) : 0);
        if (g_trace == 1 && trace_call_wanted(e->name)) {
            if (e->ret == W16_RET_REGS)
                kprintf("w16trace:   %s.%s -> regs\n", e->module, e->name);
            else
                kprintf("w16trace:   %s.%s -> 0x%x\n", e->module, e->name,
                        (uint32_t)result);
        }
    }

    /*
     * AX, or DX:AX for a long. EAX carries both back through the frame.
     * A `regs` handler is the exception: it has already written every
     * register it means to return, so touching RAX here would undo it.
     */
    if (e->ret == W16_RET_REGS) {
        win16_ending_redirect(r);
        return;
    }

    r->rax = (e->ret == W16_RET_DWORD) ? result : (result & 0xFFFF);
    if (e->ret == W16_RET_DWORD) r->rdx = (result >> 16) & 0xFFFF;
    win16_ending_redirect(r);
}

/*
 * A FAULT IN 16-BIT CODE IS THE TASK'S PROBLEM, NOT THE MACHINE'S - and
 * not a POSIX process's either.
 *
 * Milestone 12.19 made a ring 3 fault into a signal, which was right for
 * everything that existed then: user code was a process with an address
 * space and possibly a handler. A Win16 task is neither. Routing its
 * fault through the signal path kills whatever process happens to be
 * current - the kernel's own - and the log says `"kernel" killed by
 * signal 11`, which is true and useless.
 *
 * **The two are told apart by the CS selector.** A 64-bit user program
 * runs with a GDT selector; 16-bit code runs with an LDT one, and the
 * table-indicator bit says which. That is not a heuristic, it is the
 * definition: this kernel puts every Win16 segment in the LDT and
 * nothing else there.
 *
 * What happens instead is what Windows did - the task ends and the
 * system carries on. The program is pointed at the return stub, so the
 * ordinary unwind runs and `ne_run` gets control back with a zero in
 * AX, exactly as DOS Exit arranges. The shell is still there
 * afterwards, which is the whole point of not taking the kernel down.
 */
int win16_fault(struct regs *r)
{
    DWORD ret;

    if (!g_depth) return 0;             /* nothing 16-bit is running */

    /*
     * **DISARM THE WATCHPOINT FIRST.** This ends the task and the LDT
     * selector is reused, so one left armed follows a recycled selector
     * into the next program and ends that one too - at a linear address
     * that no longer means anything. 16.38 paid for that line.
     */
    /*
     * **A WATCHED WRITE IS REPORTED AND THE PROGRAM GOES ON**, December
     * 2026. A data breakpoint is a TRAP - it fires after the write - so
     * there is nothing to undo, and the first write to a word is very
     * often the program filling it correctly: VBRUN300's start-up zeroes
     * the table whose later overwrite was the question, and ending the
     * task there answered the wrong one. Each write names the instruction
     * and the value left, up to sixty-four, and then the watch is taken
     * off rather than flooding the log.
     */
    if (r->int_no == 1 && g_watch_armed) {
        uint64_t dr6;
        const uint8_t *w = (const uint8_t *)seg_pointer(g_watch_linear);

        __asm__ volatile("mov %%dr6, %0" : "=r"(dr6));
        if (dr6 & 1) {
            __asm__ volatile("mov %0, %%dr6" :: "r"((uint64_t)0));
            kprintf("w16watch: write %d from %04x:%04x leaves 0x%04x\n",
                    ++g_watch_hits, (uint32_t)(r->cs & 0xFFFF),
                    (uint32_t)(r->rip & 0xFFFF),
                    (uint32_t)(w ? (w[0] | (w[1] << 8)) : 0));
            if (g_watch_hits >= 64) {
                kprintf("w16watch: sixty-four writes, the watch taken off\n");
                w16_watch_disarm();
            }
            return 1;
        }
    }
    if (r->int_no == 1) w16_watch_disarm();

    kprintf("w16: FAULT in 16-bit code: exception %u at 0x%04x:0x%04x, "
            "the task is ended\n",
            (uint32_t)r->int_no, (uint32_t)(r->cs & 0xFFFF),
            (uint32_t)(r->rip & 0xFFFF));
    /* A general protection fault's error code is the selector it refused
       when a segment register load is what faulted - which is most of
       them in 16-bit code, and says which value was stale. */
    if (r->int_no == 13 && r->err_code)
        kprintf("w16: the selector refused was 0x%04x\n",
                (uint32_t)(r->err_code & 0xFFFF));
    /* A page fault's is the linear address that was not there, which a
       selector's base turns back into whose memory it was. */
    if (r->int_no == 14) {
        uint64_t cr2;

        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        kprintf("w16: the address was 0x%08lx, error %lx; ds base 0x%08x "
                "limit 0x%x, es base 0x%08x\n", (unsigned long)cr2,
                (unsigned long)r->err_code, ldt_base((uint16_t)r->ds),
                ldt_limit((uint16_t)r->ds), ldt_base((uint16_t)r->es));
    }

    /*
     * **AND THE REGISTERS, AND THE TOP OF THE STACK.** This is the
     * 16-bit side of the reporter 12.8 added for the SYSRET fault, and
     * it earned its place the same way: 16.18's hardest bug was a divide
     * by zero whose faulting instruction was in a function that had
     * every right to be running, and the ONLY thing that said what had
     * actually happened was BP holding a code offset rather than a
     * frame pointer, and a far return address seven words up the stack
     * that named the call the program was really inside. Neither is
     * reachable by reasoning about the instruction.
     */
    kprintf("w16: ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x "
            "bp=%04x sp=%04x ds=%04x es=%04x ss=%04x\n",
            (uint32_t)(r->rax & 0xFFFF), (uint32_t)(r->rbx & 0xFFFF),
            (uint32_t)(r->rcx & 0xFFFF), (uint32_t)(r->rdx & 0xFFFF),
            (uint32_t)(r->rsi & 0xFFFF), (uint32_t)(r->rdi & 0xFFFF),
            (uint32_t)(r->rbp & 0xFFFF), (uint32_t)(r->rsp3 & 0xFFFF),
            (uint32_t)(r->ds & 0xFFFF), (uint32_t)(r->es & 0xFFFF),
            (uint32_t)(r->ss3 & 0xFFFF));

    {
        uint32_t b = ldt_base((uint16_t)(r->ss3 & 0xFFFF));
        const uint8_t *m = b ? (const uint8_t *)seg_pointer(b) : 0;
        uint16_t sp = (uint16_t)(r->rsp3 & 0xFFFF);
        int i;

        if (m) {
            kprintf("w16: stack:");
            for (i = 0; i < 16; i++)
                kprintf(" %04x",
                        (uint32_t)(m[sp + i * 2] | (m[sp + i * 2 + 1] << 8)));
            kprintf("\n");
        }
    }

    fr_dump("the fault");

    /* and an error report offered, once the program has gone */
    errrep_app_fault(task_name(task_cur()), (int)r->int_no,
                     (int)(r->cs & 0xFFFF), (int)(r->rip & 0xFFFF));

    ret = win16_return_thunk();

    r->rax = 0;
    r->rdx = 0;
    r->cs  = (ret >> 16) & 0xFFFF;
    r->rip = ret & 0xFFFF;
    return 1;
}

/*
 * **WHAT THE CALLBACK PATH LOOKED LIKE WHEN THE KERNEL FAULTED**, for
 * panic_dump. The recorder above prints only for a callback that comes
 * back unbalanced - and 17.9 reproduced 17.7's fault as a return INTO
 * THE KERNEL through a stale stack, which never gets as far as the
 * comparison. So a ring 0 fault asks too, and the depth and the saved
 * pointers come with the history, because those are what isr49 unwinds
 * through.
 */
/*
 * **WHERE AN ENTRY FROM 16-BIT CODE LANDED.** The processor puts the
 * frame of any interrupt or INT taken at ring 3 at TSS.RSP0, and
 * `win16_enter` sets that to exactly the stack it leaves the kernel's
 * call chain on - so the frame's top must be `g_call16_sp` rounded down
 * to sixteen. Anywhere higher, and the frame and the registers pushed
 * under it were written over a kernel frame that is still in use: the
 * dispatch the outer level is in the middle of, which then returns to
 * 16-bit code with somebody else's registers.
 */
void win16_check_entry(const struct regs *r)
{
    static int said;
    uint64_t top = (uint64_t)(&r->ss3 + 1);

    if (!g_depth || said >= 4) return;
    if (top == (g_call16_sp & ~15ull)) return;

    said++;
    kprintf("w16: ENTRY FRAME MISPLACED vector %lu depth %d: frame top "
            "0x%016lx, g_call16_sp 0x%016lx, rsp0 0x%016lx, from "
            "%04x:%04x\n", r->int_no, g_depth, top, g_call16_sp,
            thread_get_rsp0(), (uint32_t)(r->cs & 0xFFFF),
            (uint32_t)(r->rip & 0xFFFF));
    fr_dump("a misplaced entry frame");
}

void win16_panic_report(void)
{
    kprintf("    call16 depth %d, g_call16_sp 0x%016lx, ret sp %04x, "
            "rsp0 0x%016lx\n", g_depth, g_call16_sp,
            (uint32_t)(g_call16_ret_sp & 0xFFFF), thread_get_rsp0());
    if (g_fr_n) fr_dump("a kernel fault");
}

static void fr_dump(const char *why)
{
    unsigned i, n = g_fr_n < FR_N ? g_fr_n : FR_N;

    kprintf("w16: the last %u crossings before %s, oldest first "
            "(D call in, d its return, C callback out, c its return):\n",
            n, why);
    for (i = g_fr_n - n; i != g_fr_n; i++) {
        const struct fr_entry *e = &g_fr[i % FR_N];

        if (e->kind == 'D' || e->kind == 'd') {
            const struct win16_entry *w =
                e->a < g_win16_count ? &g_win16_entries[e->a] : 0;

            if (e->kind == 'D')
                kprintf("w16fr: %u D %s.%s from %04x:%04x sp=%04x\n",
                        (uint32_t)e->depth, w ? w->module : "?",
                        w ? w->name : "?", (uint32_t)e->c, (uint32_t)e->b,
                        (uint32_t)e->d);
            else
                kprintf("w16fr: %u d %s.%s back to sp=%04x -> %04x\n",
                        (uint32_t)e->depth, w ? w->module : "?",
                        w ? w->name : "?", (uint32_t)e->b, (uint32_t)e->d);
        } else if (e->kind == 'C') {
            kprintf("w16fr: %u C %04x:%04x msg %04x at sp=%04x\n",
                    (uint32_t)e->depth, (uint32_t)e->a, (uint32_t)e->b,
                    (uint32_t)e->c, (uint32_t)e->d);
        } else {
            kprintf("w16fr: %u c returned %04x, sp %04x where %04x was "
                    "expected\n", (uint32_t)e->depth, (uint32_t)e->a,
                    (uint32_t)e->b, (uint32_t)e->c);
        }
    }
}

/* ------------------------------------------------------------------ */

int win16_context(struct win16_ctx *out)
{
    if (!g_ctx.valid) return 0;
    *out = g_ctx;
    return 1;
}

/*
 * A Win16 window procedure, called from the kernel.
 *
 * The SDK's signature is
 *
 *     LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM)
 *
 * which in PASCAL order is four words then a long: eight words pushed
 * left to right, the long's high word first because that is how a DWORD
 * is pushed. Get that order wrong and the procedure reads a message
 * number where a handle belongs, which every window procedure in the
 * world then falls through to DefWindowProc with.
 */
LRESULT win16_wndproc(DWORD proc, HANDLE16 hwnd, WORD msg,
                      WORD wp, LONG lp)
{
    struct win16_ctx c;
    WORD args[5];

    if (!proc) return 0;

    /* A Win32 program's procedure, stored here as a tag - see w32user.c */
    if (w32_is_proc_tag(proc)) return w32_wndproc(proc, hwnd, msg, wp, lp);

    /*
     * And one of this kernel's own, as the marker GetWindowLong and
     * GetClassInfo hand out: a program that superclasses a control of
     * ours registers a class of its own around the marker, and one that
     * subclasses passes it back through CallWindowProc. Photoshop 3 does
     * both from 32-bit code, which reaches here rather than through
     * W16CallWindowProc - where the marker has meant the class's own
     * procedure since 16.49.
     */
    if (WNDPROC_IS_NATIVE(proc)) {
        WNDPROC p = win_native_proc(proc, (HWND)hwnd);

        if (p) return p((HWND)hwnd, msg, wp, lp);
        return DefWindowProc((HWND)hwnd, msg, wp, lp);
    }

    if (!win16_context(&c)) {
        /*
         * Nothing 16-bit is running, so there is no stack to call on.
         * This is reachable - our own native shell posts messages too -
         * and doing nothing is the right answer rather than inventing a
         * stack for a program that is not there.
         */
        /*
         * Said ONCE. This is a should-not-happen path reached from the
         * message loop, so a line per occurrence is a line per message -
         * half a million of them in the boot that found it, with the
         * cause scrolled away long before.
         */
        static int told;

        if (!told) {
            told = 1;
            kprintf("w16: window procedure 0x%08x with no 16-bit caller, "
                    "said once\n", proc);
        }
        return 0;
    }

    args[0] = hwnd;
    args[1] = msg;
    args[2] = wp;
    args[3] = (WORD)(((DWORD)lp >> 16) & 0xFFFF);
    args[4] = (WORD)((DWORD)lp & 0xFFFF);

    return (LRESULT)win16_call_on(proc, c.ss, c.sp, c.ds, args, 5);
}

/*
 * Call 16-bit code on a stack and with a data selector the caller supplies.
 * The NE loader uses this: a loaded module runs on its own stack with its
 * own DGROUP in DS, which is what makes it a load rather than a call into
 * a blob.
 */
DWORD win16_call_on(DWORD target, uint16_t ss, uint16_t sp, uint16_t ds,
                    const WORD *args, int nwords)
{
    uint8_t *stack = (uint8_t *)seg_pointer(ldt_base(ss));
    int i;

    if (!stack) {
        kprintf("w16: stack selector 0x%04x is not ours\n", (uint32_t)ss);
        return 0;
    }

    /* Application code runs with its own data segment, whoever asked
       for the call - see ne_code_ds. */
    {
        uint16_t own = ne_code_ds((uint16_t)(target >> 16));

        if (own) ds = own;
    }
    /* Sixteen words: DDEML's callback takes fourteen - two words and six
       DWORDs - which the cap of eight this had refused as a nought, and a
       nought from XTYP_CONNECT is a server turning the client away. */
    if (nwords < 0 || nwords > 16) {
        kprintf("w16: call16 with %d words of arguments\n", nwords);
        return 0;
    }

    /*
     * The depth is capped because a runaway window procedure calling
     * itself should hit a message rather than quietly walk off the end.
     *
     * **EIGHT WAS A ROUND NUMBER AND TWELVE IS A MEASURED ONE.**
     * REGEDIT.EXE is the first program here to want more than eight -
     * a window procedure that builds a dialog whose controls call back
     * into it - so the cost of a level was measured rather than
     * guessed: at the old cap, rsp was 5728 bytes below thread 0's
     * 16K boot stack, which is about 716 bytes a level, and 10656
     * bytes were still free.
     *
     * Twelve therefore uses about 8.6K of the 16K and leaves 7.4K,
     * which is the margin an interrupt taken at the deepest level
     * needs. The other bound is the scratch stack `win16_call` slices
     * 512 bytes of per level, and 8192 of those bytes divides into
     * fifteen; twelve is under both with room, rather than being the
     * larger of the two and relying on the other never binding.
     *
     * **AND THIRTY-TWO SINCE EXCEL 5**, whose font drop-down goes
     * deeper than twelve: its XLCOMBO passes to the combo procedure,
     * which drives a subclassed list box, which calls back - and every
     * LB_ADDSTRING past the twelfth level was refused, so the font list
     * dropped empty. Both bounds moved with it: thread stacks have been
     * 64K since 16.54, so thirty-two levels at about 716 bytes is 23K
     * of them, and the scratch stack is 512 bytes a level for all
     * thirty-two.
     */
#define CALL16_DEPTH_MAX 32
    if (g_ending) {
        kprintf("w16: no call into %04x:%04x, its task is ending\n",
                (uint32_t)(target >> 16), (uint32_t)(target & 0xFFFF));
        return 0;
    }
    if (g_depth >= CALL16_DEPTH_MAX) {
        kprintf("w16: call16 nested more than %d deep\n", CALL16_DEPTH_MAX);
        return 0;
    }
    /*
     * **A PROCEDURE WHOSE CODE HAS GONE IS NOT CALLED.** SimCity 2000's
     * CALLBACK.DLL subclasses its launcher's window and is unloaded with
     * the game, which left the launcher's window procedure pointing into
     * a freed selector - and the IRET into it faulted in the KERNEL,
     * which stopped the machine over a program that had already ended.
     */
    if (!ldt_is_code((uint16_t)(target >> 16))) {
        kprintf("w16: no call into %04x:%04x, not a code segment any "
                "more\n", (uint32_t)(target >> 16),
                (uint32_t)(target & 0xFFFF));
        return 0;
    }

    /* PASCAL: pushed left to right, so the first argument ends up highest. */
    for (i = 0; i < nwords; i++) {
        sp -= 2;
        stack[sp]     = (uint8_t)(args[i] & 0xFF);
        stack[sp + 1] = (uint8_t)(args[i] >> 8);
    }

    /* The far return address: our own stub, which interrupts back. */
    {
        uint16_t roff = (uint16_t)(thunk16_return - thunk16_base);
        sp -= 2;
        stack[sp]     = (uint8_t)(g_thunk_sel & 0xFF);
        stack[sp + 1] = (uint8_t)(g_thunk_sel >> 8);
        sp -= 2;
        stack[sp]     = (uint8_t)(roff & 0xFF);
        stack[sp + 1] = (uint8_t)(roff >> 8);
    }

    g_depth++;
    {
        /*
         * **The outer level's kernel stack pointer has to be put back.**
         * win16_enter writes g_call16_sp and isr49 reads it, and there is
         * exactly one of it - so a nested entry overwrites the value the
         * OUTER one will unwind through, and the outer 16-bit code then
         * returns onto a stack that belonged to a call which has already
         * finished.
         *
         * That could not happen until this milestone. win16_call_on had
         * two callers, ne_run and the self-test, and both are the kernel
         * calling into 16-bit code from a kernel thread. A window
         * procedure is the first case where the kernel calls into 16-bit
         * code from INSIDE a call that 16-bit code made - and the symptom
         * was not a fault at the nesting but a wild jump much later, when
         * the outer module finally returned: CS the thunk selector, RIP
         * in the middle of a stub, and a stack pointer off the top of its
         * own segment.
         */
        uint64_t saved_ksp  = g_call16_sp;
        uint64_t saved_rsp0 = thread_get_rsp0();
        int      saved_unw  = g_fault_unwind;
        uint16_t expect     = (uint16_t)(sp + 4 + 2 * nwords);
        uint16_t back;
        DWORD r;

        fr('C', (uint16_t)(target >> 16), (uint16_t)target,
           nwords >= 2 ? args[1] : 0, sp);
        g_fr[(g_fr_n - 1) % FR_N].depth = (uint8_t)g_depth;
        g_fault_unwind = 0;

        r = win16_enter((uint16_t)(target >> 16), (uint16_t)target,
                        ss, sp, ds);

        g_call16_sp = saved_ksp;
        thread_set_rsp0(saved_rsp0);

        /*
         * **A CALLEE RETURNS WITH THE STACK WHERE THE CALL BEGAN**: past
         * the far return address and the arguments it was handed, which
         * its `retf N` cleans. Anything else is a frame that will be
         * unwound wrongly by whoever is outside it - silently, and a long
         * way from here. A library's entry point takes no stack
         * arguments and pops none, which is nwords of zero and the same
         * sum. A callee a fault unwound is the one excused case.
         */
        back = (uint16_t)g_call16_ret_sp;
        fr('c', (uint16_t)r, back, expect, 0);
        g_fr[(g_fr_n - 1) % FR_N].depth = (uint8_t)g_depth;
        if (back != expect && !g_fault_unwind) {
            kprintf("w16: a callback to %04x:%04x came back with SP %04x "
                    "where %04x was expected\n",
                    (uint32_t)(target >> 16), (uint32_t)(target & 0xFFFF),
                    (uint32_t)back, (uint32_t)expect);
            fr_dump("the unbalanced return");
        }
        g_fault_unwind = saved_unw;

        g_depth--;
        if (g_ending && g_depth < g_task_base) {
            g_ending = 0;
            r = g_end_code;
        }
        return r;
    }
}

/*
 * The kernel's own scratch stack, for calling code that has not brought one
 * of its own. Each nesting level gets its own slice.
 */
/*
 * **THE FOUR REGISTERS A DROP TO RING 3 CAN CARRY.**
 *
 * Read by `win16_enter` immediately before the IRETQ - see isr.S - and
 * zero for every ordinary call, which is what makes them a global
 * rather than four more arguments to a function that already takes
 * five: exactly one caller in this kernel sets them, and paying for it
 * everywhere else would be paying for nothing.
 *
 * They exist because a library's entry point is not a PASCAL function.
 * It reads the heap size from CX, the instance from DI and the command
 * line from ES:SI, and pops no stack arguments at all.
 */
uint16_t g_enter_cx, g_enter_di, g_enter_si, g_enter_es, g_enter_bx;

/*
 * **A TASK STARTS WITH ITS SIZES IN REGISTERS**: BX the stack, CX the
 * heap, DI the instance, as the SDK documents an application's entry.
 * Every program built with a C runtime calls InitTask and is handed them
 * again, so none of the twenty-four ever looked. A Visual Basic 3
 * program's whole first segment is one far call into VBRUN300.DLL, and
 * the runtime grows the program's data segment by BX + CX + 0x2298 - so
 * with nought in both it sized its own data wrongly and faulted a few
 * hundred calls later. December 2026.
 */
void win16_enter_bx(uint16_t bx)
{
    g_enter_bx = bx;
}

void win16_enter_regs(uint16_t cx, uint16_t di, uint16_t si, uint16_t es)
{
    g_enter_cx = cx;
    g_enter_di = di;
    g_enter_si = si;
    g_enter_es = es;
}

DWORD win16_call(DWORD target, const WORD *args, int nwords)
{
    return win16_call_ds(target, 0, args, nwords);
}

/*
 * The same, with a data segment.
 *
 * **CODE THAT HAS NO STACK STILL HAS GLOBALS.** A library's LibMain runs
 * on its caller's stack - it has none of its own, which is what makes
 * `win16_call` the right thing to reach for - but its first statement is
 * usually a write to a static, and a static is an offset into DS. Called
 * with a null one it is a general protection fault at the second
 * instruction, inside a module that has only just been relocated.
 *
 * That is 16.19's hook lesson arriving one milestone later and one layer
 * down: "call a filter on the caller's stack, WITH the caller's DS".
 * A library's DS is its own DGROUP rather than anybody else's, because
 * it is SINGLEDATA and there is exactly one.
 */
DWORD win16_call_ds(DWORD target, uint16_t ds, const WORD *args, int nwords)
{
    if (!g_stack_sel) return 0;
    return win16_call_on(target, g_stack_sel,
                         (uint16_t)(g_stack_top - (uint16_t)(g_depth * 512)),
                         ds, args, nwords);
}

/* ------------------------------------------------------------------ */

/*
 * Patch a far call's operand the way an NE import fixup will: offset word
 * then selector word, immediately after the 0x9A opcode.
 */
static void patch_far(char *site, DWORD target)
{
    site[0] = (char)(target & 0xFF);
    site[1] = (char)((target >> 8) & 0xFF);
    site[2] = (char)((target >> 16) & 0xFF);
    site[3] = (char)((target >> 24) & 0xFF);
}

/*
 * Run the 16-bit test block. This is the acceptance check for the whole
 * boundary: if it returns the right number, then the descriptor table, the
 * tiling, the ring 3 transition, the thunks, the PASCAL stack layout and
 * the far pointer translation are all correct, because getting any one of
 * them wrong produces either a fault or a different number.
 */
/*
 * A 16-bit blob, copied somewhere a segment descriptor can point at it.
 *
 * The kernel is linked in the top two gigabytes since the high-half
 * move, and a segment base is 32 bits in every processor mode - so these
 * cannot be described where the linker put them, however conveniently
 * they sit there. kalloc_low is memory below 4GB, which is exactly what
 * that constraint means, and the copy is the whole of the accommodation.
 */
static uint32_t low_copy(const void *src, uint32_t size, const char *what)
{
    uint8_t *dst = (uint8_t *)kalloc_low(size);
    const uint8_t *from = (const uint8_t *)src;
    uint32_t i;

    if (!dst) {
        kprintf("w16: no low memory for the %s block\n", what);
        return 0;
    }

    for (i = 0; i < size; i++) dst[i] = from[i];
    return seg_linear(dst);
}

void win16_selftest(void)
{
    uint16_t sel;
    uint32_t base;
    DWORD result;
    WORD args[1];
    WORD sum, version;

    /*
     * Patch first, THEN copy. The patches go into the blob the linker
     * placed and the copy is what actually runs, so doing it the other
     * way round leaves the three far calls pointing at nothing - which
     * faults inside 16-bit code with nothing to say why.
     */
    patch_far(test16_fix_version, win16_thunk_by_ordinal("WIN311", 1));
    patch_far(test16_fix_add,     win16_thunk_by_name("WIN311", "TESTADD"));
    patch_far(test16_fix_string,  win16_thunk_by_name("WIN311", "TESTSTRING"));

    base = low_copy(test16_base, (uint32_t)(test16_end - test16_base),
                    "test");
    if (!base) return;

    sel = ldt_alloc(base, (uint32_t)(test16_end - test16_base), 1);
    if (!sel) {
        kprintf("w16: no selector for the test block\n");
        return;
    }

    args[0] = 42;
    kprintf("w16: calling 0x%04x:0x%04x at ring 3\n",
            (uint32_t)sel, (uint32_t)(test16_entry - test16_base));

    result = win16_call(((DWORD)sel << 16)
                        | (DWORD)(uint16_t)(test16_entry - test16_base),
                        args, 1);

    sum     = (WORD)(result & 0xFFFF);
    version = (WORD)((result >> 16) & 0xFFFF);

    kprintf("w16: returned DX:AX = 0x%04x:0x%04x\n",
            (uint32_t)version, (uint32_t)sum);

    /* 42 + 1000 from TESTADD, plus 32 characters from TESTSTRING. */
    if (sum == 1074 && version == 0x0A03)
        kprintf("w16: selftest OK\n");
    else
        kprintf("w16: selftest WRONG, expected 0x0a03:0x0432\n");

    ldt_free(sel);
}

/*
 * The boundary's state, saved and put back at a hand-over between
 * contexts - see task.h. `g_call16_sp` is the one that matters most: it
 * is where isr49 unwinds to, and a context resumed with another's would
 * return its 16-bit code onto a kernel stack that is somebody else's.
 * TSS.RSP0 is not here because it is per THREAD already, which the
 * scheduler restores.
 */
void win16_state_save(struct win16_state *s)
{
    s->call16_sp     = g_call16_sp;
    s->call16_ret_sp = g_call16_ret_sp;
    s->depth         = g_depth;
    s->ctx           = g_ctx;
    s->fault_unwind  = g_fault_unwind;
    s->task_base     = g_task_base;
    s->ending        = g_ending;
    s->end_code      = g_end_code;
    s->stack_sel     = g_stack_sel;
    s->stack_top     = g_stack_top;
}

void win16_state_load(const struct win16_state *s)
{
    g_call16_sp     = s->call16_sp;
    g_call16_ret_sp = s->call16_ret_sp;
    g_depth         = s->depth;
    g_ctx           = s->ctx;
    g_fault_unwind  = s->fault_unwind;
    g_task_base     = s->task_base;
    g_ending        = s->ending;
    g_end_code      = s->end_code;
    g_stack_sel     = s->stack_sel;
    g_stack_top     = s->stack_top;
}

/* A context that has run nothing yet, with a scratch stack of its own. */
int win16_state_fresh(struct win16_state *s)
{
    uint8_t *mem = (uint8_t *)kalloc_low(CALL16_STACK);
    uint16_t sel;

    s->call16_sp = s->call16_ret_sp = 0;
    s->depth = 0;
    s->ctx.valid = 0;
    s->ctx.ss = s->ctx.sp = s->ctx.ds = 0;
    s->fault_unwind = 0;
    s->task_base = s->ending = 0;
    s->end_code = 0;
    s->stack_sel = 0;
    s->stack_top = 0;
    if (!mem) return 0;
    sel = ldt_alloc(seg_linear(mem), CALL16_STACK, 0);
    if (!sel) return 0;
    s->stack_sel = sel;
    s->stack_top = (uint16_t)(CALL16_STACK - 16);
    return 1;
}

/* And given back when the context is finished. kfree takes either
   arena's blocks, and the descriptor goes with them. */
void win16_state_release(struct win16_state *s)
{
    if (!s->stack_sel || s->stack_sel == g_stack_sel_boot) return;
    kfree(seg_pointer(ldt_base(s->stack_sel)));
    ldt_free(s->stack_sel);
    s->stack_sel = 0;
}

void win16_init(void)
{
    uint32_t size = (uint32_t)(thunk16_end - thunk16_base);

    /*
     * One 16-bit code descriptor over the whole generated block. D/B must
     * be 0 on it or the first instruction of a thunk decodes as 32-bit and
     * the result is nonsense; ldt_alloc is where that is enforced.
     */
    uint32_t base = low_copy(thunk16_base, size, "thunk");

    if (!base) return;
    g_thunk_sel = ldt_alloc(base, size, 1);
    g_thunk_sel16 = g_thunk_sel;

    /* Low, not merely anywhere: a selector is going to describe it. */
    g_stack_mem = (uint8_t *)kalloc_low(CALL16_STACK);
    if (g_stack_mem) {
        g_stack_sel = ldt_alloc(seg_linear(g_stack_mem), CALL16_STACK, 0);
        g_stack_top = (uint16_t)(CALL16_STACK - 16);
        g_stack_sel_boot = g_stack_sel;
    }

    if (!g_thunk_sel || !g_stack_sel) {
        kprintf("w16: could not build the thunk segment\n");
        return;
    }

    kprintf("w16: %d entry points, thunks 0x%04x (%u bytes), stack 0x%04x\n",
            g_win16_count, (uint32_t)g_thunk_sel, size, (uint32_t)g_stack_sel);

    win16_check_ordinals();
}
