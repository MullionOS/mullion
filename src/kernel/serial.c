/*
 * serial.c - COM1 logging.
 *
 * The serial port is the only debugging channel that works before the
 * framebuffer does, and the only one that survives a crash mid-repaint.
 * Every subsystem logs here. Run QEMU with -serial stdio and keep it visible.
 */

#include "serial.h"
#include "screenlog.h"
#include "bootlog.h"
#include "io.h"

#include <stdarg.h>

#define COM1 0x3F8

void serial_init(void)
{
    outb(COM1 + 1, 0x00);   /* interrupts off                     */
    outb(COM1 + 3, 0x80);   /* DLAB on                            */
    outb(COM1 + 0, 0x03);   /* divisor 3 -> 38400 baud, low byte  */
    outb(COM1 + 1, 0x00);   /* high byte                          */
    outb(COM1 + 3, 0x03);   /* 8 bits, no parity, one stop bit    */
    outb(COM1 + 2, 0xC7);   /* enable FIFO, clear, 14-byte thresh */
    outb(COM1 + 4, 0x0B);   /* RTS/DSR set                        */
}

void serial_putc(char c)
{
    uint64_t flags;

    /*
     * One character, with interrupts off, into every sink at once. A
     * thread preempted between the memory copy and the port used to put
     * its characters in a different order in each - which reads as a
     * stick log that disagrees with the serial log, two user programs
     * interleaved at different places in the two.
     */
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) :: "memory");

    /* And into memory, for the screen and for the boot stick - every
       machine built this decade has no COM1, and the log was going
       nowhere on them. */
    screenlog_putc(c);
    bootlog_putc(c);
    if (c == '\n') serial_putc('\r');
    while ((inb(COM1 + 5) & 0x20) == 0) { }
    outb(COM1, (uint8_t)c);

    if (flags & 0x200) __asm__ volatile ("sti" ::: "memory");
}

void serial_puts(const char *s)
{
    while (*s) serial_putc(*s++);
}

static void put_uint(uint64_t v, unsigned base, int width, char pad)
{
    char buf[32];
    int  n = 0;

    if (v == 0) buf[n++] = '0';
    while (v) {
        unsigned dig = v % base;
        buf[n++] = (char)(dig < 10 ? '0' + dig : 'a' + dig - 10);
        v /= base;
    }
    while (n < width) buf[n++] = pad;
    while (n--) serial_putc(buf[n]);
}

void kprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);

    while (*fmt) {
        int  width = 0;
        char pad   = ' ';

        if (*fmt != '%') { serial_putc(*fmt++); continue; }
        fmt++;

        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');

        /*
         * "l" says the argument is 64 bits. It exists because the kernel
         * is 64-bit now and a fault address, a page table entry or a
         * framebuffer base no longer fit in a word. Everything else stays
         * 32-bit on purpose: the Win16 types are the widths they always
         * were, and silently widening them here would hide exactly the
         * bugs this port is likely to introduce.
         */
        if (*fmt == 'l') {
            fmt++;
            switch (*fmt++) {
            case 'u': put_uint(va_arg(ap, uint64_t), 10, width, pad); break;
            case 'x': put_uint(va_arg(ap, uint64_t), 16, width, pad); break;
            default:  serial_putc('?'); break;
            }
            continue;
        }

        switch (*fmt++) {
        case 's': serial_puts(va_arg(ap, const char *)); break;
        case 'c': serial_putc((char)va_arg(ap, int)); break;
        case 'u': put_uint(va_arg(ap, uint32_t), 10, width, pad); break;
        case 'x': put_uint(va_arg(ap, uint32_t), 16, width, pad); break;
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) { serial_putc('-'); v = -v; }
            put_uint((uint32_t)v, 10, width, pad);
            break;
        }
        case '%': serial_putc('%'); break;
        default:  serial_putc('?'); break;
        }
    }
    va_end(ap);
}
