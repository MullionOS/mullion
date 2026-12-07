#ifndef WIN311_MMSYS_H
#define WIN311_MMSYS_H

#include "types.h"

/*
 * mmsys.h - the waveform output device, milestone 16.28.
 *
 * **THE MEASUREMENT IS WHAT SHAPED THIS, AND IT SAYS TWO THINGS.**
 *
 * Twenty-one binaries in the 3.11 distribution import from MMSYSTEM,
 * and of the twelve waveOut entry points between them only SOUNDREC.EXE
 * calls any of them from an APPLICATION. Every other caller is
 * MCIWAVE.DRV, which is the driver MCI dispatches `waveaudio` to - so
 * this is the floor MCI stands on rather than something an application
 * reaches for. That is why 16.28 is the device and MCI is its own
 * milestone: fewer things to break at once.
 *
 * And `waveOutGetNumDevs` is wanted by SEVEN binaries where the rest
 * are wanted by two, because five of those seven ask it and nothing
 * else. It is not part of playing a sound; it is the question "does
 * this machine have a sound card", asked by a program deciding whether
 * to grey a menu item.
 *
 * **THERE IS NO CAPTURE PATH, SO waveIn IS A REFUSAL.** `ac97.c` is
 * playback only - snd.h says so in its first paragraph - and a waveIn
 * that opened successfully and delivered silence would be a recording
 * that looks like it worked. Answering MMSYSERR_NODRIVER is what a
 * machine with no input device said, and `waveInGetNumDevs` answering
 * zero is what a program checks first.
 */

/* ------------------------------------------------------------------ */
/* What a program hands across the boundary.                          */
/*                                                                    */
/* Measured rather than remembered - the sixth structure to go through */
/* this, after TEXTMETRIC and MSG in 16.1, LOGFONT in 16.15,           */
/* OPENFILENAME in 16.17, CREATESTRUCT in 16.18 and the DCB in 16.26.  */
/*                                                                    */
/* **Open Watcom's own mmsystem.h was compiled with the Makefile's own */
/* Win16 flags** and an assertion on all four sizes, on MAXPNAMELEN,   */
/* and on the ten offsets that decide the rest - then compiled again   */
/* with `dwFormats` written as 36 rather than 38, to watch it fail: a  */
/* check that cannot fail proves nothing.                             */
/*                                                                    */
/* WAVEOUTCAPS is the one worth being careful with. Three sixteen-bit */
/* fields, a 32-byte array and then a DWORD at offset 38, which is    */
/* even but is not a multiple of four - so a compiler aligning to its */
/* natural boundary would put it at 40 and every field after it moves. */
/* ------------------------------------------------------------------ */

#pragma pack(push, 1)

/*
 * WAVEHDR, thirty-two bytes. The PROGRAM owns it and the buffer it
 * points at, for as long as the device has it - which is the whole of
 * what prepare and unprepare are about, and why `dwFlags` is written
 * back into the caller's own memory rather than kept here.
 */
struct wavehdr16 {
    DWORD lpData;               /* far pointer to the samples          */
    DWORD dwBufferLength;
    DWORD dwBytesRecorded;
    DWORD dwUser;
    DWORD dwFlags;
    DWORD dwLoops;
    DWORD lpNext;               /* far pointer; the DRIVER's chain     */
    DWORD reserved;
};

/* Fourteen bytes, and PCMWAVEFORMAT is this plus one word. */
struct waveformat16 {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
};

struct pcmwaveformat16 {
    struct waveformat16 wf;
    WORD  wBitsPerSample;
};

/* Forty-eight bytes. MAXPNAMELEN is 32 and is part of the layout. */
#define MM_MAXPNAMELEN 32

struct waveoutcaps16 {
    WORD  wMid;
    WORD  wPid;
    WORD  vDriverVersion;
    char  szPname[MM_MAXPNAMELEN];
    DWORD dwFormats;
    WORD  wChannels;
    DWORD dwSupport;
};

#pragma pack(pop)

