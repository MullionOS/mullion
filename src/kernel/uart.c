/*
 * uart.c - the serial port, driven rather than logged to.
 *
 * Milestone 16.26. `serial.c` has written to COM1 since milestone 1 by
 * spinning on a status bit, which is right for a log and useless for
 * anything else: it never reads, it never blocks, and a program that
 * wanted a terminal would lose every byte that arrived while it was
 * doing something else.
 *
 * So this is the other half. Four ports probed, interrupt-driven
 * receive and transmit over ring buffers, the modem lines, and the
 * chip's own loopback - which is what lets the whole path be checked on
 * a machine with nothing plugged into it.
 *
 * **COM1 IS THE LOG'S.** It is probed so the port map is true and then
 * left alone: no divisor written, no interrupt enabled, no handler
 * installed. `uart_open` refuses it by name. A machine whose only
 * serial port is the one the kernel is talking out of has no port to
 * offer a program, and saying so is better than two writers on one
 * wire.
 *
 * The one thing about a 16550 that catches everybody is the divisor
 * latch: with DLAB set in the line control register, ports +0 and +1
 * are the divisor rather than the data register and the interrupt
 * enable register. Every sequence here clears it again before doing
 * anything else.
 */

#include "uart.h"

#include "idt.h"
#include "io.h"
#include "kalloc.h"
#include "serial.h"

/*
 * The four ISA ports and their lines. These are the one case where a
 * driver may assume where its hardware is - the same exception `ata.c`
 * takes, and for the same reason: they predate any bus that could be
 * enumerated.
 *
 * COM1 and COM3 share IRQ 4; COM2 and COM4 share IRQ 3. Sharing on the
 * ISA bus is a fiction unless the cards agree to it, which is why the
 * handler checks its own IIR rather than assuming the interrupt was
 * for it - and why `irq_install` chains.
 */
static const uint16_t BASE[UART_MAX] = { 0x3F8, 0x2F8, 0x3E8, 0x2E8 };
static const uint8_t  LINE[UART_MAX] = { 4, 3, 4, 3 };

static struct uart g_uart[UART_MAX];
static int g_count;

/* Error and event bits, as the API spells them. Kept here rather than
   included from comm.h so that this file is hardware and nothing else. */
#define CE_RXOVER   0x0001
#define CE_OVERRUN  0x0002
#define CE_RXPARITY 0x0004
#define CE_FRAME    0x0008
#define CE_BREAK    0x0010

#define EV_RXCHAR   0x0001
#define EV_TXEMPTY  0x0004
#define EV_CTS      0x0008
#define EV_DSR      0x0010
#define EV_RLSD     0x0020
#define EV_BREAK    0x0040
#define EV_ERR      0x0080
#define EV_RING     0x0100

static struct uart *at(int n)
{
    if (n < 0 || n >= UART_MAX) return 0;
    if (!g_uart[n].base) return 0;
    return &g_uart[n];
}

/* ------------------------------------------------------------------ */
/* The rings.                                                          */
/*                                                                     */
/* One producer and one consumer each, and they are on opposite sides  */
/* of an interrupt - the handler fills rx and drains tx, the caller    */
/* does the reverse. A head and a tail that only ever move one way is  */
/* what makes that safe without a lock: neither side writes the        */
/* other's index. The cost is one unusable byte, because head == tail  */
/* has to mean empty.                                                  */
/* ------------------------------------------------------------------ */

static int ring_used(uint16_t head, uint16_t tail, uint16_t cap)
{
    return head >= tail ? head - tail : cap - tail + head;
}

static int ring_free(uint16_t head, uint16_t tail, uint16_t cap)
{
    return cap - 1 - ring_used(head, tail, cap);
}

/* ------------------------------------------------------------------ */

static void rx_byte(struct uart *u, uint8_t c)
{
    uint16_t next = (uint16_t)((u->rxhead + 1) % u->rxcap);

    if (next == u->rxtail) {
        /*
         * CE_RXOVER is OUR queue overflowing and CE_OVERRUN is the
         * chip's. They are different failures - one says the program is
         * not reading, the other says the interrupt did not run in time
         * - and a driver that reports one for the other sends somebody
         * looking in the wrong place.
         */
        u->err |= CE_RXOVER;
        return;
    }
    u->rx[u->rxhead] = c;
    u->rxhead = next;
    u->evt |= EV_RXCHAR;
}

