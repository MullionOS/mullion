#ifndef WIN311_WIN32_H
#define WIN311_WIN32_H

/*
 * win32.h - Win32s: a 32-bit Windows program, loaded and run (stage 1).
 *
 * Being Win32s rather than loading it, as this kernel is MCI's drivers and
 * ATM: a PE image laid out in a region of low memory that is its whole
 * address space, run natively in compatibility mode on two flat 32-bit
 * selectors - the DOS extender's arrangement, dpmi.c - with every import a
 * stub that traps on vector 30h, where a Win16 call already arrives. The
 * code selector says which kind of call it is.
 */

#include "types.h"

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

/* Vector 30h from the program's code selector. */
void win32_dispatch(struct regs *r);
/* A fault in the program: reported, and the program ended. 0 when it is
   not the program's. */
int  win32_fault(struct regs *r);

/* End the running program with CODE, from inside a call it made. */
void w32_exit(uint32_t code) __attribute__((noreturn));

/*
 * Run a PE program out of FILE. 0 when it ran, with its exit code in
 * *CODE; -1 when FILE is not a PE; -2 when it is one that could not run,
 * which the log says why.
 */
int  win32_run(const uint8_t *file, uint32_t len, const char *name,
               uint32_t *code);

/* Whether a boot module is a PE, and the self-test boot's run of one. */
int  win32_is_pe(const uint8_t *file, uint32_t len);
void win32_boot_check(const uint8_t *file, uint32_t len, const char *name);

#endif
