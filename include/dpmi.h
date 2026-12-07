#ifndef WIN311_DPMI_H
#define WIN311_DPMI_H

#include "types.h"
#include "idt.h"

/*
 * Being the DOS extender - milestone 18.3. See dpmi.c.
 *
 * A 32-bit DOS/4GW program is loaded out of its LE, given a region of low
 * memory as its whole address space and two flat 32-bit selectors over
 * it, and run natively at ring 3 in compatibility mode on the calling
 * thread. It does not return until the program exits. DOS, DPMI, BIOS and
 * port I/O are answered here as they trap.
 */

/* Where the program's text output goes - the MS-DOS Prompt's console. */
typedef void (*dpmi_out_fn)(void *ctx, const char *s, int n);

/*
 * Run `path` with command tail `args` from current directory `cwd`
 * ("C:\DOOM"). Returns the program's exit code, or -1 if it could not
 * be started - with the reason already written to `out` - or -2, having
 * written nothing, when it is not an extender's program at all: a
 * real-mode program is dosrm.c's.
 */
int dpmi_run(const char *path, const char *args, const char *cwd,
             dpmi_out_fn out, void *ctx);

/* Whether `file`'s first bytes are a program this can run. */
int dpmi_can_run(const uint8_t *file, uint32_t len);

/* The traps and interrupts that belong to the running program. */
extern uint8_t  g_dpmi_active;
extern uint16_t g_dpmi_sel[6];          /* cs ss ds es fs gs, for isr.S */
int  dpmi_trap(struct regs *r);
void dpmi_key(uint8_t sc, int extended, int up);
void dpmi_irq_tail(struct regs *r);
void dpmi_irq_ring0(void);      /* an interrupt while it is inside a DOS call */

/* Ctrl+Alt+Del's say: whether an extender's program is running, and
   ending it at the next moment it is at ring 3. See sysexit.c. */
int  dpmi_endable(void);
void dpmi_end(void);
void dpmi_repaint(void);     /* fill the border again at the next frame */

uint32_t dpmi_enter(uint32_t eip, uint32_t esp);
void     dpmi_leave(uint32_t code) __attribute__((noreturn));

#endif