static void feed_tx(struct uart *u)
{
    int room = u->fifo ? 16 : 1;

    while (room-- > 0 && u->txtail != u->txhead) {
        outb((uint16_t)(u->base + UART_THR), u->tx[u->txtail]);
        u->txtail = (uint16_t)((u->txtail + 1) % u->txcap);
    }

    if (u->txtail == u->txhead) {
        /*
         * Nothing left, so the THRE interrupt has to be turned OFF. A
         * 16550 asserts it whenever the holding register is empty, so
         * leaving it enabled with an empty queue is an interrupt that
         * re-asserts the instant it is acknowledged - a live lock that
         * looks exactly like a hang in whatever was running.
         */
        uint8_t ier = inb((uint16_t)(u->base + UART_IER));
        outb((uint16_t)(u->base + UART_IER), (uint8_t)(ier & ~IER_THRE));
        u->txbusy = 0;
        u->evt |= EV_TXEMPTY;
    }
}

static void service(struct uart *u)
{
    int guard = 64;

    for (;;) {
        uint8_t iir = inb((uint16_t)(u->base + UART_IIR));
        uint8_t id;

        if (iir & IIR_NONE) return;
        if (--guard < 0) return;

        id = (uint8_t)((iir & IIR_ID) >> 1);

        switch (id) {
        case 3: {                       /* receiver line status         */
            uint8_t lsr = inb((uint16_t)(u->base + UART_LSR));
            if (lsr & LSR_OVERRUN) u->err |= CE_OVERRUN;
            if (lsr & LSR_PARITY)  u->err |= CE_RXPARITY;
            if (lsr & LSR_FRAMING) u->err |= CE_FRAME;
            if (lsr & LSR_BREAK) { u->err |= CE_BREAK; u->evt |= EV_BREAK; }
            if (lsr & (LSR_OVERRUN | LSR_PARITY | LSR_FRAMING))
                u->evt |= EV_ERR;
            break;
        }
        case 2:                         /* data available               */
        case 6:                         /* character timeout            */
            while (inb((uint16_t)(u->base + UART_LSR)) & LSR_RX_READY)
                rx_byte(u, inb((uint16_t)(u->base + UART_RBR)));
            break;

        case 1:                         /* transmit holding empty       */
            feed_tx(u);
            break;

        case 0: {                       /* modem status                 */
            uint8_t msr = inb((uint16_t)(u->base + UART_MSR));
            u->msr = msr;
            if (msr & MSR_DCTS) u->evt |= EV_CTS;
            if (msr & MSR_DDSR) u->evt |= EV_DSR;
            if (msr & MSR_DDCD) u->evt |= EV_RLSD;
            if (msr & MSR_TERI) u->evt |= EV_RING;
            break;
        }
        default:
            /* Reading IIR already acknowledged whatever it was. */
            break;
        }
    }
}

static void uart_irq(struct regs *r)
{
    int i;

    (void)r;
    /*
     * Which port raised it is not in the interrupt. Two ports share a
     * line, and on ISA a third card may share it too, so every open
     * port on this line is asked - and `service` returns at once for
     * one with nothing pending, which is what IIR bit 0 is for.
     */
    for (i = 0; i < UART_MAX; i++)
        if (g_uart[i].base && g_uart[i].open && !g_uart[i].is_log)
            service(&g_uart[i]);
}

/* ------------------------------------------------------------------ */
/* Probing.                                                            */
/* ------------------------------------------------------------------ */

/*
 * A port that is not there reads back 0xFF on every register, because
 * nothing drives the bus. That is the first test and it is not enough:
 * a floating bus can read as anything. The second is the SCRATCH
 * register, which exists on a 16450 and later and holds whatever is
 * written to it - so writing two different values and reading both back
 * is a port answering rather than a bus floating.
 *
 * An original 8250 has no scratch register and would be missed. There
 * has not been one of those in a machine since about 1987, and "The
 * hardware this has to run on" puts the floor at 2011.
 */
static int probe(uint16_t base)
{
    uint8_t save;

    if (inb((uint16_t)(base + UART_LSR)) == 0xFF) return 0;

    save = inb((uint16_t)(base + UART_SCR));
    outb((uint16_t)(base + UART_SCR), 0xAA);
    if (inb((uint16_t)(base + UART_SCR)) != 0xAA) return 0;
    outb((uint16_t)(base + UART_SCR), 0x55);
    if (inb((uint16_t)(base + UART_SCR)) != 0x55) return 0;
    outb((uint16_t)(base + UART_SCR), save);
    return 1;
}

