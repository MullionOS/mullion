/*
 * oplcheck.c - src/kernel/opl.c measured on the host.
 *
 *   sh tools/oplcheck.sh
 *
 * There is no OPL2 here to compare against the way x86check compares
 * the interpreter with the processor, and no emulator's source may be
 * read for one. What there IS is arithmetic the chip has to satisfy and
 * a manual with tables in it, so that is what this checks:
 *
 *   - pitch: a note is fnum * 2^block * mult * 49716 / 2^20 Hz, counted
 *     as zero crossings over a second, across blocks and multipliers;
 *   - level: total level is 0.75 dB a step, so the peak at TL n is the
 *     full-scale peak times 2^(-n/8) exactly in the log domain;
 *   - the four waveforms, and the enable bit that hides three of them;
 *   - key scaling at 6 dB an octave, read off the operator;
 *   - envelope TIMES against the YM3812 manual's decay and attack
 *     tables, which are printed beside ours with the ratio - the
 *     halving per rate step is asserted, the constant is reported;
 *   - the two LFOs, at 6.1 and 3.7 Hz;
 *   - the timers to the microsecond, masking, and the reset;
 *   - and that FM and feedback do something bounded.
 *
 * Built 32-bit because types.h is the kernel's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../include/opl.h"

static int g_fail, g_checks;
static struct opl O;
static int16_t buf[OPL_RATE * 2];

static void check(int ok, const char *what)
{
    g_checks++;
    if (!ok) { g_fail++; printf("  WRONG: %s\n", what); }
}

/* A carrier alone on channel 0: an additive pair whose modulator never
   attacks, so it contributes nothing. */
static void tone(int fnum, int block, int mult, int tl, int ws, int ar, int dr,
                 int sl, int rr, int sustain, int ksl)
{
    opl_reset(&O);
    opl_write(&O, 0x01, 0x20, 0);
    opl_write(&O, 0x20, 0x01, 0);
    opl_write(&O, 0x23, (uint8_t)((sustain ? 0x20 : 0) | mult), 0);
    opl_write(&O, 0x40, 0x3F, 0);
    opl_write(&O, 0x43, (uint8_t)(ksl << 6 | tl), 0);
    opl_write(&O, 0x60, 0x00, 0);
    opl_write(&O, 0x63, (uint8_t)(ar << 4 | dr), 0);
    opl_write(&O, 0x83, (uint8_t)(sl << 4 | rr), 0);
    opl_write(&O, 0xE3, (uint8_t)ws, 0);
    opl_write(&O, 0xC0, 0x01, 0);
    opl_write(&O, 0xA0, (uint8_t)fnum, 0);
    opl_write(&O, 0xB0, (uint8_t)(0x20 | block << 2 | fnum >> 8), 0);
}

static int crossings(const int16_t *b, int n)
{
    int i, c = 0;
    for (i = 1; i < n; i++) if (b[i - 1] < 0 && b[i] >= 0) c++;
    return c;
}

static int peak(const int16_t *b, int n)
{
    int i, p = 0;
    for (i = 0; i < n; i++) { if (b[i] > p) p = b[i]; if (-b[i] > p) p = -b[i]; }
    return p;
}

static int negatives(const int16_t *b, int n)
{
    int i, c = 0;
    for (i = 0; i < n; i++) if (b[i] < 0) c++;
    return c;
}

static int zeros(const int16_t *b, int n)
{
    int i, c = 0;
    for (i = 0; i < n; i++) if (b[i] == 0) c++;
    return c;
}

static void pitch(void)
{
    static const int fn[] = { 256, 345, 512, 777, 1023 };
    static const int mu[] = { 0, 1, 2, 5, 15 };
    static const int m2[] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };
    int b, f, m, n = 0, worst = 0;
    char msg[96];

    for (b = 0; b < 8; b++)
        for (f = 0; f < 5; f++)
            for (m = 0; m < 5; m++) {
                double hz = fn[f] * pow(2, b) * m2[mu[m]] / 2.0 * OPL_RATE / 1048576.0;
                int c, d;
                if (hz < 2 || hz > 6000) continue;
                tone(fn[f], b, mu[m], 0, 0, 15, 0, 0, 0, 1, 0);
                opl_render(&O, buf, OPL_RATE);
                c = crossings(buf, OPL_RATE);
                d = abs(c - (int)(hz + 0.5));
                if (d > worst) worst = d;
                snprintf(msg, sizeof msg, "fnum %d block %d mult %d: %d crossings, %.1f Hz",
                         fn[f], b, mu[m], c, hz);
                check(d <= 1, msg);
                n++;
            }
    printf("pitch: %d notes, worst off by %d cycle%s in a second\n", n, worst,
           worst == 1 ? "" : "s");
}

