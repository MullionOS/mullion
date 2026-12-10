#ifndef WIN311_DOSINT_H
#define WIN311_DOSINT_H

#include "types.h"

struct regs;

/*
 * DOS services for Win16 code. See dosint.c for why this is reached
 * through a fault rather than through a vector of its own: the PICs put
 * the keyboard on 0x21, which is where DOS lives, and the processor's
 * own #GP error code says which interrupt a program tried to use.
 */
int dos_int21(struct regs *r);
int dos_from_gp(struct regs *r);

/*
 * The DOS directory search, 17.6. A search record is keyed by the
 * caller's own DTA and belongs to the task that opened it, so a finished
 * task gives its searches back - the rule nine other tables in this
 * kernel follow. The peak is what the boot check prints, because a
 * fixed table whose size was chosen rather than measured is the thing
 * 17.1 found three subsystems away from where it was set.
 */
void dos_task_ended(int task);
int  dos_search_peak(void);
int  dos_search_count(void);

/* The DTA, which is per task in DOS and per context here - see task.c. */
void dos_dta_get(uint64_t *dta, DWORD *far);
void dos_dta_set(uint64_t dta, DWORD far);

/* The floating-point emulator's INT 34h to 3Dh, rewritten into the
   coprocessor's instruction - see win87em.c. */
int win87_int(struct regs *r, int vector);

#endif
