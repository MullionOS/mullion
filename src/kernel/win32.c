/*
 * win32.c - Win32s: a 32-bit Windows program, loaded and run (stage 1).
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
 * address 0 is its first byte - dpmi.c's arrangement exactly. The image
 * goes at the base it asks for when that fits, which for a linker's
 * default 0x400000 it always does, and at IMAGE_AT with its relocations
 * applied when not. Below it:
 *
 *     0x0000    nothing; a null pointer reads zeros rather than faulting,
 *               which is the one thing this does not copy from Windows
 *     0x0800    the thread information block FS names
 *     0x1000    a stub per entry point in thunk32_gen.c, and the return
 *               stub the program's entry point returns into
 *     ...       the image
 *     top       the stack, STACK bytes, growing down from the region's end
 *
 * A CALL is a stub of three instructions, built here for every entry in
 * the table: `mov eax, index` / `int 30h` / `ret N`. Vector 30h is a DPL 3
 * gate already, Win16's; the dispatcher is told this is a 32-bit call by
 * the code selector, which is ours. The arguments are where stdcall left
 * them, above the return address, and `ret N` cleans them - generated from
 * the spec, never typed, which is decision 6 one bitness along.
 *
 * Stage 1 is the loader and that path; KERNEL32's core is stage 2 and
 * USER32 and GDI32 at large stage 3. See CLAUDE.md, milestone 36.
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

#define REGION    (16u * 1024 * 1024)
#define STACK     (1u * 1024 * 1024)
#define TIB_AT    0x0800u
#define THUNK_AT  0x1000u
#define STUB      16u               /* bytes a stub takes              */
#define IMAGE_AT  0x400000u         /* where an image that cannot go at
                                       its own base goes instead      */

extern uint64_t g_call16_sp;

uint8_t  g_w32_active;
uint16_t g_w32_cs;

static uint8_t  *g_mem;             /* the region, program address 0   */
static int       g_relocate;        /* the boot check: load it elsewhere */
static uint32_t  g_ret_stub;        /* the entry point returns here    */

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

void w32_exit(uint32_t code)
{
    dpmi_leave(code);
}

void win32_dispatch(struct regs *r)
{
    uint32_t index = (uint32_t)r->rax;
    const struct w32_entry *e;
    const uint32_t *a;

    if (index >= (uint32_t)g_w32_count) {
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
    r->rax = e->fn(a);
}

int win32_fault(struct regs *r)
{
    if (!g_w32_active || (uint16_t)r->cs != g_w32_cs) return 0;
    kprintf("w32: FAULT in 32-bit code: exception %u (error %x) at %08x, "
            "the program is ended\n", (uint32_t)r->int_no,
            (uint32_t)r->err_code, (uint32_t)r->rip);
    kprintf("w32: eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x "
            "ebp=%08x esp=%08x\n", (uint32_t)r->rax, (uint32_t)r->rbx,
            (uint32_t)r->rcx, (uint32_t)r->rdx, (uint32_t)r->rsi,
            (uint32_t)r->rdi, (uint32_t)r->rbp, (uint32_t)r->rsp3);
    w32_exit(0xC0000005u);              /* an access violation's code */
}

/* An import's library name without its extension, compared with a spec's
   module name regardless of case. */
static int same_module(const char *dll, const char *mod)
{
    int i;

    for (i = 0; mod[i]; i++) {
        char c = dll[i];

        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c != mod[i]) return 0;
    }
    return !dll[i] || dll[i] == '.';
}

