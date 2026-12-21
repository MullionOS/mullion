#ifndef WIN16_H
#define WIN16_H

#include "types.h"
#include "idt.h"

/*
 * The 16 to 32 bit boundary.
 *
 * A Win16 program calls an API by far-calling a thunk. The thunk puts an
 * index in AX and executes INT 30h, which is a DPL 3 trap gate into the
 * kernel; the handler finds the arguments still sitting on the caller's
 * 16-bit stack, calls the implementation, and returns with the result in AX
 * or DX:AX. The thunk then does a retf sized to the arguments, because
 * PASCAL makes the callee clean up.
 *
 * The other direction exists because the message loop has to call
 * application window procedures. IRET is the only way down to ring 3, and
 * the way back up is a far return into a stub that executes INT 31h.
 */

#define W16_RET_VOID   0
#define W16_RET_WORD   1
#define W16_RET_DWORD  2

/*
 * The handler wrote the registers itself. InitTask is the only entry
 * point in the Win16 API that returns more than one value, and it
 * returns six; see tools/mkthunk.py.
 */
#define W16_RET_REGS   3

struct win16_entry {
    const char *module;
    int         ordinal;
    const char *name;
    int         argbytes;
    int         ret;
    DWORD     (*forward)(struct regs *r, const uint8_t *args);
    char       *stub;           /* the 16-bit thunk in the thunk segment */
};

extern const struct win16_entry g_win16_entries[];
extern const int g_win16_count;

void     win16_init(void);

/* The acceptance check for the boundary: runs real 16-bit code at ring 3
   and verifies what comes back. */
void     win16_selftest(void);

/* Called from the INT 30h vector. */
void     win16_dispatch(struct regs *r);
/* A Win16 program's own INT 31h: DPMI, as 386 enhanced mode answered. */
void     win16_dpmi(struct regs *r);

/*
 * A fault taken in 16-bit code. Ends the task rather than the machine
 * or a process; see win16.c for why the signal path is the wrong one.
 * Returns non-zero when it has redirected execution.
 */
int      win16_fault(struct regs *r);

/*
 * A bound on how long a BOOT CHECK's task may run, in milliseconds, or
 * zero for none. The boot loop's posted quit ends a program that blocks
 * in GetMessage; a program that polls with PeekMessage and ends on its
 * window closing ignores it, and TERMINAL.EXE is one. See win16.c.
 */
void     win16_deadline(DWORD ms);

/*
 * The far address of a thunk, selector in the high word, which is what an
 * import fixup needs to write into a segment. Looked up by module and
 * ordinal, or by name, the two things a relocation record can carry.
 */
DWORD    win16_thunk_by_ordinal(const char *module, int ordinal);
DWORD    win16_thunk_by_name(const char *module, const char *name);

/* Whether this kernel provides a module of that name, read off the
   generated entry table rather than a list beside it. */
int      win16_module_exists(const char *module);

/* A generated stub was called (stubs_gen.c): said once per entry point,
   because that line names what to implement next. */
void     w16_stub_hit(const char *module, const char *name, uint8_t *seen);

/* The pointer leaves a screen DC a program draws through (win16user.c). */
void     w16_exclude_first_arg(WORD maybe_hdc);

/*
 * An exported VARIABLE rather than a function. See win16.c: a program
 * importing one gets an OFFSET fixup and wants the address of a value,
 * so resolving it to a thunk would hand it executable code to read.
 */
void     win16_export_data(const char *module, int ordinal,
                           const char *name, DWORD addr);

/*
 * Call 16-bit code from the kernel: far target, and up to eight words of
 * arguments already in PASCAL order. Returns whatever the callee left in
 * DX:AX.
 */
