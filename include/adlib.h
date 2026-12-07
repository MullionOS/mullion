#ifndef ADLIB_H
#define ADLIB_H

#include "types.h"

/*
 * The AdLib card: an OPL2 at ports 388h and 389h, and the path from its
 * samples to the mixer.
 *
 * The chip is opl.c; this is the CARD - the index latch, the clock the
 * chip's timers are read against, rendering up to the moment of every
 * register write so a note starts at the instruction that started it,
 * and resampling the chip's 49716 Hz to the mixer's 48000. Both ways a
 * DOS program runs here use it: the interpreter (dosrm.c) passes its
 * virtual time, the DOS extender (dpmi.c) passes adlib_clock(). A Sound
 * Blaster's FM half is the same chip at more ports, so a Sound Blaster
 * is another caller of this rather than a second chip.
 *
 * Times are microseconds on the caller's clock, which only has to be
 * monotonic and to agree with the wall clock on average.
 */

void     adlib_start(uint64_t us);
void     adlib_stop(void);

/* `port` is anything ending in 0 for the index or status, 1 for data:
   388h/389h, and a Sound Blaster's 228h/229h. */
void     adlib_out(uint16_t port, uint8_t v, uint64_t us);
uint8_t  adlib_in(uint16_t port, uint64_t us);

/* Render whatever the clock says has played since the last call. */
void     adlib_pump(uint64_t us);

/* The wall clock in microseconds, moved on by at least one on every
   call: an ISA I/O cycle to the card took about that, and a program
   that times the chip's 80 us timer with a loop of reads has to see the
   reads take time on a clock whose tick is ten milliseconds. */
uint64_t adlib_clock(void);

/* Seconds of output to keep and write to C:\ADLIB.WAV when the program
   ends, for listening on another machine. A debug switch, zero when
   committed, like g_dosrm_trace. */
extern int g_adlib_capture;

#endif