static int same_name(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int g_missing;

static int resolve(void *ctx, const char *dll, const char *name,
                   uint32_t ordinal, uint32_t *addr)
{
    int i;

    (void)ctx;
    if (name)
        for (i = 0; i < g_w32_count; i++)
            if (same_module(dll, g_w32_entries[i].module)
                && same_name(name, g_w32_entries[i].name)) {
                *addr = THUNK_AT + (uint32_t)i * STUB;
                return 0;
            }
    if (g_missing++ < 40) {
        if (name) kprintf("w32:   missing %s!%s\n", dll, name);
        else      kprintf("w32:   missing %s ordinal %u\n", dll, ordinal);
    }
    return -1;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void build_stubs(void)
{
    int i, exit_index = -1;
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
        if (same_name(g_w32_entries[i].name, "ExitProcess")) exit_index = i;
    }
    /*
     * The entry point returns here, its exit code in EAX: pushed twice so
     * that it sits where ExitProcess reads its argument, above where a
     * return address would be.
     */
    g_ret_stub = THUNK_AT + (uint32_t)g_w32_count * STUB;
    s = g_mem + g_ret_stub;
    s[0] = 0x50; s[1] = 0x50;                           /* push eax x2 */
    s[2] = 0xB8; put32(s + 3, (uint32_t)exit_index);
    s[7] = 0xCD; s[8] = 0x30;
    s[9] = 0xF4;                                        /* never here  */
}

int win32_is_pe(const uint8_t *file, uint32_t len)
{
    struct pe_image img;

    return pe_probe(file, len, &img) != -1;
}

int win32_run(const uint8_t *file, uint32_t len, const char *name,
              uint32_t *code)
{
    struct pe_image img;
    uint8_t *raw;
    uint32_t base, at, esp, missing;
    uint16_t ds, fs;
    uint16_t saved_sel[6];
    uint64_t saved_ksp, saved_rsp0;
    int r, i;

    r = pe_probe(file, len, &img);
    if (r == -1) return -1;
    if (r) { kprintf("w32: %s: %s\n", name, pe_error()); return -2; }
    if (img.dll) { kprintf("w32: %s is a library, not a program\n", name); return -2; }
    if (g_w32_active || g_dpmi_active) {
        kprintf("w32: %s: another 32-bit program is running\n", name);
        return -2;
    }
    if ((THUNK_AT + (uint32_t)(g_w32_count + 1) * STUB) > IMAGE_AT) {
        kprintf("w32: too many entry points for the stub area\n");
        return -2;
    }

    raw = (uint8_t *)kalloc_low(REGION + 4096);
    if (!raw) { kprintf("w32: %s: no memory for its address space\n", name); return -2; }
    g_mem = (uint8_t *)(((uint64_t)raw + 4095) & ~4095ull);
    base = (uint32_t)(uint64_t)g_mem;
    /* All of it, stack included: a program is owed fresh memory, and the
       region is very likely the last run's - which is how a moved image
       with its relocations left out still read right, from the previous
       image's stale copy, until this was the whole region. */
    for (i = 0; i < (int)REGION; i++) g_mem[i] = 0;

    at = img.base;
    if (at < IMAGE_AT || at > REGION - STACK || img.size > REGION - STACK - at)
        at = IMAGE_AT;
    if (g_relocate) at = (at == IMAGE_AT ? IMAGE_AT + 0x100000u : IMAGE_AT);
    r = -2;
    g_w32_cs = ldt_alloc32(base, REGION, 1);
    ds = ldt_alloc32(base, REGION, 0);
    fs = ldt_alloc32(base + TIB_AT, 0x1000 - TIB_AT, 0);
    if (!g_w32_cs || !ds || !fs) {
        kprintf("w32: %s: no descriptors\n", name);
        goto done;
    }
    if (pe_load(file, len, &img, g_mem, REGION - STACK, at) != 0) {
        kprintf("w32: %s: %s\n", name, pe_error());
        goto done;
    }
    build_stubs();
    g_missing = 0;
    i = pe_imports(g_mem, REGION, at, &img, resolve, 0);
    if (i < 0) { kprintf("w32: %s: %s\n", name, pe_error()); goto done; }
    missing = (uint32_t)i;
    if (missing) {
        kprintf("w32: %s not run: %u imports this kernel does not have\n",
                name, missing);
        goto done;
    }

    /* the thread information block: no exception handler, the stack's
       extent, and itself */
    put32(g_mem + TIB_AT + 0x00, 0xFFFFFFFFu);
    put32(g_mem + TIB_AT + 0x04, REGION);
    put32(g_mem + TIB_AT + 0x08, REGION - STACK);
    put32(g_mem + TIB_AT + 0x18, TIB_AT);

    esp = REGION - 16;
    put32(g_mem + esp, g_ret_stub);     /* the entry point returns here */

    kprintf("w32: %s: image at %08x (asked %08x), %u bytes, entry %08x, "
            "subsystem %u, region at %08x\n", name, at, img.base, img.size,
            at + img.entry, (uint32_t)img.subsystem, base);

    for (i = 0; i < 6; i++) saved_sel[i] = g_dpmi_sel[i];
    g_dpmi_sel[0] = g_w32_cs;
    g_dpmi_sel[1] = ds;
    g_dpmi_sel[2] = ds;
    g_dpmi_sel[3] = ds;
    g_dpmi_sel[4] = fs;
    g_dpmi_sel[5] = 0;
    saved_ksp = g_call16_sp;
    saved_rsp0 = thread_get_rsp0();
    g_w32_active = 1;
    *code = dpmi_enter(at + img.entry, esp);
    g_w32_active = 0;
    g_call16_sp = saved_ksp;
    thread_set_rsp0(saved_rsp0);
    for (i = 0; i < 6; i++) g_dpmi_sel[i] = saved_sel[i];
    __asm__ volatile ("sti");
    kprintf("w32: %s ended, code %08x\n", name, *code);
    r = 0;

done:
    if (g_w32_cs) ldt_free(g_w32_cs);
    if (ds) ldt_free(ds);
    if (fs) ldt_free(fs);
    g_w32_cs = 0;
    vm_revoke_user((uint64_t)base, REGION);
    kfree(raw);
    g_mem = 0;
    return r;
}

/*
 * HELLO32.EXE, at a self-test boot. A quit is posted first, as for every
 * Win16 boot module, so its MessageBoxA answers IDCANCEL rather than
 * waiting for somebody; and the rest of its exit code is checked against
 * what it can only get right if a pointer crossed both ways and the
 * screen it was told about is this one. See src/win32/hello32.c.
 *
 * And it is run twice: at the base it asks for, and then a megabyte away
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
    r = win32_run(file, len, name, &code);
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

    want = 2u | 0xF00u | (uint32_t)W16GetSystemMetrics(0) << 16;
    at_base = boot_run(file, len, name);
    g_relocate = 1;
    moved = boot_run(file, len, name);
    g_relocate = 0;
    if (at_base == want && moved == want) kprintf("w32: %s OK\n", name);
    else kprintf("w32: %s WRONG, returned %08x at its base and %08x moved, "
                 "where %08x was due\n", name, at_base, moved, want);
}
