/*
 * win32.c - Win32s: a 32-bit Windows program, loaded and run.
 *
 * WHAT WIN32S WAS, AND WHAT THIS IS. Win32s 1.30 ran a Win32 program on
 * Windows 3.1 as a 16-bit task with a flat 32-bit address space beside
 * it, and translated its calls into the 16-bit USER and GDI. This kernel
 * already has the pieces: dpmi.c runs a DOS extender's 32-bit program
 * natively in compatibility mode on two flat selectors, and the Win16 API
 * is native C that a 32-bit caller can reach as easily as a 16-bit one.
 * So, as with MCI's drivers and ATM, this is Win32s rather than a loader
 * for Microsoft's - which decision 9 keeps out anyway.
 *
 * THE ADDRESS SPACE is one region of low memory, REGION bytes, and program
 * address 0 is its first byte - dpmi.c's arrangement exactly. Win32s had
 * one address space shared by every Win32 program, and so does this; one
 * program runs at a time. Within it:
 *
 *     0x00000   nothing; a null pointer reads zeros rather than faulting,
 *               which is the one thing this does not copy from Windows
 *     0x00800   the thread information block FS names
 *     0x01000   a stub per entry point in thunk32_gen.c, and the return
 *               sentinel's
 *     0x10000   what the kernel hands the program: its command line, its
 *               module names - KDATA bytes, never freed
 *     0x400000  the images, the program's at the base it asks for, every
 *               library at its own base when that is free and moved with
 *               its relocations when not, and VirtualAlloc's blocks among
 *               them - one table of ranges says what is where
 *     top       the stack, STACK bytes, growing down from the region's end
 *
 * A CALL is a stub of three instructions, built here for every entry in
 * the table: `mov eax, index` / `int 30h` / `ret N`. Vector 30h is a DPL 3
 * gate already, Win16's; the dispatcher is told this is a 32-bit call by
 * the code selector, which is ours. The arguments are where stdcall left
 * them, above the return address, and `ret N` cleans them - generated from
 * the spec, never typed, which is decision 6 one bitness along.
 *
 * AND THE KERNEL CALLS THE PROGRAM, which a library's DllMain needs and a
 * window procedure will: `w32_call` puts the arguments and a return
 * address on the program's stack and enters it with dpmi_enter, and the
 * return address is the SENTINEL - one more stub, whose index is past the
 * table, which hands EAX back through dpmi_leave. That is the extender's
 * entry and exit, nested as deep as calls nest. ExitProcess at any depth
 * leaves through every level.
 *
 * See CLAUDE.md, milestone 36.
 */

#include "win32.h"
#include "pe.h"
#include "dpmi.h"
#include "ldt.h"
#include "kalloc.h"
#include "vm.h"
#include "idt.h"
#include "thread.h"
#include "task.h"
#include "user.h"
#include "serial.h"
#include "winexec.h"
#include "vfs.h"
#include "win16.h"

/* 32MB since Filter Factory, December 2026: 16 left Photoshop 3 and a
   plug-in nothing to share. kalloc.c's low arena holds it. */
#define REGION    (32u * 1024 * 1024)
#define STACK     (1u * 1024 * 1024)
#define TIB_AT    0x0800u
#define THUNK_AT  0x1000u
#define STUB      16u               /* bytes a stub takes              */
#define KDATA_AT  0x10000u
#define KDATA     0x30000u
#define IMAGE_AT  0x400000u         /* the lowest an image or block goes */
#define MAX_MODS  32             /* deps is a bitmask of them  */
#define MAX_RANGES 256

extern uint64_t g_call16_sp;

uint8_t  g_w32_active;
uint16_t g_w32_cs;

static uint8_t  *g_mem;             /* the region, program address 0   */
static uint32_t  g_base;            /* its linear address              */
static int       g_relocate;        /* the boot check: load it elsewhere */
static uint32_t  g_sentinel;        /* the return address of a w32_call */
static uint32_t  g_kdata;           /* the next free byte of KDATA     */
static int       g_missing;
static int       g_level;           /* w32_calls under way             */
static int       g_exiting;
static uint32_t  g_exit_code;
static uint32_t  g_esp;             /* where a nested call builds below */

/* Structured exceptions: the dispatcher seh32.S copied into the region,
   and what the dispatch under way has built. See seh_raise. */
extern const uint8_t seh32_start[], seh32_end[], seh32_dispatch[],
                     seh32_unwind[], seh32_boundary[];
static uint32_t  g_seh;             /* seh32_start in the program      */
#define SEH_AT(sym) (g_seh + (uint32_t)((sym) - seh32_start))
#define SEH_CONTINUE  0x7F000001u
#define SEH_UNHANDLED 0x7F000002u
#define CTX_SIZE      0x2CCu        /* a CONTEXT, extended registers too */
#define REC_SIZE      80u           /* an EXCEPTION_RECORD             */
static uint32_t  g_seh_frame;       /* the last dispatch's frame       */
static int       g_seh_depth;       /* dispatches nested in it         */
static struct regs *g_cur_r;        /* the trap a handler is answering */
static int       g_regs_taken;      /* and it set the registers itself */
static void seh_service(struct regs *r, uint32_t index);

/*
 * **THE TRACE, FOR A 32-BIT PROGRAM**: every call it makes that is
 * answered nought or -1, with its first four arguments - armed when the
 * program's file name begins with what `trace=` names, the switch the
 * Win16 trace has. A program stops because a call came back nought, and
 * nothing else says which; Photoshop 3 refusing to print named no call at
 * all. Only the noughts, because every call is tens of thousands of lines
 * in a start of Photoshop and slows it past any harness's patience.
 */
static int g_w32_trace;

/* Calls that say nothing about why a program stopped, and of which a
   program makes thousands, kept out of the trace. */
static int quiet(const char *n)
{
    static const char *const q[] = {
        "EnterCriticalSection", "LeaveCriticalSection", "InitializeCriticalSection",
        "DeleteCriticalSection", "HeapAlloc", "HeapFree", "HeapReAlloc",
        "HeapSize", "TlsGetValue", "TlsSetValue", "GetLastError",
        "SetLastError", "PeekMessageA", "GetMessageA", "DispatchMessageA",
        "TranslateMessage", "DefWindowProcA", "CallWindowProcA", "GetTickCount",
        "lstrlenA", "lstrcpyA", "GlobalLock", "GlobalUnlock", "LoadStringA",
        "lstrcmpA", "lstrcmpiA", "FindNextFileA", "GetWindowLongA", "GetSubMenu",
        "GetMenuItemID", "GetMenuState", "SelectObject", "GetRgnBox",
        "GetDesktopWindow", "GetAsyncKeyState", "GetParent", "TranslateMDISysAccel",
        "TranslateAcceleratorA", "SetTextColor", "CheckMenuItem", "FreeResource", 0
    };
    int i, k;

    for (i = 0; q[i]; i++) {
        for (k = 0; q[i][k] && q[i][k] == n[k]; k++) ;
        if (!q[i][k] && !n[k]) return 1;
    }
    return 0;
}

