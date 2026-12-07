/*
 * termxfer.c - Terminal's file transfers. Milestone 17.9.
 *
 * Three text transfers - send, receive and view - and two binary
 * protocols, XModem/CRC and Kermit. Every one is a state machine driven
 * by the timer and by bytes arriving, because a Win16 program may not
 * block: the real one polled its line from its message loop, and this
 * one is called from the same two places.
 *
 * ---------------------------------------------------------------------
 * WHAT IS MEASURED, AND WHAT IS NOT
 * ---------------------------------------------------------------------
 * The settings the text transfers obey are the real one's, at the
 * offsets term.h records, and so are the options its own file dialog
 * templates offer: Append LF and Strip LF for sending; Append File, Save
 * Controls and Table Format for receiving; a Host File name for a binary
 * send. The status line's words are its strings.
 *
 * The PROTOCOLS are their published specifications - XModem with the
 * CRC-16 of the XModem documents, and Kermit as the Kermit Protocol
 * Manual describes its basic form: 94-byte packets, a one-character
 * checksum, control prefixing with '#'. What the real one negotiated
 * beyond that basic form is not measured; a remote that asks for more
 * is told no, which every Kermit must accept.
 *
 * What "Table Format" does to received text - runs of two or more
 * spaces become one tab - is chosen: the name is the real one's and the
 * behaviour is what the name says.
 */
#include <windows.h>
#include <string.h>
#include <stdio.h>
#include "term.h"

int  g_xfer = XF_NONE;
BOOL g_xfer_paused;

static HFILE g_fh = HFILE_ERROR;
static char  g_name[144];
static long  g_bytes;
static BYTE  g_buf[1100];
static int   g_buflen, g_bufat;
static BOOL  g_eof;

/* text options */
static BOOL  g_append_lf, g_strip_lf, g_controls, g_table;
static BOOL  g_after_cr;            /* the last byte sent was a CR */
static DWORD g_wait_until;          /* pacing: not before this tick */
static BOOL  g_wait_echo;           /* a character is waiting for its echo */
static BYTE  g_echo_of;
static BOOL  g_wait_prompt;
static char  g_prompt[24];
static int   g_prompt_at;
static int   g_col;                 /* for word wrap */
static int   g_spaces;              /* table format: pending spaces */

/* ---- helpers ------------------------------------------------------------ */

static BOOL fill(void)
{
    int n;

    if (g_bufat < g_buflen) return TRUE;
    if (g_eof || g_fh == HFILE_ERROR) return FALSE;
    n = _lread(g_fh, g_buf, 512);
    if (n <= 0) { g_eof = TRUE; return FALSE; }
    g_buflen = n;
    g_bufat = 0;
    return TRUE;
}

static void close_file(void)
{
    if (g_fh != HFILE_ERROR) _lclose(g_fh);
    g_fh = HFILE_ERROR;
}

static const char *base_of(const char *path)
{
    const char *p = path, *q;

    for (q = path; *q; q++) if (*q == '\\' || *q == ':') p = q + 1;
    return p;
}

static void begin(int kind, const char *path, int what)
{
    char s[40];

    g_xfer = kind;
    g_xfer_paused = FALSE;
    g_bytes = 0;
    g_buflen = g_bufat = 0;
    g_eof = FALSE;
    g_after_cr = FALSE;
    g_wait_until = 0;
    g_wait_echo = FALSE;
    g_wait_prompt = FALSE;
    g_col = 0;
    g_spaces = 0;
    lstrcpy(g_name, (LPSTR)path);
    LoadString(g_inst, what, s, sizeof s);
    term_status(s, base_of(path));
}

void xfer_stop(BOOL quiet)
{
    (void)quiet;
    if (g_xfer == XF_RECVTEXT && g_spaces) {
        char sp[80];
        int n = g_spaces < 80 ? g_spaces : 79;

        _fmemset(sp, ' ', n);
        _lwrite(g_fh, sp, n);
    }
    close_file();
    g_xfer = XF_NONE;
    g_xfer_paused = FALSE;
    term_status_off();
}

/* "^M" and its kind, the notation the settings carry control
   characters in. */
static int decode_carets(const char *in, char *out, int max)
{
    int n = 0;

    while (*in && n < max) {
        if (in[0] == '^' && in[1]) {
            out[n++] = (char)(in[1] & 0x1F);
            in += 2;
        } else {
            out[n++] = *in++;
        }
    }
    return n;
}

/* ---- sending a text file ------------------------------------------------ */

