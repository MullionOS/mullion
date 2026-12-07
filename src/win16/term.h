/*
 * term.h - what terminal.c, termemu.c and termxfer.c share. Milestone 17.9.
 *
 * Terminal is three files where the other applications here are one,
 * because it is three programs that happen to share a window: a settings
 * editor with a file format, a terminal emulator, and two file transfer
 * protocols. They share the settings image and a handful of calls.
 */
#ifndef WIN311_TERM_H
#define WIN311_TERM_H

/*
 * ---- THE SETTINGS, WHICH ARE THE .TRM FILE ------------------------------
 *
 * A .TRM is FOUR KILOBYTES, ALWAYS: the real one copies a 4096-byte
 * structure at its data segment's 0x3262 into a block and writes it out
 * whole, and on load copies it straight back (seg 30, 0x99d and 0x6b1).
 * So the format IS the structure, and every offset below was read off
 * files the real TERMINAL.EXE saved on this kernel, one setting changed
 * before each save (17.9) - and, for the Modem Commands strings, off the
 * dialog's own OK handler, which reads ids 10 to 21 into it.
 *
 * Most settings are stored as the CONTROL ID of the radio button that
 * shows them, which is why so many of the values below are ids.
 */
#define TRM_SIZE        4096

#define T_SIG           0x000   /* "DCS 3.30" */
#define T_EOF           0x03F   /* 0x1A */
#define T_LEN           0x040   /* WORD, 0x1000 */
#define T_COMMFLAGS     0x080   /* 1 parity check, 2 carrier detect */
#define T_PORT          0x082   /* 1 for COM1 ..., 0xFF none */
#define T_X083          0x083   /* 1, meaning not measured */
#define T_X085          0x085   /* 2, meaning not measured */
#define T_BAUD          0x08C   /* WORD */
#define T_DATA          0x08E   /* id 22..25 for 5..8 bits */
#define T_PARITY        0x08F   /* id 41..45: none odd even mark space */
#define T_STOP          0x090   /* id 31..33: 1, 1.5, 2 */
#define T_FLOW          0x091   /* id 51..53: xon/xoff hardware none */
#define T_SCROLLS       0x101   /* 0xC0 when the scroll bars are hidden */
#define T_EMUL          0x102   /* id 11 TTY, 13 VT52, 14 VT100 */
#define T_ANSWER        0x104   /* "Terminal^M" */
#define T_WRAP          0x130   /* the Terminal Modes, a byte each */
#define T_ECHO          0x131
#define T_SOUND         0x132
#define T_CRIN          0x133   /* CR -> CR/LF inbound */
#define T_CROUT         0x134   /* and outbound */
#define T_COLS          0x135   /* id 31 for 80, 32 for 132 */
#define T_CURSOR        0x136   /* id 41 block, 42 underline */
#define T_BLINK         0x137
#define T_FONT          0x138   /* the face, 32 bytes */
#define T_FONTSIZE      0x158   /* WORD, points */
#define T_TRANSL        0x15A   /* country, 1 for None */
#define T_BUFLINES      0x15C   /* WORD */
#define T_IBM           0x15E   /* IBM to ANSI */
#define T_WINKEYS       0x15F   /* Function, Arrow and Ctrl keys for Windows */
#define T_BINPROTO      0x182   /* id 13 XModem/CRC, 12 Kermit */
#define T_X183          0x183   /* WORD 2000, WORD 2000, BYTE 20: not measured */
#define T_TXFLOW        0x202   /* id 11 standard, 12 a character, 13 a line */
#define T_TXCHAROPT     0x203   /* id 21 delay, 22 wait for echo */
#define T_TXCHARDELAY   0x204   /* tenths of a second */
#define T_TXLINEOPT     0x205   /* id 31 delay, 32 wait for prompt */
#define T_TXLINEDELAY   0x206
#define T_TXPROMPT      0x207   /* "^M", up to 0x21F */
#define T_TXWRAP        0x21F
#define T_TXWRAPCOL     0x220   /* WORD, 79 */
#define T_PHONE         0x282   /* 32 bytes */
#define T_TIMEOUT       0x2A2   /* seconds, at least 30 */
#define T_REDIAL        0x2A4
#define T_SIGNAL        0x2A5
#define T_MODEM         0x302   /* id 41 Hayes .. 44 None */
#define T_MODEMSTR      0x303   /* ten 32-byte commands, see term_modem_off */
#define T_FKVISIBLE     0x580   /* Keys Visible; 2 until the dialog is OK'd */
#define T_FKNAME        0x596   /* 4 levels x 8 keys x 20 bytes */
#define T_FKCMD         0x816   /* 4 levels x 8 keys x 44 bytes */