static struct w32_mod {
    char     name[32];              /* as imported: W32DLL.DLL         */
    uint32_t at;
    struct pe_image img;
    int      dll, inited;
    int      refs;                  /* LoadLibraryA's, less FreeLibrary's */
    uint32_t deps;                  /* the modules it imports from     */
} g_mods[MAX_MODS];
static int g_nmods;
static int g_init_order[MAX_MODS], g_ninit;
#define MAX_FAILED 16
static char g_failed[MAX_FAILED][32];   /* libraries refused this run   */
static int g_nfailed;
static char g_exe_path[VFS_MAX_PATH];   /* the program's own, when on a disk */

void win32_set_path(const char *path)
{
    int i = 0;

    if (path) for (; path[i] && i < (int)sizeof(g_exe_path) - 1; i++) g_exe_path[i] = path[i];
    g_exe_path[i] = 0;
}

/*
 * A library on a disk, looked for as 3.1 looked for one: beside the
 * program, then in the Windows directory and its SYSTEM, then in
 * SYSTEM\WIN32S where Win32s kept its own. The whole file, which the
 * caller frees once it is laid out.
 */
static uint8_t *disk_library(const char *norm, uint32_t *len)
{
    char path[VFS_MAX_PATH];
    const char *sys = vfs_system_dir();
    static const char *const sub[] = { "\\", "\\SYSTEM\\", "\\SYSTEM\\WIN32S\\" };
    int d, i, n;

    for (d = -1; d < 3; d++) {
        const char *pre = d < 0 ? g_exe_path : sys;

        if (!pre || !pre[0]) continue;
        n = 0;
        for (i = 0; pre[i] && n < (int)sizeof(path) - 40; i++) path[n++] = pre[i];
        if (d < 0) {                    /* the program's own directory */
            while (n && path[n - 1] != '\\') n--;
        } else {
            for (i = 0; sub[d][i]; i++) path[n++] = sub[d][i];
        }
        for (i = 0; norm[i] && n < (int)sizeof(path) - 1; i++) path[n++] = norm[i];
        path[n] = 0;
        {
            uint8_t *b = vfs_read_all(path, 32u * 1024 * 1024, len, 1);

            if (b) { kprintf("w32: library %s from %s\n", norm, path); return b; }
        }
    }
    return 0;
}

static struct range { uint32_t at, size; int kind; } g_ranges[MAX_RANGES];
static int g_nranges;

/* ------------------------------------------------------------------ */
/* Program memory                                                     */

void *w32_mem(uint32_t addr, uint32_t n)
{
    if (!g_mem || !addr || addr > REGION || n > REGION - addr) return 0;
    return g_mem + addr;
}

const char *w32_str(uint32_t addr)
{
    uint32_t i;

    if (!g_mem || !addr || addr >= REGION) return 0;
    for (i = addr; i < REGION; i++)
        if (!g_mem[i]) return (const char *)g_mem + addr;
    return 0;
}

uint32_t w32_addr(const void *p)
{
    return (uint32_t)((const uint8_t *)p - g_mem);
}

/*
 * Room on the program's own stack, below where it last trapped, for a
 * structure the kernel rebuilds in its 32-bit shape to hand it - a
 * CREATESTRUCT, a MINMAXINFO. w32_call then builds below that, and the
 * caller puts the mark back with w32_set_esp when the call is done.
 */
uint32_t w32_esp(void) { return g_esp; }
void w32_set_esp(uint32_t esp) { g_esp = esp; }

uint32_t w32_push(uint32_t n)
{
    if (!g_esp) g_esp = REGION - 4096;
    g_esp = (g_esp - ((n + 3) & ~3u)) & ~3u;
    return g_esp;
}

uint32_t w32_kdata(uint32_t n)
{
    uint32_t at = g_kdata;

    n = (n + 3) & ~3u;
    if (n > KDATA_AT + KDATA - g_kdata) return 0;
    g_kdata += n;
    return at;
}

static int overlaps(uint32_t at, uint32_t size)
{
    int i;

    for (i = 0; i < g_nranges; i++)
        if (at < g_ranges[i].at + g_ranges[i].size
            && g_ranges[i].at < at + size)
            return 1;
    return 0;
}

static uint32_t take(uint32_t at, uint32_t size, int kind)
{
    if (g_nranges == MAX_RANGES) return 0;
    g_ranges[g_nranges].at = at;
    g_ranges[g_nranges].size = size;
    g_ranges[g_nranges].kind = kind;
    g_nranges++;
    return at;
}

/*
 * SIZE bytes of the region, at WANT when that is free and inside it,
 * else at the first 64K boundary that is: what an image and a VirtualAlloc
 * block are both given, so that the two can never overlap.
 */
uint32_t w32_reserve(uint32_t want, uint32_t size, int kind)
{
    uint32_t at, top = REGION - STACK;

    size = (size + 0xFFF) & ~0xFFFu;
    if (!size || size > top - IMAGE_AT) return 0;
    if (want && !(want & 0xFFF) && want >= IMAGE_AT && want <= top - size
        && !overlaps(want, size))
        return take(want, size, kind);
    for (at = IMAGE_AT; at <= top - size; at += 0x10000)
        if (!overlaps(at, size)) return take(at, size, kind);
    return 0;
}

/* How much of the region is not yet reserved, and how big it is: what
   GlobalMemoryStatus answers from. */
uint32_t w32_region_free(uint32_t *total)
{
    uint32_t used = 0;
    int i;

    for (i = 0; i < g_nranges; i++) used += g_ranges[i].size;
    if (total) *total = REGION;
    return used < REGION - STACK - IMAGE_AT ? REGION - STACK - IMAGE_AT - used : 0;
}

int w32_release(uint32_t at)
{
    int i, j;

    for (i = 0; i < g_nranges; i++)
        if (g_ranges[i].at == at && g_ranges[i].kind == W32_BLOCK) {
            uint32_t k;

            for (k = 0; k < g_ranges[i].size; k++) g_mem[at + k] = 0;
            for (j = i; j < g_nranges - 1; j++) g_ranges[j] = g_ranges[j + 1];
            g_nranges--;
            return 0;
        }
    return -1;
}

static void release_image(uint32_t at)
{
    int i, j;

    for (i = 0; i < g_nranges; i++)
        if (g_ranges[i].at == at && g_ranges[i].kind == W32_IMAGE) {
            uint32_t k;

            for (k = 0; k < g_ranges[i].size; k++) g_mem[at + k] = 0;
            for (j = i; j < g_nranges - 1; j++) g_ranges[j] = g_ranges[j + 1];
            g_nranges--;
            return;
        }
}

