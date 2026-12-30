/*
 * mpu401.c - a Roland MPU-401 in UART mode, for DOS programs.
 *
 * Port 331h is the card's status when read and its command register
 * when written; 330h is data both ways. The status has two bits that
 * matter, both active low: bit 6 says the card will take a byte, bit 7
 * that it has one to give. Two commands matter too. FFh resets it, and
 * it answers FEh, the acknowledgement, on 330h; 3Fh puts it in UART
 * mode, also answered FEh, after which every byte written to 330h is
 * MIDI and goes straight to the synthesiser - and the only command the
 * card still hears is the reset. That is what nearly every game's music
 * driver of 1990 to 1996 used: the "intelligent" mode's sequencer was
 * the card's own and was given up early. Its other commands are
 * acknowledged and do nothing, which is how a driver that sends a few
 * of them on the way to UART mode gets there.
 *
 * Writing 0FFh resets a card already in UART mode too, which is how a
 * driver that finds the card left in UART mode by the last program gets
 * it back; that reset alone gives no acknowledgement on the silicon, but
 * one is given here, as most clones did, so a driver that waits for it
 * after any reset finds it.
 *
 * The MIDI stream is a byte stream, so the parser keeps the RUNNING
 * STATUS - a message may leave out its status byte when it repeats the
 * last one - skips a SysEx to its F7, and lets a real-time byte (F8h
 * and up) through between any two bytes of a message without disturbing
 * it. fmsynth.c takes whole messages, packed as midiOutShortMsg packs
 * them.
 *
 * Where the synthesiser's instruments come from, and what that means
 * for how a game's score sounds, is in fmsynth.h; this card is only the
 * door a DOS program finds it through. No interrupt is raised: UART mode
 * drivers poll the status, and the card's IRQ is the intelligent mode's.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */

#include "mpu401.h"
#include "fmsynth.h"
#include "opl.h"
#include "snd.h"
#include "serial.h"

#define MPU_DATA    0x330
#define MPU_STAT    0x331

#define ST_NO_INPUT 0x80        /* bit 7 set: nothing to read          */
#define ACK         0xFE

static struct fmsynth g_fm;
static int        g_on, g_uart;
static uint8_t    g_rx[4];      /* acknowledgements waiting on 330h    */
static int        g_nrx;

/* The parser. */
static uint8_t    g_status;     /* running status, 0 for none          */
static uint8_t    g_data[2];
static int        g_have, g_need;
static int        g_sysex;

static uint32_t   g_msgs, g_bytes;

/* The stream: midi.c's resampling, at its gain - so a game's score
   comes out as loud as a Windows program's. */
static uint64_t   g_t0, g_done;
static struct snd_stream *g_snd;
static int16_t    g_last;
static uint32_t   g_pos;

/* Every ten seconds of sound, a line saying how loud it was: what says
   a score is playing, on a machine nobody inside can hear. */
static uint64_t   g_sumsq;
static uint32_t   g_nsum, g_secs, g_peak;

#define STEP    ((uint32_t)(((uint64_t)OPL_RATE << 16) / SND_RATE))
#define CHUNK   1024
#define CUSHION (3 * SND_PERIOD)
#define GAIN    2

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
    for (n = 0; n < k; n++) {
        int a = out[n] < 0 ? -out[n] : out[n];
        g_sumsq += (uint64_t)(a * a);
        if ((uint32_t)a > g_peak) g_peak = (uint32_t)a;
    }
    g_nsum += k;
    if (g_nsum >= 10u * SND_RATE) {
        uint64_t ms = g_sumsq / g_nsum, r = 0;
        while ((r + 1) * (r + 1) <= ms) r++;
        g_secs += 10;
        kprintf("mpu401: %u s, %u messages, %u notes, RMS %u peak %u\n",
                g_secs, g_msgs, g_fm.notes, (uint32_t)r, g_peak);
        g_sumsq = 0; g_nsum = 0; g_peak = 0;
    }
    if (k && g_snd) snd_write(g_snd, out, k);
}

static void render_to(uint64_t us)
{
    static int16_t nat[CHUNK];
    uint64_t want = (us - g_t0) * OPL_RATE / 1000000;
    uint64_t n;

    if (want <= g_done) return;
    n = want - g_done;
    if (n > OPL_RATE / 2) { g_done = want - CHUNK; n = CHUNK; }
    g_done = want;

    if (!g_snd) {
        if (!fms_active(&g_fm) || !snd_available()) return;
        g_snd = snd_open(SND_RATE, 1);
        if (!g_snd) return;
        snd_cushion(g_snd, CUSHION);
        {
            static const int16_t z[256];
            int i;
            for (i = 0; i < CUSHION / 256; i++) snd_write(g_snd, z, 256);
        }
        kprintf("mpu401: the first note, after %u MIDI messages\n", g_msgs);
    }
    while (n) {
        uint32_t k = n > CHUNK ? CHUNK : (uint32_t)n;
        if (fms_active(&g_fm)) {
            fms_render(&g_fm, nat, k);
        } else {
            uint32_t i;
            for (i = 0; i < k; i++) nat[i] = 0;
        }
        emit(nat, k);
        n -= k;
    }
}

