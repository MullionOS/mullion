/*
 * comm.c - the Win16 COMM API, over the 16550 in uart.c.
 *
 * Milestone 16.26. Seventeen entry points, sixteen of them one
 * contiguous run of ordinals in USER, and what they are FOR was
 * measured before any of this was written: six binaries in the whole
 * 3.11 distribution import one, and they split cleanly in two.
 * CARDFILE, PRINTMAN and MAIN.CPL open, write, check the error word
 * and close - they are printing to a serial printer and never read a
 * byte. TERMINAL, RASSER and RASMXS read as well, set event masks and
 * send breaks.
 *
 * So the API has two shapes of caller and both are here. What is NOT
 * here is any of the network redirector that sits beside it in USER's
 * ordinal space - that is an explicit non-goal, and the WNet calls are
 * refused rather than absent for the same reason printing is: the
 * loader will not run a module one import short, so a refusal is
 * "this does nothing" where an absence is "the program does not
 * start".
 *
 * **SetCommState IS THE ONE CALL THAT DOES NOT TAKE A DEVICE ID**, and
 * that is not a slip in the header. The id is the DCB's own `Id`
 * field, so a program configures a port by filling in a structure that
 * names it. Every other call in the set takes the id as its first
 * argument. A wrapper that added one would compile, run, and configure
 * whichever port the caller last opened.
 */

#include "task.h"
#include "comm.h"

#include "io.h"
#include "kalloc.h"
#include "serial.h"
#include "uart.h"
#include "user.h"
#include "win16kernel.h"
#include "win16seg.h"

#define COMM_MAX      UART_MAX

/*
 * **WHAT SetCommEventMask RETURNS IS A WINDOW INTO THE DRIVER.**
 *
 * The SDK says it answers a far pointer to the event WORD, and a
 * program is supposed to read that word and nothing else. TERMINAL.EXE
 * does something else: it calls SetCommEventMask(cid, 0), adds 0x23 to
 * the offset it got back, reads that byte and tests bit 7. Bit 7 of a
 * 16550's modem status register is carrier detect, and the function
 * that does it feeds TERMINAL's carrier indicator.
 *
 * Measured by disassembling the call site rather than inferred - see
 * "The port that was already there" in CLAUDE.md - and it means the
 * LAYOUT of this block is part of the interface for at least one
 * shipped application. So the block is laid out deliberately: the
 * event word first, because that is documented, and the live modem
 * status at offset 0x23, because that is what TERMINAL reads. A block
 * of zeros would work too and would report no carrier for ever, which
 * is merely true rather than right.
 */
#define EVT_BLOCK_SIZE   0x40
#define EVT_MSR_OFFSET   0x23

struct comm {
    int      used;
    int      task;              /* which task opened it */
    int      port;              /* the uart.c index                    */
    DCB16    dcb;
    WORD     evtmask;
    WORD     events;            /* accumulated, cleared when read      */
    WORD     err;

    WORD     evtsel;            /* the block SetCommEventMask hands out */
    uint8_t *evt;

    HWND     notify;
    int      wnotify;           /* bytes of room to notify at          */
    int      notify_outq;
    WORD     last_evt;
};

static struct comm g_comm[COMM_MAX];

static struct comm *of(int id)
{
    if (id < 0 || id >= COMM_MAX) return 0;
    if (!g_comm[id].used) return 0;
    return &g_comm[id];
}

void comm_init(void)
{
    int i;
    for (i = 0; i < COMM_MAX; i++) g_comm[i].used = 0;
}

/* ------------------------------------------------------------------ */

static void default_dcb(DCB16 *d, int id)
{
    int i;
    uint8_t *p = (uint8_t *)d;

    for (i = 0; i < (int)sizeof *d; i++) p[i] = 0;

    /*
     * 9600 8N1, which is what a DCB arrives holding if the program
     * never calls SetCommState. XON and XOFF are the ASCII control
     * characters rather than zero, because a program that turns
     * software flow control on without setting them would otherwise be
     * flow-controlling on NUL.
     */
    d->Id       = (BYTE)id;
    d->BaudRate = 9600;
    d->ByteSize = 8;
    d->Parity   = NOPARITY;
    d->StopBits = ONESTOPBIT;
    d->XonChar  = 0x11;
    d->XoffChar = 0x13;
    d->XonLim   = 64;
    d->XoffLim  = 64;
    d->Flags1   = DCB_BINARY;
}