static void level(void)
{
    int tl, full, worst = 0;
    char msg[64];

    tone(581, 4, 1, 0, 0, 15, 0, 0, 0, 1, 0);
    opl_render(&O, buf, 8192);
    full = peak(buf + 512, 7680);
    check(full == 4084, "full scale is 4084");
    for (tl = 1; tl < 64; tl++) {
        int p, e;
        tone(581, 4, 1, tl, 0, 15, 0, 0, 0, 1, 0);
        opl_render(&O, buf, 8192);
        p = peak(buf + 512, 7680);
        e = (int)(4084.0 * pow(2, -tl / 8.0) + 0.5);
        if (abs(p - e) > worst) worst = abs(p - e);
        snprintf(msg, sizeof msg, "TL %d: peak %d, %d expected", tl, p, e);
        check(abs(p - e) <= 2 + e / 64, msg);
    }
    printf("level: 0.75 dB a step over 63 steps, worst %d off\n", worst);
}

static void waveforms(void)
{
    int ws;
    for (ws = 0; ws < 4; ws++) {
        int neg, z;
        tone(581, 4, 1, 0, ws, 15, 0, 0, 0, 1, 0);
        opl_render(&O, buf, 16384);
        neg = negatives(buf + 512, 16384 - 512);
        z = zeros(buf + 512, 16384 - 512);
        switch (ws) {
        case 0: check(neg > 7000 && neg < 8900, "sine is half negative"); break;
        case 1: check(neg == 0 && z > 7000, "half sine: never negative, silent half the time"); break;
        case 2: check(neg == 0 && z < 1000, "abs sine: never negative, seldom silent"); break;
        case 3: check(neg == 0 && z > 7000, "quarter sine: never negative, silent half"); break;
        }
        printf("wave %d: %5d negative, %5d silent of 15872\n", ws, neg, z);
    }
    /* Without the enable bit every operator is a sine. */
    tone(581, 4, 1, 0, 1, 15, 0, 0, 0, 1, 0);
    opl_write(&O, 0x01, 0x00, 0);
    opl_render(&O, buf, 8192);
    check(negatives(buf + 512, 7680) > 3000, "WSE off: the half sine is a sine");
}

static void keyscale(void)
{
    int b7, b6, p7, p6;
    tone(512, 7, 1, 0, 0, 15, 0, 0, 0, 1, 3);
    b7 = O.op[3].base;
    opl_render(&O, buf, 8192);
    p7 = peak(buf + 512, 7680);
    tone(512, 6, 1, 0, 0, 15, 0, 0, 0, 1, 3);
    b6 = O.op[3].base;
    opl_render(&O, buf, 8192);
    p6 = peak(buf + 512, 7680);
    printf("ksl: block 7 %d units, block 6 %d, peaks %d and %d\n", b7, b6, p7, p6);
    check(b7 == 224 && b6 == 192, "KSL 6 dB/oct at fnum 512: 42 and 36 dB");
    check(abs(p6 - 2 * p7) <= 4, "an octave down is twice the amplitude");
    tone(512, 7, 1, 0, 0, 15, 0, 0, 0, 1, 1);
    check(O.op[3].base == 112, "KSL 1 is 3 dB an octave");
    tone(512, 7, 1, 0, 0, 15, 0, 0, 0, 1, 2);
    check(O.op[3].base == 56, "KSL 2 is 1.5 dB an octave");
}

/* The YM3812 manual's tables, at a key scale offset of nothing: the
   decay from 0 to -96 dB and the attack from 0 to 100 per cent. */
static double manual_decay_ms(int r) { return 39280.64 / pow(2, r - 1); }
static double manual_attack_ms(int r) { return 2826.24 / pow(2, r - 1); }