DWORD    win16_call(DWORD target, const WORD *args, int nwords);
DWORD    win16_call_ds(DWORD target, uint16_t ds, const WORD *args, int nwords);
void     win16_enter_regs(uint16_t cx, uint16_t di, uint16_t si, uint16_t es);
void     win16_enter_bx(uint16_t bx);
/* The callback path's state and recent history, for a ring 0 fault. */
void     win16_panic_report(void);
/* That a ring 3 entry's frame landed under the live call16 stack. */
struct regs;
void     win16_check_entry(const struct regs *r);

/*
 * The same, but on a stack and with a data selector the caller supplies.
 * This is what the NE loader uses: a loaded module runs on its own stack
 * with its own DGROUP in DS.
 */
DWORD    win16_call_on(DWORD target, uint16_t ss, uint16_t sp, uint16_t ds,
                       const WORD *args, int nwords);

/* The selector the generated thunks live in. */
uint16_t win16_thunk_selector(void);
DWORD    win16_return_thunk(void);

/*
 * Where the 16-bit program was standing when it called in.
 *
 * This exists because the API is not one-way. A Win16 program calls
 * DispatchMessage and DispatchMessage calls the program's own window
 * procedure, so the kernel needs a 16-bit stack and a 16-bit DS to make
 * that call on - and the honest answer to "which stack" is the one the
 * caller is already using, at the offset it has already reached.
 *
 * `valid` is zero when nothing 16-bit is in progress, which is the
 * ordinary state at boot and while our own native shell is running.
 */
struct win16_ctx {
    uint16_t ss, sp, ds;
    int      valid;
};

int      win16_context(struct win16_ctx *out);
int      win16_depth(void);

/*
 * **EVERYTHING THE BOUNDARY KEEPS ABOUT THE CODE IT IS IN**, which was a
 * handful of globals for as long as one task ran - and is still, because
 * only one context runs at a time and this is saved and put back at the
 * hand-over between them. See task.c. The scratch stack is here too: a
 * callback on one context's slice must not be overwritten by another's.
 */
struct win16_state {
    uint64_t call16_sp, call16_ret_sp;
    int      depth;
    struct win16_ctx ctx;
    int      fault_unwind;
    uint16_t stack_sel, stack_top;
    int      task_base, ending;
    uint16_t end_code;
};

void     win16_state_save(struct win16_state *s);

/* The depth of the running task's entry, for ending it from a callback;
   returns the old one. The exit code an end deeper than that reports. */
int      win16_task_base(int base);
void     win16_end_code(uint16_t code);
int      win16_task_ending(void);
struct regs;
void     win16_ending_redirect(struct regs *r);
void     win16_state_load(const struct win16_state *s);
int      win16_state_fresh(struct win16_state *s);
void     win16_state_release(struct win16_state *s);

/*
 * Call a Win16 window procedure at `proc` - a far address - with the four
 * arguments a WNDPROC takes, and return what it left in DX:AX.
 */
LRESULT  win16_wndproc(DWORD proc, HANDLE16 hwnd, WORD msg,
                       WORD wp, LONG lp);

/*
 * A CREATESTRUCT in memory a 16-bit program can reach, as a far
 * pointer: what WM_CREATE carries to a 16-bit window procedure, where
 * a flat address would be meaningless.
 *
 * **BUILT FOR ANY WINDOW WHOSE PROCEDURE IS 16-BIT**, rather than for
 * one a program created itself - which is the bug MPLAYER.EXE found in
 * 16.29. A control in a dialog is created by `dlg_build` calling the
 * native CreateWindow, and its procedure belongs to the program just
 * the same. The class and window names are COPIED into the block,
 * because a dialog has them as flat strings out of a template.
 *
 * `w16_set_createparams` is the one field only `W16CreateWindow`
 * knows: the caller's own lpCreateParams, which is already far.
 */
DWORD    w16_createstruct(WORD inst, WORD menu, WORD parent,
                          int cy, int cx, int y, int x, DWORD style,
                          const char *name, const char *cls);
void     w16_createstruct_free(DWORD cs);
void     w16_set_createparams(DWORD far_param);
DWORD    w16_get_createparams(void);

