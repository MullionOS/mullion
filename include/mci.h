#ifndef WIN311_MCI_H
#define WIN311_MCI_H

#include "types.h"

/*
 * mci.h - the Media Control Interface, milestone 16.29.
 *
 * **MCI IS A DISPATCHER AND ITS DRIVERS ARE MICROSOFT'S**, which is the
 * whole shape of this milestone. `MCIWAVE.DRV`, `MCISEQ.DRV` and
 * `MCICDA.DRV` are what implemented `waveaudio`, `sequencer` and
 * `cdaudio`, and what they import from MMSYSTEM is its DRIVER half -
 * `mciDriverNotify`, `mciGetDriverData`, `mciSetDriverData`. So
 * exposing `mciSendCommand` as an entry point resolves nothing on its
 * own: the command would be routed to a file this project cannot ship.
 *
 * The way out is the one the DOS section records for a DOS extender and
 * 16.19 took for `LoadLibrary`: **be the driver rather than load
 * theirs.** `waveaudio` is answered here, over the device 16.28 built,
 * and `MCIWAVE.DRV` is never looked for.
 *
 * What that costs is bounded and was measured before it was started:
 * MPLAYER.EXE's own call sites push ELEVEN distinct messages, and its
 * whole use of the string interface is one template - `status <alias>
 * mode` - sitting in its data with a sentinel where the alias goes.
 */

/* ------------------------------------------------------------------ */
/* The parameter blocks.                                              */
/*                                                                    */
/* Measured against Open Watcom's own mmsystem.h with the Makefile's   */
/* Win16 flags, and then measured again with one number wrong. **THE   */
/* RESERVED WORDS ARE THE POINT**: MCI_OPEN_PARMS puts a UINT at 4 and */
/* then PADS BY HAND, so its first far pointer is at 8 rather than at  */
/* 6 - which is not something a reader can derive, only measure. Same  */
/* in MCI_SYSINFO_PARMS, and the seventh structure in this project to  */
/* go through this after the DCB in 16.26 and the WAVEHDR in 16.28.    */
/* ------------------------------------------------------------------ */

#pragma pack(push, 1)

struct mci_generic16 {
    DWORD dwCallback;
};

struct mci_open16 {
    DWORD dwCallback;
    WORD  wDeviceID;
    WORD  wReserved0;
    DWORD lpstrDeviceType;
    DWORD lpstrElementName;
    DWORD lpstrAlias;
};

struct mci_play16 {
    DWORD dwCallback;
    DWORD dwFrom;
    DWORD dwTo;
};

struct mci_seek16 {
    DWORD dwCallback;
    DWORD dwTo;
};

struct mci_status16 {
    DWORD dwCallback;
    DWORD dwReturn;
    DWORD dwItem;
    DWORD dwTrack;
};

struct mci_info16 {
    DWORD dwCallback;
    DWORD lpstrReturn;
    DWORD dwRetSize;
};

struct mci_getdevcaps16 {
    DWORD dwCallback;
    DWORD dwReturn;
    DWORD dwItem;
};

struct mci_sysinfo16 {
    DWORD dwCallback;
    DWORD lpstrReturn;
    DWORD dwRetSize;
    DWORD dwNumber;
    WORD  wDeviceType;
    WORD  wReserved0;
};

struct mci_set16 {
    DWORD dwCallback;
    DWORD dwTimeFormat;
    DWORD dwAudio;
};

#pragma pack(pop)

typedef char mci_generic16_is_4[(sizeof(struct mci_generic16) == 4)
                                ? 1 : -1];
typedef char mci_open16_is_20[(sizeof(struct mci_open16) == 20) ? 1 : -1];
typedef char mci_play16_is_12[(sizeof(struct mci_play16) == 12) ? 1 : -1];
typedef char mci_seek16_is_8[(sizeof(struct mci_seek16) == 8) ? 1 : -1];
typedef char mci_status16_is_16[(sizeof(struct mci_status16) == 16)
                                ? 1 : -1];