/* The data bytes a status byte takes, or -1 for one with no message. */
static int needs(uint8_t st)
{
    switch (st & 0xF0) {
    case 0xC0: case 0xD0: return 1;
    case 0xF0:
        if (st == 0xF1 || st == 0xF3) return 1;
        if (st == 0xF2) return 2;
        return 0;
    default:   return 2;
    }
}

static void deliver(void)
{
    if (g_status < 0xF0) {
        fms_msg(&g_fm, (uint32_t)g_status | (uint32_t)g_data[0] << 8 |
                       (uint32_t)(g_have > 1 ? g_data[1] : 0) << 16);
        g_msgs++;
    }
}

/* One byte of the stream. */
static void midi_byte(uint8_t b)
{
    g_bytes++;
    if (b >= 0xF8) return;                      /* real time: no effect */
    if (b == 0xF0) { g_sysex = 1; g_status = 0; return; }
    if (b == 0xF7) { g_sysex = 0; return; }
    if (g_sysex) {
        if (b < 0x80) return;
        g_sysex = 0;                            /* a status ends a SysEx */
    }
    if (b & 0x80) {
        g_status = b;
        g_have = 0;
        g_need = needs(b);
        if (g_need == 0) {                      /* tune request and such */
            if (b >= 0xF0) g_status = 0;
        }
        return;
    }
    if (!g_status) return;                      /* data with no status  */
    g_data[g_have++] = b;
    if (g_have >= g_need) {
        deliver();
        g_have = 0;
        if (g_status >= 0xF0) g_status = 0;     /* no running status    */
    }
}

static void ack(void)
{
    if (g_nrx < (int)sizeof g_rx) g_rx[g_nrx++] = ACK;
}

static void reset(void)
{
    fms_all_off(&g_fm);
    g_uart = 0;
    g_status = 0;
    g_have = 0;
    g_sysex = 0;
    g_nrx = 0;
}

void mpu_start(uint64_t us)
{
    fms_reset(&g_fm);
    reset();
    g_on = 1;
    g_t0 = us;
    g_done = 0;
    g_last = 0;
    g_pos = 0;
    g_snd = 0;
    g_msgs = 0;
    g_bytes = 0;
    g_sumsq = 0; g_nsum = 0; g_secs = 0; g_peak = 0;
}

void mpu_pump(uint64_t us)
{
    if (g_on) render_to(us);
}

int mpu_out(uint16_t port, uint8_t v, uint64_t us)
{
    if (!g_on || (port != MPU_DATA && port != MPU_STAT)) return 0;
    if (port == MPU_STAT) {
        if (v == 0xFF) {
            render_to(us);
            if (g_uart) kprintf("mpu401: reset out of UART mode\n");
            reset();
            ack();
        } else if (!g_uart) {
            if (v == 0x3F) {
                g_uart = 1;
                kprintf("mpu401: UART mode\n");
            }
            ack();
        }
        return 1;
    }
    if (g_uart) {
        render_to(us);
        midi_byte(v);
    }
    return 1;
}

int mpu_in(uint16_t port, uint8_t *v, uint64_t us)
{
    int i;

    (void)us;
    if (!g_on || (port != MPU_DATA && port != MPU_STAT)) return 0;
    if (port == MPU_STAT) {
        *v = g_nrx ? 0x00 : ST_NO_INPUT;        /* always ready to take */
        return 1;
    }
    if (!g_nrx) { *v = 0xFF; return 1; }
    *v = g_rx[0];
    for (i = 1; i < g_nrx; i++) g_rx[i - 1] = g_rx[i];
    g_nrx--;
    return 1;
}

void mpu_stop(void)
{
    if (!g_on) return;
    g_on = 0;
    if (g_bytes)
        kprintf("mpu401: %u MIDI bytes, %u messages, %u notes%s\n", g_bytes,
                g_msgs, g_fm.notes, g_snd ? "" : ", and none sounded");
    if (g_snd) { snd_close(g_snd); g_snd = 0; }
}

/* ------------------------------------------------------------------ */