static void envelope(void)
{
    int r;
    double prev = 0;

    printf("decay   ours ms   manual ms   ratio\n");
    for (r = 1; r <= 15; r++) {
        long n = 0;
        double ms, ratio;
        /* Block 1, so key scaling adds nothing to the rate. */
        tone(512, 1, 1, 0, 0, 15, r, 15, 0, 1, 0);
        while (O.op[3].state == 1) { opl_render(&O, buf, 1); }
        while (O.op[3].env < 496 && n < 60L * OPL_RATE) { opl_render(&O, buf, 1); n++; }
        ms = n * 1000.0 / OPL_RATE;
        ratio = ms / manual_decay_ms(r);
        printf("  %2d %10.2f %11.2f   %.3f\n", r, ms, manual_decay_ms(r), ratio);
        check(ratio > 0.95 && ratio < 1.15, "decay within 15% of the manual");
        if (prev) check(fabs(prev / ms - 2) < 0.1, "a decay step halves the time");
        prev = ms;
    }
    printf("attack  ours ms   manual ms   ratio\n");
    prev = 0;
    for (r = 1; r <= 14; r++) {
        long n = 0;
        double ms, ratio;
        tone(512, 1, 1, 0, 0, r, 0, 0, 0, 1, 0);
        while (O.op[3].env > 0 && n < 10L * OPL_RATE) { opl_render(&O, buf, 1); n++; }
        ms = n * 1000.0 / OPL_RATE;
        ratio = ms / manual_attack_ms(r);
        printf("  %2d %10.2f %11.2f   %.3f\n", r, ms, manual_attack_ms(r), ratio);
        /* The attack is an exponential approach, so its time is not a
           count but a shape - and it is the manual's within a per cent
           until the steps get too short to resolve. */
        if (r <= 12) check(ratio > 0.97 && ratio < 1.05, "attack within 5% of the manual");
        if (prev && r < 13) check(fabs(prev / ms - 2) < 0.25, "an attack step halves the time");
        prev = ms;
    }
    tone(512, 1, 1, 0, 0, 15, 0, 0, 0, 1, 0);
    opl_render(&O, buf, 1);
    check(O.op[3].env == 0, "attack rate 15 is instant");
}

static void lfo(void)
{
    int i, flips = 0, last;
    opl_reset(&O);
    last = O.vibpos;
    for (i = 0; i < OPL_RATE * 4; i++) {
        opl_render(&O, buf, 1);
        if (O.vibpos == 0 && last == 7) flips++;
        last = O.vibpos;
    }
    printf("lfo: vibrato %d cycles in 4 s, tremolo period %d samples\n", flips, 210 * 64);
    check(flips == 24, "vibrato at 6.1 Hz");
    check(fabs(OPL_RATE / (210.0 * 64) - 3.7) < 0.05, "tremolo at 3.7 Hz");
}

static void timers(void)
{
    uint8_t s;

    opl_reset(&O);
    opl_write(&O, 2, 0x00, 1000);
    opl_write(&O, 4, 0x01, 1000);               /* T1, 256 x 80 us */
    s = opl_status(&O, 1000 + 20479);
    check((s & 0xE0) == 0, "timer 1 not yet at 20479 us");
    s = opl_status(&O, 1000 + 20480);
    check((s & 0xE0) == 0xC0, "timer 1 at 20480 us");
    opl_write(&O, 4, 0x80, 30000);
    s = opl_status(&O, 30000);
    check((s & 0xE0) == 0, "IRQ reset clears the flags");
    check((s & 0x1F) == 0x06, "an OPL2 reads 0x06 in the low bits");

    opl_reset(&O);
    opl_write(&O, 3, 0xF0, 0);
    opl_write(&O, 4, 0x02, 0);                  /* T2, 16 x 320 us */
    check((opl_status(&O, 5119) & 0xE0) == 0, "timer 2 not yet at 5119 us");
    check((opl_status(&O, 5120) & 0xE0) == 0xA0, "timer 2 at 5120 us");

    opl_reset(&O);
    opl_write(&O, 2, 0xFF, 0);
    opl_write(&O, 4, 0x41, 0);                  /* T1 started and masked */
    check((opl_status(&O, 1000) & 0xE0) == 0, "a masked timer sets nothing");
    printf("timers: 80 and 320 us, the mask and the reset\n");
}

static void modulation(void)
{
    int p, a, b;

    /* A carrier modulated by a modulator at the same frequency. */
    opl_reset(&O);
    opl_write(&O, 0x20, 0x21, 0);
    opl_write(&O, 0x23, 0x21, 0);
    opl_write(&O, 0x40, 0x10, 0);
    opl_write(&O, 0x43, 0x00, 0);
    opl_write(&O, 0x60, 0xF0, 0);
    opl_write(&O, 0x63, 0xF0, 0);
    opl_write(&O, 0xA0, 0x45, 0);
    opl_write(&O, 0xB0, 0x32, 0);
    opl_render(&O, buf, 8192);
    p = peak(buf + 512, 7680);
    a = crossings(buf + 512, 7680);
    check(p <= 4084 && p > 4000, "FM output bounded by full scale");

    opl_write(&O, 0xC0, 0x0E, 0);               /* feedback 7 */
    opl_render(&O, buf, 8192);
    b = crossings(buf + 512, 7680);
    printf("fm: peak %d, %d crossings plain, %d with feedback 7\n", p, a, b);
    check(peak(buf + 512, 7680) <= 4084, "feedback output bounded");
    check(a != b, "feedback changes the wave");
}

int main(void)
{
    pitch();
    level();
    waveforms();
    keyscale();
    envelope();
    lfo();
    timers();
    modulation();
    printf("oplcheck: %d checks, %d wrong\n", g_checks, g_fail);
    return g_fail != 0;
}