typedef char mci_info16_is_12[(sizeof(struct mci_info16) == 12) ? 1 : -1];
typedef char mci_caps16_is_12[(sizeof(struct mci_getdevcaps16) == 12)
                              ? 1 : -1];
typedef char mci_sysinfo16_is_20[(sizeof(struct mci_sysinfo16) == 20)
                                 ? 1 : -1];
typedef char mci_set16_is_12[(sizeof(struct mci_set16) == 12) ? 1 : -1];

/* ---- the messages, and only the ones a caller can reach ---------- */

#define MCI_OPEN                0x0803
#define MCI_CLOSE               0x0804
#define MCI_PLAY                0x0806
#define MCI_SEEK                0x0807
#define MCI_STOP                0x0808
#define MCI_PAUSE               0x0809
#define MCI_INFO                0x080A
#define MCI_GETDEVCAPS          0x080B
#define MCI_SET                 0x080D
#define MCI_SYSINFO             0x0810
#define MCI_STATUS              0x0814
#define MCI_RESUME              0x0855

#define MCI_NOTIFY              0x00000001ul
#define MCI_WAIT                0x00000002ul
#define MCI_FROM                0x00000004ul
#define MCI_TO                  0x00000008ul
#define MCI_TRACK               0x00000010ul

#define MCI_OPEN_SHAREABLE      0x00000100ul
#define MCI_OPEN_ELEMENT        0x00000200ul
#define MCI_OPEN_ALIAS          0x00000400ul
#define MCI_OPEN_ELEMENT_ID     0x00000800ul
#define MCI_OPEN_TYPE_ID        0x00001000ul
#define MCI_OPEN_TYPE           0x00002000ul

#define MCI_SEEK_TO_START       0x00000100ul
#define MCI_SEEK_TO_END         0x00000200ul

#define MCI_STATUS_ITEM         0x00000100ul
#define MCI_STATUS_START        0x00000200ul

#define MCI_STATUS_LENGTH           1ul
#define MCI_STATUS_POSITION         2ul
#define MCI_STATUS_NUMBER_OF_TRACKS 3ul
#define MCI_STATUS_MODE             4ul
#define MCI_STATUS_MEDIA_PRESENT    5ul
#define MCI_STATUS_TIME_FORMAT      6ul
#define MCI_STATUS_READY            7ul
#define MCI_STATUS_CURRENT_TRACK    8ul

#define MCI_INFO_PRODUCT        0x00000100ul
#define MCI_INFO_FILE           0x00000200ul

#define MCI_GETDEVCAPS_ITEM     0x00000100ul

#define MCI_GETDEVCAPS_CAN_RECORD      1ul
#define MCI_GETDEVCAPS_HAS_AUDIO       2ul
#define MCI_GETDEVCAPS_HAS_VIDEO       3ul
#define MCI_GETDEVCAPS_DEVICE_TYPE     4ul
#define MCI_GETDEVCAPS_USES_FILES      5ul
#define MCI_GETDEVCAPS_COMPOUND_DEVICE 6ul
#define MCI_GETDEVCAPS_CAN_EJECT       7ul
#define MCI_GETDEVCAPS_CAN_PLAY        8ul
#define MCI_GETDEVCAPS_CAN_SAVE        9ul

#define MCI_SYSINFO_QUANTITY    0x00000100ul
#define MCI_SYSINFO_OPEN        0x00000200ul
#define MCI_SYSINFO_NAME        0x00000400ul
#define MCI_SYSINFO_INSTALLNAME 0x00000800ul

#define MCI_SET_TIME_FORMAT     0x00000400ul
#define MCI_SET_AUDIO           0x00000800ul
#define MCI_SET_ON              0x00002000ul
#define MCI_SET_OFF             0x00004000ul

#define MCI_ALL_DEVICE_ID       0xFFFF

#define MCI_STRING_OFFSET       512
#define MCI_DEVTYPE_WAVEFORM_AUDIO  (MCI_STRING_OFFSET + 10)
#define MCI_DEVTYPE_SEQUENCER       (MCI_STRING_OFFSET + 11)