static int apply(struct comm *c)
{
    int parity = c->dcb.Parity;
    int stop   = c->dcb.StopBits == TWOSTOPBITS ? 2 : 1;

    if (c->dcb.ByteSize < 5 || c->dcb.ByteSize > 8) return IE_BYTESIZE;
    if (!c->dcb.BaudRate) return IE_BAUDRATE;
    if (uart_setup(c->port, c->dcb.BaudRate, c->dcb.ByteSize,
                   parity, stop) < 0)
        return IE_BAUDRATE;

    /*
     * fRtsDisable and fDtrDisable are the sense a modern reader gets
     * backwards: the bit SET means the line is DOWN. TERMINAL sets
     * both on the way out, which is how it hangs up, so getting the
     * sense wrong leaves a modem connected after the program has gone.
     */
    uart_set_rts(c->port, !(c->dcb.Flags1 & DCB_RTSDISABLE));
    uart_set_dtr(c->port, !(c->dcb.Flags1 & DCB_DTRDISABLE));
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * A device name is "COMn" or "LPTn", optionally with a colon, and the
 * digit is ONE-BASED where every id in this file is zero-based. That
 * off-by-one is the whole of the name parsing and it is the part worth
 * being careful about: COM1 is id 0.
 */
static int parse_name(const char *s, int *is_lpt)
{
    int n;

    *is_lpt = 0;
    if (!s) return -1;

    if ((s[0] == 'C' || s[0] == 'c') &&
        (s[1] == 'O' || s[1] == 'o') &&
        (s[2] == 'M' || s[2] == 'm')) {
        n = s[3] - '0';
    } else if ((s[0] == 'L' || s[0] == 'l') &&
               (s[1] == 'P' || s[1] == 'p') &&
               (s[2] == 'T' || s[2] == 't')) {
        *is_lpt = 1;
        n = s[3] - '0';
    } else {
        return -1;
    }

    if (n < 1 || n > 9) return -1;
    if (s[4] && s[4] != ':') return -1;
    return n - 1;
}

int comm_open(const char *name, WORD inq, WORD outq)
{
    int id, is_lpt, rc;
    struct comm *c;

    id = parse_name(name, &is_lpt);
    if (id < 0) return IE_BADID;

    /*
     * **A PARALLEL PORT IS REFUSED, AND THAT IS THE NON-GOAL RATHER
     * THAN A GAP.** Three of the six callers here open one in order to
     * print, and printing has been off the list since the start.
     * IE_HARDWARE is the true answer - "the device is not present" -
     * and it is what a 1993 program got from a machine with no such
     * port, so it is handled rather than reported as an error nobody
     * can explain.
     */
    if (is_lpt) {
        kprintf("comm: %s refused - there is no parallel port, "
                "and printing is not a goal\n", name);
        return IE_HARDWARE;
    }

    if (id >= COMM_MAX) return IE_BADID;
    c = &g_comm[id];
    if (c->used) return IE_OPEN;

    rc = uart_open(id, inq, outq);
    if (rc == -2) {
        kprintf("comm: %s refused - it is the kernel's log port\n", name);
        return IE_HARDWARE;
    }
    if (rc == -1) return IE_HARDWARE;
    if (rc == -3) return IE_OPEN;
    if (rc < 0)   return IE_MEMORY;

    c->used    = 1;
    c->task    = task_cur();
    c->port    = id;
    c->evtmask = 0;
    c->events  = 0;
    c->err     = 0;
    c->notify  = 0;
    c->wnotify = 0;
    c->last_evt = 0;
    default_dcb(&c->dcb, id);
    apply(c);

    /*
     * The event block is real Win16 memory with a real selector,
     * because a far pointer is what SetCommEventMask answers with and
     * a program will dereference it. Same move as the LOGFONT
     * EnumFontFamilies hands out in 16.15 and the CREATESTRUCT in 16.18,
     * and for the same reason: a flat pointer is not a thing 16-bit
     * code can follow.
     */
    c->evtsel = W16GlobalAlloc(0x0042 /* GMEM_MOVEABLE|ZEROINIT */,
                               EVT_BLOCK_SIZE);
    c->evt = c->evtsel ? (uint8_t *)w16_ptr((DWORD)c->evtsel << 16) : 0;

    kprintf("comm: %s open as id %d\n", name, id);
    return id;
}

int comm_close(int id)
{
    struct comm *c = of(id);

    if (!c) return IE_NOPEN;

    uart_close(c->port);
    if (c->evtsel) W16GlobalFree(c->evtsel);
    c->evtsel = 0;
    c->evt = 0;
    c->used = 0;
    return 0;
}

int comm_read(int id, void *buf, int n)
{
    struct comm *c = of(id);
    int got;

    if (!c) return IE_NOPEN;
    if (n <= 0) return 0;

    got = uart_read(c->port, (uint8_t *)buf, n);
    if (got < 0) return IE_NOPEN;

    /*
     * **A NEGATIVE RETURN FROM ReadComm IS NOT AN ERROR CODE, IT IS A
     * COUNT WITH A FLAG.** The documented behaviour is that the
     * absolute value is how many bytes were read and the sign says an
     * error occurred as well, which GetCommError then reports. A
     * reader that treats a negative as a failure and discards the
     * buffer loses good bytes on the first parity error.
     */
    if (uart_get(c->port) && uart_get(c->port)->err)
        return -got;
    return got;
}

int comm_write(int id, const void *buf, int n)
{
    struct comm *c = of(id);
    int put;

    if (!c) return IE_NOPEN;
    if (n <= 0) return 0;

    put = uart_write(c->port, (const uint8_t *)buf, n);
    if (put < 0) return IE_NOPEN;
    if (put < n) c->err |= CE_TXFULL;
    return put;
}

int comm_get_state(int id, DCB16 *dcb)
{
    struct comm *c = of(id);
    int i;

    if (!c) return IE_NOPEN;
    for (i = 0; i < (int)sizeof *dcb; i++)
        ((uint8_t *)dcb)[i] = ((const uint8_t *)&c->dcb)[i];
    return 0;
}

int comm_set_state(const DCB16 *dcb)
{
    struct comm *c;
    int i;

    /* The id is in the structure. See the file header. */
    c = of(dcb->Id);
    if (!c) return IE_NOPEN;

    for (i = 0; i < (int)sizeof *dcb; i++)
        ((uint8_t *)&c->dcb)[i] = ((const uint8_t *)dcb)[i];
    return apply(c);
}

int comm_get_error(int id, COMSTAT16 *stat)
{
    struct comm *c = of(id);
    struct uart *u;
    WORD err;

    if (!c) return IE_NOPEN;
    u = uart_get(c->port);

    err = (WORD)(c->err | (u ? u->err : 0));
    c->err = 0;
    if (u) u->err = 0;

    if (stat) {
        uint8_t msr = uart_modem(c->port);
        stat->status   = 0;
        /* status bit 0 is fCtsHold and bit 1 fDsrHold: transmission is
           held up waiting for a line that is not there. */
        if (uart_tx_queued(c->port) && !(msr & MSR_CTS)) stat->status |= 0x01;
        if (uart_tx_queued(c->port) && !(msr & MSR_DSR)) stat->status |= 0x02;
        stat->cbInQue  = (WORD)uart_rx_queued(c->port);
        stat->cbOutQue = (WORD)uart_tx_queued(c->port);
    }

    /*
     * **GetCommError CLEARS WHAT IT REPORTS**, which is why a program
     * calls it in its message loop rather than only when something has
     * gone wrong: it is how the driver is told the error was noticed.
     * A version that only reported would leave every error latched for
     * ever after the first one.
     */
    return (int)err;
}

/*
 * The queue codes are the documented pair and they are easy to swap:
 * 0 is the TRANSMIT queue and 1 is the RECEIVE queue. TERMINAL flushes
 * both on the way out, one after the other, so it would survive them
 * being the wrong way round - which is exactly why the constant is
 * written down here rather than inferred from a program that cannot
 * tell.
 */
int comm_flush(int id, int queue)
{
    struct comm *c = of(id);

    if (!c) return IE_NOPEN;
    if (queue == 0)      uart_flush_tx(c->port);
    else if (queue == 1) uart_flush_rx(c->port);
    else return IE_BADID;
    return 0;
}

int comm_set_break(int id)
{
    struct comm *c = of(id);
    if (!c) return IE_NOPEN;
    uart_set_break(c->port, 1);
    return 0;
}

int comm_clear_break(int id)
{
    struct comm *c = of(id);
    if (!c) return IE_NOPEN;
    uart_set_break(c->port, 0);
    return 0;
}

/*
 * TransmitCommChar puts a character AT THE FRONT of the transmit
 * queue, not the back - it is how XOFF gets out past a queue full of
 * data the receiver has asked us to stop sending. Nothing in the
 * distribution imports it; it is here because it is four lines and
 * because a queue that can only be appended to could not do what the
 * call is named for.
 */
int comm_transmit_char(int id, char ch)
{
    struct comm *c = of(id);
    uint8_t b = (uint8_t)ch;

    if (!c) return IE_NOPEN;
    if (uart_tx_queued(c->port) >= 1) {
        /* There is no front-insert on the ring, so the honest answer
           for a busy queue is the documented refusal rather than a
           character sent late and out of order. */
        c->err |= CE_TXFULL;
        return IE_DEFAULT;
    }
    return uart_write(c->port, &b, 1) == 1 ? 0 : IE_DEFAULT;
}

int comm_unget_char(int id, char ch)
{
    struct comm *c = of(id);
    if (!c) return IE_NOPEN;
    return uart_unget(c->port, (uint8_t)ch) == 0 ? 0 : IE_DEFAULT;
}

/* ------------------------------------------------------------------ */

static const char *skip_spaces(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == ',') p++;
    return p;
}

