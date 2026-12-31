#ifndef SB_H
#define SB_H

#include "types.h"

/*
 * A Sound Blaster Pro 2 at 220h - a Sound Blaster 2.0 until 18.15 - and
 * channel 1 of the 8237 it plays through. Its mixer is at 224h and 225h,
 * its FM chip at 220h and 221h as well as 228h and 388h, and its output a
 * stereo stream: register 0Eh's bit 1 makes an 8-bit transfer's bytes
 * alternate left and right, at half the time constant's rate in frames.
 * DSP 3.02, BLASTER T4. The 16-bit transfers of an SB16 are not here,
 * deliberately: they would move DOOM's sound off channel 1, where all of
 * 18.9's timing is.
 *
 * The card is three things and only one of them is here. Its FM half is
 * an OPL2 at 228h and 229h, which is adlib.c's chip at two more ports;
 * its interrupt is the caller's, because the interpreter has an 8259 and
 * the extender delivers frames; and its memory is the caller's, because
 * a DMA address is a physical address below a megabyte and each DOS path
 * keeps that megabyte somewhere different. What is here is the DSP - the
 * reset handshake, the command bytes, 8-bit DMA in its single-cycle,
 * auto-initialised and high-speed forms, the direct DAC, the silence
 * block and the forced interrupt - and the DMA channel that feeds it.
 *
 * Both DOS paths use it, on the AdLib's terms: the interpreter passes its
 * virtual clock and the extender adlib_clock(), in microseconds that only
 * have to be monotonic and agree with the wall clock on average. The
 * samples are fetched as that clock says they would have been played, so
 * a block's interrupt arrives when the block has played - which is what
 * a driver of the era times its next block by.
 */

/* A byte of conventional memory, at a physical address below 1MB. */
typedef uint8_t (*sb_mem_fn)(uint32_t phys);

void     sb_start(uint64_t us, sb_mem_fn mem);
void     sb_stop(void);

/* A port the card or the DMA controller answers: 1 if it was one. The FM
   ports, 228h and 229h and the AdLib's 388h and 389h, go to adlib.c. */
int      sb_out(uint16_t port, uint8_t v, uint64_t us);
int      sb_in(uint16_t port, uint8_t *v, uint64_t us);

/* Fetch and play whatever the clock says has played since last asked. */
void     sb_pump(uint64_t us);

/*
 * The card's interrupt line. It goes up at the end of a block or on a
 * forced interrupt, and down when the program reads 22Eh - so a program
 * that never acknowledges gets one interrupt, as on the card. A caller
 * counts RAISES, which are edges, and delivers one interrupt per edge.
 *
 * **A BLOCK THAT ENDS BEFORE THE LAST ONE WAS ACKNOWLEDGED IS STILL OWED
 * ITS INTERRUPT**, up to four of them: the line goes straight back up at
 * the acknowledgement. On the card that never arises, because nothing is
 * late; here the extender pumps the card only when the program traps, so
 * two blocks can end inside one pump, and a driver that refills half its
 * buffer per interrupt would replay a stale half for every one merged.
 */
int      sb_irq_pending(void);
uint32_t sb_irq_raises(void);

/* The program wrote an end of interrupt to the PIC: its handler is done
   with the block it was refilling. See block_end's wait. */
void     sb_eoi(void);

/* What the card did, for the log when a program ends. */
uint32_t sb_bytes_played(void);

/* Seconds of output to keep and write to C:\SB.WAV when the program
   ends, for listening elsewhere. A debug switch, zero when committed. */
extern int g_sb_capture;

void     sb_selftest(void);

#endif