#define MCI_MODE_NOT_READY      (MCI_STRING_OFFSET + 12)
#define MCI_MODE_STOP           (MCI_STRING_OFFSET + 13)
#define MCI_MODE_PLAY           (MCI_STRING_OFFSET + 14)
#define MCI_MODE_RECORD         (MCI_STRING_OFFSET + 15)
#define MCI_MODE_SEEK           (MCI_STRING_OFFSET + 16)
#define MCI_MODE_PAUSE          (MCI_STRING_OFFSET + 17)
#define MCI_MODE_OPEN           (MCI_STRING_OFFSET + 18)

#define MCI_FORMAT_MILLISECONDS 0
#define MCI_FORMAT_FRAMES       3
#define MCI_FORMAT_BYTES        8
#define MCI_FORMAT_SAMPLES      9

/*
 * **DIGITAL VIDEO, milestone 32.** The device type is the vendor
 * header's; every command number and flag below was read out of
 * MCIAVI.DRV's own command table, the RCDATA resource "MCIAVI" that
 * the string interface parses - which lists each keyword with its value
 * and so is the measurement rather than a memory of digitalv.h.
 */
#define MCI_DEVTYPE_DIGITAL_VIDEO   (MCI_STRING_OFFSET + 8)

#define MCI_STEP                0x080E
#define MCI_REALIZE             0x0840
#define MCI_WINDOW              0x0841
#define MCI_PUT                 0x0842
#define MCI_WHERE               0x0843
#define MCI_UPDATE              0x0854
#define MCI_SETAUDIO            0x0873
#define MCI_SETVIDEO            0x0876
#define MCI_SIGNAL              0x0875
#define MCI_CONFIGURE           0x087A

#define MCI_DGV_OPEN_WS         0x00010000ul
#define MCI_DGV_OPEN_PARENT     0x00020000ul
#define MCI_DGV_WINDOW_HWND     0x00010000ul
#define MCI_DGV_WINDOW_STATE    0x00040000ul
#define MCI_DGV_WINDOW_TEXT     0x00080000ul
#define MCI_DGV_RECT            0x00010000ul
#define MCI_DGV_PUT_SOURCE      0x00020000ul
#define MCI_DGV_PUT_DESTINATION 0x00040000ul
#define MCI_DGV_PUT_WINDOW      0x00200000ul
#define MCI_DGV_WHERE_SOURCE    0x00020000ul
#define MCI_DGV_WHERE_DESTINATION 0x00040000ul
#define MCI_DGV_WHERE_WINDOW    0x00200000ul
#define MCI_DGV_UPDATE_HDC      0x00020000ul
#define MCI_DGV_STEP_REVERSE    0x00010000ul
#define MCI_DGV_STEP_FRAMES     0x00020000ul

#define MCI_DGV_STATUS_HWND     0x00004001ul
#define MCI_DGV_STATUS_FRAME_RATE 0x0000400Eul
#define MCI_DGV_STATUS_WINDOW_VISIBLE   0x00004021ul
#define MCI_DGV_STATUS_WINDOW_MINIMIZED 0x00004022ul
#define MCI_DGV_STATUS_WINDOW_MAXIMIZED 0x00004023ul
#define MCI_DGV_GETDEVCAPS_CAN_STRETCH  0x00004001ul
#define MCI_DGV_GETDEVCAPS_CAN_FREEZE   0x00004002ul
#define MCI_DGV_GETDEVCAPS_MAX_WINDOWS  0x00004003ul
#define MCI_DGV_GETDEVCAPS_HAS_STILL    0x00004005ul
#define MCI_DGV_GETDEVCAPS_MAXIMUM_RATE 0x0000400Aul
#define MCI_DGV_GETDEVCAPS_MINIMUM_RATE 0x0000400Bul

#pragma pack(push, 1)
struct mci_rect16 { int16_t left, top, right, bottom; };

