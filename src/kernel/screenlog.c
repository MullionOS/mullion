/*
 * screenlog.c - the kernel's log, on the screen, for a machine with no
 * serial port.
 *
 * Serial logging is the primary debugging channel - decision 7 - and it
 * assumes a COM port. The first boot on real silicon, a 2011-era HP
 * notebook in October 2026, had none: it reached the pointer and froze,
 * and whether that was a fault, an interrupt storm or a spin, nothing
 * could say, because everything the kernel had to say went to a port
 * that was not there. This is the same log, kept in memory and painted
 * where a phone camera can see it.
 *
 * It keeps two rings: the last lines written, and the FIRST lines from
 * the drivers that find hardware - PCI, storage, USB, sound, PS/2 - since
 * which devices a machine has is the question every report starts with,
 * and by the time anything goes wrong they have long scrolled past.
 *
 * Painted three ways, and none of them goes through GDI, because the
 * moment it is needed is the moment nothing above fb.c can be trusted:
 *
 *   - on a kernel FAULT, before the halt;
 *   - by a WATCHDOG on the timer, when nothing has made progress for five
 *     seconds - with how many times each interrupt line has fired and
 *     where the timer found the processor, which is what tells a storm
 *     from a spin;
 *   - LIVE, one line at a time as it is written, when the boot menu's
 *     debug entry passes `log=screen` - until the shell's message loop
 *     starts, because a log painted over the desktop the whole time is
 *     a desktop nobody can use;
 *   - and after that ON DEMAND, Ctrl+Alt+L to show it and again to hide
 *     it, which the second real boot asked for.
 */

#include "screenlog.h"
#include "fb.h"
#include "font.h"
#include "idt.h"
#include "serial.h"
#include "user.h"
#include "bootlog.h"
#include "errrep.h"

#define COLS        104
#define RING        64
#define HWLINES     80
#define CELL_W      8
#define CELL_H      (FONT_HEIGHT + 1)

static char     g_ring[RING][COLS];
static int      g_head;                 /* the line being written */
static int      g_col;
static uint32_t g_lines;
static char     g_hw[HWLINES][COLS];
static int      g_nhw;

static int      g_live, g_live_row;
static volatile uint32_t g_irq_count[16];
static volatile uint32_t g_progress, g_seen_progress, g_quiet_ticks;
static volatile int      g_watching, g_dumped;

static const char *const g_hw_prefixes[] = {
    "pci:", "fb:", "virtio-gpu:", "ata:", "ahci:", "nvme:", "blk:",
    "vfs:", "usb:", "hda:", "ac97:", "snd:", "ps2:", "net:", "e1000:",
    "uart:", "cmdline:", 0
};

static int starts(const char *s, const char *p)
{
    while (*p) if (*s++ != *p++) return 0;
    return 1;
}

static void paint_line(int row, const char *s, uint32_t fg, uint32_t bg)
{
    int x, r, c, w = (int)fb_width();
    int y = row * CELL_H;

    int ended = 0;

    if (!fb_ready() || y + CELL_H > (int)fb_height()) return;

    /* The whole width, so a short line leaves no remains of a longer
       one painted there before it. MSB is the leftmost column, which is
       how shape.c reads the same table. */
    for (x = 0; x < COLS && (x + 1) * CELL_W <= w; x++) {
        char ch;
        int gi;

        if (!ended && !s[x]) ended = 1;
        ch = ended ? ' ' : s[x];
        gi = font_glyph_index(ch);
        for (r = 0; r < CELL_H; r++) {
            uint8_t b = r < FONT_HEIGHT ? g_sysfont_bits[gi][r] : 0;
            for (c = 0; c < CELL_W; c++)
                fb_pixel(x * CELL_W + c, y + r,
                         (b & (0x80u >> c)) ? fg : bg);
        }
    }
}

/* The panel, once a dump is drawn: the drawing memory is a backbuffer
   at every scale now, and fb_present is what copies it out. */