BOOL xfer_send_text(const char *path, BOOL append_lf, BOOL strip_lf)
{
    OFSTRUCT of;

    g_fh = OpenFile((LPSTR)path, &of, OF_READ);
    if (g_fh == HFILE_ERROR) { term_box(484, MB_OK | MB_ICONEXCLAMATION,
                                        NULL); return FALSE; }
    begin(XF_SENDTEXT, path, 163);
    g_append_lf = append_lf;
    g_strip_lf = strip_lf;
    g_prompt_at = 0;
    {
        int n = decode_carets(TS(T_TXPROMPT), g_prompt, sizeof g_prompt - 1);
        g_prompt[n] = 0;
    }
    return TRUE;
}

static void send_byte(BYTE c)
{
    char s[2];
    int n = 0;

    if (c == '\n' && g_after_cr && g_strip_lf) { g_after_cr = FALSE; return; }
    s[n++] = (char)c;
    if (c == '\r' && g_append_lf) s[n++] = '\n';
    g_after_cr = c == '\r';
    com_send_typed(s, n);
    g_bytes += n;
}

static void send_text_tick(void)
{
    int budget = 64;
    BYTE flow = TB(T_TXFLOW);

    while (budget-- > 0) {
        BYTE c;

        if (g_xfer_paused || g_wait_echo || g_wait_prompt) break;
        if (g_wait_until && GetTickCount() < g_wait_until) break;
        g_wait_until = 0;
        if (!fill()) { xfer_stop(FALSE); return; }
        c = g_buf[g_bufat++];

        /* word wrap outgoing text at the column */
        if (TB(T_TXWRAP) && c != '\r' && c != '\n') {
            if (g_col >= (int)TW(T_TXWRAPCOL)) { send_byte('\r'); g_col = 0; }
        }
        if (c == '\r' || c == '\n') g_col = 0; else g_col++;

        send_byte(c);
        if (flow == 12) {                       /* a character at a time */
            if (TB(T_TXCHAROPT) == 22) { g_wait_echo = TRUE; g_echo_of = c; }
            else g_wait_until = GetTickCount() + TB(T_TXCHARDELAY) * 100L;
            break;
        }
        if (flow == 13 && c == '\r') {          /* a line at a time */
            if (TB(T_TXLINEOPT) == 32) { g_wait_prompt = TRUE;
                                         g_prompt_at = 0; }
            else g_wait_until = GetTickCount() + TB(T_TXLINEDELAY) * 100L;
            break;
        }
    }
    term_status_bytes(g_bytes);
}

/* ---- receiving a text file ---------------------------------------------- */

BOOL xfer_recv_text(const char *path, BOOL append, BOOL controls, BOOL table)
{
    OFSTRUCT of;

    g_fh = HFILE_ERROR;
    if (append) {
        g_fh = OpenFile((LPSTR)path, &of, OF_WRITE);
        if (g_fh != HFILE_ERROR) _llseek(g_fh, 0L, 2);
    }
    if (g_fh == HFILE_ERROR) g_fh = OpenFile((LPSTR)path, &of, OF_CREATE);
    if (g_fh == HFILE_ERROR) { term_box(481, MB_OK | MB_ICONEXCLAMATION,
                                        NULL); return FALSE; }
    begin(XF_RECVTEXT, path, 164);
    g_controls = controls;
    g_table = table;
    return TRUE;
}

void xfer_capture(const char FAR *p, int n)
{
    char out[300];
    int k = 0;

    if (g_xfer != XF_RECVTEXT || g_xfer_paused) return;
    while (n-- > 0) {
        BYTE c = (BYTE)*p++;

        if (!g_controls && c < 32 && c != '\r' && c != '\n' && c != '\t'
            && c != 12)
            continue;
        if (g_table) {
            if (c == ' ') { g_spaces++; continue; }
            if (g_spaces == 1) out[k++] = ' ';
            else if (g_spaces > 1) out[k++] = '\t';
            g_spaces = 0;
        }
        out[k++] = (char)c;
        if (k > (int)sizeof out - 4) {
            _lwrite(g_fh, out, k); g_bytes += k; k = 0;
        }
    }
    if (k) { _lwrite(g_fh, out, k); g_bytes += k; }
    term_status_bytes(g_bytes);
}

/* ---- viewing a text file ------------------------------------------------- */

