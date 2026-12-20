/*
 * w32seh.c - structured exception handling, Win32s stage 4: a program's
 * own handlers on the chain at FS:[0], called for faults and for
 * RaiseException, the chain unwound with RtlUnwind, and the top-level
 * filter asked when nothing took an exception.
 *
 * Built with no C runtime (-zl), like HELLO32.EXE, so that no handler is
 * on the chain but the ones it puts there - and they are put there by
 * hand rather than by __try, so that every record, every call and every
 * answer is this file's own and nothing is a compiler's.
 *
 * It answers through its exit code:
 *
 *   bit 0   the chain it starts with is one record, the boundary the
 *           kernel puts round a call into the program
 *   bit 1   a divide by zero reached its handler as 0xC0000094 at the
 *           IDIV, and the program continued with the divisor the handler
 *           put in the context
 *   bit 2   a read beyond the program's memory reached it as an access
 *           violation, and continued past the instruction with the EAX
 *           the handler chose
 *   bit 3   RaiseException reached it with its code, flags and two
 *           arguments, and returned when the handler continued, ESP
 *           where it was
 *   bit 4   two handlers were asked in chain order, the inner one
 *           searching on and the outer one taking it
 *   bit 5   RtlUnwind from the outer handler called the inner one again
 *           with EXCEPTION_UNWINDING, left the outer record at the head
 *           of the chain and returned its fourth argument
 *   bit 6   an exception with no handler of its own stopped at the
 *           boundary and was handed to the top-level filter, which
 *           continued the program
 *   bit 7   UnhandledExceptionFilter answered what the program's filter
 *           answered
 *   bit 8   an INT 3 reached it as a breakpoint with the context at the
 *           INT 3 itself, as Windows NT has it, and continued past it
 *           when the handler stepped over it
 *   bit 9   an exception raised inside a window procedure, which the
 *           kernel called from inside CreateWindowExA, stopped at the
 *           boundary round that call and went to the filter - never to
 *           the handler this file had on the chain outside it, which
 *           would have jumped out of the kernel's call for ever
 */
#include <windows.h>

unsigned get_fs0(void);
#pragma aux get_fs0 = "mov eax, fs:[0]" value [eax];
void set_fs0(unsigned);
#pragma aux set_fs0 = "mov fs:[0], eax" parm [eax];
unsigned get_esp(void);
#pragma aux get_esp = "mov eax, esp" value [eax];
int do_div(int a, int b);
#pragma aux do_div = "cdq" "idiv ecx" parm [eax] [ecx] value [eax] modify [edx];
unsigned do_av(void);
#pragma aux do_av = 0xA1 0x00 0x00 0x00 0xF0 value [eax];   /* mov eax,[F0000000] */
void do_int3(void);
#pragma aux do_int3 = 0xCC;

typedef DWORD (__stdcall *UNWIND)(PVOID, PVOID, PEXCEPTION_RECORD, DWORD);

struct reg { struct reg *prev; void *handler; };

static unsigned g_seen;             /* what the handlers saw */
static unsigned g_order;
static struct reg *g_outer_frame;
static DWORD g_unwound, g_head_after;

static int __cdecl on_div(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)f; (void)d;
    if (e->ExceptionCode == 0xC0000094 && (DWORD)e->ExceptionAddress == c->Eip
        && *(unsigned char *)c->Eip == 0xF7)
        g_seen |= 1;
    c->Ecx = 4;
    return 0;                       /* ExceptionContinueExecution */
}

static int __cdecl on_av(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)f; (void)d;
    if (e->ExceptionCode != 0xC0000005 || *(unsigned char *)c->Eip != 0xA1)
        return 1;
    c->Eip += 5;
    c->Eax = 0x1234;
    return 0;
}

static int __cdecl on_raise(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)f; (void)c; (void)d;
    if (e->ExceptionCode == 0xE0000001 && e->ExceptionFlags == 0
        && e->NumberParameters == 2 && e->ExceptionInformation[0] == 7
        && e->ExceptionInformation[1] == 9)
        g_seen |= 2;
    return 0;
}

static int __cdecl inner(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)f; (void)c; (void)d;
    if (e->ExceptionFlags & 2) { g_unwound++; return 1; }   /* unwinding */
    g_order = g_order * 10 + 1;
    return 1;                       /* ExceptionContinueSearch */
}

static int __cdecl outer(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)c; (void)d;
    if (e->ExceptionFlags & 2) return 1;
    g_order = g_order * 10 + 2;
    if (e->ExceptionCode == 0xE0000003) {
        DWORD r = ((UNWIND)RtlUnwind)(f, 0, e, 0x55);

        if (r == 0x55) g_seen |= 4;
        g_head_after = get_fs0();
    }
    return 0;
}