static void show(void)
{
    fb_present();
}

void screenlog_putc(char c)
{
    char *line = g_ring[g_head];

    if (c == '\r') return;
    if (c != '\n') {
        if (g_col < COLS - 1) { line[g_col++] = c; line[g_col] = 0; }
        return;
    }

    line[g_col] = 0;
    /* Input and the storage check's file listing are not hardware, and
       would fill the ring before the drivers that are have spoken. */
    if (g_nhw < HWLINES &&
        !starts(line, "ps2: key") && !starts(line, "ps2: mouse") &&
        !starts(line, "usb: key") && !starts(line, "usb: mouse") &&
        !starts(line, "vfs:   ")) {
        int i;
        for (i = 0; g_hw_prefixes[i]; i++)
            if (starts(line, g_hw_prefixes[i])) {
                int k;
                for (k = 0; k < COLS; k++) g_hw[g_nhw][k] = line[k];
                g_nhw++;
                break;
            }
    }
    if (g_live) {
        int rows = (int)fb_height() / CELL_H;
        if (rows > 0) {
            paint_line(g_live_row % rows, line, 0xFFFFFF, 0x000080);
            paint_line((g_live_row + 1) % rows, "", 0xFFFFFF, 0x000000);
            g_live_row++;
            show();
        }
    }
    g_lines++;
    g_head = (g_head + 1) % RING;
    g_col = 0;
    g_ring[g_head][0] = 0;
    g_progress++;
}

void screenlog_live(int on) { g_live = on; }

void screenlog_irq(int irq)
{
    if (irq >= 0 && irq < 16) g_irq_count[irq]++;
}

void screenlog_progress(void) { g_progress++; }

/* ------------------------------------------------------------------ */

static void fmt_hex(char *o, uint64_t v, int digits)
{
    int i;
    for (i = digits - 1; i >= 0; i--) {
        o[i] = "0123456789abcdef"[v & 15];
        v >>= 4;
    }
}

static int put(char *o, int n, const char *s)
{
    while (*s && n < COLS - 1) o[n++] = *s++;
    o[n] = 0;
    return n;
}

static int putu(char *o, int n, uint32_t v)
{
    char t[12];
    int k = 0;
    if (!v) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + v % 10); v /= 10; }
    while (k && n < COLS - 1) o[n++] = t[--k];
    o[n] = 0;
    return n;
}

/*
 * The whole screen: why, the interrupt counts and where the processor
 * was, the hardware lines, then as many of the last lines as fit. White
 * on blue, which is unmistakably not part of the desktop.
 */