static const char *read_uint(const char *p, uint32_t *out)
{
    uint32_t v = 0;
    int any = 0;

    while (*p >= '0' && *p <= '9') { v = v * 10 + (uint32_t)(*p++ - '0'); any = 1; }
    if (any) *out = v;
    return p;
}

/*
 * BuildCommDCB parses the string DOS's MODE command took:
 *
 *     COM1:9600,n,8,1
 *
 * A baud rate under 110 is an ABBREVIATION rather than a rate - 96
 * means 9600, 12 means 1200 - which is the one rule in it nobody
 * guesses, and which exists because MODE accepted both.
 *
 * Nothing in the distribution imports this. It is here because it is
 * the only documented way to turn a settings string into a DCB, and
 * every INI file of the era stored one.
 */
int comm_build_dcb(const char *def, DCB16 *dcb)
{
    const char *p = def;
    uint32_t v;
    int id = 0, is_lpt;

    if (!def || !dcb) return IE_DEFAULT;

    default_dcb(dcb, 0);

    id = parse_name(p, &is_lpt);
    if (id >= 0) {
        dcb->Id = (BYTE)(is_lpt ? (id | LPTx) : id);
        p += 4;
        if (*p == ':') p++;
    }

    p = skip_spaces(p);
    v = 0;
    p = read_uint(p, &v);
    if (v) {
        static const uint32_t SHORT[] = {
            11, 110u, 15, 150u, 30, 300u, 60, 600u, 12, 1200u,
            24, 2400u, 48, 4800u, 96, 9600u, 19, 19200u
        };
        uint32_t i;
        for (i = 0; i < sizeof SHORT / sizeof SHORT[0]; i += 2)
            if (v == SHORT[i]) { v = SHORT[i + 1]; break; }
        dcb->BaudRate = (WORD)v;
    }

    p = skip_spaces(p);
    switch (*p) {
    case 'n': case 'N': dcb->Parity = NOPARITY;    p++; break;
    case 'o': case 'O': dcb->Parity = ODDPARITY;   p++; break;
    case 'e': case 'E': dcb->Parity = EVENPARITY;  p++; break;
    case 'm': case 'M': dcb->Parity = MARKPARITY;  p++; break;
    case 's': case 'S': dcb->Parity = SPACEPARITY; p++; break;
    default: break;
    }

    p = skip_spaces(p);
    v = 0;
    p = read_uint(p, &v);
    if (v >= 5 && v <= 8) dcb->ByteSize = (BYTE)v;

    p = skip_spaces(p);
    v = 0;
    read_uint(p, &v);
    if (v == 2)      dcb->StopBits = TWOSTOPBITS;
    else if (v == 1) dcb->StopBits = ONESTOPBIT;

    if (dcb->Parity != NOPARITY) dcb->Flags1 |= DCB_PARITY;
    return 0;
}