int w32_range_of(uint32_t addr, uint32_t *at, uint32_t *size)
{
    int i;

    for (i = 0; i < g_nranges; i++)
        if (addr >= g_ranges[i].at && addr - g_ranges[i].at < g_ranges[i].size) {
            *at = g_ranges[i].at;
            *size = g_ranges[i].size;
            return g_ranges[i].kind;
        }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Calls in both directions                                           */

void w32_exit(uint32_t code)
{
    g_exiting = 1;
    g_exit_code = code;
    dpmi_leave(code);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
         | (uint32_t)p[3] << 24;
}

/*
 * Call the program's EIP with N arguments, first argument first, and
 * return what it leaves in EAX. Below the stack pointer the program last
 * trapped with, or the top of its stack when it has not started.
 */
uint32_t w32_call(uint32_t eip, const uint32_t *args, int n)
{
    uint32_t esp = (g_esp ? g_esp - 64 : REGION - 16) & ~0xFu, r, outer = g_esp;
    uint16_t saved_sel[6];
    uint64_t saved_ksp, saved_rsp0;
    int i;

    /*
     * A boundary on the exception chain, so that a dispatch inside this
     * call stops at it rather than hand the exception to a handler
     * outside it - which would jump out of this call and never come
     * back to the sentinel. See seh32.S.
     */
    uint32_t chain = 0;

    if (g_seh) {
        esp -= 8;
        chain = rd32le(g_mem + TIB_AT);
        put32(g_mem + esp, chain);
        put32(g_mem + esp + 4, SEH_AT(seh32_boundary));
        put32(g_mem + TIB_AT, esp);
    }
    esp -= 4u * (uint32_t)n + 4;
    put32(g_mem + esp, g_sentinel);
    for (i = 0; i < n; i++) put32(g_mem + esp + 4 + 4u * (uint32_t)i, args[i]);

    for (i = 0; i < 6; i++) saved_sel[i] = g_dpmi_sel[i];
    saved_ksp = g_call16_sp;
    saved_rsp0 = thread_get_rsp0();
    g_level++;
    r = dpmi_enter(eip, esp);
    g_level--;
    g_call16_sp = saved_ksp;
    thread_set_rsp0(saved_rsp0);
    for (i = 0; i < 6; i++) g_dpmi_sel[i] = saved_sel[i];
    g_esp = outer;
    if (g_seh) put32(g_mem + TIB_AT, chain);
    /* ExitProcess under this call leaves through the call that made it */
    if (g_exiting && g_level > 0) dpmi_leave(g_exit_code);
    return r;
}

uint32_t w32_ut_call(uint32_t index, const uint32_t *a);
void w32_ut_end(void);

/*
 * **FS IS THE PROGRAM'S TIB AND NOTHING ON THE WAY BACK RESTORES IT.** An
 * interrupt frame carries CS and SS and the stub keeps DS and ES, and FS
 * is left alone so that a process's thread pointer survives - so when a
 * call made on the program's behalf ran 16-bit code, the 16-bit code's FS
 * came back into the 32-bit program. Photoshop 3, after calling PSUT16
 * through the universal thunk, read FS:[0] for its exception chain and
 * got the real-mode vector table's first entry. Put back as the call ends.
 */
static void fs_back(void)
{
    uint16_t fs = g_dpmi_sel[4];

    if (fs) __asm__ volatile ("movw %0, %%fs" : : "r"(fs));
}

void win32_dispatch(struct regs *r)
{
    uint32_t index = (uint32_t)r->rax, outer = g_esp;
    const struct w32_entry *e;
    const uint32_t *a;

    if (index == (uint32_t)g_w32_count) {           /* the sentinel */
        const uint32_t *eax = (const uint32_t *)w32_mem((uint32_t)r->rsp3 + 4, 4);

        dpmi_leave(eax ? *eax : 0);
    }
    if (index >= 0x7E000000u && index < 0x7E000100u) {   /* a universal thunk */
        a = (const uint32_t *)w32_mem((uint32_t)r->rsp3 + 4, 12);
        if (!a) { r->rax = 0; return; }
        g_esp = (uint32_t)r->rsp3;
        r->rax = w32_ut_call(index, a);
        g_esp = outer;
        fs_back();
        return;
    }
    if (index == SEH_CONTINUE || index == SEH_UNHANDLED) {
        seh_service(r, index);
        return;
    }
    if (index > (uint32_t)g_w32_count) {
        kprintf("w32: call to unknown entry %u from %08x\n", index,
                (uint32_t)r->rip);
        r->rax = 0;
        return;
    }
    e = &g_w32_entries[index];
    /* the arguments are above the return address the IAT call pushed */
    a = (const uint32_t *)w32_mem((uint32_t)r->rsp3 + 4,
                                  e->argbytes ? e->argbytes : 4);
    if (!a) {
        kprintf("w32: %s.%s called with its stack outside the program\n",
                e->module, e->name);
        r->rax = 0;
        return;
    }
    msg_present_due();
    g_esp = (uint32_t)r->rsp3;
    g_cur_r = r;
    g_regs_taken = 0;
    {
        uint32_t v = e->fn(a);

        if (!g_regs_taken) r->rax = v;
        /* with `tracecalls=` the calls it names, whatever they answer;
           without it every call answered nought or -1 */
        if (g_w32_trace && (g_trace_calls[0] ? trace_call_wanted(e->name)
                            : (!v || v == 0xFFFFFFFFu) && !quiet(e->name))) {
            uint32_t n = e->argbytes / 4, k;

            kprintf("w32trace: %s.%s(", e->module, e->name);
            for (k = 0; k < n && k < 4; k++) kprintf(k ? ",%x" : "%x", a[k]);
            kprintf("%s) -> %x\n", n > 4 ? ",..." : "", v);
        }
    }
    g_regs_taken = 0;
    g_cur_r = 0;
    g_esp = outer;
    fs_back();
}

/*
 * A CONTEXT out of a trap frame, and back. The layout is the published
 * i386 one; the selectors are the program's own.
 */
static void ctx_from(uint8_t *c, const struct regs *r, uint32_t eip, uint32_t esp)
{
    put32(c + 0x00, 0x10007u);              /* CONTEXT_FULL */
    put32(c + 0x8C, g_dpmi_sel[5]);         /* gs */
    put32(c + 0x90, g_dpmi_sel[4]);         /* fs */
    put32(c + 0x94, g_dpmi_sel[3]);         /* es */
    put32(c + 0x98, g_dpmi_sel[2]);         /* ds */
    put32(c + 0x9C, (uint32_t)r->rdi);
    put32(c + 0xA0, (uint32_t)r->rsi);
    put32(c + 0xA4, (uint32_t)r->rbx);
    put32(c + 0xA8, (uint32_t)r->rdx);
    put32(c + 0xAC, (uint32_t)r->rcx);
    put32(c + 0xB0, (uint32_t)r->rax);
    put32(c + 0xB4, (uint32_t)r->rbp);
    put32(c + 0xB8, eip);
    put32(c + 0xBC, g_w32_cs);
    put32(c + 0xC0, (uint32_t)r->rflags);
    put32(c + 0xC4, esp);
    put32(c + 0xC8, g_dpmi_sel[1]);         /* ss */
    put32(c + 0x1C, 0x037Fu);               /* the FPU's control word */
}

/*
 * The registers a CONTEXT names, into the trap frame - 0 when its EIP
 * or ESP is not in the program. The flags a program may set are the
 * arithmetic ones and the direction, never the interrupt or trap flag.
 */
static int ctx_to(struct regs *r, const uint8_t *c)
{
    uint32_t eip = rd32le(c + 0xB8), esp = rd32le(c + 0xC4);

    if (eip >= REGION || esp < 4 || esp > REGION) return 0;
    r->rdi = rd32le(c + 0x9C); r->rsi = rd32le(c + 0xA0);
    r->rbx = rd32le(c + 0xA4); r->rdx = rd32le(c + 0xA8);
    r->rcx = rd32le(c + 0xAC); r->rax = rd32le(c + 0xB0);
    r->rbp = rd32le(c + 0xB4);
    r->rip = eip; r->rsp3 = esp;
    r->rflags = (r->rflags & ~0xCD5ull) | (rd32le(c + 0xC0) & 0xCD5u);
    return 1;
}

/*
 * Raise an exception into the program: its record and context on its
 * own stack below BELOW, and the program resumed in seh32_dispatch with
 * the two of them on top. 0 when there is no dispatcher, no stack room,
 * or the dispatch has recursed too deep - a handler that faults each
 * time it is called would otherwise be called until the stack ran out.
 */
static int seh_raise(struct regs *r, uint32_t below, uint32_t code,
                     uint32_t flags, uint32_t addr, uint32_t n,
                     const uint32_t *info, uint32_t eip, uint32_t esp)
{
    uint32_t sp, ctx, rec, i;
    uint8_t *p;

    if (!g_seh || !g_mem) return 0;
    if (r->rip >= g_seh && r->rip < g_seh + (uint32_t)(seh32_end - seh32_start))
        return 0;                           /* the dispatcher itself */
    if (g_seh_frame && below <= g_seh_frame) g_seh_depth++;
    else g_seh_depth = 0;
    if (g_seh_depth > 16) {
        kprintf("w32: exception %08x raised inside its own dispatch, "
                "sixteen deep\n", code);
        return 0;
    }
    sp = (below - 16 - CTX_SIZE - REC_SIZE - 8) & ~15u;
    if (below > REGION || sp < REGION - STACK + 256) return 0;
    ctx = sp + 8;
    rec = ctx + CTX_SIZE;
    p = g_mem + sp;
    for (i = 0; i < 8 + CTX_SIZE + REC_SIZE; i++) p[i] = 0;
    ctx_from(g_mem + ctx, r, eip, esp);
    p = g_mem + rec;
    put32(p + 0, code);
    put32(p + 4, flags);
    put32(p + 12, addr);
    if (n > 15) n = 15;
    put32(p + 16, n);
    for (i = 0; i < n; i++) put32(p + 20 + 4 * i, info[i]);
    put32(g_mem + sp, rec);
    put32(g_mem + sp + 4, ctx);
    r->rsp3 = sp;
    r->rip = SEH_AT(seh32_dispatch);
    r->rflags &= ~0x500ull;                 /* no trap flag, DF clear */
    g_seh_frame = sp;
    return 1;
}

/*
 * What an exception nobody handled says in the log: its code, where,
 * the registers out of its context, the code there and the stack.
 */
void w32_report(uint32_t rec, uint32_t ctx)
{
    const uint8_t *e = (const uint8_t *)w32_mem(rec, REC_SIZE);
    const uint8_t *c = (const uint8_t *)w32_mem(ctx, 0xCC);
    uint32_t eip, esp;

    if (!e || !c) {
        kprintf("w32: an exception with its record outside the program\n");
        return;
    }
    eip = rd32le(c + 0xB8); esp = rd32le(c + 0xC4);
    kprintf("w32: exception %08x at %08x that nothing handled\n",
            rd32le(e), rd32le(e + 12));
    if (rd32le(e) == 0xC0000005u && rd32le(e + 16) >= 2)
        kprintf("w32: a %s of %08x in the program's terms\n",
                rd32le(e + 20) ? "write" : "read", rd32le(e + 24));
    kprintf("w32: eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x "
            "ebp=%08x esp=%08x eip=%08x\n", rd32le(c + 0xB0), rd32le(c + 0xA4),
            rd32le(c + 0xAC), rd32le(c + 0xA8), rd32le(c + 0xA0),
            rd32le(c + 0x9C), rd32le(c + 0xB4), esp, eip);
    if (eip < REGION - 16) {
        const uint8_t *k = g_mem + eip;
        kprintf("w32: code %02x %02x %02x %02x %02x %02x %02x %02x\n",
                k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7]);
    }
    if (esp >= 16 && esp < REGION - 64) {
        const uint8_t *w = g_mem + esp;
        int i;

        kprintf("w32: stack");
        for (i = 0; i < 16; i++) kprintf(" %08x", rd32le(w + 4 * i));
        kprintf("\n");
    }
}

