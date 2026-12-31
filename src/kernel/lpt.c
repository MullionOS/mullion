/*
 * lpt.c - a Disney Sound Source on LPT1, heard as a Covox until it is
 * strobed. See lpt.h.
 *
 * **THE OUTPUT IS A HELD VALUE.** Both devices are a DAC whose output
 * stays where the last byte put it: the Covox's moves at each data write,
 * the Sound Source's at each of its own ticks, seven thousand a second,
 * when a byte comes out of the FIFO. So rendering is one value carried
 * across the output's samples, changed at the instants it changed - which
 * for the Covox is the virtual moment of the program's OUT, rendered up
 * to before the new byte lands. An empty FIFO holds the last byte, as the
 * card's latch did.
 */
#include "lpt.h"
#include "snd.h"
#include "serial.h"

#define LPT_DATA    0x378
#define LPT_STAT    0x379
#define LPT_CTRL    0x37A
#define SS_RATE     7000                /* the card's own clock, about     */
#define SS_FIFO     16
#define CHUNK       1024
#define CUSHION     (3 * SND_PERIOD)

static int      g_on;
static uint8_t  g_data, g_ctrl;
static int      g_ss;                   /* a pulse has been seen          */
static uint8_t  g_fifo[SS_FIFO];
static int      g_head, g_n;
static uint8_t  g_dac;                  /* what the DAC is putting out    */
static uint64_t g_t0, g_done;           /* output samples since g_t0      */
static struct snd_stream *g_snd;
static int16_t *g_cap;                  /* the self-test's buffer         */
static uint32_t g_cap_n, g_cap_max;
static uint32_t g_pushes, g_drops, g_writes, g_played;

static void emit(const int16_t *s, uint32_t n)
{
    if (g_cap) {
        while (n-- && g_cap_n < g_cap_max) g_cap[g_cap_n++] = *s++;
        return;
    }
    if (!g_snd) {
        static const int16_t z[256];
        int i;
        if (!snd_available()) return;
        g_snd = snd_open(SND_RATE, 1);
        if (!g_snd) return;
        snd_cushion(g_snd, CUSHION);
        for (i = 0; i < CUSHION / 256; i++) snd_write(g_snd, z, 256);
    }
    snd_write(g_snd, s, n);
}

/*
 * **TWO CLOCKS: THE SOUND'S AND THE PROGRAM'S.** Samples go out on the
 * caller's clock, which follows the wall, because that is what the mixer
 * plays at. The Sound Source's FIFO drains on the PROGRAM's - its
 * instructions at the measured rate, never ahead of the wall - because
 * that is what a program polling it races. Wolfenstein 3D pushes thirty-
 * two bytes and reads the status to find the FIFO full: 485 instructions,
 * microseconds on a real machine, but 3.8 ms of wall time under an
 * emulator running the interpreter at two thousand instructions a
 * millisecond - in which the FIFO drained twenty-six bytes and the card
 * was taken to be absent. On the program's clock it drains one and a
 * half. Drained only at the pump, once a step, so a burst of accesses
 * between two steps sees it stand still. The Covox has no FIFO: its byte
 * is heard from the instant of the OUT, rendered at every access.
 */
static uint64_t g_cpu_last;             /* the program's clock, last pump */
static uint64_t g_tick_frac;            /* towards the next 1/7000 s      */

static void pop(void)
{
    if (!g_n) return;
    g_dac = g_fifo[g_head];
    g_head = (g_head + 1) % SS_FIFO;
    g_n--;
    g_played++;
}

static void render_to(uint64_t us, uint64_t cpu)
{
    static int16_t out[CHUNK];
    uint64_t want = (us - g_t0) * SND_RATE / 1000000;
    uint64_t n = 0, i, ticks = 0, done = 0;
    uint32_t k = 0;

    if (g_ss && cpu > g_cpu_last) {
        uint64_t f = (cpu - g_cpu_last) * SS_RATE + g_tick_frac;
        ticks = f / 1000000;
        g_tick_frac = f % 1000000;
    }
    if (cpu > g_cpu_last) g_cpu_last = cpu;
    if (us >= g_t0 && want > g_done) {
        n = want - g_done;
        if (n > SND_RATE / 2) { g_done = want - CHUNK; n = CHUNK; }
        g_done = want;
    }
    /* Nothing has been written yet: no stream, and no silence sent. */
    if (!g_ss && !g_writes) return;
    for (i = 0; i < n; i++) {
        /* this sample's share of the ticks, spread evenly */
        while (done < ticks * (i + 1) / n) { pop(); done++; }
        out[k++] = (int16_t)(((int)g_dac - 128) << 8);
        if (k == CHUNK) { emit(out, k); k = 0; }
    }
    while (done < ticks) { pop(); done++; }
    if (k) emit(out, k);
}

/* At an access: the Covox's byte lands at its instant, and the FIFO
   waits for the pump. */
static void touch(uint64_t us)
{
    if (!g_ss) render_to(us, g_cpu_last);
}

static void reset(void)
{
    g_data = 0x80;
    g_ctrl = 0x0C;
    g_ss = 0;
    g_head = g_n = 0;
    g_dac = 0x80;
    g_done = 0;
    g_tick_frac = 0;
    g_pushes = g_drops = g_writes = g_played = 0;
}

