#ifndef WIN311_WIN32_H
#define WIN311_WIN32_H

/*
 * win32.h - Win32s: a 32-bit Windows program, loaded and run.
 *
 * Being Win32s rather than loading it, as this kernel is MCI's drivers and
 * ATM: a PE image laid out in a region of low memory that is its whole
 * address space, run natively in compatibility mode on two flat 32-bit
 * selectors - the DOS extender's arrangement, dpmi.c - with every import a
 * stub that traps on vector 30h, where a Win16 call already arrives. The
 * code selector says which kind of call it is. See win32.c.
 */

#include "types.h"

/* A Win32s program's whole address space. 32MB since Filter Factory,
   December 2026: 16 left Photoshop 3 and a plug-in nothing to share.
   kalloc.c's low arena holds it. */
#define W32_REGION  (32u * 1024 * 1024)

struct regs;

struct w32_entry {
    const char *module;         /* USER32, without the .DLL            */
    const char *name;           /* the exported name                   */
    uint16_t    argbytes;       /* what the stub's `ret N` cleans      */
    uint32_t  (*fn)(const uint32_t *a);
};

extern const struct w32_entry g_w32_entries[];
extern const int g_w32_count;

extern uint8_t  g_w32_active;   /* a Win32 program is running          */
extern uint16_t g_w32_cs;       /* and this is its code selector       */

/* A program address as kernel memory, N bytes of it, or null when it
   is not all inside the program's region. */
void       *w32_mem(uint32_t addr, uint32_t n);
/* A program's string, or null when it does not end inside the region. */
const char *w32_str(uint32_t addr);
/* Kernel memory inside the region, as a program address. */
uint32_t    w32_addr(const void *p);
/* N bytes of the region for something the kernel hands the program, which
   it keeps for as long as the program runs; 0 when there is no room. */
uint32_t    w32_kdata(uint32_t n);

/* What the region holds, range by range - an image or a VirtualAlloc
   block - so that the two can never overlap. */
#define W32_IMAGE 1
#define W32_BLOCK 2
uint32_t w32_reserve(uint32_t want, uint32_t size, int kind);
int      w32_release(uint32_t at);
int      w32_range_of(uint32_t addr, uint32_t *at, uint32_t *size);

/* Modules: a handle is an image's base, or a token for a library the
   kernel itself is. */
uint32_t    w32_module_handle(const char *name);
WORD        w32_module_word(uint32_t hmod);     /* the word USER knows it by */
uint32_t    w32_module_of_word(WORD w);
uint32_t    w32_load_library(const char *name);
int         w32_free_library(uint32_t hmod);
uint32_t    w32_region_top(void);
uint32_t    w32_region_free(uint32_t *total);
uint32_t    w32_proc_address(uint32_t hmod, const char *name, uint32_t ordinal);
const char *w32_module_name(uint32_t hmod);
const char *w32_cmdline(void);

/* Room on the program's stack for a structure handed to it; the mark
   is put back with w32_set_esp. See win32.c. */
uint32_t w32_push(uint32_t n);
uint32_t w32_esp(void);
void     w32_set_esp(uint32_t esp);

/* USER32: a 32-bit window procedure stored where a Win16 one is, as a
   tag, and called with its message translated. See w32user.c. */
int      w32_is_proc_tag(uint32_t p);
uint32_t w32_proc_tag(uint32_t addr);
int32_t  w32_wndproc(uint32_t tag, uint16_t hwnd, uint16_t msg, uint16_t wp, int32_t lp);
void     w32_user_start(void);
void     w32_library_classes_gone(uint32_t lo, uint32_t hi);

/* Call the program at EIP with N arguments, first argument first. */
uint32_t w32_call(uint32_t eip, const uint32_t *args, int n);

/* Vector 30h from the program's code selector. */
void win32_dispatch(struct regs *r);
/* A fault in the program: reported, and the program ended. 0 when it is
   not the program's. */
int  win32_fault(struct regs *r);

/* Structured exceptions, seh32.S's kernel half. From inside a KERNEL32
   call: RaiseException's dispatch, and RtlUnwind sent to the dispatcher
   in the program. w32_unhandled is UnhandledExceptionFilter, handed an
   EXCEPTION_POINTERS; w32_report puts an exception in the log. */
void     w32_raise(uint32_t code, uint32_t flags, uint32_t n, const uint32_t *info);
void     w32_unwind(void);
uint32_t w32_unhandled(uint32_t ptrs);
void     w32_report(uint32_t rec, uint32_t ctx);

/* End the running program with CODE, from inside a call it made. */
void w32_exit(uint32_t code) __attribute__((noreturn));

/*
 * Run a PE program out of FILE with ARGS. 0 when it ran, with its exit
 * code in *CODE; -1 when FILE is not a PE; -2 when it is one that could
 * not run, which the log says why.
 */
int  win32_run(const uint8_t *file, uint32_t len, const char *name,
               const char *args, uint32_t *code);

/* Where the next program to run is on a disk, so that its libraries
   are looked for beside it and GetModuleFileName answers the whole path;
   null for a boot module. */
void win32_set_path(const char *path);

/* Whether a boot module is a PE, and the self-test boot's run of one. */
int  win32_is_pe(const uint8_t *file, uint32_t len);
void win32_boot_check(const uint8_t *file, uint32_t len, const char *name);

/* KERNEL32's own state, set up before a program and given back after it:
   handles, TLS, the last error. See w32kernel.c. */
void     w32_kernel_start(void);
void     w32_kernel_end(void);
/* What W32CRT.EXE answers on this machine - see w32kernel.c. */
uint32_t w32crt_expected(void);

#endif