/* The dispatcher's two calls back: ESP names [record][context]. */
static void seh_service(struct regs *r, uint32_t index)
{
    const uint32_t *pp = (const uint32_t *)w32_mem((uint32_t)r->rsp3, 8);
    const uint8_t *e, *c;
    uint32_t outer = g_esp;

    e = pp ? (const uint8_t *)w32_mem(pp[0], REC_SIZE) : 0;
    c = pp ? (const uint8_t *)w32_mem(pp[1], CTX_SIZE) : 0;
    if (!e || !c) {
        kprintf("w32: the exception dispatcher lost its record\n");
        w32_exit(0xC0000005u);
    }
    if (index == SEH_UNHANDLED) {
        g_esp = (uint32_t)r->rsp3;
        if (w32_unhandled((uint32_t)r->rsp3) != 0xFFFFFFFFu) {
            g_esp = outer;
            w32_exit(rd32le(e));
        }
        g_esp = outer;
    } else if (rd32le(e + 4) & 1) {         /* EXCEPTION_NONCONTINUABLE */
        kprintf("w32: a handler continued a noncontinuable exception\n");
        w32_report(pp[0], pp[1]);
        w32_exit(0xC0000025u);
    }
    if (!ctx_to(r, c)) {
        kprintf("w32: an exception handler resumed outside the program\n");
        w32_exit(rd32le(e));
    }
    g_seh_frame = 0;
    g_seh_depth = 0;
    fs_back();
}

/*
 * RaiseException, from inside the KERNEL32 call that asked: the context
 * is the caller's as the call will return to it, past its arguments.
 */
void w32_raise(uint32_t code, uint32_t flags, uint32_t n, const uint32_t *info)
{
    struct regs *r = g_cur_r;
    const uint32_t *ret = r ? (const uint32_t *)w32_mem((uint32_t)r->rsp3, 4) : 0;

    if (!ret || !seh_raise(r, (uint32_t)r->rsp3, code, flags & 1, *ret, n,
                           info, *ret, (uint32_t)r->rsp3 + 4 + 16)) {
        kprintf("w32: exception %08x raised with no way to dispatch it\n", code);
        w32_exit(code);
    }
    g_regs_taken = 1;
}

