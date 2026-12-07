#ifndef OPL_H
#define OPL_H

#include "types.h"

/*
 * The YM3812, which is what an AdLib is and what a Sound Blaster's FM
 * half is: nine channels of two-operator FM, written through 244
 * registers and read through one status byte.
 *
 * This file is the CHIP and nothing else. There is no port, no clock,
 * no mixer and no kernel in it - the caller says what time it is and
 * asks for samples - which is what lets tools/oplcheck.c build it on the
 * host and measure it, the way x86check measures x86.c. Where it sits
 * in the machine is adlib.c's business, and a Sound Blaster is one more
 * caller of the same chip rather than a second copy of it.
 *
 * It runs at the chip's own rate: a 3.579545 MHz crystal over 72, which
 * is 49716 samples a second. Everything a program sets - an F-number, a
 * rate, a timer - is defined against that clock, so resampling to the
 * mixer happens outside it rather than being folded into the arithmetic.
 */

#define OPL_RATE 49716

struct opl_op {
    uint32_t phase;             /* 20 bits, a cycle is 1 << 20         */
    uint32_t inc;               /* per sample, without vibrato          */
    uint16_t env;               /* attenuation, 0.1875 dB units, 0-511  */
    uint16_t base;              /* total level and key scaling, same    */
    uint8_t  state;             /* OPL_EG_*                             */
    uint8_t  key;               /* bit 0 the channel, bit 1 rhythm      */
    int16_t  out, prev;         /* the last two outputs, for feedback   */
    uint8_t  am, vib, egt, ksr, mult;
    uint8_t  ksl, tl, ar, dr, sl, rr, ws;
};

struct opl_ch {
    uint16_t fnum;
    uint8_t  block, fb, cnt, key;
};

struct opl {
    uint8_t  reg[256];
    struct opl_op op[18];
    struct opl_ch ch[9];

    uint32_t egcnt;             /* the envelope clock, a sample a tick  */
    uint32_t lfo;               /* samples, for vibrato and tremolo     */
    uint16_t trem;              /* 0-209, the tremolo triangle          */
    uint8_t  vibpos;            /* 0-7                                  */
    uint32_t noise;             /* the rhythm section's LFSR            */

    /* The two timers, which are the only thing a program reads back -
       and the way every AdLib detection routine of the era works. */
    uint8_t  ctrl, status;
    uint64_t t1_next, t2_next;  /* microseconds, 0 when stopped         */
    uint64_t now;
};

/* Power-on state: every register zero, every envelope at silence. */
void    opl_reset(struct opl *o);

/* A register write, at `us` microseconds on the caller's clock. Only the
   timers care about the time; everything else takes effect at the next
   sample rendered. */
void    opl_write(struct opl *o, uint8_t reg, uint8_t v, uint64_t us);

/* The status register at `us`: bit 7 an interrupt, bit 6 timer 1 ran
   out, bit 5 timer 2. The low bits read 0x06 on an OPL2, which is how a
   program tells it from an OPL3. */
uint8_t opl_status(struct opl *o, uint64_t us);

/* `n` mono samples at OPL_RATE. */
void    opl_render(struct opl *o, int16_t *out, uint32_t n);

/* How many operators are making a sound - none, and a caller can stop
   rendering silence it would only throw away. */
int     opl_active(const struct opl *o);

/* The tables tools/mkopltab.py computes. */
extern const uint16_t opl_logsin[256];
extern const uint16_t opl_exp[256];
extern const uint8_t  opl_ksl[16];

void    opl_selftest(void);

#endif
