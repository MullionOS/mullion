#ifndef UART_H
#define UART_H

#include "types.h"

/*
 * uart.h - the 8250/16550 serial port, as hardware.
 *
 * `serial.c` has driven COM1 since milestone 1 and is not this: it is
 * polled output for the log, it never reads a byte, and it must keep
 * working while everything else is broken. This is the other half - a
 * real driver with interrupt-driven receive, ring buffers and modem
 * control - so that the Win16 COMM API in `comm.c` has something under
 * it.
 *
 * **COM1 IS THE LOG'S AND IS NOT DRIVEN HERE.** It is probed, so that
 * the port map is honest, and then left exactly as `serial_init` set
 * it. A machine whose only port is COM1 therefore offers a program no
 * port at all, which is what a machine with a serial console does.
 *
 * The register file is eight ports from the base, and three of them
 * mean two different things depending on the divisor latch bit in the
 * line control register - which is the one thing about a 16550 that
 * catches everybody: reading +0 with DLAB set does not read a
 * character.
 */

#define UART_MAX      4

/* Offsets from the base port. */
#define UART_RBR      0   /* read: the received byte                   */
#define UART_THR      0   /* write: the byte to send                   */
#define UART_DLL      0   /* with DLAB: divisor, low                   */
#define UART_IER      1   /* interrupt enable                          */
#define UART_DLM      1   /* with DLAB: divisor, high                  */
#define UART_IIR      2   /* read: which interrupt                     */
#define UART_FCR      2   /* write: FIFO control                       */
#define UART_LCR      3   /* line control, and DLAB                    */
#define UART_MCR      4   /* modem control: DTR, RTS, OUT2, LOOP       */
#define UART_LSR      5   /* line status: data ready, THR empty, errs  */
#define UART_MSR      6   /* modem status: CTS, DSR, RI, DCD           */
#define UART_SCR      7   /* scratch: nothing uses it but the probe    */

#define IER_RX        0x01
#define IER_THRE      0x02
#define IER_LINE      0x04
#define IER_MODEM     0x08

#define IIR_NONE      0x01  /* bit 0 SET means no interrupt pending    */
#define IIR_ID        0x0E

#define FCR_ENABLE    0x01
#define FCR_CLR_RX    0x02
#define FCR_CLR_TX    0x04
#define FCR_TRIG_14   0xC0

#define LCR_5BITS     0x00
#define LCR_8BITS     0x03
#define LCR_2STOP     0x04
#define LCR_PARITY    0x08
#define LCR_EVEN      0x10
#define LCR_STICK     0x20
#define LCR_BREAK     0x40
#define LCR_DLAB      0x80

#define MCR_DTR       0x01
#define MCR_RTS       0x02
#define MCR_OUT1      0x04
#define MCR_OUT2      0x08  /* gates the interrupt onto the bus        */
#define MCR_LOOP      0x10  /* the chip's own loopback                 */

#define LSR_RX_READY  0x01
#define LSR_OVERRUN   0x02
#define LSR_PARITY    0x04
#define LSR_FRAMING   0x08
#define LSR_BREAK     0x10
#define LSR_THRE      0x20
#define LSR_TEMT      0x40

#define MSR_DCTS      0x01
#define MSR_DDSR      0x02
#define MSR_TERI      0x04
#define MSR_DDCD      0x08
#define MSR_CTS       0x10
#define MSR_DSR       0x20
#define MSR_RI        0x40
#define MSR_DCD       0x80

struct uart {
    uint16_t base;          /* 0 when the port is not there            */
    uint8_t  irq;
    uint8_t  fifo;          /* a 16550A whose FIFO actually works      */
    uint8_t  is_log;        /* COM1: serial.c owns it, we do not       */
    uint8_t  open;

    uint8_t *rx;
    uint8_t *tx;
    uint16_t rxcap, txcap;
    volatile uint16_t rxhead, rxtail;
    volatile uint16_t txhead, txtail;

    volatile uint16_t err;      /* CE_ bits, accumulated until read    */
    volatile uint16_t evt;      /* EV_ bits, accumulated until read    */
    uint16_t evtmask;
    volatile uint8_t  msr;      /* the last modem status read          */
    uint8_t  txbusy;            /* the THRE interrupt is enabled       */
};

void  uart_init(void);
int   uart_count(void);
struct uart *uart_get(int n);          /* 0-based: 0 is COM1           */

int   uart_open(int n, uint16_t rxq, uint16_t txq);
void  uart_close(int n);
int   uart_setup(int n, uint32_t baud, int bits, int parity, int stop);

int   uart_read(int n, uint8_t *buf, int max);
int   uart_write(int n, const uint8_t *buf, int len);
int   uart_rx_queued(int n);
int   uart_tx_queued(int n);
void  uart_flush_rx(int n);
void  uart_flush_tx(int n);
int   uart_unget(int n, uint8_t c);

void  uart_set_break(int n, int on);
void  uart_set_dtr(int n, int on);
void  uart_set_rts(int n, int on);
uint8_t uart_modem(int n);

void  uart_selftest(void);

#endif
