#ifndef COMM_H
#define COMM_H

#include "types.h"
#include "user.h"

/*
 * comm.h - the Win16 COMM API.
 *
 * Seventeen entry points, and sixteen of them are one contiguous run of
 * ordinals - USER.200 to USER.215 - which is itself worth noticing: the
 * serial port went into USER as a unit rather than growing a call at a
 * time. EnableCommNotification is USER.245 and arrived with 3.1.
 *
 * Six binaries in the whole 3.11 distribution import any of them, and
 * they are two distinct uses rather than one. CARDFILE, PRINTMAN and
 * MAIN.CPL open a port, write, check the error word and close - they
 * are PRINTING to a serial printer and never read a byte. TERMINAL,
 * RASSER and RASMXS read as well, set event masks and send breaks -
 * they are talking to a modem. Three of the seventeen are imported by
 * nothing at all: TransmitCommChar, UngetCommChar and BuildCommDCB.
 * They are here because they are cheap, and that is said rather than
 * implied.
 *
 * **A DCB IS TWENTY-FIVE BYTES AND THE OFFSETS WERE MEASURED**, by
 * compiling the vendor's own declaration with an assertion on the size
 * and on every field, and then running it again with one number wrong
 * to watch it fail. Fourteen fields of four widths around a
 * sixteen-bit bitfield is the shape a compiler lays out differently
 * from what anybody remembers - the same question TEXTMETRIC asked in
 * 16.1, LOGFONT in 16.15, OPENFILENAME in 16.17 and CREATESTRUCT in 16.18.
 */

/* OpenComm and friends answer a negative one of these. */
#define IE_BADID     (-1)
#define IE_OPEN      (-2)
#define IE_NOPEN     (-3)
#define IE_MEMORY    (-4)
#define IE_DEFAULT   (-5)
#define IE_HARDWARE  (-10)
#define IE_BYTESIZE  (-11)
#define IE_BAUDRATE  (-12)

/* The error word GetCommError reports and then clears. */
#define CE_RXOVER    0x0001
#define CE_OVERRUN   0x0002
#define CE_RXPARITY  0x0004
#define CE_FRAME     0x0008
#define CE_BREAK     0x0010
#define CE_CTSTO     0x0020
#define CE_DSRTO     0x0040
#define CE_RLSDTO    0x0080
#define CE_TXFULL    0x0100
#define CE_PTO       0x0200
#define CE_IOE       0x0400
#define CE_DNS       0x0800
#define CE_OOP       0x1000
#define CE_MODE      0x8000

/* The event word SetCommEventMask arms and GetCommEventMask reads. */
#define EV_RXCHAR    0x0001
#define EV_RXFLAG    0x0002
#define EV_TXEMPTY   0x0004
#define EV_CTS       0x0008
#define EV_DSR       0x0010
#define EV_RLSD      0x0020
#define EV_BREAK     0x0040
#define EV_ERR       0x0080
#define EV_RING      0x0100
#define EV_PERR      0x0200
#define EV_CTSS      0x0400
#define EV_DSRS      0x0800
#define EV_RLSDS     0x1000
#define EV_RINGTE    0x2000

/* EscapeCommFunction. TERMINAL sends SETXON and SETRTS, measured at its
   own call sites; the rest are here because they are a line each. */
#define SETXOFF      1
#define SETXON       2
#define SETRTS       3
#define CLRRTS       4
#define SETDTR       5
#define CLRDTR       6
#define RESETDEV     7
#define GETMAXLPT    8
#define GETMAXCOM    9
#define GETBASEIRQ   10

/* An LPT device id carries this bit. There is no parallel port here and
   printing is a non-goal, so OpenComm refuses one - see comm.c. */
#define LPTx         0x80

/* WM_COMMNOTIFY's wParam bits. */
#define CN_RECEIVE   0x0001
#define CN_TRANSMIT  0x0002
#define CN_EVENT     0x0004