void screenlog_dump(const char *why, const struct regs *r)
{
    char l[COLS];
    int rows, row = 0, n, i, fit, start;

    if (!fb_ready()) return;
    rows = (int)fb_height() / CELL_H;

    /* A dump is the last thing on the screen: live painting carrying on
       after it wraps round and writes over the line that says why. */
    g_live = 0;

    n = put(l, 0, "*** ");
    n = put(l, n, why);
    paint_line(row++, l, 0xFFFF55, 0x000080);

    if (r) {
        n = put(l, 0, "    rip ");
        fmt_hex(l + n, r->rip, 16); n += 16; l[n] = 0;
        n = put(l, n, "  cs ");
        fmt_hex(l + n, r->cs & 0xFFFF, 4); n += 4; l[n] = 0;
        n = put(l, n, "  vector ");
        n = putu(l, n, (uint32_t)r->int_no);
        n = put(l, n, "  error ");
        fmt_hex(l + n, r->err_code & 0xFFFFFFFF, 8); n += 8; l[n] = 0;
        paint_line(row++, l, 0xFFFFFF, 0x000080);
    }

    n = put(l, 0, "    irq counts:");
    for (i = 0; i < 16; i++) {
        n = put(l, n, " ");
        n = putu(l, n, (uint32_t)i);
        n = put(l, n, "=");
        n = putu(l, n, g_irq_count[i]);
    }
    paint_line(row++, l, 0xFFFFFF, 0x000080);
    n = put(l, 0, "    log lines: ");
    n = putu(l, n, g_lines);
    paint_line(row++, l, 0xFFFFFF, 0x000080);

    /*
     * PCI device lines two to a row: a laptop has twenty or thirty of
     * them, and one a row would push out the storage, USB and sound
     * lines that are the reason for looking.
     */
    /*
     * Everything but the PCI list first, and the list after it: the
     * first real machine's dump was cut off after its PCI list and lost
     * every USB and sound line. The list is what gets truncated now.
     */
    paint_line(row++, "--- hardware", 0xFFFF55, 0x000080);
    for (i = 0; i < g_nhw && row < rows * 11 / 20; i++)
        if (!starts(g_hw[i], "pci:"))
            paint_line(row++, g_hw[i], 0xFFFFFF, 0x000080);
    for (i = 0; i < g_nhw && row < rows * 11 / 20; i++) {
        if (!starts(g_hw[i], "pci:")) continue;
        if (starts(g_hw[i], "pci:   ") && i + 1 < g_nhw &&
            starts(g_hw[i + 1], "pci:   ")) {
            int k, c = 0;
            for (k = 0; g_hw[i][k] && c < 51; k++) l[c++] = g_hw[i][k];
            while (c < 52) l[c++] = ' ';
            for (k = 7; g_hw[i + 1][k] && c < COLS - 1; k++)
                l[c++] = g_hw[i + 1][k];
            l[c] = 0;
            paint_line(row++, l, 0xFFFFFF, 0x000080);
            i++;
        } else {
            paint_line(row++, g_hw[i], 0xFFFFFF, 0x000080);
        }
    }

    paint_line(row++, "--- last lines", 0xFFFF55, 0x000080);
    fit = rows - row;
    if (fit > RING - 1) fit = RING - 1;
    start = (g_head - fit + RING * 2) % RING;
    for (i = 0; i < fit && row < rows; i++)
        paint_line(row++, g_ring[(start + i) % RING], 0xFFFFFF, 0x000080);

    show();

    /* And to the stick, after the picture rather than before it: if the
       flush is what hangs - a fault inside the very drivers it goes
       through - the screen has already said why. */
    bootlog_flush();
}

/*
 * From the timer, a hundred times a second. Progress is a log line, a
 * PeekMessage or a system call; fifteen seconds of none is a stall,
 * painted once. It was five, and the boot's own user programs - which
 * sleep, poll and wait for signals quietly - tripped it under emulation,
 * measured. The interrupted RIP is the useful
 * number: in a storm it is inside an interrupt handler or the line's
 * own code, in a spin it is the loop.
 */
void screenlog_tick(const struct regs *r)
{
    if (!g_watching) return;
    if (g_progress != g_seen_progress) {
        g_seen_progress = g_progress;
        g_quiet_ticks = 0;
        return;
    }
    if (++g_quiet_ticks == 1500 && !g_dumped) {
        g_dumped = 1;
        errrep_mark("a stall: nothing happened for 15 seconds");
        screenlog_dump("STALL: no log line, message or system call for 15 seconds", r);
    }
}

void screenlog_watch(int on) { g_watching = on; g_quiet_ticks = 0; }

/*
 * On demand, which is what the second real boot asked for: painted live
 * the log covers the desktop being debugged, and scrolls past faster
 * than a camera. The keyboard path only asks - it may be an interrupt -
 * and the message loop, which is allowed to paint, answers.
 */
static volatile int g_requested;
static int          g_showing;

void screenlog_request(void) { g_requested = 1; }

void screenlog_poll(void)
{
    if (!g_requested) return;
    g_requested = 0;

    if (!g_showing) {
        g_showing = 1;
        screenlog_dump("the log, on request - Ctrl+Alt+L puts the desktop "
                       "back", 0);
    } else {
        g_showing = 0;
        InvalidateRect(0, NULL, TRUE);
    }
}