/*
 * RtlUnwind is seh32_unwind, in the program: the call is sent there as
 * though the program had called it directly, its return address and
 * arguments where the stub found them.
 */
void w32_unwind(void)
{
    struct regs *r = g_cur_r;

    if (!r || !g_seh) return;
    r->rip = SEH_AT(seh32_unwind);
    g_regs_taken = 1;
    g_seh_frame = 0;
    g_seh_depth = 0;
}

/*
 * A fault in the program is an exception the program may handle, as on
 * Windows: an access violation, a divide by zero, an illegal
 * instruction. Only when it cannot be dispatched is the program ended
 * here, with what the trap frame says.
 */
int win32_fault(struct regs *r)
{
    uint32_t code, info[2], n = 0, eip = (uint32_t)r->rip;

    if (!g_w32_active || (uint16_t)r->cs != g_w32_cs) return 0;
    /*
     * An INT 3 from ring 3 arrives as a general protection fault naming
     * vector 3, whose gate is the kernel's. It is a breakpoint, and as
     * on Windows NT the context's EIP is the INT 3 itself: a handler
     * that continues steps past it, or meets it again.
     */
    if (r->int_no == 13 && r->err_code == ((3u << 3) | 2u)
        && eip < REGION && g_mem[eip] == 0xCC) {
        code = 0x80000003u;
        goto raise;
    }
    if (r->int_no == 3) eip--;
    switch (r->int_no) {
    case 0:  code = 0xC0000094u; break;     /* integer divide by zero */
    case 1:  code = 0x80000004u; break;     /* single step */
    case 3:  code = 0x80000003u; break;     /* breakpoint */
    case 4:  code = 0xC0000095u; break;     /* integer overflow */
    case 5:  code = 0xC000008Cu; break;     /* array bounds exceeded */
    case 6:  code = 0xC000001Du; break;     /* illegal instruction */
    case 16: code = 0xC0000090u; break;     /* floating point */
    case 17: code = 0x80000002u; break;     /* misalignment */
    default:
        code = 0xC0000005u;                 /* an access violation */
        info[0] = 0; info[1] = 0xFFFFFFFFu; n = 2;
        if (r->int_no == 14) {
            uint64_t cr2;

            __asm__ volatile ("movq %%cr2, %0" : "=r"(cr2));
            info[0] = (r->err_code & 2) ? 1 : 0;
            info[1] = (uint32_t)(cr2 - (uint64_t)g_mem);
        }
        break;
    }
raise:
    if (seh_raise(r, (uint32_t)r->rsp3, code, 0, eip, n, info, eip,
                  (uint32_t)r->rsp3))
        return 1;

    kprintf("w32: FAULT in 32-bit code: exception %u (error %x) at %08x, "
            "the program is ended\n", (uint32_t)r->int_no,
            (uint32_t)r->err_code, (uint32_t)r->rip);
    kprintf("w32: eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x "
            "ebp=%08x esp=%08x\n", (uint32_t)r->rax, (uint32_t)r->rbx,
            (uint32_t)r->rcx, (uint32_t)r->rdx, (uint32_t)r->rsi,
            (uint32_t)r->rdi, (uint32_t)r->rbp, (uint32_t)r->rsp3);
    if (n) kprintf("w32: the address was %08x in the program's terms\n", info[1]);
    if (g_mem && r->rip < REGION - 16) {
        const uint8_t *c = g_mem + r->rip;
        kprintf("w32: code %02x %02x %02x %02x %02x %02x %02x %02x\n",
                c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7]);
    }
    w32_exit(code);
}

/* ------------------------------------------------------------------ */
/* Modules                                                            */