typedef char wavehdr16_is_32[(sizeof(struct wavehdr16) == 32) ? 1 : -1];
typedef char waveformat16_is_14[(sizeof(struct waveformat16) == 14)
                                ? 1 : -1];
typedef char pcmwaveformat16_is_16[(sizeof(struct pcmwaveformat16) == 16)
                                   ? 1 : -1];
typedef char waveoutcaps16_is_48[(sizeof(struct waveoutcaps16) == 48)
                                 ? 1 : -1];

/* ---- the numbers, out of the vendor's header --------------------- */

#define MMSYSERR_NOERROR        0
#define MMSYSERR_ERROR          1
#define MMSYSERR_BADDEVICEID    2
#define MMSYSERR_NOTENABLED     3
#define MMSYSERR_ALLOCATED      4
#define MMSYSERR_INVALHANDLE    5
#define MMSYSERR_NODRIVER       6
#define MMSYSERR_NOMEM          7
#define MMSYSERR_NOTSUPPORTED   8
#define MMSYSERR_BADERRNUM      9
#define MMSYSERR_INVALFLAG      10
#define MMSYSERR_INVALPARAM     11

#define WAVERR_BADFORMAT        32
#define WAVERR_STILLPLAYING     33
#define WAVERR_UNPREPARED       34
#define WAVERR_SYNC             35

#define WHDR_DONE               0x0001
#define WHDR_PREPARED           0x0002
#define WHDR_BEGINLOOP          0x0004
#define WHDR_ENDLOOP            0x0008
#define WHDR_INQUEUE            0x0010

#define WAVE_FORMAT_PCM         1
#define WAVE_FORMAT_QUERY       1
#define WAVE_ALLOWSYNC          2
#define WAVE_MAPPER             0xFFFF

#define CALLBACK_TYPEMASK       0x00070000ul
#define CALLBACK_NULL           0x00000000ul
#define CALLBACK_WINDOW         0x00010000ul
#define CALLBACK_TASK           0x00020000ul
#define CALLBACK_FUNCTION       0x00030000ul

#define MM_WOM_OPEN             0x03BB
#define MM_WOM_CLOSE            0x03BC
#define MM_WOM_DONE             0x03BD

/*
 * The formats a device says it can take, as a bitmask. Ours is every
 * one of the twelve the era defined, because `snd.c` resamples on the
 * way in and the eight-bit case is converted here - so refusing any of
 * them would be refusing something that works.
 */
#define WAVE_FORMAT_1M08 0x0001
#define WAVE_FORMAT_1S08 0x0002
#define WAVE_FORMAT_1M16 0x0004
#define WAVE_FORMAT_1S16 0x0008
#define WAVE_FORMAT_2M08 0x0010
#define WAVE_FORMAT_2S08 0x0020
#define WAVE_FORMAT_2M16 0x0040
#define WAVE_FORMAT_2S16 0x0080
#define WAVE_FORMAT_4M08 0x0100
#define WAVE_FORMAT_4S08 0x0200
#define WAVE_FORMAT_4M16 0x0400
#define WAVE_FORMAT_4S16 0x0800
#define WAVE_FORMAT_ALL  0x0FFF

/* ------------------------------------------------------------------ */
/* The device.                                                        */
/* ------------------------------------------------------------------ */

void wave_init(void);

/*
 * Called from the timer, which is where `voice.c` is fed from and for
 * the same reason: a Win16 task is never preempted here, so a feed that
 * ran only when the program asked for a message would stutter whenever
 * the program was busy between two GetMessage calls.
 */
void wave_tick(void);

/*
 * And the notifications are delivered from the MESSAGE LOOP rather than
 * from the timer, which is the one structural decision in this file.
 * Marking a header done is a store; DELIVERING it is a PostMessage or a
 * far call into 16-bit code, and neither belongs in an interrupt. That
 * is the split Windows itself had, where the driver ran at interrupt
 * time and MMSYSTEM handed the notification to the task.
 */
