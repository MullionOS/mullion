/*
 * adlib.c - the AdLib card: an OPL2 at 388h and 389h, and its samples
 * into the mixer.
 *
 * Three things a card does that a chip does not, and each is here for a
 * reason a program can see:
 *
 *   - IT RENDERS UP TO THE WRITE. A register write changes the sound at
 *     the instant it is made, and a tune is nothing but writes at
 *     instants - Wolfenstein 3D's music is a list of register writes
 *     with delays between them, played from a 700 Hz interrupt. So
 *     before each write the chip is run up to the caller's "now", and a
 *     note begins at the instruction that began it rather than at the
 *     next mixer period, twenty milliseconds of jitter later.
 *
 *   - IT KEEPS A CUSHION. Samples are produced exactly as fast as the
 *     clock moves, so a mixer that drains the stream once a period would
 *     find it empty at the end of every one. The stream is started with
 *     two periods of silence in it and kept there.
 *
 *   - IT RESAMPLES PROPERLY. The chip runs at 49716 Hz and the mixer at
 *     48000; the mixer's own resampling is nearest neighbour, which its
 *     header says is wrong for music, so this interpolates.
 */
#include "adlib.h"
#include "opl.h"
#include "snd.h"
#include "timer.h"
#include "kalloc.h"
#include "serial.h"
#include "vfs.h"
#include "riff.h"

int g_adlib_capture = 0;

static struct opl g_opl;
static uint8_t    g_idx;
static int        g_on;
static uint64_t   g_t0;             /* the caller's clock at the start  */
static uint64_t   g_done;           /* chip samples rendered            */
static struct snd_stream *g_snd;
static int16_t    g_last;           /* the chip sample before the chunk */
static uint32_t   g_pos;            /* 16.16, from g_last               */
static uint64_t   g_clock;
static uint32_t   g_writes;

/* What the log says every ten seconds of sound: the evidence that a
   tune is playing, for a machine nobody inside can hear. */
static uint64_t   g_sumsq;
static uint32_t   g_nsum, g_secs, g_peak;

static int16_t   *g_cap;
static uint32_t   g_capn, g_capmax;

/* 49716 / 48000 in 16.16. */
#define STEP ((uint32_t)(((uint64_t)OPL_RATE << 16) / SND_RATE))

#define CHUNK 1024
/* What the mixer keeps queued: three periods, as sb.c does. */
#define CUSHION (3 * SND_PERIOD)

/* The chip's full scale is 4084 an operator, and a tune of the era sits
   well under it: Wolfenstein 3D's peaks at 3468 and averages an RMS of
   400, seventeen decibels under the speaker's square wave. Twice that is
   still nowhere near clipping. Chosen, not measured. */
#define GAIN 2

/*
 * **AND NO FURTHER THAN THE END OF THE KERNEL'S TICK.** A microsecond a
 * call that is never paid back is a clock that runs fast whenever a
 * program traps more often than once a microsecond of wall time - and
 * Descent does, so 18.5's version of this ran half again as fast as the
 * wall there: fifty seconds of music rendered in thirty-two, and the
 * Sound Blaster's blocks ending early. Held at the tick's end it leads
 * the wall clock by at most a tick, which still gives a detection loop
 * a thousand reads to see an 80 us timer run out in.
 */
#define CLOCK_TICK_US 1000         /* the kernel's tick, since 18.9 */

uint64_t adlib_clock(void)
{
    uint64_t wall = (uint64_t)timer_ms() * 1000;
    uint64_t t = g_clock + 1;

    if (t < wall) t = wall;
    if (t >= wall + CLOCK_TICK_US) t = g_clock;
    g_clock = t;
    return t;
}

