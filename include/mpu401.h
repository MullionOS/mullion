#ifndef MPU401_H
#define MPU401_H

#include "types.h"

/*
 * A Roland MPU-401 at 330h and 331h, in UART mode, for DOS programs:
 * the MIDI bytes a game sends go to this project's own General MIDI
 * synthesiser, fmsynth.c, the one MMSYSTEM's midiOut plays through.
 *
 * Like adlib.c it is a CARD with no CPU in it: both ways a DOS program
 * runs here call it - the interpreter (dosrm.c) with its virtual time,
 * the DOS extender (dpmi.c) with adlib_clock() - and it renders the
 * synthesiser up to the moment of every message, so a note starts at
 * the instruction that sent it, into a mixer stream of its own.
 *
 * Times are microseconds on the caller's clock, as adlib.h's are.
 */

void mpu_start(uint64_t us);
void mpu_stop(void);

/* 1 when the port is the card's - 330h data, 331h status and command -
   and the access was answered. */
int  mpu_out(uint16_t port, uint8_t v, uint64_t us);
int  mpu_in(uint16_t port, uint8_t *v, uint64_t us);

/* Render whatever the clock says has played since the last call. */
void mpu_pump(uint64_t us);

/* The card's protocol and the MIDI parser, against arithmetic: a reset
   and UART mode acknowledged, running status, a SysEx skipped, a real-
   time byte inside a message, and notes reaching the synthesiser. */
void mpu_selftest(void);

#endif