/*
 * A MSG copied into memory a 16-bit program can reach, as a far
 * pointer. What a WH_MSGFILTER hook is handed. See win16user.c.
 */
struct tagMSG;
DWORD    w16_msg_far(const struct tagMSG *m);

/*
 * And an EVENTMSG the same way, for the journal hooks - except that this
 * one goes in BOTH directions. A record hook reads what the system wrote
 * into it; a playback hook WRITES into it and the system reads it back,
 * which is why the block is handed out rather than copied out and why
 * there is a `_read` beside the `_far`.
 */
struct tagEVENTMSG;
DWORD    w16_eventmsg_far(const struct tagEVENTMSG *e);
int      w16_eventmsg_read(DWORD far_ev, struct tagEVENTMSG *out);

/*
 * **ANY structure, copied into memory a 16-bit program can reach.** The
 * generalisation of the two above rather than a third copy of them, and
 * what 16.53's owner-draw messages travel in: a DRAWITEMSTRUCT and a
 * MEASUREITEMSTRUCT are declared packed, so the bytes a native parent is
 * handed a pointer to and the bytes a 16-bit parent is handed a far
 * pointer to are the same bytes.
 *
 * **Allocated per call rather than cached**, which is the one way this
 * differs from the MSG and the EVENTMSG. Those two are safe to cache
 * because nothing reaches them except PeekMessage, and a WM_DRAWITEM
 * handler is a PROGRAM's code that may paint - including, in principle,
 * another owner-drawn list box. A cached block would be the one that
 * nests.
 *
 * `_read` is for the fields that are IN-OUT, which is MEASUREITEMSTRUCT's
 * `itemHeight`.
 */
DWORD    w16_block_far(const void *src, int bytes);
int      w16_block_read(DWORD blk, void *dst, int bytes);
void     w16_block_free(DWORD blk);

/*
 * **THE DISPATCH TRACE, AND HOW TO POINT IT AT ONE MODULE.**
 *
 * `g_trace` makes `win16_dispatch` print every entry point a program
 * asks for and what it was ANSWERED, which is the instrument that has
 * found the last several milestones' worth of bugs - see "The bits were
 * the small half" for why the answer half matters.
 *
 * It is off, because a whole boot traced is tens of thousands of lines
 * and the question is always about ONE program. `g_trace_module` is how
 * to ask that question: put a module's name in it, and `ne_run` turns
 * the trace on for the duration of that module's run and off again
 * afterwards. Empty means off, and the comparison ignores case and
 * matches a PREFIX, so "write" is enough.
 *
 * It is a variable rather than a build flag deliberately: this is edited
 * during an investigation and must never be committed as anything but
 * empty, which is easy to see in a diff and easy to get wrong in a
 * `#define`. 16.38 and the PBRUSH fault after it each re-added a probe
 * of their own before this existed.
 */
extern int  g_trace;
extern char g_trace_module[16];
extern char g_trace_calls[96];     /* and which calls; empty is all */
extern int  g_trace_quiet;
extern int  trace_call_wanted(const char *name); /* DOS is "DOS" */
int         w16_trace_wanted(const char *module_name);

/*
 * And the data watchpoint, which names the INSTRUCTION rather than the
 * call. The trace says which of a program's calls a thing was; this says
 * who wrote a word of its own data, which is the question that follows
 * when nothing it asked for was wrong. Name a module and a DGROUP
 * offset, and `ne_run` arms DR0 on that word for the run; the write
 * arrives in `win16_fault` as a #DB with the registers and the stack
 * printed, which is how 16.38 found the `rep stosw` in Write.
 *
 * Committed empty and zero, for the reason `g_trace_module` is.
 */
extern char g_watch_module[16];
extern WORD g_watch_off;
int         w16_watch_wanted(const char *module_name);
void        w16_watch_arm(WORD ds_sel);
void        w16_watch_disarm(void);
void        w16_watch_linear(uint32_t linear);
struct regs;
int         w16_watch_kernel(struct regs *r);

#endif