long comm_escape(int id, int fn)
{
    struct comm *c;

    /*
     * Three of these are asked of the SYSTEM rather than of a port,
     * and are answered before the id is looked up - which is what
     * makes them work with no port open at all. GETMAXCOM is how a
     * program builds the list in a settings dialog.
     */
    switch (fn) {
    case GETMAXCOM: {
        int i, max = -1;
        for (i = 0; i < UART_MAX; i++)
            if (uart_get(i)) max = i;
        return max;
    }
    case GETMAXLPT:
        /* No parallel port. -1 is the honest answer and is what a
           program checks for before offering one. */
        return -1;
    case GETBASEIRQ: {
        struct uart *u = uart_get(id);
        return u ? (long)u->irq : -1;
    }
    default:
        break;
    }

    c = of(id);
    if (!c) return IE_NOPEN;

    switch (fn) {
    case SETXOFF: uart_write(c->port, (const uint8_t *)&c->dcb.XoffChar, 1);
                  return 0;
    case SETXON:  uart_write(c->port, (const uint8_t *)&c->dcb.XonChar, 1);
                  return 0;
    case SETRTS:  uart_set_rts(c->port, 1); return 0;
    case CLRRTS:  uart_set_rts(c->port, 0); return 0;
    case SETDTR:  uart_set_dtr(c->port, 1); return 0;
    case CLRDTR:  uart_set_dtr(c->port, 0); return 0;
    case RESETDEV:
        /* Documented as a no-op for a serial port; it is for a printer
           that can be reset. Answering zero is the true answer. */
        return 0;
    default:
        kprintf("comm: EscapeCommFunction %d not implemented\n", fn);
        return IE_DEFAULT;
    }
}

