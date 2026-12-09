# MMSYSTEM - the multimedia extensions, milestone 16.28.
#
# **WHAT IS HERE IS THE WAVEFORM OUTPUT DEVICE AND THE CENSUS, AND THAT
# SPLIT IS THE MEASUREMENT'S.** Twenty-one binaries in the 3.11
# distribution import from MMSYSTEM and name 72 entry points between
# them; of the twelve waveOut calls, only SOUNDREC.EXE reaches any of
# them from an application and every other caller is MCIWAVE.DRV.
#
# So this is the floor MCI stands on. MCI itself is its own milestone,
# because it is a DISPATCHER whose device types live in driver files
# this project cannot ship - see "The tail ran out" in CLAUDE.md, where
# the answer is to be the driver rather than to load theirs.
#
# Every ordinal below is the one Open Watcom's own mmsystem.lib
# publishes for that name, and `win16_check_ordinals` compares the two
# tables at boot - which is the check 16.14 paid a milestone for and 16.23
# got back in one line of a boot log.

# ---- the census -----------------------------------------------------
#
# waveOutGetNumDevs is the most-wanted of all of them at SEVEN binaries,
# five of which ask it and nothing else: it is "does this machine have a
# sound card", not part of playing anything.
#
# The rest answer zero, which is true rather than convenient. There is
# no capture path in ac97.c, no synthesiser and no auxiliary line.
5   MMSYSTEMGETVERSION  -     word  W16MMSystemGetVersion
201 MIDIOUTGETNUMDEVS   -     word  W16MidiOutGetNumDevs

# ---- MIDI output, milestone 29 --------------------------------------
#
# One device: a General MIDI synthesiser on a YM3812 of its own
# (fmsynth.c, midi.c), the job 3.1's MSADLIB.DRV did. MIDIOUTCAPS is 50
# bytes and MIDIHDR 28, the vendor's mmsystem.h measured.

202 MIDIOUTGETDEVCAPS        wpw     word  W16MidiOutGetDevCaps
203 MIDIOUTGETERRORTEXT      wpw     word  W16MidiOutGetErrorText
204 MIDIOUTOPEN              pwddd   word  W16MidiOutOpen
205 MIDIOUTCLOSE             w       word  W16MidiOutClose
206 MIDIOUTPREPAREHEADER     wpw     word  W16MidiOutPrepareHeader
207 MIDIOUTUNPREPAREHEADER   wpw     word  W16MidiOutUnprepareHeader
208 MIDIOUTSHORTMSG          wd      word  W16MidiOutShortMsg
209 MIDIOUTLONGMSG           wpw     word  W16MidiOutLongMsg
210 MIDIOUTRESET             w       word  W16MidiOutReset
211 MIDIOUTGETVOLUME         wp      word  W16MidiOutGetVolume
212 MIDIOUTSETVOLUME         wd      word  W16MidiOutSetVolume
213 MIDIOUTCACHEPATCHES      wwpw    word  W16MidiOutCachePatches
214 MIDIOUTCACHEDRUMPATCHES  wwpw    word  W16MidiOutCacheDrumPatches
215 MIDIOUTGETID             wp      word  W16MidiOutGetID
216 MIDIOUTMESSAGE           wwdd    dword W16MidiOutMessage
302 MIDIINGETDEVCAPS         wpw     word  W16MidiInGetDevCaps
304 MIDIINOPEN               pwddd   word  W16MidiInOpen
301 MIDIINGETNUMDEVS    -     word  W16MidiInGetNumDevs
350 AUXGETNUMDEVS       -     word  W16AuxGetNumDevs
401 WAVEOUTGETNUMDEVS   -     word  W16WaveOutGetNumDevs
501 WAVEINGETNUMDEVS    -     word  W16WaveInGetNumDevs

# ---- the clock ------------------------------------------------------
#
# timeGetTime is the single most imported entry point in the module -
# ten of the twenty-one - and not one of its callers is a shipped
# desktop application. It is milliseconds since boot, answered out of
# the same counter the scheduler and the caret already read, because two
# copies of one measurement is how the one nobody uses drifts.
607 TIMEGETTIME         -     dword W16TimeGetTime

# ---- waveform output ------------------------------------------------
402 WAVEOUTGETDEVCAPS   wpw   word  W16WaveOutGetDevCaps
403 WAVEOUTGETERRORTEXT wpw   word  W16WaveOutGetErrorText
404 WAVEOUTOPEN         pwpddd word W16WaveOutOpen
405 WAVEOUTCLOSE        w     word  W16WaveOutClose
406 WAVEOUTPREPAREHEADER wpw  word  W16WaveOutPrepareHeader
407 WAVEOUTUNPREPAREHEADER wpw word W16WaveOutUnprepareHeader
408 WAVEOUTWRITE        wpw   word  W16WaveOutWrite
409 WAVEOUTPAUSE        w     word  W16WaveOutPause
410 WAVEOUTRESTART      w     word  W16WaveOutRestart
411 WAVEOUTRESET        w     word  W16WaveOutReset
412 WAVEOUTGETPOSITION  wpw   word  W16WaveOutGetPosition
420 WAVEOUTGETID        wp    word  W16WaveOutGetID

# Volume, pitch and playback rate were things a 1993 card had in
# hardware. The mixer here has none of them and `dwSupport` says so, so
# a program that read the capabilities never asks - and one that asks
# anyway is told MMSYSERR_NOTSUPPORTED rather than having its request
# silently dropped.
413 WAVEOUTGETPITCH     wp    word  W16WaveOutGetPitch
414 WAVEOUTSETPITCH     wd    word  W16WaveOutSetPitch
415 WAVEOUTGETVOLUME    wp    word  W16WaveOutGetVolume
416 WAVEOUTSETVOLUME    wd    word  W16WaveOutSetVolume