/*
 * The DCB, field for field as the SDK declares it and as the vendor's
 * header compiles it, so that a 1993 program's DCB IS our DCB and
 * nothing has to be copied in and out. Twenty-five bytes, packed.
 *
 * The bitfields occupy the two bytes at offset 12 and 13, least
 * significant bit first. They are declared here as two BYTES with named
 * masks rather than as C bitfields, because a bitfield's allocation
 * order is implementation-defined and this structure's is not - it is
 * whatever a 1993 compiler produced, and that is a fact to match rather
 * than a thing to re-derive.
 */
#pragma pack(push, 1)
typedef struct {
    BYTE  Id;
    WORD  BaudRate;
    BYTE  ByteSize;
    BYTE  Parity;
    BYTE  StopBits;
    WORD  RlsTimeout;
    WORD  CtsTimeout;
    WORD  DsrTimeout;
    BYTE  Flags1;          /* offset 12 */
    BYTE  Flags2;          /* offset 13 */
    char  XonChar;
    char  XoffChar;
    WORD  XonLim;
    WORD  XoffLim;
    char  PeChar;
    char  EofChar;
    char  EvtChar;
    WORD  TxDelay;
} DCB16;
#pragma pack(pop)

typedef char dcb16_is_25_bytes[sizeof(DCB16) == 25 ? 1 : -1];

/* Flags1, at offset 12. TERMINAL's close path ORs 0x82 into this byte,
   which is fRtsDisable | fDtrDisable - dropping both lines, which is
   what hanging up a modem means. That is the layout confirmed by a
   shipped binary as well as by the header. */
#define DCB_BINARY      0x01
#define DCB_RTSDISABLE  0x02
#define DCB_PARITY      0x04
#define DCB_OUTXCTSFLOW 0x08
#define DCB_OUTXDSRFLOW 0x10
/* bits 5 and 6 are fDummy */
#define DCB_DTRDISABLE  0x80

/* Flags2, at offset 13. */
#define DCB_OUTX        0x01
#define DCB_INX         0x02
#define DCB_PECHAR      0x04
#define DCB_NULL        0x08
#define DCB_CHEVT       0x10
#define DCB_DTRFLOW     0x20
#define DCB_RTSFLOW     0x40

#pragma pack(push, 1)
typedef struct {
    BYTE  status;
    WORD  cbInQue;
    WORD  cbOutQue;
} COMSTAT16;
#pragma pack(pop)

typedef char comstat16_is_5_bytes[sizeof(COMSTAT16) == 5 ? 1 : -1];

/* Parity, as the DCB spells it. */
#define NOPARITY     0
#define ODDPARITY    1
#define EVENPARITY   2
#define MARKPARITY   3
#define SPACEPARITY  4

#define ONESTOPBIT   0
#define ONE5STOPBITS 1
#define TWOSTOPBITS  2

void comm_init(void);
void comm_task_ended(int task);
void comm_tick(void);
void comm_selftest(void);

/* The API itself. The far-pointer arguments are converted in
   win16user.c, which is where every Win16 pointer stops being one. */
int   comm_open(const char *name, WORD inq, WORD outq);
int   comm_close(int id);
int   comm_read(int id, void *buf, int n);
int   comm_write(int id, const void *buf, int n);
int   comm_get_state(int id, DCB16 *dcb);
int   comm_set_state(const DCB16 *dcb);
int   comm_get_error(int id, COMSTAT16 *stat);
int   comm_flush(int id, int queue);
int   comm_set_break(int id);
int   comm_clear_break(int id);
int   comm_transmit_char(int id, char c);
int   comm_unget_char(int id, char c);
int   comm_build_dcb(const char *def, DCB16 *dcb);
long  comm_escape(int id, int fn);
WORD  comm_get_event_mask(int id, int clear);
int   comm_set_event_mask(int id, WORD mask, WORD *sel, WORD *off);
int   comm_enable_notify(int id, HWND hwnd, int wnotify, int outq);

#endif