/* ------------------------------------------------------------------ */

static WORD take_events(struct comm *c)
{
    struct uart *u = uart_get(c->port);
    WORD e;

    if (u) {
        c->events = (WORD)(c->events | u->evt);
        u->evt = 0;
    }
    e = c->events;
    return e;
}

WORD comm_get_event_mask(int id, int clear)
{
    struct comm *c = of(id);
    WORD e;

    if (!c) return 0;
    e = (WORD)(take_events(c) & c->evtmask);
    c->events &= (WORD)~(WORD)clear;
    if (c->evt) {
        c->evt[0] = (uint8_t)(c->events & 0xFF);
        c->evt[1] = (uint8_t)(c->events >> 8);
    }
    return e;
}

/*
 * Answers a FAR POINTER to the event word, which is what the
 * declaration says and what one shipped application relies on rather
 * more thoroughly than the declaration allows. See the block comment
 * at the top of this file: TERMINAL reads offset 0x23 of what comes
 * back.
 */
int comm_set_event_mask(int id, WORD mask, WORD *sel, WORD *off)
{
    struct comm *c = of(id);

    *sel = *off = 0;
    if (!c) return IE_NOPEN;

    c->evtmask = mask;
    c->events  = 0;
    if (c->evt) {
        c->evt[0] = c->evt[1] = 0;
        c->evt[EVT_MSR_OFFSET] = uart_modem(c->port);
    }
    *sel = c->evtsel;
    *off = 0;
    return 0;
}

/*
 * EnableCommNotification asks for a WM_COMMNOTIFY to be posted rather
 * than for the program to poll. The thresholds are what make it
 * useful: cbWriteNotify bytes received, or the transmit queue falling
 * below cbOutQueue. Minus one for either means "never for that
 * reason", which is how a program asks for only one of the two.
 */
