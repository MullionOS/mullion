#ifndef WIN311_VOICE_H
#define WIN311_VOICE_H

#include "types.h"

/*
 * SOUND, the 1993 module, which is a queue of NOTES rather than a buffer
 * of samples. See voice.c.
 *
 * A program describes music the way sheet music does - this note, for a
 * sixteenth, at this tempo - hands the whole phrase over and returns to
 * its message loop. Nothing about it is a waveform, which is why it
 * could drive a PC speaker and a synthesiser card from one interface and
 * why it is a completely different shape from the mixer 12.10 built
 * underneath it.
 */

void voice_init(void);

/* Called from the timer interrupt: keeps every sounding voice fed. */
void voice_tick(void);

/* How many notes are still queued or sounding, across every voice. The
   self-check's way of asking whether the queue is actually draining. */
int  voice_pending(void);

void voice_selftest(void);

/*
 * The entry points, in the module's own spelling. Every one of these is
 * imported by something in the 3.11 distribution and nothing else in the
 * module is - measured across all 286 of its NE binaries, which between
 * them name ordinals 1, 2, 3, 4, 5, 9, 10 and 17 and no others.
 */
int  OpenSound(void);
int  CloseSound(void);
int  SetVoiceQueueSize(int voice, int bytes);
int  SetVoiceNote(int voice, int value, int length, int cdots);
int  SetVoiceAccent(int voice, int tempo, int volume, int mode, int pitch);
int  StartSound(void);
int  StopSound(void);

#endif