/*
 * A 16550A is told from a 16450 by enabling the FIFO and reading the
 * interrupt identification register back: bits 6 and 7 both set means
 * the FIFO is there AND working. The original 16550 sets bit 7 and not
 * bit 6, because its FIFO was broken and had to be left off - which is
 * why the test is for both bits rather than for either.
 */
static int has_fifo(uint16_t base)
{
    uint8_t iir;

    outb((uint16_t)(base + UART_FCR),
         (uint8_t)(FCR_ENABLE | FCR_CLR_RX | FCR_CLR_TX | FCR_TRIG_14));
    iir = inb((uint16_t)(base + UART_IIR));
    return (iir & 0xC0) == 0xC0;
}

void uart_init(void)
{
    int i;

    for (i = 0; i < UART_MAX; i++) {
        struct uart *u = &g_uart[i];

        u->base = 0;
        if (!probe(BASE[i])) continue;

        u->base   = BASE[i];
        u->irq    = LINE[i];
        u->is_log = (i == 0);
        g_count++;

        if (u->is_log) {
            /*
             * Probed and left exactly as it was. `serial_init` set this
             * port up and kprintf is using it; writing a divisor here
             * would change the baud rate under the log, and the symptom
             * would be every line after this one arriving as rubbish.
             */
            kprintf("uart: COM%d at %x, irq %d - the log's, not driven\n",
                    i + 1, u->base, u->irq);
            continue;
        }

        u->fifo = (uint8_t)has_fifo(u->base);

        outb((uint16_t)(u->base + UART_IER), 0);
        outb((uint16_t)(u->base + UART_MCR), 0);

        kprintf("uart: COM%d at %x, irq %d, %s\n", i + 1, u->base, u->irq,
                u->fifo ? "16550A with a working FIFO" : "16450, no FIFO");
    }

    if (!g_count) {
        kprintf("uart: no serial port found\n");
        return;
    }

    /*
     * One handler, chained onto both lines. Installing it is not the
     * same as unmasking the line - which this project has recorded
     * since 12.10 - so the unmask happens in `uart_open`, when there is
     * something to receive for.
     */
    irq_install(3, uart_irq);
    irq_install(4, uart_irq);
}

int uart_count(void)
{
    return g_count;
}

struct uart *uart_get(int n)
{
    return at(n);
}

/* ------------------------------------------------------------------ */

int uart_open(int n, uint16_t rxq, uint16_t txq)
{
    struct uart *u = at(n);

    if (!u) return -1;
    if (u->is_log) return -2;
    if (u->open) return -3;

    if (rxq < 64)   rxq = 64;
    if (txq < 64)   txq = 64;
    if (rxq > 8192) rxq = 8192;
    if (txq > 8192) txq = 8192;

    u->rx = kalloc(rxq);
    u->tx = kalloc(txq);
    if (!u->rx || !u->tx) return -4;

    u->rxcap = rxq;
    u->txcap = txq;
    u->rxhead = u->rxtail = u->txhead = u->txtail = 0;
    u->err = u->evt = 0;
    u->evtmask = 0;
    u->txbusy = 0;
    u->open = 1;

    /* 9600 8N1 is the documented default a DCB arrives holding, and is
       what a program gets if it never calls SetCommState. */
    uart_setup(n, 9600, 8, 0, 1);

    if (u->fifo)
        outb((uint16_t)(u->base + UART_FCR),
             (uint8_t)(FCR_ENABLE | FCR_CLR_RX | FCR_CLR_TX | FCR_TRIG_14));

    /*
     * OUT2 is not a modem line. On an ISA card it gates the chip's
     * interrupt onto the bus, so a driver that sets every other bit and
     * forgets this one has a port that works perfectly when polled and
     * never interrupts.
     */
    outb((uint16_t)(u->base + UART_MCR),
         (uint8_t)(MCR_DTR | MCR_RTS | MCR_OUT2));
    u->msr = inb((uint16_t)(u->base + UART_MSR));

    outb((uint16_t)(u->base + UART_IER),
         (uint8_t)(IER_RX | IER_LINE | IER_MODEM));
    irq_unmask(u->irq);

    kprintf("uart: COM%d open, %u byte rx queue, %u byte tx\n",
            n + 1, rxq, txq);
    return 0;
}