int comm_enable_notify(int id, HWND hwnd, int wnotify, int outq)
{
    struct comm *c = of(id);

    if (!c) return 0;
    c->notify      = hwnd;
    c->wnotify     = wnotify;
    c->notify_outq = outq;
    c->last_evt    = 0;
    return 1;
}

/*
 * Called from the message loop rather than from the interrupt, because
 * PostMessage touches the queue and a Win16 task is never preempted -
 * see "Current state". A notification raised in the handler would be
 * appending to a queue the program may be walking.
 */
void comm_tick(void)
{
    int i;

    for (i = 0; i < COMM_MAX; i++) {
        struct comm *c = &g_comm[i];
        WORD w = 0;

        if (!c->used || !c->notify) continue;

        if (c->wnotify >= 0 && uart_rx_queued(c->port) >= c->wnotify)
            w |= CN_RECEIVE;
        if (c->notify_outq >= 0 && uart_tx_queued(c->port) <= c->notify_outq)
            w |= CN_TRANSMIT;
        if (take_events(c) & c->evtmask)
            w |= CN_EVENT;

        /* Only on a CHANGE, or a program that never drains its queue
           gets one message per trip round the loop for ever. */
        if (w && w != c->last_evt)
            PostMessage(c->notify, WM_COMMNOTIFY, (WPARAM)i, (LPARAM)w);
        c->last_evt = w;
    }
}

/*
 * A port left open by a task that has gone is the seventh instance of
 * the shape this project keeps recording - except that here it is
 * worse than a slot, because an open port is a live interrupt handler
 * feeding a ring that nothing will ever read, and a DTR still asserted
 * at whatever is on the other end. Closed with the task, beside the
 * windows and the menus.
 */
void comm_task_ended(int task)
{
    int i;
    for (i = 0; i < COMM_MAX; i++)
        if (g_comm[i].used && g_comm[i].task == task) {
            kprintf("comm: closing id %d, left open by a task that ended\n",
                    i);
            comm_close(i);
        }
}

/* ------------------------------------------------------------------ */

