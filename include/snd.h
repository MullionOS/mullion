#ifndef SND_H
#define SND_H

#include "types.h"

/*
 * Sound: the mixer, and what a driver has to provide.
 *
 * The split matters more than either half. A DRIVER moves one stream of
 * samples to one piece of hardware at one rate. A MIXER is what makes
 * that useful: several things want to make a noise at once, at whatever
 * rate each of them happens to have, and something has to add them
 * together before the hardware sees them. Windows 3.x had no mixer at
 * all - one application held the sound device and everyone else was
 * told no - and reproducing that would be faithful and useless.
 *
 * Everything internal is 16-bit signed stereo at SND_RATE, because
 * mixing needs one format and choosing anything else means converting
 * twice. A stream declares its own rate and gets resampled on the way
 * in.
 */

#define SND_RATE       48000
#define SND_CHANNELS   2

/*
 * **HOW MANY STREAMS THERE ARE IS ARITHMETIC, NOT A ROUND NUMBER**, and
 * it was four until 16.28 - which was exactly what the two things that
 * existed then held, and both of them hold theirs FOR EVER:
 *
 *      voice.c    3   VOICES, opened by OpenSound and deliberately
 *                     never closed, because snd_close frees the ring
 *                     at once and a program that plays a note and
 *                     closes would be silent
 *      MessageBeep 1  one stream, opened once, for the same reason
 *      ------------------------------------------------------------
 *                  4
 *
 * So the first program to make any noise at all left NOTHING for a
 * waveform device, and `waveOutOpen` answered MMSYSERR_ALLOCATED for
 * the rest of the life of the machine. Each of those decisions is
 * right on its own; what was wrong is that the mixer was sized to the
 * callers that happened to exist.
 *
 * It is 3 + 1 + WAVE_DEVS now, which is what can be open at once, and
 * costs nothing until a stream is opened: the table is a small struct
 * apiece and the 64KB ring is allocated by snd_open. **And a DOS program
 * brings four more** - the speaker, the AdLib, the Sound Blaster and,
 * since the MPU-401, a MIDI synthesiser - beside the four USER keeps for
 * ever, so it is twelve.
 */
#define SND_STREAMS    12

/* Frames per period, and how many periods the hardware cycles through.
   A period is the unit of "the card has finished with this, refill it";
   smaller means lower latency and more interrupts. */
#define SND_PERIOD     1024
#define SND_PERIODS    4

struct snd_stream;

/*
 * What a driver implements. `start` is handed the physical address of a
 * ring of SND_PERIODS periods and must play them in order for ever,
 * calling snd_fill_period as each one is finished with.
 */
struct snd_driver {
    const char *name;
    int  (*start)(uint64_t phys, uint32_t period_frames, uint32_t periods);
    void (*stop)(void);
    /* Which period the hardware is playing now, for anyone checking
       that it is actually moving. */
    uint32_t (*position)(void);

    /*
     * How many periods the driver has REFILLED. That is a different
     * question from where the card is, and the more important one: a
     * card handed a ring of buffers will play through them once whether
     * or not anything is listening for the interrupt, so a position
     * that moved proves only that DMA started. A refill count that
     * moved proves the interrupt arrived and the ring is being kept
     * alive - which is the difference between a second of sound and an
     * hour of it.
     */
    uint32_t (*refills)(void);
};

int  snd_init(void);
int  snd_available(void);
const char *snd_driver_name(void);

/*
 * A stream. `rate` may be anything; samples are resampled to SND_RATE
 * on the way in, by nearest neighbour, which is honest for a first cut
 * and audibly wrong for music. Anything that cares should resample
 * properly and hand over SND_RATE.
 */
struct snd_stream *snd_open(uint32_t rate, uint32_t channels);
void               snd_close(struct snd_stream *s);

/* Queue frames. Returns how many were taken, which may be fewer than
   asked when the stream's buffer is full. */
uint32_t snd_write(struct snd_stream *s, const int16_t *frames,
                   uint32_t count);

/* How many frames the stream would take right now. A generator that can
   produce any amount - a tone, a note queue - wants to ask rather than
   to write and unwind what was refused. */
uint32_t snd_room(struct snd_stream *s);

/*
 * A stream fed in bursts rather than as the hardware asks - a DOS game's
 * card, advanced whenever the kernel next has control - wants a cushion:
 * the mixer waits until this many frames are queued before it plays,
 * holds the last frame rather than dropping to silence when the queue
 * runs dry, and waits for the cushion again after; and a queue grown past
 * three cushions is cut back to one, so the latency cannot creep. Each
 * dry spell used to be a click - see 18.9.
 */
void snd_cushion(struct snd_stream *s, uint32_t frames);

/*
 * A recording of what the mixer hands the hardware, for a sound nobody
 * inside the machine can hear: armed for `seconds`, filled a period at a
 * time from the driver's interrupt, and written as a stereo WAV to `path`
 * when asked - from a thread, never from the interrupt. sb.c arms it
 * beside its own capture, so the card's output and the final mix of the
 * same run can be compared. See 18.9.
 */
void snd_capture_start(uint32_t seconds);
void snd_capture_write(const char *path);

/* Called by the driver when the hardware has finished with a period.
   Mixes every active stream into it. */
void snd_fill_period(int16_t *out, uint32_t frames);

void snd_selftest(void);

/* The drivers. */
int  ac97_init(struct snd_driver **out);
int  hda_init(struct snd_driver **out);
/* The timer's look at a stream whose interrupt never came - see hda.c. */
void hda_tick(void);
void hda_disable(void);         /* `hda=off`: find it, touch nothing */

#endif
