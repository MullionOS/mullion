#ifndef BOOTLOG_H
#define BOOTLOG_H

#include "types.h"

/*
 * The whole log, written to BOOTnnnn.LOG on the boot stick's MULLIONLOG
 * partition. See bootlog.c.
 */
void bootlog_putc(char c);      /* every character kprintf writes */
void bootlog_init(void);        /* once the volumes are mounted */
void bootlog_flush(void);       /* write what has not been written */
void bootlog_tick(void);        /* from PeekMessage: a flush a second */
const char *bootlog_path(void); /* this boot's file, "" when there is none */

/* The ring, read: characters ever written, and a copy of them from
   *from on, which moves *from - see dbwin.c, which shows it. */
uint64_t bootlog_written(void);
uint32_t bootlog_copy(uint64_t *from, char *out, uint32_t max);

#endif