static void emit(const int16_t *nat, uint32_t n)
{
    static int16_t out[CHUNK + 8];
    uint32_t k = 0;

    while ((g_pos >> 16) < n) {
        uint32_t i = g_pos >> 16, f = g_pos & 0xFFFF;
        int a = i ? nat[i - 1] : g_last, b = nat[i];
        int v = (a + (int)(((int64_t)(b - a) * f) >> 16)) * GAIN;
        out[k++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        g_pos += STEP;
    }
    g_pos -= n << 16;
    g_last = nat[n - 1];
    if (!k) return;
    {
        uint32_t i;
        for (i = 0; i < k; i++) {
            int v = out[i] < 0 ? -out[i] : out[i];
            g_sumsq += (uint64_t)(v * v);
            if ((uint32_t)v > g_peak) g_peak = (uint32_t)v;
        }
        g_nsum += k;
        if (g_nsum >= 10u * SND_RATE) {
            uint64_t ms = g_sumsq / g_nsum, r = 0;
            while ((r + 1) * (r + 1) <= ms) r++;
            g_secs += 10;
            kprintf("adlib: %u s, %u register writes, %d operators sounding, "
                    "RMS %u peak %u\n", g_secs, g_writes, opl_active(&g_opl),
                    (uint32_t)r, g_peak);
            g_sumsq = 0; g_nsum = 0; g_peak = 0;
        }
    }
    if (g_snd) snd_write(g_snd, out, k);
    if (g_cap && g_capn < g_capmax) {
        uint32_t i;
        for (i = 0; i < k && g_capn < g_capmax; i++) g_cap[g_capn++] = out[i];
    }
}

static void render_to(uint64_t us)
{
    static int16_t nat[CHUNK];
    uint64_t want = (us - g_t0) * OPL_RATE / 1000000;
    uint64_t n;

    if (want <= g_done) return;
    n = want - g_done;
    /* A program that stopped for half a second has a gap, not a backlog
       to be played at speed. */
    if (n > OPL_RATE / 2) { g_done = want - CHUNK; n = CHUNK; }
    g_done = want;

    if (!g_snd) {
        if (!opl_active(&g_opl)) return;
        if (!snd_available()) return;
        g_snd = snd_open(SND_RATE, 1);
        if (!g_snd) return;
        snd_cushion(g_snd, CUSHION);
        {
            static const int16_t z[256];
            int i;
            for (i = 0; i < CUSHION / 256; i++) snd_write(g_snd, z, 256);
        }
        kprintf("adlib: the first note, after %u register writes\n", g_writes);
    }
    while (n) {
        uint32_t k = n > CHUNK ? CHUNK : (uint32_t)n;
        if (opl_active(&g_opl)) {
            opl_render(&g_opl, nat, k);
        } else {
            uint32_t i;
            for (i = 0; i < k; i++) nat[i] = 0;
        }
        emit(nat, k);
        n -= k;
    }
}

void adlib_start(uint64_t us)
{
    opl_reset(&g_opl);
    g_idx = 0;
    g_on = 1;
    g_t0 = us;
    g_done = 0;
    g_last = 0;
    g_pos = 0;
    g_writes = 0;
    g_snd = 0;
    g_capn = 0;
    g_capmax = 0;
    g_sumsq = 0; g_nsum = 0; g_secs = 0; g_peak = 0;
    if (g_adlib_capture > 0) {
        g_capmax = (uint32_t)g_adlib_capture * SND_RATE;
        if (!g_cap) g_cap = kalloc(g_capmax * sizeof(int16_t));
        if (!g_cap) g_capmax = 0;
    }
}

void adlib_pump(uint64_t us)
{
    if (g_on) render_to(us);
}

void adlib_out(uint16_t port, uint8_t v, uint64_t us)
{
    if (!g_on) return;
    if (!(port & 1)) { g_idx = v; return; }
    render_to(us);
    opl_write(&g_opl, g_idx, v, us - g_t0);
    g_writes++;
}

uint8_t adlib_in(uint16_t port, uint64_t us)
{
    if (!g_on || (port & 1)) return 0xFF;
    return opl_status(&g_opl, us - g_t0);
}

/* What was kept, as a 48 kHz mono WAV on C:. */
static void capture_write(void)
{
    struct vfs_file *f;
    uint8_t h[44];
    uint32_t bytes = g_capn * 2;

    if (!g_cap || !g_capn) return;
    riff_wave_header(h, SND_RATE, 1, bytes);
    if (vfs_create("C:\\ADLIB.WAV", &f) != 0) {
        kprintf("adlib: could not write C:\\ADLIB.WAV\n");
        return;
    }
    vfs_write(f, h, 44);
    vfs_write(f, g_cap, bytes);
    vfs_close(f);
    kprintf("adlib: %u ms of output written to C:\\ADLIB.WAV\n",
            g_capn * 1000 / SND_RATE);
}

void adlib_stop(void)
{
    if (!g_on) return;
    g_on = 0;
    if (g_writes)
        kprintf("adlib: %u register writes%s\n", g_writes,
                g_snd ? "" : ", and no note was ever keyed");
    if (g_snd) { snd_close(g_snd); g_snd = 0; }
    capture_write();
    g_capn = 0;
}
