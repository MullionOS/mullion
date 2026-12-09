#ifndef FMSYNTH_H
#define FMSYNTH_H

#include "types.h"
#include "opl.h"

/*
 * A General MIDI synthesiser on the YM3812 - what 3.1's own AdLib driver
 * was, written here: nine two-operator voices, sixteen MIDI channels
 * mapped onto them as notes come and go, and channel 10 played as
 * percussion. It takes MIDI messages and gives samples at OPL_RATE.
 *
 * Like opl.c it has no port, clock, mixer or kernel in it, so that the
 * host can build it and measure it (tools/fmcheck.c). Where it sits in
 * the machine - MMSYSTEM's midiOut, its stream into the mixer - is
 * midi.c's business.
 *
 * The instruments are this project's own, computed by tools/mkfmbank.py
 * into fmbank_gen.c; see that file for how, and "Fidelity: still
 * unverified" for what that means.
 */

#define FMS_VOICES 9

struct fms_voice {
    uint8_t  on;                /* keyed on                              */
    uint8_t  held;              /* released while the pedal is down      */
    uint8_t  chan, note, vel;   /* chan 0xFF: never used                 */
    uint8_t  patch_tl;          /* the carrier's level, before velocity  */
    uint8_t  cnt;               /* additive: velocity on both operators  */
    uint8_t  mod_tl;
    uint8_t  sounding_note;     /* the pitch played: a drum's own        */
    uint32_t age;               /* when keyed on or off, for stealing    */
};

struct fms_chan {
    uint8_t  program;
    uint8_t  volume, expr;      /* controllers 7 and 11                  */
    uint8_t  pedal;             /* controller 64                         */
    uint8_t  rpn_lsb, rpn_msb;  /* controllers 100 and 101               */
    uint8_t  range;             /* the bend range, in semitones          */
    int16_t  bend;              /* -8192 .. 8191                         */
};

struct fmsynth {
    struct opl       opl;
    struct fms_voice v[FMS_VOICES];
    struct fms_chan  c[16];
    uint32_t         clock;     /* counts notes, for stealing            */
    uint8_t          master;    /* attenuation, 0.75 dB steps            */
    uint32_t         notes;     /* note-ons, for the log                 */
};

void fms_reset(struct fmsynth *s);

/* A short MIDI message, packed as midiOutShortMsg packs it: status in
   the low byte, then the two data bytes. Running status is the caller's
   business - a short message always carries its status. */
void fms_msg(struct fmsynth *s, uint32_t msg);

/* Every note off and every controller back to its default. */
void fms_all_off(struct fmsynth *s);

/* An overall level, 0 to 0xFFFF as midiOutSetVolume's low word. */
void fms_set_volume(struct fmsynth *s, uint16_t v);

/* `n` mono samples at OPL_RATE. */
void fms_render(struct fmsynth *s, int16_t *out, uint32_t n);

/* Whether anything is making a sound. */
int  fms_active(const struct fmsynth *s);

/* The tables tools/mkfmbank.py computes. */
extern const uint8_t  fm_bank[128][11];
extern const uint8_t  fm_drum[47][12];
extern const uint16_t fm_note_fnum[128];
extern const uint8_t  fm_note_block[128];
extern const uint16_t fm_fine[64];
extern const uint8_t  fm_att[128];

#endif