void uart_close(int n)
{
    struct uart *u = at(n);

    if (!u || !u->open) return;

    outb((uint16_t)(u->base + UART_IER), 0);
    outb((uint16_t)(u->base + UART_MCR), 0);

    kfree(u->rx);
    kfree(u->tx);
    u->rx = u->tx = 0;
    u->open = 0;
    u->txbusy = 0;
}

int uart_setup(int n, uint32_t baud, int bits, int parity, int stop)
{
    struct uart *u = at(n);
    uint16_t div;
    uint8_t  lcr;

    if (!u || u->is_log) return -1;
    if (baud < 50 || baud > 115200) return -2;
    if (bits < 5 || bits > 8) return -3;

    /*
     * The crystal is 1.8432 MHz divided by 16, so the divisor is
     * 115200 / baud - and a baud rate that does not divide it exactly
     * is approximated rather than refused, which is what the hardware
     * does anyway.
     */
    div = (uint16_t)(115200u / baud);
    if (!div) div = 1;

    lcr = (uint8_t)(bits - 5);
    if (stop == 2)  lcr |= LCR_2STOP;
    if (parity) {
        lcr |= LCR_PARITY;
        if (parity == 2) lcr |= LCR_EVEN;             /* 1 odd, 2 even  */
        if (parity == 3) lcr |= (uint8_t)(LCR_EVEN | LCR_STICK); /* mark */
        if (parity == 4) lcr |= LCR_STICK;                      /* space */
    }

    outb((uint16_t)(u->base + UART_LCR), LCR_DLAB);
    outb((uint16_t)(u->base + UART_DLL), (uint8_t)(div & 0xFF));
    outb((uint16_t)(u->base + UART_DLM), (uint8_t)(div >> 8));
    outb((uint16_t)(u->base + UART_LCR), lcr);   /* clears DLAB with it */
    return 0;
}

int uart_read(int n, uint8_t *buf, int max)
{
    struct uart *u = at(n);
    int got = 0;

    if (!u || !u->open) return -1;

    while (got < max && u->rxtail != u->rxhead) {
        buf[got++] = u->rx[u->rxtail];
        u->rxtail = (uint16_t)((u->rxtail + 1) % u->rxcap);
    }
    return got;
}

int uart_write(int n, const uint8_t *buf, int len)
{
    struct uart *u = at(n);
    int put = 0;

    if (!u || !u->open) return -1;

    while (put < len &&
           ring_free(u->txhead, u->txtail, u->txcap) > 0) {
        u->tx[u->txhead] = buf[put++];
        u->txhead = (uint16_t)((u->txhead + 1) % u->txcap);
    }

    /*
     * Kicking the transmitter means enabling the THRE interrupt, not
     * writing a byte here. Writing directly races the handler for the
     * holding register, and the loser's byte is not dropped - it
     * overwrites the winner's, so what comes out is one byte of two
     * different characters' bits.
     */
    if (put && !u->txbusy) {
        uint8_t ier = inb((uint16_t)(u->base + UART_IER));
        u->txbusy = 1;
        outb((uint16_t)(u->base + UART_IER), (uint8_t)(ier | IER_THRE));
    }
    return put;
}

int uart_rx_queued(int n)
{
    struct uart *u = at(n);
    if (!u || !u->open) return 0;
    return ring_used(u->rxhead, u->rxtail, u->rxcap);
}

int uart_tx_queued(int n)
{
    struct uart *u = at(n);
    if (!u || !u->open) return 0;
    return ring_used(u->txhead, u->txtail, u->txcap);
}

void uart_flush_rx(int n)
{
    struct uart *u = at(n);
    if (!u || !u->open) return;
    u->rxtail = u->rxhead;
}

void uart_flush_tx(int n)
{
    struct uart *u = at(n);
    if (!u || !u->open) return;
    u->txhead = u->txtail;
}

/*
 * Putting a byte BACK is a read-side operation, so it moves the tail
 * backwards rather than the head forwards - which is also why only one
 * fits: the byte before the tail is the one the last read consumed, and
 * a second unget would tread on data still queued.
 */
int uart_unget(int n, uint8_t c)
{
    struct uart *u = at(n);
    uint16_t back;

    if (!u || !u->open) return -1;

    back = (uint16_t)((u->rxtail + u->rxcap - 1) % u->rxcap);
    if (back == u->rxhead) return -2;
    u->rx[back] = c;
    u->rxtail = back;
    return 0;
}