/*
 * Ten bits, every one a question the card's protocol or the parser
 * could get wrong and a game would hear as silence or a wrong note:
 *   0  the status says nothing to read before anything is asked
 *   1  a reset is acknowledged with FEh on 330h, then nothing is left
 *   2  3Fh is acknowledged and puts the card in UART mode
 *   3  in UART mode a command other than reset is not acknowledged
 *   4  a note-on reaches the synthesiser as one message
 *   5  running status: two more notes with no status byte
 *   6  a SysEx in the middle is skipped and running status is lost
 *   7  a real-time byte between two data bytes changes nothing
 *   8  a program change and a channel pressure take one data byte
 *   9  a reset in UART mode silences every note and leaves UART mode
 * Run with a clock that does not move, so nothing is rendered.
 */
void mpu_selftest(void)
{
    static const char *const what[] = {
        "the empty status", "a reset's acknowledgement", "UART mode",
        "no acknowledgement in UART mode", "a note-on", "running status",
        "a SysEx skipped", "a real-time byte inside a message",
        "one-byte messages", "a reset in UART mode",
    };
    unsigned bits = 0, i, m0, n0;
    uint8_t v = 0, v2 = 0;

    mpu_start(0);
    if (mpu_in(MPU_STAT, &v, 0) && v == ST_NO_INPUT) bits |= 1u << 0;

    mpu_out(MPU_STAT, 0xFF, 0);
    mpu_in(MPU_STAT, &v, 0);
    mpu_in(MPU_DATA, &v2, 0);
    if (v == 0x00 && v2 == ACK && mpu_in(MPU_STAT, &v, 0) && v == ST_NO_INPUT)
        bits |= 1u << 1;

    mpu_out(MPU_STAT, 0x3F, 0);
    mpu_in(MPU_DATA, &v2, 0);
    if (v2 == ACK && g_uart) bits |= 1u << 2;

    mpu_out(MPU_STAT, 0xAC, 0);                 /* "version", intelligent */
    mpu_in(MPU_STAT, &v, 0);
    if (v == ST_NO_INPUT && g_uart) bits |= 1u << 3;

    n0 = g_fm.notes;
    mpu_out(MPU_DATA, 0x90, 0);
    mpu_out(MPU_DATA, 60, 0);
    mpu_out(MPU_DATA, 100, 0);
    if (g_msgs == 1 && g_fm.notes == n0 + 1) bits |= 1u << 4;

    mpu_out(MPU_DATA, 64, 0);
    mpu_out(MPU_DATA, 100, 0);
    mpu_out(MPU_DATA, 67, 0);
    mpu_out(MPU_DATA, 100, 0);
    if (g_msgs == 3 && g_fm.notes == n0 + 3) bits |= 1u << 5;

    m0 = g_msgs;
    mpu_out(MPU_DATA, 0xF0, 0);                 /* the GM reset's SysEx */
    mpu_out(MPU_DATA, 0x7E, 0);
    mpu_out(MPU_DATA, 0x7F, 0);
    mpu_out(MPU_DATA, 0x09, 0);
    mpu_out(MPU_DATA, 0x01, 0);
    mpu_out(MPU_DATA, 0xF7, 0);
    mpu_out(MPU_DATA, 72, 0);                   /* no status to run on */
    mpu_out(MPU_DATA, 100, 0);
    if (g_msgs == m0 && g_fm.notes == n0 + 3) bits |= 1u << 6;

    mpu_out(MPU_DATA, 0x91, 0);
    mpu_out(MPU_DATA, 48, 0);
    mpu_out(MPU_DATA, 0xF8, 0);                 /* the clock, in between */
    mpu_out(MPU_DATA, 90, 0);
    if (g_msgs == m0 + 1 && g_fm.notes == n0 + 4) bits |= 1u << 7;

    mpu_out(MPU_DATA, 0xC2, 0);                 /* program 41, a violin */
    mpu_out(MPU_DATA, 40, 0);
    mpu_out(MPU_DATA, 0xD2, 0);
    mpu_out(MPU_DATA, 64, 0);
    if (g_msgs == m0 + 3 && g_fm.c[2].program == 40) bits |= 1u << 8;

    mpu_out(MPU_STAT, 0xFF, 0);
    mpu_in(MPU_DATA, &v2, 0);
    if (!g_uart && v2 == ACK && !fms_active(&g_fm)) bits |= 1u << 9;
    else if (fms_active(&g_fm)) {
        /* a released note rings on: what matters is every key let go */
        for (i = 0; i < FMS_VOICES && !g_fm.v[i].on; i++) ;
        if (!g_uart && v2 == ACK && i == FMS_VOICES) bits |= 1u << 9;
    }

    g_bytes = 0;                                /* nothing to report    */
    mpu_stop();
    for (i = 0; i < 10; i++)
        if (!(bits & (1u << i))) kprintf("mpu401: %s WRONG\n", what[i]);
    kprintf("mpu401: selftest %s, %u of 1023\n", bits == 1023 ? "OK" : "WRONG",
            bits);
}
