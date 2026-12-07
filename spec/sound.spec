# sound.spec - the SOUND module, milestone 16.14.
#
# EIGHT ENTRY POINTS, AND THE EIGHT WERE MEASURED RATHER THAN CHOSEN.
# The module has seventeen; all 286 NE binaries the 3.11 distribution
# ships were asked which of them they import, and between them they name
# exactly these - WINMINE (1, 2, 4, 5, 9, 10), RASMON (1, 2, 3, 4, 9)
# and USER.EXE itself (17). The other nine are absent rather than
# stubbed, so a module wanting one is reported by name at load instead
# of being handed a function that returns zero and plays silence.
#
# Everything here is a small integer: a voice number, a note, a length.
# There is not a pointer in the module, which is what let the same six
# calls drive a PC speaker and a synthesiser card.
1   OPENSOUND         -       int   OpenSound
2   CLOSESOUND        -       int   CloseSound
3   SETVOICEQUEUESIZE ii      int   SetVoiceQueueSize
4   SETVOICENOTE      iiii    int   SetVoiceNote
5   SETVOICEACCENT    iiiii   int   SetVoiceAccent
9   STARTSOUND        -       int   StartSound
10  STOPSOUND         -       int   StopSound
17  DOBEEP            -       int   W16DoBeep