# ---- waveform input, which is a refusal -----------------------------
#
# ac97.c is playback only - snd.h says so in its first paragraph - so
# there is no device to open. These are here rather than absent because
# the loader will not run a module with one unresolved import: an
# absence is "SOUNDREC does not start" where a refusal is "SOUNDREC
# cannot record", which is the argument 16.2 made for MessageBox and 16.18
# made for the printer.
502 WAVEINGETDEVCAPS    wpw   word  W16WaveInGetDevCaps
504 WAVEINOPEN          pwpddd word W16WaveInOpen
505 WAVEINCLOSE         w     word  W16WaveInClose
506 WAVEINPREPAREHEADER wpw   word  W16WaveInPrepareHeader
507 WAVEINUNPREPAREHEADER wpw word W16WaveInUnprepareHeader
508 WAVEINADDBUFFER     wpw   word  W16WaveInAddBuffer
509 WAVEINSTART         w     word  W16WaveInStart
510 WAVEINSTOP          w     word  W16WaveInStop
511 WAVEINRESET         w     word  W16WaveInReset
512 WAVEINGETPOSITION   wpw   word  W16WaveInGetPosition
513 WAVEINGETID         wp    word  W16WaveInGetID

# ---- MCI, milestone 16.29 -------------------------------------------
#
# **THREE ENTRY POINTS, AND THEY ARE THE WHOLE OF WHAT MPLAYER.EXE IS
# WAITING ON.** 16.28 closed the other five it wanted - the census and
# the clock - so what is left of the fourteenth shipped application is
# this.
#
# The dispatcher behind them is `mci.c`, and what it dispatches TO is
# this kernel rather than a driver file: MCIWAVE.DRV implemented
# `waveaudio` and decision 9 keeps it out of the distribution, so the
# answer is the one the DOS section records for a DOS extender and 16.19
# took for LoadLibrary - be the driver rather than load theirs.
#
# `mciSendCommand`'s second argument is a MESSAGE and its fourth is a
# far pointer to a parameter block whose SHAPE depends on the message,
# which is why it is a plain dword here and is converted inside.
701 MCISENDCOMMAND      wwdd  dword W16mciSendCommand
702 MCISENDSTRING       ppww  dword W16mciSendString
706 MCIGETERRORSTRING   dpw   word  W16mciGetErrorString

# And the one four other binaries want - MSHEARTS, SND.CPL, WINCHAT and
# WINPOPUP - none of which is MPLAYER. It gets no application running on
# its own and is here because it is a few lines on top of a reader that
# has to exist anyway.
2   SNDPLAYSOUND        pw    word  W16sndPlaySound

# ---- the chunked file I/O, milestone 16.31 ---------------------------
#
# **IT IS NOT THE CHUNKED FILE READER THE NAME SUGGESTS.** Four of
# SOUNDREC's eight `mmioOpen` call sites open a MEMORY file - a RIFF
# image built inside a Win16 global block through the 'MEM ' I/O
# procedure - and the other four open a real file, three to read and
# one to create. A reader that implemented only the obvious one would
# get three of the eight; see "The ranking ran out" in CLAUDE.md, where
# the flags are read off the pushes.
#
# `mmioGetInfo` is imported by SOUNDREC.EXE and by nothing else in the
# distribution, because a memory file written past its buffer is
# REALLOCATED and may move. `mmioSeek`, which a reader would assume is
# central, is imported only by MCISEQ.DRV and MCIWAVE.DRV - both
# drivers this kernel replaces rather than loads - and is here because
# it is a few lines, which is said rather than implied.
1210 MMIOOPEN            ppd   word  W16mmioOpen
1211 MMIOCLOSE           ww    word  W16mmioClose
1212 MMIOREAD            wpl   long  W16mmioRead
1213 MMIOWRITE           wpl   long  W16mmioWrite
1214 MMIOSEEK            wli   long  W16mmioSeek
1215 MMIOGETINFO         wpw   word  W16mmioGetInfo
1216 MMIOSETINFO         wpw   word  W16mmioSetInfo
1217 MMIOSETBUFFER       wplw  word  W16mmioSetBuffer
1218 MMIOFLUSH           ww    word  W16mmioFlush
1219 MMIOADVANCE         wpw   word  W16mmioAdvance
1220 MMIOSTRINGTOFOURCC  pw    dword W16mmioStringToFOURCC
1221 MMIOINSTALLIOPROC   dpd   dword W16mmioInstallIOProc
1222 MMIOSENDMESSAGE     wwll  long  W16mmioSendMessage
1223 MMIODESCEND         wppw  word  W16mmioDescend
1224 MMIOASCEND          wpw   word  W16mmioAscend
1225 MMIOCREATECHUNK     wpw   word  W16mmioCreateChunk
1226 MMIORENAME          pppd  word  W16mmioRename

# ---- the multimedia timer, for VBA - see win16misc.c ----------------
602 TIMESETEVENT        wwpdw word  W16timeSetEvent
603 TIMEKILLEVENT       w     word  W16timeKillEvent
604 TIMEGETDEVCAPS      pw    word  W16timeGetDevCaps
605 TIMEBEGINPERIOD     w     word  W16timeBeginPeriod
606 TIMEENDPERIOD       w     word  W16timeEndPeriod