static void mcr_bit(struct uart *u, uint8_t bit, int on)
{
    uint8_t mcr = inb((uint16_t)(u->base + UART_MCR));
    outb((uint16_t)(u->base + UART_MCR),
         (uint8_t)(on ? (mcr | bit) : (mcr & ~bit)));
}

void uart_set_dtr(int n, int on)
{
    struct uart *u = at(n);
    if (u && u->open) mcr_bit(u, MCR_DTR, on);
}

void uart_set_rts(int n, int on)
{
    struct uart *u = at(n);
    if (u && u->open) mcr_bit(u, MCR_RTS, on);
}

/*
 * A break is not a character. It is the line held at the spacing level
 * for longer than one frame, which the receiver reports as a framing
 * error with a zero byte - so it is a BIT in the line control register
 * that stays set until something clears it, and the duration is the
 * caller's business rather than the chip's.
 */
void uart_set_break(int n, int on)
{
    struct uart *u = at(n);
    uint8_t lcr;

    if (!u || !u->open) return;
    lcr = inb((uint16_t)(u->base + UART_LCR));
    outb((uint16_t)(u->base + UART_LCR),
         (uint8_t)(on ? (lcr | LCR_BREAK) : (lcr & ~LCR_BREAK)));
}

uint8_t uart_modem(int n)
{
    struct uart *u = at(n);
    if (!u || !u->open) return 0;
    u->msr = inb((uint16_t)(u->base + UART_MSR));
    return u->msr;
}

/* ------------------------------------------------------------------ */
/* The check.                                                          */
/*                                                                     */
/* **THE CHIP HAS ITS OWN LOOPBACK AND THAT IS WHY THIS IS CHECKABLE   */
/* AT ALL.** Bit 4 of the modem control register ties the transmitter  */
/* to the receiver INSIDE the part: the shift registers still run, the */
/* divisor still divides, the FIFO still fills and the interrupts      */
/* still fire, but nothing reaches the wire. So a machine with nothing */
/* plugged into it can still answer whether the whole path works -     */
/* which is the standard 12.10 set for the sound card, where the only  */
/* honest check was to ask the hardware whether it had moved.          */
/*                                                                     */
/* Loopback also crosses the modem lines over: DTR appears as DSR and  */
/* RTS as CTS, so the modem-status half is checked by the same switch. */
/* ------------------------------------------------------------------ */

static int wait_rx(int n, int want, int spins)
{
    while (spins-- > 0) {
        if (uart_rx_queued(n) >= want) return 1;
        __asm__ volatile ("pause");
    }
    return 0;
}

