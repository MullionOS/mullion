#ifndef WIN311_MIDI_H
#define WIN311_MIDI_H

#include "types.h"

/*
 * MMSYSTEM's MIDI output, milestone 29: one device, a General MIDI
 * synthesiser on the YM3812 (fmsynth.c), in a stream of its own into
 * the mixer. The structures are the vendor's mmsystem.h, measured:
 * MIDIOUTCAPS is 50 bytes and MIDIHDR 28.
 */

#pragma pack(push, 1)
struct midioutcaps16 {
    WORD  wMid, wPid, vDriverVersion;
    char  szPname[32];
    WORD  wTechnology, wVoices, wNotes, wChannelMask;
    DWORD dwSupport;
};

struct midihdr16 {
    DWORD lpData;
    DWORD dwBufferLength;
    DWORD dwBytesRecorded;
    DWORD dwUser;
    DWORD dwFlags;
    DWORD lpNext;
    DWORD reserved;
};
#pragma pack(pop)

#define MIDIERR_UNPREPARED      64
#define MIDIERR_STILLPLAYING    65
#define MIDIERR_NOMAP           66
#define MIDIERR_NOTREADY        67
#define MIDIERR_NODEVICE        68
#define MIDIERR_INVALIDSETUP    69

#define MHDR_DONE       0x0001
#define MHDR_PREPARED   0x0002
#define MHDR_INQUEUE    0x0004

#define MOD_FMSYNTH     4
#define MIDICAPS_VOLUME 1
#define MIDI_MAPPER     0xFFFF

#define MM_MOM_OPEN     0x03C7
#define MM_MOM_CLOSE    0x03C8
#define MM_MOM_DONE     0x03C9

void midi_init(void);
void midi_tick(void);            /* the timer: keep the stream fed       */
void midi_task_ended(int task);
void midi_selftest(void);

/* For MCI's own sequencer, which is native: the same device, opened and
   played without a handle a program can see. 0 when there is no card or
   the device is a program's. */
int  midi_native_open(void);
void midi_native_msg(uint32_t msg);
void midi_native_close(void);

/* Note-ons the synthesiser has started since the device last opened. */
uint32_t midi_notes(void);

WORD W16MidiOutGetDevCaps(WORD id, DWORD lpcaps, WORD size);
WORD W16MidiOutGetErrorText(WORD err, DWORD lptext, WORD size);
WORD W16MidiOutOpen(DWORD lphmo, WORD id, DWORD callback, DWORD instance,
                    DWORD flags);
WORD W16MidiOutClose(WORD h);
WORD W16MidiOutPrepareHeader(WORD h, DWORD lphdr, WORD size);
WORD W16MidiOutUnprepareHeader(WORD h, DWORD lphdr, WORD size);
WORD W16MidiOutShortMsg(WORD h, DWORD msg);
WORD W16MidiOutLongMsg(WORD h, DWORD lphdr, WORD size);
WORD W16MidiOutReset(WORD h);
WORD W16MidiOutGetVolume(WORD id, DWORD lpvol);
WORD W16MidiOutSetVolume(WORD id, DWORD vol);
WORD W16MidiOutCachePatches(WORD h, WORD bank, DWORD lppatch, WORD flags);
WORD W16MidiOutCacheDrumPatches(WORD h, WORD patch, DWORD lpkey, WORD flags);
WORD W16MidiOutGetID(WORD h, DWORD lpid);
DWORD W16MidiOutMessage(WORD h, WORD msg, DWORD p1, DWORD p2);

WORD W16MidiInGetDevCaps(WORD id, DWORD lpcaps, WORD size);
WORD W16MidiInOpen(DWORD lphmi, WORD id, DWORD callback, DWORD instance,
                   DWORD flags);

#endif