struct mci_dgv_open16 {         /* MCI_OPEN_PARMS, then the window's */
    DWORD dwCallback;
    WORD  wDeviceID;
    WORD  wReserved0;
    DWORD lpstrDeviceType;
    DWORD lpstrElementName;
    DWORD lpstrAlias;
    DWORD dwStyle;
    WORD  hWndParent;
    WORD  wReserved1;
};

struct mci_dgv_window16 {
    DWORD dwCallback;
    WORD  hWnd;
    WORD  wReserved1;
    WORD  nCmdShow;
    WORD  wReserved2;
    DWORD lpstrText;
};

struct mci_dgv_rect16 {         /* PUT and WHERE: left, top, WIDTH, HEIGHT */
    DWORD dwCallback;
    struct mci_rect16 rc;
};

struct mci_dgv_update16 {
    DWORD dwCallback;
    struct mci_rect16 rc;
    WORD  hDC;
    WORD  wReserved0;
};

struct mci_dgv_step16 {
    DWORD dwCallback;
    DWORD dwFrames;
};
#pragma pack(pop)

typedef char mci_dgv_open16_is_28[(sizeof(struct mci_dgv_open16) == 28)
                                  ? 1 : -1];
typedef char mci_dgv_window16_is_16[(sizeof(struct mci_dgv_window16) == 16)
                                    ? 1 : -1];
typedef char mci_dgv_rect16_is_12[(sizeof(struct mci_dgv_rect16) == 12)
                                  ? 1 : -1];
typedef char mci_dgv_update16_is_16[(sizeof(struct mci_dgv_update16) == 16)
                                    ? 1 : -1];

/* The waveform device's own status items, which are in the flag word
   rather than in the item's low bits - 0x4000 is what says "this is the
   wave driver's question, not MCI's". */
#define MCI_WAVE_STATUS_FORMATTAG      0x00004001ul
#define MCI_WAVE_STATUS_CHANNELS       0x00004002ul
#define MCI_WAVE_STATUS_SAMPLESPERSEC  0x00004003ul
#define MCI_WAVE_STATUS_AVGBYTESPERSEC 0x00004004ul
#define MCI_WAVE_STATUS_BLOCKALIGN     0x00004005ul
#define MCI_WAVE_STATUS_BITSPERSAMPLE  0x00004006ul

/*
 * The sequencer's own status items - and 0x4002 and 0x4003 are the
 * waveform device's channel count and rate as well, so which one is
 * meant is a question about the DEVICE rather than about the number.
 */
#define MCI_SEQ_STATUS_TEMPO    0x00004002ul
#define MCI_SEQ_STATUS_PORT     0x00004003ul
#define MCI_SEQ_STATUS_SLAVE    0x00004007ul
#define MCI_SEQ_STATUS_MASTER   0x00004008ul
#define MCI_SEQ_STATUS_OFFSET   0x00004009ul
#define MCI_SEQ_STATUS_DIVTYPE  0x0000400Aul
#define MCI_SEQ_OFFSET          1216
#define MCI_SEQ_DIV_PPQN        (MCI_SEQ_OFFSET + 0)
#define MCI_SEQ_DIV_SMPTE_24    (MCI_SEQ_OFFSET + 1)
#define MCI_SEQ_DIV_SMPTE_25    (MCI_SEQ_OFFSET + 2)
#define MCI_SEQ_DIV_SMPTE_30DROP (MCI_SEQ_OFFSET + 3)
#define MCI_SEQ_DIV_SMPTE_30    (MCI_SEQ_OFFSET + 4)
#define MCI_SEQ_FILE            0x00004002ul
#define MCI_SEQ_NONE            65533ul
#define MCI_SEQ_MAPPER          65535ul

#define MCI_WAVE_GETDEVCAPS_INPUTS  0x00004001ul
#define MCI_WAVE_GETDEVCAPS_OUTPUTS 0x00004002ul

/* ---- the errors, which are 256 plus an index -------------------- */

