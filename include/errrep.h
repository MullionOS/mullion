#ifndef ERRREP_H
#define ERRREP_H

#include "types.h"
#include "gdi.h"

/*
 * errrep.c - ERROR REPORT: a boot that stopped, written up afterwards.
 *
 * A boot that stops on a kernel fault or a stall says so in its own log
 * (errrep_mark), and the log is on the stick or the disk. The next boot
 * reads the previous log (errrep_previous, from bootlog.c), finds the
 * mark, and once the desktop is up asks whether to make a report. A
 * report is scrubbed of what could identify the person or the place,
 * shown in full, and saved beside the log for the person to attach to an
 * issue by hand. Nothing is ever sent: see update.h for the rule.
 */
void errrep_mark(const char *why);      /* the boot stops here, and why */
/* bootlog.c: the last boot's log, by its 8.3 name and the name shown */
void errrep_previous(char letter, const char *name83, const char *shown);
void errrep_boot(void);                 /* once the desktop is up */
/* win16.c: a program stopped on a fault - offered once the message loop
   runs, and only one at a time. */
void errrep_app_fault(const char *program, int exception, int cs, int ip);
int  errrep_poll(HWND owner);           /* Program Manager's timer: 1 if it
                                           asked, so the timer stops there */
void errrep_selftest(void);

/* Scrubbing one line, for the self-check and anything else that shows a
   log line to somebody else. `out` holds `max` bytes. */
void errrep_scrub(const char *in, char *out, int max);

#endif
