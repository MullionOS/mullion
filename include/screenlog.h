#ifndef SCREENLOG_H
#define SCREENLOG_H

#include "types.h"

struct regs;

/*
 * The kernel log, kept in memory and painted on the screen - for a
 * machine with no serial port, which is every machine built this decade.
 * See screenlog.c.
 */
void screenlog_putc(char c);            /* every character kprintf writes */
void screenlog_irq(int irq);            /* every interrupt, counted */
void screenlog_progress(void);          /* the message loop is alive */

void screenlog_live(int on);            /* `log=screen`: paint as written */
void screenlog_watch(int on);           /* the stall watchdog */
void screenlog_tick(const struct regs *r);   /* from the timer */

/* Ctrl+Alt+L: show the dump, or take it away again. Asked for from the
   keyboard path, carried out from the message loop by screenlog_poll. */
void screenlog_request(void);
void screenlog_poll(void);

/* Paint the hardware lines and the last lines, and why. */
void screenlog_dump(const char *why, const struct regs *r);

#endif