#define MCIERR_BASE                     256
#define MCIERR_INVALID_DEVICE_ID        (MCIERR_BASE + 1)
#define MCIERR_UNRECOGNIZED_KEYWORD     (MCIERR_BASE + 3)
#define MCIERR_UNRECOGNIZED_COMMAND     (MCIERR_BASE + 5)
#define MCIERR_HARDWARE                 (MCIERR_BASE + 6)
#define MCIERR_INVALID_DEVICE_NAME      (MCIERR_BASE + 7)
#define MCIERR_OUT_OF_MEMORY            (MCIERR_BASE + 8)
#define MCIERR_DEVICE_OPEN              (MCIERR_BASE + 9)
#define MCIERR_MISSING_COMMAND_STRING   (MCIERR_BASE + 11)
#define MCIERR_PARAM_OVERFLOW           (MCIERR_BASE + 12)
#define MCIERR_MISSING_STRING_ARGUMENT  (MCIERR_BASE + 13)
#define MCIERR_BAD_INTEGER              (MCIERR_BASE + 14)
#define MCIERR_MISSING_PARAMETER        (MCIERR_BASE + 17)
#define MCIERR_UNSUPPORTED_FUNCTION     (MCIERR_BASE + 18)
#define MCIERR_FILE_NOT_FOUND           (MCIERR_BASE + 19)
#define MCIERR_DEVICE_NOT_READY         (MCIERR_BASE + 20)
#define MCIERR_INTERNAL                 (MCIERR_BASE + 21)
#define MCIERR_OUTOFRANGE               (MCIERR_BASE + 26)
#define MCIERR_DEVICE_TYPE_REQUIRED     (MCIERR_BASE + 31)
#define MCIERR_DUPLICATE_ALIAS          (MCIERR_BASE + 33)
#define MCIERR_BAD_TIME_FORMAT          (MCIERR_BASE + 37)
#define MCIERR_INVALID_FILE             (MCIERR_BASE + 40)
#define MCIERR_NULL_PARAMETER_BLOCK     (MCIERR_BASE + 41)
#define MCIERR_FILENAME_REQUIRED        (MCIERR_BASE + 48)
#define MCIERR_EXTRA_CHARACTERS         (MCIERR_BASE + 49)
#define MCIERR_DEVICE_NOT_INSTALLED     (MCIERR_BASE + 50)
#define MCIERR_FILE_READ                (MCIERR_BASE + 92)

#define MM_MCINOTIFY            0x03B9

#define MCI_NOTIFY_SUCCESSFUL   1
#define MCI_NOTIFY_SUPERSEDED   2
#define MCI_NOTIFY_ABORTED      4
#define MCI_NOTIFY_FAILURE      8

/* sndPlaySound's flags. SND_SYNC is zero, which is why a caller that
   wants to carry on has to say SND_ASYNC rather than the other way
   round. */
#define SND_SYNC                0x0000
#define SND_ASYNC               0x0001
#define SND_NODEFAULT           0x0002
#define SND_MEMORY              0x0004
#define SND_LOOP                0x0008
#define SND_NOSTOP              0x0010

/* ------------------------------------------------------------------ */

/* The three entry points MPLAYER.EXE is waiting on, plus the one four
   other binaries want. Declared here so that `thunktab_gen.c` checks
   the generated prototypes against them - see mmsys.h. */
DWORD W16mciSendCommand(WORD id, WORD msg, DWORD flags, DWORD parms);
DWORD W16mciSendString(DWORD lpcmd, DWORD lpret, WORD retlen, WORD hwnd);
WORD  W16mciGetErrorString(DWORD err, DWORD lpbuf, WORD len);
WORD  W16sndPlaySound(DWORD lpname, WORD flags);

void mci_init(void);

/* Playback finished, the mode changed, a notification is due: all three
   are noticed from the MESSAGE LOOP, beside `wave_deliver` and for the
   same reason. Nothing here runs in an interrupt. */
void mci_deliver(void);

void mci_task_ended(int task);

void mci_selftest(void);
void mci_seq_selftest(void);

#endif