#define FK_NAME_LEN     20
#define FK_CMD_LEN      44

extern BYTE g_trm[TRM_SIZE];
extern HINSTANCE g_inst;

#define TB(off)         (g_trm[off])
#define TW(off)         (*(WORD *)&g_trm[off])
#define TS(off)         ((char *)&g_trm[off])

int  term_modem_off(int id);        /* Modem Commands id 10..21 -> offset */
void term_defaults(void);

/* ---- the screen, termemu.c ------------------------------------------- */

#define ROWS            25

extern HWND g_term;                 /* the DC_Term window */
extern int  g_cols;                 /* 80 or 132 */
extern int  g_cellw, g_cellh;

BOOL emu_init(void);                /* allocate the buffer for g_trm */
BOOL emu_fits(void);                /* the buffer is the shape g_trm asks for */
void emu_free(void);
void emu_reset(void);
void emu_feed(const char FAR *p, int n);     /* bytes from the line */
void emu_local(const char FAR *p, int n);    /* bytes shown, not sent */
void emu_clear_buffer(void);
void emu_font(void);                /* the settings' font, and the cell */
void emu_layout(void);              /* scroll ranges, after a size change */
int  emu_key(WPARAM vk);            /* a key the remote wants; TRUE if sent */
void emu_blink(void);               /* the timer, half a second */
void emu_select_all(void);
HGLOBAL emu_selection(void);        /* CF_TEXT of the selection, or 0 */
BOOL emu_has_selection(void);
LONG FAR PASCAL _export TermProc(HWND, UINT, UINT, LONG);

/* ---- the line, terminal.c --------------------------------------------- */

extern int g_comm;                  /* OpenComm's id, or -1 */
void com_send(const char FAR *p, int n);        /* to the remote */
void com_send_typed(const char FAR *p, int n);  /* with echo and CR/LF */
void term_status(const char *what, const char *name);
void term_status_bytes(long n);
void term_status_retries(int n);
void term_status_off(void);
void term_beep(void);
int  term_box(int id, UINT flags, const char *arg);

/* ---- the transfers, termxfer.c ----------------------------------------- */

#define XF_NONE         0
#define XF_SENDTEXT     1
#define XF_RECVTEXT     2
#define XF_VIEW         3
#define XF_SENDBIN      4
#define XF_RECVBIN      5

extern int  g_xfer;                 /* what is going on, XF_ */
extern BOOL g_xfer_paused;

BOOL xfer_send_text(const char *path, BOOL append_lf, BOOL strip_lf);
BOOL xfer_recv_text(const char *path, BOOL append, BOOL controls,
                    BOOL table);
BOOL xfer_view(const char *path);
BOOL xfer_send_bin(const char *path);
BOOL xfer_recv_bin(const char *path);
void xfer_tick(void);               /* the timer: pacing and timeouts */
BOOL xfer_rx(const char FAR *p, int n);  /* TRUE if it took the bytes */
void xfer_capture(const char FAR *p, int n);    /* receive text file */
void xfer_stop(BOOL quiet);
void xfer_host_name(const char *name);  /* Send Binary's Host File */

#endif