static char upper(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* A library name with its extension, upper case: W32DLL -> W32DLL.DLL. */
static void norm_name(const char *in, char *out, int max)
{
    int i, dot = 0;

    for (i = 0; in[i] && i < max - 5; i++) {
        out[i] = upper(in[i]);
        if (in[i] == '.') dot = 1;
        if (in[i] == '\\' || in[i] == '/' || in[i] == ':') dot = 0;
    }
    out[i] = 0;
    if (!dot) { out[i++] = '.'; out[i++] = 'D'; out[i++] = 'L'; out[i++] = 'L'; out[i] = 0; }
}

static int same_name(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Whether a library is one this kernel is, KERNEL32 and the rest: a
   module some spec file names. */
static int ours(const char *dll)
{
    int i;

    for (i = 0; i < g_w32_count; i++) {
        const char *m = g_w32_entries[i].module, *d = dll;

        while (*m && upper(*d) == *m) { m++; d++; }
        if (!*m && (!*d || *d == '.')) return 1;
    }
    return 0;
}

/* A library refused - missing, not Win32, or an import short - is not
   looked for again this run: a module imports dozens of calls from one,
   and each would read and lay out the file again. */
static void refused(const char *norm)
{
    int i;

    if (g_nfailed == MAX_FAILED) return;
    for (i = 0; i < 31 && norm[i]; i++) g_failed[g_nfailed][i] = norm[i];
    g_failed[g_nfailed++][i] = 0;
}

static int find_mod(const char *norm)
{
    int i;

    for (i = 0; i < g_nmods; i++)
        if (same_name(g_mods[i].name, norm)) return i;
    return -1;
}

static int resolve(void *ctx, const char *dll, const char *name,
                   uint32_t ordinal, uint32_t *addr);

/*
 * A library: its image found, laid out, its imports resolved - which may
 * load others first - and its place in the order DllMain is called in
 * taken after theirs. Index into g_mods, or -1.
 */
static int load_mod(const char *dll)
{
    char norm[32], low[32];
    const uint8_t *file;
    uint8_t *owned = 0;
    uint32_t len, at;
    struct w32_mod *m;
    int i, k, r, slot;

    /* A name with a path in it is that file and nowhere else, and is known
       afterwards by its base name: Photoshop loads each of its plug-ins as
       C:\PS3\PLUGINS\TWIRL8B.8BF. */
    {
        const char *base = dll;

        for (i = 0; dll[i]; i++)
            if (dll[i] == '\\' || dll[i] == '/' || dll[i] == ':') base = dll + i + 1;
        norm_name(base, norm, sizeof(norm));
        k = find_mod(norm);
        if (k >= 0) return k;
        for (i = 0; i < g_nfailed; i++) if (same_name(g_failed[i], norm)) return -1;
        for (slot = 1; slot < g_nmods; slot++)
            if (!g_mods[slot].at && !g_mods[slot].name[0]) break;
        if (slot == MAX_MODS) { kprintf("w32: too many libraries\n"); return -1; }
        if (base != dll) {
            file = owned = vfs_read_all(dll, 32u * 1024 * 1024, &len, 1);
            if (!file) { kprintf("w32: no library %s\n", dll); return -1; }
            goto found;
        }
    }

    for (i = 0; norm[i]; i++) low[i] = lower(norm[i]);
    low[i] = 0;
    file = mod_image(low, &len);
    if (!file) file = owned = disk_library(norm, &len);
    if (!file) { kprintf("w32: no library %s here\n", norm); refused(norm); return -1; }

found:
    m = &g_mods[slot];
    if (pe_probe(file, len, &m->img) != 0 || !m->img.dll) {
        kprintf("w32: %s is not a Win32 library\n", norm);
        if (owned) kfree(owned);
        return -1;
    }
    at = w32_reserve(m->img.base, m->img.size, W32_IMAGE);
    r = at ? pe_load(file, len, &m->img, g_mem, REGION - STACK, at) : -1;
    if (owned) kfree(owned);
    if (r != 0) {
        kprintf("w32: %s could not be laid out: %s\n", norm,
                at ? pe_error() : "no room in the address space");
        return -1;
    }
    for (i = 0; i < 31 && norm[i]; i++) m->name[i] = norm[i];
    m->name[i] = 0;
    m->at = at;
    m->dll = 1;
    m->inited = 0;
    m->refs = 0;
    m->deps = 0;
    k = slot;
    if (slot == g_nmods) g_nmods++;
    kprintf("w32: library %s at %08x (asked %08x), %u bytes\n", norm, at,
            m->img.base, m->img.size);
    /* a library with an import missing would call through a slot left
       as the file had it, so it is refused, as Windows refused one */
    r = pe_imports(g_mem, REGION, at, &g_mods[k].img, resolve, &k);
    if (r != 0) {
        kprintf("w32: %s not loaded: %s\n", norm,
                r < 0 ? pe_error() : "imports this kernel does not have");
        release_image(at);
        g_mods[k].name[0] = 0;
        g_mods[k].at = 0;
        refused(norm);
        return -1;
    }
    g_init_order[g_ninit++] = k;
    return k;
}

static int resolve(void *ctx, const char *dll, const char *name,
                   uint32_t ordinal, uint32_t *addr)
{
    int i;
    uint32_t rva;

    if (ours(dll)) {
        if (name)
            for (i = 0; i < g_w32_count; i++) {
                const char *m = g_w32_entries[i].module, *d = dll;

                while (*m && upper(*d) == *m) { m++; d++; }
                if (*m || (*d && *d != '.')) continue;
                if (same_name(name, g_w32_entries[i].name)) {
                    *addr = THUNK_AT + (uint32_t)i * STUB;
                    return 0;
                }
            }
    } else {
        i = load_mod(dll);
        if (i >= 0 && ctx) g_mods[*(int *)ctx].deps |= 1u << i;
        if (i >= 0 && pe_export(g_mem, g_mods[i].at, &g_mods[i].img, name,
                                ordinal, &rva) == 0) {
            *addr = g_mods[i].at + rva;
            return 0;
        }
    }
    if (g_missing++ < 40) {
        if (name) kprintf("w32:   missing %s!%s\n", dll, name);
        else      kprintf("w32:   missing %s ordinal %u\n", dll, ordinal);
    }
    return -1;
}

/* What a module handle is: an image's base, or one of these for a
   library the kernel is, which nothing dereferences. */
#define OUR_HMOD 0x00030000u

/*
 * **A CLASS BELONGS TO THE MODULE THAT REGISTERED IT**, in Win32s as in
 * 3.1, so USER is told which 32-bit module a class, a window or a dialog
 * is: a word that no Win16 instance can be - those are selectors ending
 * in 7 or F, and this is even. Photoshop 3 registers a "Slider" class
 * and so does Filter Factory, a plug-in of another vendor's, and with
 * no owner on either the plug-in's was refused and it did nothing.
 */
#define MOD_WORD 0xFE00u

WORD w32_module_word(uint32_t hmod)
{
    int k;

    for (k = 0; hmod && k < g_nmods; k++)
        if (g_mods[k].at == hmod) return (WORD)(MOD_WORD | (unsigned)k << 1);
    return 0;
}

uint32_t w32_module_of_word(WORD w)
{
    unsigned k = (w & ~MOD_WORD) >> 1;

    if ((w & 0xFF01) != MOD_WORD || k >= (unsigned)g_nmods) return 0;
    return g_mods[k].at;
}

uint32_t w32_module_handle(const char *name)
{
    char norm[32];
    int i;

    if (!name) return g_nmods ? g_mods[0].at : 0;
    norm_name(name, norm, sizeof(norm));
    i = find_mod(norm);
    if (i >= 0) return g_mods[i].at;
    /* a library this kernel is: the index of its first entry point */
    for (i = 0; i < g_w32_count; i++) {
        const char *m = g_w32_entries[i].module, *d = norm;

        while (*m && *d == *m) { m++; d++; }
        if (!*m && (!*d || *d == '.')) return OUR_HMOD + (uint32_t)i;
    }
    return 0;
}

uint32_t w32_load_library(const char *name)
{
    int i, k;

    if (ours(name)) return w32_module_handle(name);
    k = load_mod(name);
    if (k < 0) return 0;
    if (k) g_mods[k].refs++;
    for (i = 0; i < g_ninit; i++) {
        int m = g_init_order[i];

        if (!g_mods[m].inited && g_mods[m].img.entry) {
            uint32_t args[3] = { g_mods[m].at, 1, 0 };     /* PROCESS_ATTACH */

            g_mods[m].inited = 1;
            if (!w32_call(g_mods[m].at + g_mods[m].img.entry, args, 3))
                kprintf("w32: %s's DllMain refused\n", g_mods[m].name);
        }
    }
    return g_mods[k].at;
}

/*
 * A library nothing holds any more: no LoadLibraryA left uncounted and no
 * live module importing from it. Its DllMain is told, its memory given
 * back and its slot freed, and then whatever it imported is asked the
 * same question. Photoshop loads each of its forty-four plug-ins to read
 * what it is and frees it again, so a FreeLibrary that did nothing would
 * run out of slots and address space long before the last of them.
 */
static void try_unload(int k)
{
    struct w32_mod *m = &g_mods[k];
    uint32_t deps;
    int i, j;

    if (k <= 0 || !m->at || m->refs > 0) return;
    for (i = 0; i < g_nmods; i++)
        if (i != k && g_mods[i].at && (g_mods[i].deps & (1u << k))) return;
    if (m->inited && m->img.entry && !g_exiting) {
        uint32_t args[3] = { m->at, 0, 0 };                /* PROCESS_DETACH */

        m->inited = 0;
        w32_call(m->at + m->img.entry, args, 3);
    }
    for (i = 0; i < g_ninit; i++)
        if (g_init_order[i] == k) {
            for (j = i; j < g_ninit - 1; j++) g_init_order[j] = g_init_order[j + 1];
            g_ninit--;
            break;
        }
    kprintf("w32: library %s unloaded\n", m->name);
    w32_library_classes_gone(m->at, m->at + m->img.size);
    release_image(m->at);
    deps = m->deps;
    m->at = 0;
    m->name[0] = 0;
    m->deps = 0;
    for (i = 0; i < MAX_MODS; i++)
        if (deps & (1u << i)) try_unload(i);
}

/* The highest address a program's own memory reaches, its stack below. */
uint32_t w32_region_top(void) { return REGION - STACK; }

int w32_free_library(uint32_t hmod)
{
    int i;

    if (hmod >= OUR_HMOD && hmod < OUR_HMOD + (uint32_t)g_w32_count) return 1;
    for (i = 1; i < g_nmods; i++)
        if (g_mods[i].at && g_mods[i].at == hmod) {
            if (g_mods[i].refs > 0) g_mods[i].refs--;
            try_unload(i);
            return 1;
        }
    return 0;
}

uint32_t w32_proc_address(uint32_t hmod, const char *name, uint32_t ordinal)
{
    uint32_t rva;
    int i;

    if (hmod >= OUR_HMOD && hmod < OUR_HMOD + (uint32_t)g_w32_count) {
        const char *mod = g_w32_entries[hmod - OUR_HMOD].module;

        if (!name) return 0;
        for (i = 0; i < g_w32_count; i++)
            if (same_name(g_w32_entries[i].module, mod)
                && same_name(g_w32_entries[i].name, name))
                return THUNK_AT + (uint32_t)i * STUB;
        return 0;
    }
    for (i = 0; i < g_nmods; i++)
        if (g_mods[i].at == hmod
            && pe_export(g_mem, hmod, &g_mods[i].img, name, ordinal, &rva) == 0)
            return hmod + rva;
    return 0;
}

/* A module's image, and where it is, for its resources - the program's
   own for a handle of nought. */
const struct pe_image *w32_module_image(uint32_t hmod, uint32_t *at)
{
    int i;

    if (!hmod && g_nmods) { *at = g_mods[0].at; return &g_mods[0].img; }
    for (i = 0; i < g_nmods; i++)
        if (g_mods[i].at == hmod) { *at = g_mods[i].at; return &g_mods[i].img; }
    return 0;
}

uint8_t *w32_base(void) { return g_mem; }

const char *w32_module_name(uint32_t hmod)
{
    int i;

    if ((!hmod || hmod == g_mods[0].at) && g_exe_path[0]) return g_exe_path;
    if (!hmod && g_nmods) return g_mods[0].name;
    for (i = 0; i < g_nmods; i++)
        if (g_mods[i].at == hmod) return g_mods[i].name;
    if (hmod >= OUR_HMOD && hmod < OUR_HMOD + (uint32_t)g_w32_count)
        return g_w32_entries[hmod - OUR_HMOD].module;
    return 0;
}

static void build_stubs(void)
{
    int i;
    uint8_t *s;

    for (i = 0; i < g_w32_count; i++) {
        s = g_mem + THUNK_AT + (uint32_t)i * STUB;
        s[0] = 0xB8; put32(s + 1, (uint32_t)i);         /* mov eax, i */
        s[5] = 0xCD; s[6] = 0x30;                       /* int 30h    */
        if (g_w32_entries[i].argbytes) {
            s[7] = 0xC2;                                /* ret N      */
            s[8] = (uint8_t)g_w32_entries[i].argbytes;
            s[9] = 0;
        } else s[7] = 0xC3;                             /* ret        */
    }
    /*
     * The sentinel: whatever the kernel called returns here, its answer
     * in EAX, pushed twice so that it sits where a handler reads its
     * first argument, above where a return address would be.
     */
    g_sentinel = THUNK_AT + (uint32_t)g_w32_count * STUB;
    s = g_mem + g_sentinel;
    s[0] = 0x50; s[1] = 0x50;                           /* push eax x2 */
    s[2] = 0xB8; put32(s + 3, (uint32_t)g_w32_count);
    s[7] = 0xCD; s[8] = 0x30;
    s[9] = 0xF4;                                        /* never here  */
}

int win32_is_pe(const uint8_t *file, uint32_t len)
{
    struct pe_image img;

    return pe_probe(file, len, &img) != -1;
}

/* The program's own name and command line, handed back by KERNEL32. */
static char g_cmdline[256];
const char *w32_cmdline(void) { return g_cmdline; }

int win32_run(const uint8_t *file, uint32_t len, const char *name,
              const char *args, uint32_t *code)
{
    struct w32_mod *exe = &g_mods[0];
    uint8_t *raw;
    uint32_t at;
    uint16_t ds = 0, fs = 0;
    int r, i, n;

    r = pe_probe(file, len, &exe->img);
    if (r == -1) return -1;
    if (r) { kprintf("w32: %s: %s\n", name, pe_error()); return -2; }
    if (exe->img.dll) { kprintf("w32: %s is a library, not a program\n", name); return -2; }
    {
        const char *b = name;
        int k;

        for (k = 0; name[k]; k++) if (name[k] == '\\' || name[k] == ':') b = name + k + 1;
        g_w32_trace = 0;
        if (g_trace_module[0]) {
            for (k = 0; g_trace_module[k] && b[k]; k++)
                if ((g_trace_module[k] | 0x20) != (b[k] | 0x20)) break;
            g_w32_trace = !g_trace_module[k];
        }
    }
    if (g_w32_active || g_dpmi_active) {
        kprintf("w32: %s: another 32-bit program is running\n", name);
        return -2;
    }
    if ((THUNK_AT + (uint32_t)(g_w32_count + 1) * STUB) > KDATA_AT) {
        kprintf("w32: too many entry points for the stub area\n");
        return -2;
    }

    raw = (uint8_t *)kalloc_low(REGION + 4096);
    if (!raw) { kprintf("w32: %s: no memory for its address space\n", name); return -2; }
    g_mem = (uint8_t *)(((uint64_t)raw + 4095) & ~4095ull);
    g_base = (uint32_t)(uint64_t)g_mem;
    /* All of it, stack included: a program is owed fresh memory, and the
       region is very likely the last run's - which is how a moved image
       with its relocations left out still read right, from the previous
       image's stale copy, until this was the whole region. */
    for (i = 0; i < (int)REGION; i++) g_mem[i] = 0;
    g_nranges = 0; g_nmods = 1; g_ninit = 0; g_kdata = KDATA_AT;
    g_mods[0].deps = 0; g_mods[0].refs = 0; g_nfailed = 0;
    g_level = 0; g_exiting = 0; g_esp = 0; g_missing = 0;

    r = -2;
    g_w32_cs = ldt_alloc32(g_base, REGION, 1);
    ds = ldt_alloc32(g_base, REGION, 0);
    fs = ldt_alloc32(g_base + TIB_AT, 0x1000 - TIB_AT, 0);
    if (!g_w32_cs || !ds || !fs) {
        kprintf("w32: %s: no descriptors\n", name);
        goto done;
    }

    at = w32_reserve(g_relocate ? 0 : exe->img.base, exe->img.size, W32_IMAGE);
    if (g_relocate && at == exe->img.base)   /* the boot check: not there */
        at = w32_reserve(0, exe->img.size, W32_IMAGE);
    if (!at || pe_load(file, len, &exe->img, g_mem, REGION - STACK, at) != 0) {
        kprintf("w32: %s: %s\n", name, at ? pe_error() : "no room for it");
        goto done;
    }
    exe->at = at;
    exe->dll = 0;
    for (i = 0, n = 0; name[i] && n < 31; i++) exe->name[n++] = upper(name[i]);
    exe->name[n] = 0;
    for (i = 0, n = 0; name[i] && n < (int)sizeof(g_cmdline) - 2; i++)
        g_cmdline[n++] = name[i];
    if (args && *args) {
        g_cmdline[n++] = ' ';
        for (i = 0; args[i] && n < (int)sizeof(g_cmdline) - 1; i++)
            g_cmdline[n++] = args[i];
    }
    g_cmdline[n] = 0;

    build_stubs();
    {
        uint32_t len = (uint32_t)(seh32_end - seh32_start);

        g_seh = w32_kdata(len);
        for (i = 0; g_seh && i < (int)len; i++) g_mem[g_seh + i] = seh32_start[i];
    }
    g_seh_frame = 0; g_seh_depth = 0;
    w32_kernel_start();
    g_w32_active = 1;               /* DllMain runs before the program */
    for (i = 0; i < 6; i++) g_dpmi_sel[i] = 0;
    g_dpmi_sel[0] = g_w32_cs;
    g_dpmi_sel[1] = ds;
    g_dpmi_sel[2] = ds;
    g_dpmi_sel[3] = ds;
    g_dpmi_sel[4] = fs;

    { int me = 0; i = pe_imports(g_mem, REGION, at, &exe->img, resolve, &me); }
    if (i < 0) { kprintf("w32: %s: %s\n", name, pe_error()); goto done; }
    if (i || g_missing) {
        kprintf("w32: %s not run: %d imports this kernel does not have\n",
                name, g_missing);
        goto done;
    }

    /* the thread information block: no exception handler, the stack's
       extent, and itself */
    put32(g_mem + TIB_AT + 0x00, 0xFFFFFFFFu);
    put32(g_mem + TIB_AT + 0x04, REGION);
    put32(g_mem + TIB_AT + 0x08, REGION - STACK);
    put32(g_mem + TIB_AT + 0x18, TIB_AT);

    kprintf("w32: %s: image at %08x (asked %08x), %u bytes, entry %08x, "
            "subsystem %u, region at %08x\n", name, at, exe->img.base,
            exe->img.size, at + exe->img.entry, (uint32_t)exe->img.subsystem,
            g_base);

    /* each library's DllMain, the ones it imports from first */
    for (i = 0; i < g_ninit && !g_exiting; i++) {
        struct w32_mod *m = &g_mods[g_init_order[i]];
        uint32_t a[3];

        if (!m->img.entry) continue;
        a[0] = m->at; a[1] = 1; a[2] = 0;           /* DLL_PROCESS_ATTACH */
        m->inited = 1;
        if (!w32_call(m->at + m->img.entry, a, 3) && !g_exiting) {
            kprintf("w32: %s not run: %s's DllMain refused\n", name, m->name);
            goto done;
        }
    }

    if (!g_exiting) *code = w32_call(at + exe->img.entry, 0, 0);
    if (g_exiting) *code = g_exit_code;
    __asm__ volatile ("sti");
    kprintf("w32: %s ended, code %08x\n", name, *code);
    r = 0;

done:
    g_w32_active = 0;
    g_seh = 0;
    w32_kernel_end();
    w32_ut_end();
    if (g_w32_cs) ldt_free(g_w32_cs);
    if (ds) ldt_free(ds);
    if (fs) ldt_free(fs);
    g_w32_cs = 0;
    vm_revoke_user((uint64_t)g_base, REGION);
    kfree(raw);
    g_mem = 0;
    return r;
}

/*
 * The self-test boot's two Win32 programs. A quit is posted first, as for
 * every Win16 boot module, so a MessageBoxA answers IDCANCEL rather than
 * waiting for somebody; and what each answers is checked against what it
 * can only get right if the whole path worked:
 *
 *   HELLO32.EXE  no C runtime: three USER32 calls and ExitProcess. See
 *                src/win32/hello32.c.
 *   W32CRT.EXE   Open Watcom's own C runtime starting over KERNEL32, and
 *                a library of ours imported, relocated and initialised.
 *                See src/win32/w32crt.c.
 *   W32WIN.EXE   a window of a 32-bit class: its procedure called with
 *                messages translated, painting, a message loop, and an
 *                MDI workspace subclassed the way Photoshop 3's is. See
 *                src/win32/w32win.c.
 *   W32SEH.EXE   structured exceptions: faults, RaiseException, two
 *                handlers in order, RtlUnwind, the top-level filter, and
 *                the boundary round a call the kernel makes into the
 *                program, with the program's own records on FS:0. See
 *                src/win32/w32seh.c.
 *   W32PLUG.EXE  what Photoshop's plug-ins needed: a library freed and
 *                loaded again, its own resources enumerated and found, a
 *                Win32 version block, named file mapping. See
 *                src/win32/w32plug.c.
 *   W32MSV.EXE   the C runtimes Photoshop's disc ships, when a builder
 *                has put them in build/: each loaded and its sprintf
 *                called. See src/win32/w32msv.c.
 *
 * Each is run twice: at the base it asks for, and then a megabyte away
 * with its base relocations applied, because a linker's default base
 * always fits here and the relocation path would otherwise never run.
 */
static uint32_t boot_run(const uint8_t *file, uint32_t len, const char *name)
{
    uint32_t code = 0;
    int tid, told, r;

    tid = task_alloc(name);
    told = task_set(tid);
    PostQuitMessage(0x5A);
    r = win32_run(file, len, name, "-t", &code);
    msgq_clear_quit();
    win_task_ended(tid);
    task_set(told);
    task_free(tid);
    return r ? 0xFFFFFFFFu : code;
}

void win32_boot_check(const uint8_t *file, uint32_t len, const char *name)
{
    uint32_t want, at_base, moved;
    extern unsigned short W16GetSystemMetrics(int);

    if (same_name(name, "hello32.exe"))
        want = 2u | 0xF00u | (uint32_t)W16GetSystemMetrics(0) << 16;
    else if (same_name(name, "w32crt.exe"))
        want = w32crt_expected();
    else if (same_name(name, "w32win.exe"))
        want = 0x3FFF;
    else if (same_name(name, "w32seh.exe"))
        want = 0x3FF;
    else if (same_name(name, "w32plug.exe"))
        want = 0x7FFFF;
    else if (same_name(name, "w32msv.exe"))
        want = (mod_image("msvcrt10.dll", 0) ? 3u : 0) | (mod_image("crtdll.dll", 0) ? 12u : 0);
    else {
        kprintf("w32: %s is not one of the boot checks, not run\n", name);
        return;
    }
    at_base = boot_run(file, len, name);
    g_relocate = 1;
    moved = boot_run(file, len, name);
    g_relocate = 0;
    if (at_base == want && moved == want) kprintf("w32: %s OK\n", name);
    else kprintf("w32: %s WRONG, returned %08x at its base and %08x moved, "
                 "where %08x was due\n", name, at_base, moved, want);
}