void comm_selftest(void)
{
    DCB16 dcb;
    COMSTAT16 st;
    char buf[32];
    int pass = 0, total = 10;
    int id, i, n;

    /* 1. A name that is not a device is refused, and so is a digit out
          of range - the two ways a name can be wrong. */
    if (comm_open("NOPE", 64, 64) == IE_BADID &&
        comm_open("COM0", 64, 64) == IE_BADID)
        pass++;
    else
        kprintf("comm: a bad device name was not refused\n");

    /* 2. LPT1 is refused as hardware that is not there, which is the
          non-goal rather than a gap. */
    if (comm_open("LPT1:", 64, 64) == IE_HARDWARE) pass++;
    else kprintf("comm: LPT1 was not refused\n");

    /* 3. COM1 is the log's and is refused too. */
    if (comm_open("COM1", 64, 64) == IE_HARDWARE) pass++;
    else kprintf("comm: COM1 was not refused - it is the log's port\n");

    id = comm_open("COM2:", 256, 256);
    if (id < 0) {
        kprintf("comm: COM2 would not open (%d), "
                "%d of %d checks passed\n", id, pass, total);
        return;
    }

    /* 4. A second open of the same port is IE_OPEN rather than a
          second id onto one piece of hardware. */
    if (comm_open("COM2", 64, 64) == IE_OPEN) pass++;
    else kprintf("comm: COM2 opened twice\n");

    /* 5. The default DCB is 9600 8N1 and carries the id it was opened
          with - which is what SetCommState will read it back out of. */
    if (comm_get_state(id, &dcb) == 0 && dcb.BaudRate == 9600 &&
        dcb.ByteSize == 8 && dcb.Parity == NOPARITY &&
        dcb.StopBits == ONESTOPBIT && dcb.Id == (BYTE)id)
        pass++;
    else
        kprintf("comm: the default DCB is not 9600 8N1\n");

    /* 6. SetCommState takes the id from the STRUCTURE. Changing the
          rate through a DCB whose Id names this port has to stick, and
          a DCB naming a port that is not open has to be refused - which
          is the check that says the id is being read from the right
          place rather than ignored. */
    comm_get_state(id, &dcb);
    dcb.BaudRate = 19200;
    dcb.ByteSize = 7;
    dcb.Parity   = EVENPARITY;
    if (comm_set_state(&dcb) == 0 &&
        comm_get_state(id, &dcb) == 0 &&
        dcb.BaudRate == 19200 && dcb.ByteSize == 7) {
        DCB16 other = dcb;
        other.Id = (BYTE)(COMM_MAX - 1);
        if (comm_set_state(&other) == IE_NOPEN) pass++;
        else kprintf("comm: SetCommState ignored the DCB's own Id\n");
    } else {
        kprintf("comm: SetCommState did not take\n");
    }

    /* 7. BuildCommDCB, including the abbreviation rule: 96 means 9600,
          which is the one thing about that string nobody guesses. */
    if (comm_build_dcb("COM2:96,e,7,2", &dcb) == 0 &&
        dcb.BaudRate == 9600 && dcb.Parity == EVENPARITY &&
        dcb.ByteSize == 7 && dcb.StopBits == TWOSTOPBITS &&
        dcb.Id == 1 && (dcb.Flags1 & DCB_PARITY))
        pass++;
    else
        kprintf("comm: BuildCommDCB read the string wrong\n");

    /* Back to 9600 8N1 and into the chip's loopback for the rest. */
    if (comm_build_dcb("COM2:9600,n,8,1", &dcb) == 0)
        comm_set_state(&dcb);
    {
        struct uart *u = uart_get(id);
        outb((uint16_t)(u->base + UART_MCR),
             (uint8_t)(MCR_DTR | MCR_RTS | MCR_OUT2 | MCR_LOOP));
    }

    /* 8. Bytes through the API rather than through the driver, and the
          queue depths GetCommError reports along the way. */
    comm_flush(id, 0);
    comm_flush(id, 1);
    comm_write(id, "hello", 5);
    for (i = 0; i < 4000000; i++) {
        comm_get_error(id, &st);
        if (st.cbInQue >= 5) break;
        __asm__ volatile ("pause");
    }
    n = comm_read(id, buf, (int)sizeof buf);
    if (n == 5 && buf[0] == 'h' && buf[4] == 'o') pass++;
    else kprintf("comm: %d bytes back through the API, wanted 5\n", n);

    /* 9. EscapeCommFunction: CLRRTS has to drop CTS in loopback, and
          GETMAXCOM has to name a port that exists. */
    comm_escape(id, CLRRTS);
    if (!(uart_modem(id) & MSR_CTS)) {
        comm_escape(id, SETRTS);
        if ((uart_modem(id) & MSR_CTS) && comm_escape(id, GETMAXCOM) >= 1 &&
            comm_escape(id, GETMAXLPT) == -1)
            pass++;
        else
            kprintf("comm: an escape did not do what it says\n");
    } else {
        kprintf("comm: CLRRTS did not drop CTS\n");
    }

    /* 10. The event word. Arm EV_RXCHAR, send a byte, and the mask has
           to report it and then stop reporting it once it is cleared -
           because GetCommEventMask clearing what it reports is the
           whole contract. */
    {
        WORD sel = 0, off = 0;

        comm_flush(id, 1);
        comm_set_event_mask(id, EV_RXCHAR, &sel, &off);
        comm_write(id, "x", 1);
        for (i = 0; i < 4000000; i++) {
            if (comm_get_event_mask(id, 0) & EV_RXCHAR) break;
            __asm__ volatile ("pause");
        }
        if ((comm_get_event_mask(id, EV_RXCHAR) & EV_RXCHAR) && sel &&
            !(comm_get_event_mask(id, 0) & EV_RXCHAR))
            pass++;
        else
            kprintf("comm: the event word did not report and clear\n");
    }

    {
        struct uart *u = uart_get(id);
        outb((uint16_t)(u->base + UART_MCR),
             (uint8_t)(MCR_DTR | MCR_RTS | MCR_OUT2));
    }
    comm_close(id);

    kprintf("comm: %d of %d checks passed\n", pass, total);
}
