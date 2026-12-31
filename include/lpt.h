#ifndef LPT_H
#define LPT_H

#include "types.h"

/*
 * The printer port's sound devices, for DOS programs: a Disney Sound
 * Source on LPT1, at 378h, which a program that never strobes it hears
 * as a Covox Speech Thing.
 *
 * Both were a DAC on a parallel port. The Covox took the byte on the data
 * lines as it was written, so a program played a sample by writing one
 * at its rate from the timer interrupt. The Sound Source had a sixteen-
 * byte FIFO it played at about seven kilohertz by itself: a program put a
 * byte on the data lines, pulsed SELECT IN on the control port (0Ch, then
 * 04h) to push it, and kept going while the status port's bit 6 - FIFO
 * full - stayed clear. Wolfenstein 3D's published source is where that
 * protocol was read, down to its detection: power on, wait, find the FIFO
 * empty, push thirty-two bytes and find it full.
 *
 * **ONE PORT, TWO DEVICES, TOLD APART BY USE.** The data lines are the
 * Covox until the first pulse; after it they are the Sound Source's
 * latch and only the FIFO is heard. A program written for one never does
 * what the other needs.
 *
 * A CARD on adlib.c's terms: no CPU in it, times in microseconds on the
 * caller's clock, rendered up to every access into a mixer stream of its
 * own.
 */

void lpt_start(uint64_t us);
void lpt_stop(void);

/* 1 when the port is LPT1's, 378h to 37Ah, and the access was answered.
   LPT2 and LPT3's places answer as nothing there, without a refusal. */
int  lpt_out(uint16_t port, uint8_t v, uint64_t us);
int  lpt_in(uint16_t port, uint8_t *v, uint64_t us);

/* Render up to us on the sound's clock, and drain the Sound Source's FIFO
   up to cpu_us on the program's - see lpt.c. One clock serves for both
   where the caller has only one. */
void lpt_pump(uint64_t us, uint64_t cpu_us);

/* The FIFO, its full bit, the seven-kilohertz drain and the Covox, against
   arithmetic, rendered into a buffer rather than the mixer. */
void lpt_selftest(void);

#endif