BOOL xfer_view(const char *path)
{
    OFSTRUCT of;

    g_fh = OpenFile((LPSTR)path, &of, OF_READ);
    if (g_fh == HFILE_ERROR) { term_box(484, MB_OK | MB_ICONEXCLAMATION,
                                        NULL); return FALSE; }
    begin(XF_VIEW, path, 165);
    return TRUE;
}

static void view_tick(void)
{
    int n;

    if (g_xfer_paused) return;
    if (!fill()) { xfer_stop(FALSE); return; }
    n = g_buflen - g_bufat;
    if (n > 128) n = 128;
    emu_local((char FAR *)g_buf + g_bufat, n);
    g_bufat += n;
    g_bytes += n;
    term_status_bytes(g_bytes);
}

/* ---- XModem/CRC ---------------------------------------------------------- */

#define SOH 0x01
#define STX 0x02
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18

static int   g_proto;               /* 13 xmodem, 12 kermit */
static int   g_xstate;
static BYTE  g_blk;
static BOOL  g_crc;
static int   g_retries;
static DWORD g_deadline;
static BYTE  g_pkt[140];
static int   g_pktlen;

#define XS_WAITSTART    1           /* sender: for 'C' or NAK */
#define XS_WAITACK      2
#define XS_WAITEOTACK   3
#define XR_START        10          /* receiver: asking */
#define XR_BLOCK        11

static WORD crc16(const BYTE *p, int n)
{
    WORD crc = 0;
    int i;

    while (n-- > 0) {
        crc ^= (WORD)*p++ << 8;
        for (i = 0; i < 8; i++)
            crc = (crc & 0x8000) ? (WORD)((crc << 1) ^ 0x1021)
                                 : (WORD)(crc << 1);
    }
    return crc;
}

static void fail(int id)
{
    char name[144];

    lstrcpy(name, g_name);
    close_file();
    g_xfer = XF_NONE;
    term_status_off();
    term_box(id, MB_OK | MB_ICONEXCLAMATION, base_of(name));
}

static void x_build_block(void)
{
    int n, i;

    n = 0;
    while (n < 128) {
        if (!fill()) break;
        g_pkt[3 + n++] = g_buf[g_bufat++];
    }
    if (n == 0) { g_pktlen = 0; return; }
    for (i = n; i < 128; i++) g_pkt[3 + i] = 0x1A;
    g_pkt[0] = SOH;
    g_pkt[1] = g_blk;
    g_pkt[2] = (BYTE)~g_blk;
    if (g_crc) {
        WORD c = crc16(g_pkt + 3, 128);

        g_pkt[131] = (BYTE)(c >> 8);
        g_pkt[132] = (BYTE)c;
        g_pktlen = 133;
    } else {
        BYTE s = 0;

        for (i = 0; i < 128; i++) s += g_pkt[3 + i];
        g_pkt[131] = s;
        g_pktlen = 132;
    }
    g_bytes += n;
}

static void x_send_pkt(void)
{
    com_send((char FAR *)g_pkt, g_pktlen);
    g_deadline = GetTickCount() + 10000L;
}

/* ---- Kermit, the basic form ---------------------------------------------- */

#define KMAXL   94
#define tochar(x)   ((BYTE)((x) + 32))
#define unchar(x)   ((int)(x) - 32)
#define ctl(x)      ((BYTE)((x) ^ 64))

static int   g_kseq;
static BYTE  g_rx[200];             /* a packet being received */
static int   g_rxlen;
static BOOL  g_inpkt;
static char  g_host[64];            /* the name the remote is told */

#define KS_S    20                  /* sender: S sent, waiting */
#define KS_F    21
#define KS_D    22
#define KS_Z    23
#define KS_B    24
#define KR_S    30                  /* receiver: waiting for S */
#define KR_FD   31                  /* for F, D, Z or B */

static void k_send(BYTE type, const BYTE *data, int n)
{
    BYTE p[KMAXL + 8];
    int i, s = 0, len = n + 3;

    p[0] = SOH;
    p[1] = tochar(len);
    p[2] = tochar(g_kseq);
    p[3] = type;
    for (i = 0; i < n; i++) p[4 + i] = data[i];
    for (i = 1; i < 4 + n; i++) s += p[i];
    p[4 + n] = tochar((s + ((s & 192) >> 6)) & 63);
    p[5 + n] = '\r';
    _fmemcpy(g_pkt, p, 6 + n);
    g_pktlen = 6 + n;
    com_send((char FAR *)p, 6 + n);
    g_deadline = GetTickCount() + 10000L;
}