void wave_deliver(void);

/* Which task's waveOutOpen is running, so that its devices go with it -
   the bracket `ne_run` already puts round the metafile, menu, atom,
   registry and icon tables. */


/* Given back when a task ends, on the terms every other table here is. */
void wave_task_ended(int task);

/* How many buffers have been finished with, for the self-check: a
   position that moved says DMA started and a completion count that
   moved says the queue is being drained. Same distinction snd.h draws
   between a card's position and a driver's refills. */
uint32_t wave_completed(void);

/*
 * The entry points themselves, declared here rather than left to the
 * generated table's own `extern` - which is the thing 16.1 built and
 * this module did not have: `thunktab_gen.c` includes this header, so
 * the compiler compares every generated prototype against the real
 * declaration and a spec line with the wrong argument letters is a
 * conflicting-types error rather than a stack that unbalances.
 */
WORD  W16WaveOutGetNumDevs(void);
WORD  W16WaveInGetNumDevs(void);
WORD  W16MidiOutGetNumDevs(void);
WORD  W16MidiInGetNumDevs(void);
WORD  W16AuxGetNumDevs(void);
WORD  W16MMSystemGetVersion(void);
DWORD W16TimeGetTime(void);

WORD  W16WaveOutOpen(DWORD lphwo, WORD id, DWORD lpfmt, DWORD callback,
                     DWORD instance, DWORD flags);
WORD  W16WaveOutClose(WORD h);
WORD  W16WaveOutPrepareHeader(WORD h, DWORD lphdr, WORD size);
WORD  W16WaveOutUnprepareHeader(WORD h, DWORD lphdr, WORD size);
WORD  W16WaveOutWrite(WORD h, DWORD lphdr, WORD size);
WORD  W16WaveOutPause(WORD h);
WORD  W16WaveOutRestart(WORD h);
WORD  W16WaveOutReset(WORD h);
WORD  W16WaveOutGetPosition(WORD h, DWORD lpmmt, WORD size);
WORD  W16WaveOutGetID(WORD h, DWORD lpid);
WORD  W16WaveOutGetDevCaps(WORD id, DWORD lpcaps, WORD size);
WORD  W16WaveOutGetErrorText(WORD err, DWORD lptext, WORD size);
WORD  W16WaveOutGetVolume(WORD id, DWORD lp);
WORD  W16WaveOutSetVolume(WORD id, DWORD v);
WORD  W16WaveOutGetPitch(WORD h, DWORD lp);
WORD  W16WaveOutSetPitch(WORD h, DWORD v);

WORD  W16WaveInOpen(DWORD a, WORD b, DWORD c, DWORD d, DWORD e, DWORD f);
WORD  W16WaveInGetDevCaps(WORD a, DWORD b, WORD c);
WORD  W16WaveInClose(WORD h);
WORD  W16WaveInStart(WORD h);
WORD  W16WaveInStop(WORD h);
WORD  W16WaveInReset(WORD h);
WORD  W16WaveInAddBuffer(WORD h, DWORD p, WORD n);
WORD  W16WaveInPrepareHeader(WORD h, DWORD p, WORD n);
WORD  W16WaveInUnprepareHeader(WORD h, DWORD p, WORD n);
WORD  W16WaveInGetPosition(WORD h, DWORD p, WORD n);
WORD  W16WaveInGetID(WORD h, DWORD p);

/*
 * The door native code uses. `mci.c` plays a file the KERNEL read, so
 * its samples are a flat pointer and there is no WAVEHDR anywhere -
 * and these are the same functions the entry points dispatch to rather
 * than a second implementation, which is the rule 16.16 set with
 * `listbox_add` and for the reason it set it.
 */
WORD     wave_open_native(uint32_t rate, uint16_t channels, uint16_t bits);
int      wave_write_native(WORD h, const uint8_t *data, uint32_t len);
uint32_t wave_position(WORD h);
int      wave_busy(WORD h);

void wave_selftest(void);

#endif
