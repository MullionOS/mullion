#ifndef SERIAL_H
#define SERIAL_H

#include "types.h"

void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);

/* Supports %s %c %d %u %x %04x %% only. Enough for a kernel, deliberately
   not enough to be tempting for anything else. */
void kprintf(const char *fmt, ...);

#endif