static int __cdecl on_bp(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)f; (void)d;
    if (e->ExceptionCode == 0x80000003
        && *(unsigned char *)e->ExceptionAddress == 0xCC
        && (DWORD)e->ExceptionAddress == c->Eip)
        g_seen |= 8;
    c->Eip++;
    return 0;
}

static int g_outside_called;

static int __cdecl outside(EXCEPTION_RECORD *e, void *f, CONTEXT *c, void *d)
{
    (void)e; (void)f; (void)c; (void)d;
    g_outside_called = 1;
    return 0;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CREATE) RaiseException(0xE0000006, 0, 0, 0);
    return DefWindowProcA(h, m, w, l);
}

static LONG g_filter_answer;
static DWORD g_filter_code;

static LONG __stdcall filter(EXCEPTION_POINTERS *p)
{
    g_filter_code = p->ExceptionRecord->ExceptionCode;
    return g_filter_answer;
}

void __cdecl start(void)
{
    unsigned code = 0, head = get_fs0(), esp;
    struct reg r1, r2;
    DWORD args[2];
    int q;
    LPTOP_LEVEL_EXCEPTION_FILTER old;

    if (head != 0xFFFFFFFF && ((struct reg *)head)->prev == (struct reg *)0xFFFFFFFF)
        code |= 0x1;

    r1.prev = (struct reg *)head; r1.handler = (void *)on_div;
    set_fs0((unsigned)&r1);
    q = do_div(100, 0);
    set_fs0(head);
    if ((g_seen & 1) && q == 25) code |= 0x2;

    r1.prev = (struct reg *)head; r1.handler = (void *)on_av;
    set_fs0((unsigned)&r1);
    if (do_av() == 0x1234) code |= 0x4;
    set_fs0(head);

    r1.prev = (struct reg *)head; r1.handler = (void *)on_raise;
    set_fs0((unsigned)&r1);
    args[0] = 7; args[1] = 9;
    esp = get_esp();
    RaiseException(0xE0000001, 0, 2, args);
    if ((g_seen & 2) && get_esp() == esp) code |= 0x8;
    set_fs0(head);

    r2.prev = (struct reg *)head; r2.handler = (void *)outer;
    r1.prev = &r2; r1.handler = (void *)inner;
    set_fs0((unsigned)&r1);
    RaiseException(0xE0000002, 0, 0, 0);
    if (g_order == 12) code |= 0x10;
    set_fs0((unsigned)&r1);
    g_outer_frame = &r2;
    RaiseException(0xE0000003, 0, 0, 0);
    if ((g_seen & 4) && g_unwound == 1 && g_head_after == (DWORD)&r2) code |= 0x20;
    set_fs0(head);

    g_filter_answer = EXCEPTION_CONTINUE_EXECUTION;
    old = SetUnhandledExceptionFilter(filter);
    RaiseException(0xE0000004, 0, 0, 0);
    if (g_filter_code == 0xE0000004) code |= 0x40;
    {
        EXCEPTION_RECORD er;
        EXCEPTION_POINTERS ep;

        er.ExceptionCode = 0xE0000005; er.ExceptionFlags = 0;
        er.ExceptionRecord = 0; er.ExceptionAddress = 0; er.NumberParameters = 0;
        ep.ExceptionRecord = &er; ep.ContextRecord = 0;
        g_filter_answer = EXCEPTION_EXECUTE_HANDLER;
        if (UnhandledExceptionFilter(&ep) == EXCEPTION_EXECUTE_HANDLER
            && g_filter_code == 0xE0000005)
            code |= 0x80;
    }
    {
        WNDCLASSA wc;
        HWND w;

        wc.style = 0; wc.lpfnWndProc = wndproc; wc.cbClsExtra = 0;
        wc.cbWndExtra = 0; wc.hInstance = GetModuleHandleA(0); wc.hIcon = 0;
        wc.hCursor = 0; wc.hbrBackground = 0; wc.lpszMenuName = 0;
        wc.lpszClassName = "W32Seh";
        g_filter_answer = EXCEPTION_CONTINUE_EXECUTION;
        g_filter_code = 0;
        r1.prev = (struct reg *)head; r1.handler = (void *)outside;
        set_fs0((unsigned)&r1);
        if (RegisterClassA(&wc)) {
            w = CreateWindowExA(0, "W32Seh", "", WS_OVERLAPPED, 0, 0, 10, 10,
                                0, 0, wc.hInstance, 0);
            if (w && g_filter_code == 0xE0000006 && !g_outside_called)
                code |= 0x200;
            if (w) DestroyWindow(w);
        }
        set_fs0(head);
    }
    SetUnhandledExceptionFilter(old);

    r1.prev = (struct reg *)head; r1.handler = (void *)on_bp;
    set_fs0((unsigned)&r1);
    do_int3();
    set_fs0(head);
    if (g_seen & 8) code |= 0x100;

    ExitProcess(code);
}