static void k_resend(void)
{
    com_send((char FAR *)g_pkt, g_pktlen);
    g_deadline = GetTickCount() + 10000L;
}

static int k_params(BYTE *d)
{
    d[0] = tochar(KMAXL);           /* MAXL */
    d[1] = tochar(10);              /* TIME */
    d[2] = tochar(0);               /* NPAD */
    d[3] = ctl(0);                  /* PADC */
    d[4] = tochar(13);              /* EOL */
    d[5] = '#';                     /* QCTL */
    return 6;
}

/* Encode file data into a D packet's field. */
static int k_encode(BYTE *out)
{
    int n = 0;

    while (n < KMAXL - 8) {
        BYTE c, lo;

        if (!fill()) break;
        c = g_buf[g_bufat++];
        lo = (BYTE)(c & 0x7F);
        g_bytes++;
        if (lo < 32 || lo == 127) {
            out[n++] = '#';
            out[n++] = ctl(c);
        } else if (lo == '#') {
            out[n++] = '#';
            out[n++] = c;
        } else {
            out[n++] = c;
        }
    }
    return n;
}

static void k_decode_write(const BYTE *d, int n)
{
    BYTE out[200];
    int k = 0, i;

    for (i = 0; i < n; i++) {
        BYTE c = d[i];

        if (c == '#' && i + 1 < n) {
            c = d[++i];
            if ((c & 0x7F) != '#') c = ctl(c);
        }
        out[k++] = c;
    }
    _lwrite(g_fh, out, k);
    g_bytes += k;
}

static void k_next_data(void)
{
    BYTE d[KMAXL];
    int n = k_encode(d);

    g_kseq = (g_kseq + 1) & 63;
    if (n) { g_xstate = KS_D; k_send('D', d, n); }
    else   { g_xstate = KS_Z; k_send('Z', NULL, 0); }
}

/* A whole packet has arrived in g_rx; act on it. */
static void k_packet(void)
{
    int len, seq, n, i, s = 0;
    BYTE type, *d;

    if (g_rxlen < 5) return;
    len = unchar(g_rx[1]);
    if (len < 3 || len + 2 > g_rxlen) return;
    for (i = 1; i < len + 1; i++) s += g_rx[i];
    if (g_rx[len + 1] != tochar((s + ((s & 192) >> 6)) & 63)) {
        if (g_xfer == XF_RECVBIN) k_send('N', NULL, 0);
        return;
    }
    seq = unchar(g_rx[2]);
    type = g_rx[3];
    d = g_rx + 4;
    n = len - 3;

    if (type == 'E') {
        char msg[100];

        n = n < 99 ? n : 99;
        _fmemcpy(msg, d, n);
        msg[n] = 0;
        close_file();
        g_xfer = XF_NONE;
        term_status_off();
        term_box(727, MB_OK | MB_ICONEXCLAMATION, msg);
        return;
    }

    if (g_xfer == XF_SENDBIN) {
        if (type == 'N') { k_resend(); return; }
        if (type != 'Y' || seq != g_kseq) return;
        g_retries = 0;
        switch (g_xstate) {
        case KS_S: {
            BYTE f[64];
            int k = 0;

            for (i = 0; g_host[i] && k < 60; i++) f[k++] = (BYTE)g_host[i];
            g_kseq = (g_kseq + 1) & 63;
            g_xstate = KS_F;
            k_send('F', f, k);
            break;
        }
        case KS_F:
        case KS_D:
            k_next_data();
            term_status_bytes(g_bytes);
            break;
        case KS_Z:
            g_kseq = (g_kseq + 1) & 63;
            g_xstate = KS_B;
            k_send('B', NULL, 0);
            break;
        case KS_B:
            xfer_stop(FALSE);
            break;
        }
        return;
    }

    /* receiving */
    if (seq != g_kseq) {
        /* a repeat of the last one: ACK it again */
        if (seq == ((g_kseq + 63) & 63)) {
            BYTE t = (BYTE)g_kseq;

            g_kseq = seq;
            k_send('Y', NULL, 0);
            g_kseq = t;
        }
        return;
    }
    g_retries = 0;
    switch (type) {
    case 'S': {
        BYTE p[8];

        k_send('Y', p, k_params(p));
        g_kseq = (g_kseq + 1) & 63;
        g_xstate = KR_FD;
        break;
    }
    case 'F':
        k_send('Y', NULL, 0);
        g_kseq = (g_kseq + 1) & 63;
        break;
    case 'D':
        if (g_fh != HFILE_ERROR) k_decode_write(d, n);
        k_send('Y', NULL, 0);
        g_kseq = (g_kseq + 1) & 63;
        term_status_bytes(g_bytes);
        break;
    case 'Z':
        k_send('Y', NULL, 0);
        g_kseq = (g_kseq + 1) & 63;
        close_file();
        break;
    case 'B':
        k_send('Y', NULL, 0);
        close_file();
        g_xfer = XF_NONE;
        term_status_off();
        break;
    default:
        k_send('N', NULL, 0);
    }
}