void uart_selftest(void)
{
    static const uint8_t msg[] = { 'W', '3', '1', '1', 0x00, 0xFF, 0x55 };
    uint8_t  back[16];
    struct uart *u;
    int pass = 0, total = 7;
    int port = -1;
    int i, got;

    for (i = 1; i < UART_MAX; i++)
        if (g_uart[i].base) { port = i; break; }

    if (port < 0) {
        kprintf("uart: no port but COM1 to check - "
                "the log's port is never driven here\n");
        return;
    }

    if (uart_open(port, 256, 256) != 0) {
        kprintf("uart: COM%d would not open\n", port + 1);
        return;
    }
    u = at(port);

    /* 1. The divisor latch reads back what was written to it, which is
          the one register that can be written and verified without
          anything being attached. */
    outb((uint16_t)(u->base + UART_LCR), LCR_DLAB);
    outb((uint16_t)(u->base + UART_DLL), 0x0C);
    outb((uint16_t)(u->base + UART_DLM), 0x00);
    if (inb((uint16_t)(u->base + UART_DLL)) == 0x0C &&
        inb((uint16_t)(u->base + UART_DLM)) == 0x00)
        pass++;
    else
        kprintf("uart: the divisor latch does not read back\n");
    outb((uint16_t)(u->base + UART_LCR), LCR_8BITS);

    /* Into loopback, with the interrupts left exactly as an open port
       has them - the point is to exercise the real path. */
    outb((uint16_t)(u->base + UART_MCR),
         (uint8_t)(MCR_DTR | MCR_RTS | MCR_OUT2 | MCR_LOOP));
    uart_flush_rx(port);
    uart_flush_tx(port);

    /* 2. Seven bytes out and the same seven back, including a NUL and
          an 0xFF - a driver that used a NUL to end a string, or a
          signed char for a byte, gets one of those wrong. */
    uart_write(port, msg, (int)sizeof msg);
    if (wait_rx(port, (int)sizeof msg, 4000000)) {
        got = uart_read(port, back, (int)sizeof back);
        if (got == (int)sizeof msg) {
            int same = 1;
            for (i = 0; i < got; i++)
                if (back[i] != msg[i]) same = 0;
            if (same) pass++;
            else      kprintf("uart: the bytes came back changed\n");
        } else {
            kprintf("uart: %d bytes back, wanted %d\n", got, (int)sizeof msg);
        }
    } else {
        kprintf("uart: nothing came back through loopback\n");
    }

    /* 3. And the interrupt is what carried them. `txbusy` is cleared by
          `feed_tx`, which only ever runs inside the handler, so a zero
          here says the THRE interrupt fired - a port that was being
          polled somewhere would still pass check 2 and fail this. */
    if (!u->txbusy) pass++;
    else kprintf("uart: the transmitter never reported itself empty\n");

    /* 4. In loopback DTR appears as DSR and RTS as CTS, so dropping RTS
          has to drop CTS. This is the modem-status path, and it is the
          half that has nothing to do with characters. */
    uart_set_rts(port, 0);
    if (!(uart_modem(port) & MSR_CTS)) {
        uart_set_rts(port, 1);
        if (uart_modem(port) & MSR_CTS) pass++;
        else kprintf("uart: CTS did not come back with RTS\n");
    } else {
        kprintf("uart: CTS did not follow RTS down\n");
    }

    /* 5. Unget puts a byte in front of the queue rather than behind it,
          which is the whole of what it promises. */
    uart_flush_rx(port);
    uart_write(port, (const uint8_t *)"Z", 1);
    if (wait_rx(port, 1, 4000000) && uart_unget(port, 'A') == 0) {
        got = uart_read(port, back, 2);
        if (got == 2 && back[0] == 'A' && back[1] == 'Z') pass++;
        else kprintf("uart: unget put the byte in the wrong place\n");
    } else {
        kprintf("uart: unget refused\n");
    }

    /* 6. A queue that overflows reports CE_RXOVER rather than losing
          bytes silently. The ring is 256, so 300 bytes cannot fit -
          and the error is accumulated rather than returned, because
          that is what GetCommError reads. */
    uart_flush_rx(port);
    u->err = 0;
    for (i = 0; i < 300; i++)
        rx_byte(u, (uint8_t)i);
    if (u->err & CE_RXOVER) pass++;
    else kprintf("uart: a full receive queue did not report an overrun\n");

    /*
     * 7. And out of loopback, where the bytes have nowhere to go but
     *    the wire. The chip reports two different kinds of empty: THRE
     *    says the holding register has been handed on, and TEMT says
     *    the SHIFT register has finished clocking the last bit out.
     *    Only the second one says a byte left the part, which is why
     *    this waits for TEMT rather than for the queue to drain.
     *
     *    That is as far as the kernel can see. Whether anything was on
     *    the other end is a question for somebody else, so the line
     *    below is written for a host to read back out of
     *    build/com2.log - the same standard as the ping in 12.11, where
     *    the last step is an agreement with something outside the
     *    machine.
     */
    outb((uint16_t)(u->base + UART_MCR),
         (uint8_t)(MCR_DTR | MCR_RTS | MCR_OUT2));
    uart_flush_rx(port);

    uart_write(port, (const uint8_t *)"MULLION COM2 WITNESS\r\n", 21);
    for (i = 0; i < 40000000; i++) {
        if (!uart_tx_queued(port) &&
            (inb((uint16_t)(u->base + UART_LSR)) & LSR_TEMT))
            break;
        __asm__ volatile ("pause");
    }
    if (!uart_tx_queued(port) &&
        (inb((uint16_t)(u->base + UART_LSR)) & LSR_TEMT)) {
        pass++;
        kprintf("uart: wrote the witness line on COM2, "
                "shift register empty\n");
    } else {
        kprintf("uart: the witness line never finished going out\n");
    }

    u->err = 0;
    uart_flush_rx(port);
    uart_close(port);

    kprintf("uart: %d of %d checks passed on COM%d\n", pass, total, port + 1);
}