void lpt_start(uint64_t us)
{
    reset();
    g_t0 = us;
    g_cpu_last = 0;
    g_snd = 0;
    g_on = 1;
}

void lpt_stop(void)
{
    if (!g_on) return;
    if (g_ss)
        kprintf("lpt: Sound Source: %u bytes pushed, %u played, %u past a full FIFO\n",
                g_pushes, g_played, g_drops);
    else if (g_writes)
        kprintf("lpt: Covox: %u samples written\n", g_writes);
    if (g_snd) { snd_close(g_snd); g_snd = 0; }
    g_on = 0;
}

void lpt_pump(uint64_t us, uint64_t cpu_us)
{
    if (g_on) render_to(us, cpu_us);
}

int lpt_out(uint16_t port, uint8_t v, uint64_t us)
{
    if (!g_on) return 0;
    if ((port >= 0x3BC && port <= 0x3BE) || (port >= 0x278 && port <= 0x27A)) return 1;
    if (port < LPT_DATA || port > LPT_CTRL) return 0;
    touch(us);
    if (port == LPT_DATA) {
        g_data = v;
        if (!g_ss) {
            g_writes++;
            g_dac = v;
        }
    } else if (port == LPT_CTRL) {
        /* SELECT IN rising pushes the data lines into the FIFO. */
        if ((v & 0x08) && !(g_ctrl & 0x08)) {
            if (!g_ss) kprintf("lpt: a Sound Source pulse - the data lines are its now\n");
            g_ss = 1;
            g_pushes++;
            if (g_n < SS_FIFO) {
                g_fifo[(g_head + g_n) % SS_FIFO] = g_data;
                g_n++;
            } else {
                g_drops++;
            }
        }
        g_ctrl = v;
    }
    return 1;
}

int lpt_in(uint16_t port, uint8_t *v, uint64_t us)
{
    if (!g_on) return 0;
    if ((port >= 0x3BC && port <= 0x3BE) || (port >= 0x278 && port <= 0x27A)) {
        *v = 0xFF;                      /* a floating bus: nothing there */
        return 1;
    }
    if (port < LPT_DATA || port > LPT_CTRL) return 0;
    touch(us);
    if (port == LPT_DATA) *v = g_data;
    else if (port == LPT_CTRL) *v = (uint8_t)(g_ctrl | 0xE0);
    else *v = (uint8_t)(0x98 | (g_n >= SS_FIFO ? 0x40 : 0));    /* idle, selected */
    return 1;
}

/*
 * Every expected value worked out on paper: at 48000 Hz a 7000 Hz tick
 * comes on output sample 7 (7 x 7000 = 49000 >= 48000) and then every six
 * or seven, so sixteen bytes drain in sixteen ticks - 110 samples, two
 * and a third milliseconds.
 */
void lpt_selftest(void)
{
    static int16_t cap[4096];
    uint8_t s;
    int score = 0, bits = 0, i, ok;

#define CHECK(cond) do { if (cond) score |= 1 << bits; bits++; } while (0)
    g_cap = cap; g_cap_n = 0; g_cap_max = 4096;
    lpt_start(0);

    lpt_in(LPT_STAT, &s, 10);                   /* 0: empty after power-on */
    CHECK(!(s & 0x40));
    lpt_out(LPT_CTRL, 0x04, 20);
    for (i = 0; i < 32; i++) {                  /* 1: 32 pushes, full      */
        lpt_out(LPT_DATA, (uint8_t)(0x90 + i), 30);
        lpt_out(LPT_CTRL, 0x0C, 30);
        lpt_out(LPT_CTRL, 0x04, 30);
    }
    lpt_in(LPT_STAT, &s, 30);
    CHECK((s & 0x40) && g_n == 16 && g_drops == 16);
    CHECK(g_writes == 1);                       /* 2: only the first byte, */
    g_cap_n = 0;                                /*    before any pulse     */
    lpt_pump(3200, 3200);                       /* 3: drained in 16 ticks, */
    ok = g_n == 0 && g_played == 16 && g_dac == 0x9F;   /*  the last held  */
    CHECK(ok);
    lpt_in(LPT_STAT, &s, 3300);                 /* 4: empty again          */
    CHECK(!(s & 0x40));
    /* 5: and the last byte, 9Fh, is what the DAC holds afterwards */
    CHECK(g_cap_n > 20 && cap[g_cap_n - 1] == (int16_t)((0x9F - 128) << 8));

    lpt_stop();                                 /* 6: a Covox, held values */
    lpt_start(0);
    g_cap_n = 0;
    lpt_out(LPT_DATA, 0xC0, 1000);              /* sample 48 on            */
    lpt_out(LPT_DATA, 0x40, 2000);              /* sample 96 on            */
    lpt_pump(3000, 3000);
    CHECK(g_cap_n == 144 - 48 && cap[0] == (int16_t)(0x40 << 8)
          && cap[47] == (int16_t)(0x40 << 8) && cap[48] == (int16_t)-(0x40 << 8));
    lpt_in(0x279, &s, 3100);                    /* 7: LPT2 is not there    */
    CHECK(s == 0xFF);
    lpt_stop();
    g_cap = 0;
    kprintf("lpt: selftest %s, %d of %d\n",
            score == (1 << bits) - 1 ? "OK" : "WRONG", score, (1 << bits) - 1);
#undef CHECK
}