/* ---- starting a binary transfer ----------------------------------------- */

static void start_protocol(BOOL sending, const char *path)
{
    g_proto = TB(T_BINPROTO) == 12 ? 12 : 13;
    g_retries = 0;
    g_inpkt = FALSE;
    g_rxlen = 0;
    g_kseq = 0;
    if (g_proto == 13) {
        g_blk = 1;
        g_crc = TRUE;
        if (sending) {
            g_xstate = XS_WAITSTART;
            g_deadline = GetTickCount() + 60000L;
        } else {
            g_xstate = XR_START;
            g_deadline = 0;             /* ask at once */
        }
    } else if (sending) {
        BYTE p[8];

        g_xstate = KS_S;
        k_send('S', p, k_params(p));
    } else {
        g_xstate = KR_S;
        g_deadline = GetTickCount() + 60000L;
    }
    (void)path;
}

BOOL xfer_send_bin(const char *path)
{
    OFSTRUCT of;
    const char *b;
    int i;

    g_fh = OpenFile((LPSTR)path, &of, OF_READ);
    if (g_fh == HFILE_ERROR) { term_box(484, MB_OK | MB_ICONEXCLAMATION,
                                        NULL); return FALSE; }
    begin(XF_SENDBIN, path, 163);
    if (!g_host[0]) {
        b = base_of(path);
        for (i = 0; b[i] && i < 63; i++) g_host[i] = b[i];
        g_host[i] = 0;
        AnsiUpper(g_host);
    }
    start_protocol(TRUE, path);
    return TRUE;
}

BOOL xfer_recv_bin(const char *path)
{
    OFSTRUCT of;

    g_fh = OpenFile((LPSTR)path, &of, OF_CREATE);
    if (g_fh == HFILE_ERROR) { term_box(481, MB_OK | MB_ICONEXCLAMATION,
                                        NULL); return FALSE; }
    begin(XF_RECVBIN, path, 164);
    start_protocol(FALSE, path);
    return TRUE;
}

void xfer_host_name(const char *name)
{
    int i;

    for (i = 0; name && name[i] && i < 63; i++) g_host[i] = name[i];
    g_host[i] = 0;
}

/* ---- the line, for the binary protocols ---------------------------------- */

static void x_receive_byte(BYTE c)
{
    if (g_xfer == XF_SENDBIN) {
        switch (g_xstate) {
        case XS_WAITSTART:
            if (c == 'C' || c == NAK) {
                g_crc = c == 'C';
                x_build_block();
                if (!g_pktlen) { BYTE e = EOT; com_send((char FAR *)&e, 1);
                                 g_xstate = XS_WAITEOTACK; return; }
                g_xstate = XS_WAITACK;
                x_send_pkt();
            } else if (c == CAN) {
                fail(725);
            }
            return;
        case XS_WAITACK:
            if (c == ACK) {
                g_retries = 0;
                g_blk++;
                term_status_bytes(g_bytes);
                x_build_block();
                if (!g_pktlen) {
                    BYTE e = EOT;

                    com_send((char FAR *)&e, 1);
                    g_xstate = XS_WAITEOTACK;
                    g_deadline = GetTickCount() + 10000L;
                    return;
                }
                x_send_pkt();
            } else if (c == NAK) {
                if (++g_retries > 10) { fail(723); return; }
                term_status_retries(g_retries);
                x_send_pkt();
            } else if (c == CAN) {
                fail(725);
            }
            return;
        case XS_WAITEOTACK:
            if (c == ACK) xfer_stop(FALSE);
            else if (c == NAK) { BYTE e = EOT; com_send((char FAR *)&e, 1); }
            return;
        }
        return;
    }

    /* receiving: gather a block */
    if (g_xstate == XR_START || g_xstate == XR_BLOCK) {
        if (g_rxlen == 0) {
            if (c == EOT) {
                BYTE a = ACK;

                com_send((char FAR *)&a, 1);
                xfer_stop(FALSE);
                return;
            }
            if (c == CAN) { fail(724); return; }
            if (c != SOH) return;
        }
        g_rx[g_rxlen++] = c;
        g_deadline = GetTickCount() + 10000L;
        if (g_rxlen == (g_crc ? 133 : 132)) {
            BOOL ok = g_rx[1] == (BYTE)~g_rx[2];
            BYTE r;

            if (ok && g_crc) {
                WORD crc = crc16(g_rx + 3, 128);

                ok = g_rx[131] == (BYTE)(crc >> 8) && g_rx[132] == (BYTE)crc;
            } else if (ok) {
                BYTE s = 0;
                int i;

                for (i = 0; i < 128; i++) s += g_rx[3 + i];
                ok = g_rx[131] == s;
            }
            g_rxlen = 0;
            g_xstate = XR_BLOCK;
            if (ok && g_rx[1] == g_blk) {
                _lwrite(g_fh, g_rx + 3, 128);
                g_bytes += 128;
                g_blk++;
                g_retries = 0;
                r = ACK;
                term_status_bytes(g_bytes);
            } else if (ok && g_rx[1] == (BYTE)(g_blk - 1)) {
                r = ACK;                    /* a repeat */
            } else {
                if (++g_retries > 10) { fail(723); return; }
                term_status_retries(g_retries);
                r = NAK;
            }
            com_send((char FAR *)&r, 1);
        }
    }
}

BOOL xfer_rx(const char FAR *p, int n)
{
    if (g_xfer == XF_SENDTEXT) {
        int i;

        for (i = 0; i < n; i++) {
            BYTE c = (BYTE)p[i];

            if (g_wait_echo && c == g_echo_of) g_wait_echo = FALSE;
            if (g_wait_prompt && g_prompt[0]) {
                if (c == (BYTE)g_prompt[g_prompt_at]) {
                    if (!g_prompt[++g_prompt_at]) g_wait_prompt = FALSE;
                } else {
                    g_prompt_at = c == (BYTE)g_prompt[0];
                }
            }
        }
        return FALSE;
    }
    if (g_xfer != XF_SENDBIN && g_xfer != XF_RECVBIN) return FALSE;

    while (n-- > 0) {
        BYTE c = (BYTE)*p++;

        if (g_proto == 13) {
            x_receive_byte(c);
            if (g_xfer == XF_NONE) break;
            continue;
        }
        /* Kermit: a packet runs from SOH to its end-of-line */
        if (c == SOH) { g_inpkt = TRUE; g_rxlen = 0; }
        if (!g_inpkt) continue;
        if (g_rxlen < (int)sizeof g_rx) g_rx[g_rxlen++] = c;
        if (c == '\r') {
            g_inpkt = FALSE;
            k_packet();
            g_rxlen = 0;
            if (g_xfer == XF_NONE) break;
        }
    }
    return TRUE;
}

/* ---- the timer ------------------------------------------------------------ */

void xfer_tick(void)
{
    DWORD now = GetTickCount();

    switch (g_xfer) {
    case XF_SENDTEXT: send_text_tick(); return;
    case XF_VIEW:     view_tick(); return;
    case XF_SENDBIN:
    case XF_RECVBIN:  break;
    default:          return;
    }
    if (g_xfer_paused) return;

    if (g_proto == 13 && g_xfer == XF_RECVBIN && g_xstate == XR_START) {
        if (!g_deadline || now >= g_deadline) {
            BYTE c;

            if (++g_retries > 10) { fail(723); return; }
            if (g_retries > 4) g_crc = FALSE;
            c = g_crc ? 'C' : NAK;
            com_send((char FAR *)&c, 1);
            g_deadline = now + 3000L;
        }
        return;
    }
    if (g_deadline && now >= g_deadline) {
        if (++g_retries > 10) {
            fail(g_xfer == XF_SENDBIN ? 389 : 390);
            return;
        }
        term_status_retries(g_retries);
        if (g_proto == 12) {
            if (g_xfer == XF_SENDBIN) k_resend();
            else { k_send('N', NULL, 0); }
        } else if (g_xfer == XF_SENDBIN && g_xstate == XS_WAITACK) {
            x_send_pkt();
        } else if (g_xfer == XF_RECVBIN) {
            BYTE r = NAK;

            g_rxlen = 0;
            com_send((char FAR *)&r, 1);
            g_deadline = now + 10000L;
        } else {
            g_deadline = now + 10000L;
        }
    }
}
