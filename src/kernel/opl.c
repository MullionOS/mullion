/*
 * opl.c - the YM3812, an OPL2: what an AdLib is, and what a Sound
 * Blaster's FM half is.
 *
 * Written from the chip's documented register map and from the published
 * analysis of the decapped part, which describes the arithmetic rather
 * than any program: no emulator's source was read for it. What the
 * analysis settles is the SHAPE of the computation, and that is what is
 * here:
 *
 *   - An operator's phase is a 20-bit counter advanced by the F-number
 *     shifted by the block and scaled by the multiplier, so a note is
 *     fnum * 49716 / 2^(20 - block) Hz. Its top ten bits index the wave.
 *
 *   - The wave is a quarter sine held as -log2, and the operator's
 *     attenuation is ADDED to it in the same log units; one exponent
 *     table turns the sum back into an amplitude. A volume is an
 *     addition and the chip has no multiplier.
 *
 *   - Attenuation is 9 bits of 0.1875 dB - the envelope, plus total
 *     level at 0.75 dB a step, plus key scaling, plus tremolo.
 *
 *   - The envelope is a counter, not a curve: at a rate r it moves on
 *     every 2^(12 - r/4)th sample by a pattern chosen by r & 3, so each
 *     step of four in the rate halves the time. An attack moves by a
 *     fraction of the distance left, which is what makes it an
 *     exponential approach in the log domain.
 *
 * What is NOT settled by anything on hand is recorded as such in
 * CLAUDE.md: the rhythm section's phase tricks are an approximation, and
 * the depth of operator-to-operator modulation - the modulator's output
 * added straight onto the carrier's ten-bit phase - is a reading rather
 * than a measurement.
 */
#include "opl.h"

enum { OPL_EG_OFF, OPL_EG_ATTACK, OPL_EG_DECAY, OPL_EG_SUSTAIN, OPL_EG_RELEASE };

/* The multiplier, doubled so that the half is an integer. */
static const uint8_t MULT2[16] = {
    1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30
};

/* Register offset to slot; -1 for the four gaps in each block. */
static const int8_t SLOT_OF[32] = {
     0,  1,  2,  3,  4,  5, -1, -1,  6,  7,  8,  9, 10, 11, -1, -1,
    12, 13, 14, 15, 16, 17, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

static int slot_ch(int s) { return (s / 6) * 3 + s % 3; }
static int ch_mod(int c)  { return (c / 3) * 6 + c % 3; }

/* ------------------------------------------------------------------ */

static void update_op(struct opl *o, int s)
{
    struct opl_op *op = &o->op[s];
    struct opl_ch *ch = &o->ch[slot_ch(s)];
    int k;

    op->inc = (((uint32_t)ch->fnum << ch->block) * MULT2[op->mult]) >> 1;

    /* Key scaling: the curve at block 7, an octave of it per block below,
       and the setting choosing 0, 3, 1.5 or 6 dB an octave of it. */
    k = (opl_ksl[ch->fnum >> 6] << 2) - ((7 - ch->block) << 5);
    if (k < 0) k = 0;
    switch (op->ksl) {
    case 0: k = 0; break;
    case 1: k >>= 1; break;
    case 2: k >>= 2; break;
    default: break;
    }
    op->base = (uint16_t)((op->tl << 2) + k);
}

static void key(struct opl_op *op, uint8_t bit, int on)
{
    uint8_t was = op->key;

    if (on) op->key |= bit;
    else op->key &= (uint8_t)~bit;
    if (!was && op->key) {
        op->state = OPL_EG_ATTACK;
        op->phase = 0;
    } else if (was && !op->key && op->state != OPL_EG_OFF) {
        op->state = OPL_EG_RELEASE;
    }
}

static void rhythm_keys(struct opl *o)
{
    uint8_t bd = o->reg[0xBD];
    int on = bd & 0x20;

    key(&o->op[12], 2, on && (bd & 0x10));     /* bass drum, both ops */
    key(&o->op[15], 2, on && (bd & 0x10));
    key(&o->op[16], 2, on && (bd & 0x08));     /* snare               */
    key(&o->op[14], 2, on && (bd & 0x04));     /* tom-tom             */
    key(&o->op[17], 2, on && (bd & 0x02));     /* cymbal              */
    key(&o->op[13], 2, on && (bd & 0x01));     /* hi-hat              */
}

void opl_reset(struct opl *o)
{
    uint8_t *p = (uint8_t *)o;
    uint32_t i;
    int s;

    for (i = 0; i < sizeof(*o); i++) p[i] = 0;
    for (s = 0; s < 18; s++) {
        o->op[s].env = 511;
        o->op[s].state = OPL_EG_OFF;
        update_op(o, s);
    }
    o->noise = 1;
}

/* ------------------------------------------------------------------ */
/* The timers                                                         */
/* ------------------------------------------------------------------ */

static uint32_t t1_period(const struct opl *o) { return (256u - o->reg[2]) * 80u; }
static uint32_t t2_period(const struct opl *o) { return (256u - o->reg[3]) * 320u; }

static void timers(struct opl *o, uint64_t us)
{
    if (us < o->now) us = o->now;
    o->now = us;
    if (o->t1_next && us >= o->t1_next) {
        if (!(o->ctrl & 0x40)) o->status |= 0x40;
        o->t1_next += ((us - o->t1_next) / t1_period(o) + 1) * t1_period(o);
    }
    if (o->t2_next && us >= o->t2_next) {
        if (!(o->ctrl & 0x20)) o->status |= 0x20;
        o->t2_next += ((us - o->t2_next) / t2_period(o) + 1) * t2_period(o);
    }
    if (o->status & 0x60) o->status |= 0x80;
}

uint8_t opl_status(struct opl *o, uint64_t us)
{
    timers(o, us);
    return (uint8_t)(o->status | 0x06);
}

/* ------------------------------------------------------------------ */
/* Registers                                                          */
/* ------------------------------------------------------------------ */

void opl_write(struct opl *o, uint8_t r, uint8_t v, uint64_t us)
{
    int s, c;

    timers(o, us);
    o->reg[r] = v;

    switch (r & 0xE0) {
    case 0x20: case 0x40: case 0x60: case 0x80: case 0xE0:
        if (r >= 0x20 && (s = SLOT_OF[r & 0x1F]) >= 0) {
            struct opl_op *op = &o->op[s];
            switch (r & 0xE0) {
            case 0x20:
                op->am = (v >> 7) & 1; op->vib = (v >> 6) & 1;
                op->egt = (v >> 5) & 1; op->ksr = (v >> 4) & 1;
                op->mult = v & 15;
                break;
            case 0x40: op->ksl = v >> 6; op->tl = v & 63; break;
            case 0x60: op->ar = v >> 4; op->dr = v & 15; break;
            case 0x80: op->sl = v >> 4; op->rr = v & 15; break;
            case 0xE0: op->ws = v & 3; break;
            }
            update_op(o, s);
            return;
        }
        break;
    }

    if (r >= 0xA0 && r <= 0xA8) {
        c = r - 0xA0;
        o->ch[c].fnum = (uint16_t)((o->ch[c].fnum & 0x300) | v);
    } else if (r >= 0xB0 && r <= 0xB8) {
        c = r - 0xB0;
        o->ch[c].fnum = (uint16_t)((o->ch[c].fnum & 0xFF) | (v & 3) << 8);
        o->ch[c].block = (v >> 2) & 7;
        key(&o->op[ch_mod(c)], 1, v & 0x20);
        key(&o->op[ch_mod(c) + 3], 1, v & 0x20);
    } else if (r >= 0xC0 && r <= 0xC8) {
        c = r - 0xC0;
        o->ch[c].fb = (v >> 1) & 7;
        o->ch[c].cnt = v & 1;
        return;
    } else if (r == 0xBD) {
        rhythm_keys(o);
        return;
    } else if (r == 0x04) {
        if (v & 0x80) { o->status = 0; return; }
        o->ctrl = v;
        if (!(v & 1)) o->t1_next = 0;
        else if (!o->t1_next) o->t1_next = us + t1_period(o);
        if (!(v & 2)) o->t2_next = 0;
        else if (!o->t2_next) o->t2_next = us + t2_period(o);
        return;
    } else {
        return;
    }
    /* An F-number or a block changed: both operators of the channel. */
    update_op(o, ch_mod(c));
    update_op(o, ch_mod(c) + 3);
}

/* ------------------------------------------------------------------ */
/* The envelope                                                       */
/* ------------------------------------------------------------------ */

static const uint8_t EG_PAT[4][8] = {
    { 0, 1, 0, 1, 0, 1, 0, 1 },
    { 0, 1, 0, 1, 1, 1, 0, 1 },
    { 0, 1, 1, 1, 0, 1, 1, 1 },
    { 0, 1, 1, 1, 1, 1, 1, 1 },
};

/* How far the envelope moves on this tick of its clock at rate r. */
static int eg_step(uint32_t cnt, int r)
{
    int hi = r >> 2, lo = r & 3;

    if (r == 0) return 0;
    if (hi < 12) {
        int shift = 12 - hi;
        if (cnt & ((1u << shift) - 1)) return 0;
        return EG_PAT[lo][(cnt >> shift) & 7];
    }
    return EG_PAT[lo][cnt & 7] << (hi - 12);
}

/* A rate setting, with key scaling: 4R plus the key's place. */
static int eg_rate(const struct opl *o, const struct opl_op *op,
                   const struct opl_ch *ch, int r)
{
    int ksn, rof;

    if (!r) return 0;
    ksn = (ch->block << 1) |
          (((o->reg[8] & 0x40) ? ch->fnum >> 8 : ch->fnum >> 9) & 1);
    rof = op->ksr ? ksn : ksn >> 2;
    r = 4 * r + rof;
    return r > 63 ? 63 : r;
}

static void eg_tick(struct opl *o, struct opl_op *op, const struct opl_ch *ch)
{
    int e = op->env, k, sl;

    switch (op->state) {
    case OPL_EG_ATTACK: {
        int r = eg_rate(o, op, ch, op->ar);
        if (r >= 60) e = 0;
        else if ((k = eg_step(o->egcnt, r)) != 0) e += ((~e) * k) >> 3;
        if (e <= 0) { e = 0; op->state = OPL_EG_DECAY; }
        break;
    }
    case OPL_EG_DECAY:
        sl = (op->sl == 15 ? 31 : op->sl) << 4;
        e += eg_step(o->egcnt, eg_rate(o, op, ch, op->dr));
        if (e >= sl) { e = sl; op->state = OPL_EG_SUSTAIN; }
        break;
    case OPL_EG_SUSTAIN:
        /* A percussive envelope does not hold: it carries on down at
           the release rate with the key still on. */
        if (!op->egt) e += eg_step(o->egcnt, eg_rate(o, op, ch, op->rr));
        break;
    case OPL_EG_RELEASE:
        e += eg_step(o->egcnt, eg_rate(o, op, ch, op->rr));
        break;
    default:
        return;
    }
    if (e >= 511) {
        e = 511;
        if (op->state != OPL_EG_ATTACK) op->state = OPL_EG_OFF;
    }
    op->env = (uint16_t)e;
}

/* ------------------------------------------------------------------ */
/* The output                                                         */
/* ------------------------------------------------------------------ */

/* One operator at a ten-bit phase and an attenuation: the wave in the
   log domain, the attenuation added, and the exponent table back out. */
static int wave(int p, uint32_t att, int ws)
{
    uint32_t l;
    int q = p & 255, neg = 0, v;

    if (p & 256) q = 255 - q;
    switch (ws) {
    case 0: neg = p & 512; break;
    case 1: if (p & 512) return 0; break;
    case 2: break;
    default:
        if (p & 256) return 0;
        q = p & 255;
        break;
    }
    l = opl_logsin[q] + (att << 3);
    if ((l >> 8) > 12) return 0;
    v = (int)(((opl_exp[(l & 255) ^ 255] | 0x400) << 1) >> (l >> 8));
    return neg ? -v : v;
}

static uint32_t op_att(const struct opl_op *op, int trem)
{
    uint32_t a = (uint32_t)op->env + op->base + (op->am ? (uint32_t)trem : 0);
    return a > 511 ? 511 : a;
}

static void op_advance(struct opl *o, struct opl_op *op, const struct opl_ch *ch)
{
    uint32_t inc = op->inc;

    if (op->vib) {
        int d = (ch->fnum >> 7) & 7, f;
        static const int8_t SHAPE[8] = { 0, 1, 2, 1, 0, -1, -2, -1 };
        if (!(o->reg[0xBD] & 0x40)) d >>= 1;
        f = ch->fnum + (SHAPE[o->vibpos] * d) / 2;
        if (f < 0) f = 0;
        inc = (((uint32_t)f << ch->block) * MULT2[op->mult]) >> 1;
    }
    op->phase = (op->phase + inc) & 0xFFFFF;
}

/* A melodic channel's two operators. */
static int channel(struct opl *o, int c, int trem)
{
    struct opl_ch *ch = &o->ch[c];
    struct opl_op *m = &o->op[ch_mod(c)], *k = m + 3;
    int ws = (o->reg[1] & 0x20) != 0, fm, o1 = 0, o2 = 0;

    eg_tick(o, m, ch);
    eg_tick(o, k, ch);
    if (m->state == OPL_EG_OFF && k->state == OPL_EG_OFF) {
        op_advance(o, m, ch);
        op_advance(o, k, ch);
        m->prev = m->out = 0;
        return 0;
    }
    fm = ch->fb ? (m->out + m->prev) >> (9 - ch->fb) : 0;
    if (m->state != OPL_EG_OFF)
        o1 = wave((int)(m->phase >> 10) + fm, op_att(m, trem), ws ? m->ws : 0);
    m->prev = m->out;
    m->out = (int16_t)o1;
    if (k->state != OPL_EG_OFF)
        o2 = wave((int)(k->phase >> 10) + (ch->cnt ? 0 : o1),
                  op_att(k, trem), ws ? k->ws : 0);
    op_advance(o, m, ch);
    op_advance(o, k, ch);
    return ch->cnt ? o1 + o2 : o2;
}

/* The rhythm section: channels 6 to 8 as five instruments. The hi-hat,
   snare and cymbal take their phase from bits of two operators and a
   noise generator; how exactly is APPROXIMATE here - see the header. */
static int rhythm(struct opl *o, int trem)
{
    struct opl_ch *c7 = &o->ch[7], *c8 = &o->ch[8];
    struct opl_op *hh = &o->op[13], *tt = &o->op[14];
    struct opl_op *sd = &o->op[16], *cy = &o->op[17];
    int ws = (o->reg[1] & 0x20) != 0;
    int sum = channel(o, 6, trem) * 2;
    uint32_t p13, p17;
    int a, b, res, nb = o->noise & 1;

    eg_tick(o, hh, c7); eg_tick(o, sd, c7);
    eg_tick(o, tt, c8); eg_tick(o, cy, c8);
    p13 = hh->phase >> 10;
    p17 = cy->phase >> 10;
    a = (int)((((p13 >> 2) ^ (p13 >> 7)) | (p13 >> 3)) & 1);
    b = (int)(((p17 >> 3) ^ (p17 >> 5)) & 1);
    res = a | b;

    if (hh->state != OPL_EG_OFF)
        sum += 2 * wave((res << 9) | ((res ^ nb) ? 0xD0 : 0x34),
                        op_att(hh, trem), ws ? hh->ws : 0);
    if (sd->state != OPL_EG_OFF) {
        int bit8 = (int)((p13 >> 8) & 1);
        sum += 2 * wave((bit8 << 9) | ((bit8 ^ nb) << 8),
                        op_att(sd, trem), ws ? sd->ws : 0);
    }
    if (tt->state != OPL_EG_OFF)
        sum += 2 * wave((int)(tt->phase >> 10), op_att(tt, trem), ws ? tt->ws : 0);
    if (cy->state != OPL_EG_OFF)
        sum += 2 * wave((res << 9) | 0x80, op_att(cy, trem), ws ? cy->ws : 0);

    op_advance(o, hh, c7); op_advance(o, sd, c7);
    op_advance(o, tt, c8); op_advance(o, cy, c8);
    return sum;
}

int opl_active(const struct opl *o)
{
    int s, n = 0;
    for (s = 0; s < 18; s++)
        if (o->op[s].state != OPL_EG_OFF) n++;
    return n;
}

void opl_render(struct opl *o, int16_t *out, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        int c, sum = 0, t, trem;
        int rhy = (o->reg[0xBD] & 0x20) != 0;

        o->egcnt++;
        o->lfo++;
        if (!(o->lfo & 63)) o->trem = (uint16_t)((o->trem + 1) % 210);
        if (!(o->lfo & 1023)) o->vibpos = (uint8_t)((o->vibpos + 1) & 7);
        o->noise = (o->noise >> 1) |
                   ((((o->noise >> 0) ^ (o->noise >> 14)) & 1) << 22);

        t = o->trem < 105 ? o->trem : 209 - o->trem;
        trem = (o->reg[0xBD] & 0x80) ? t >> 2 : t >> 4;

        for (c = 0; c < (rhy ? 6 : 9); c++)
            sum += channel(o, c, trem);
        if (rhy) sum += rhythm(o, trem);

        if (sum > 32767) sum = 32767;
        if (sum < -32768) sum = -32768;
        out[i] = (int16_t)sum;
    }
}

/* ------------------------------------------------------------------ */
/* The kernel's own build, asked six things                           */
/* ------------------------------------------------------------------ */

#ifndef OPL_HOST
#include "serial.h"

static struct opl g_st;
static int16_t    g_stbuf[4096];

/* One sine on channel 0: an additive pair with the modulator silenced,
   so the carrier alone is heard. */
static void st_tone(struct opl *o, int fnum, int block, int tl, int ws)
{
    opl_reset(o);
    opl_write(o, 0x01, 0x20, 0);
    opl_write(o, 0x20, 0x21, 0);            /* sustain, multiplier 1   */
    opl_write(o, 0x23, 0x21, 0);
    opl_write(o, 0x40, 0x3F, 0);            /* modulator silent        */
    opl_write(o, 0x43, (uint8_t)tl, 0);
    opl_write(o, 0x60, 0x00, 0);            /* the modulator never sounds */
    opl_write(o, 0x63, 0xF0, 0);            /* instant attack          */
    opl_write(o, 0x80, 0x0F, 0);
    opl_write(o, 0x83, 0x0F, 0);            /* sustain at the top      */
    opl_write(o, 0xE3, (uint8_t)ws, 0);
    opl_write(o, 0xC0, 0x01, 0);            /* additive                */
    opl_write(o, 0xA0, (uint8_t)fnum, 0);
    opl_write(o, 0xB0, (uint8_t)(0x20 | block << 2 | fnum >> 8), 0);
}

static int st_peak(int16_t *b, int n, int *neg)
{
    int i, pk = 0;
    *neg = 0;
    for (i = 0; i < n; i++) {
        if (b[i] > pk) pk = b[i];
        if (-b[i] > pk) pk = -b[i];
        if (b[i] < 0) (*neg)++;
    }
    return pk;
}

void opl_selftest(void)
{
    struct opl *o = &g_st;
    int score = 0, pk, pk8, neg, i, up = 0;
    uint8_t s1, s2;

    /* 1: the detection every program of the era does - timers masked
       and reset, then timer 1 at 0xFF started and 80 us waited. */
    opl_reset(o);
    opl_write(o, 4, 0x60, 0);
    opl_write(o, 4, 0x80, 0);
    s1 = opl_status(o, 10);
    opl_write(o, 2, 0xFF, 20);
    opl_write(o, 4, 0x21, 20);
    s2 = opl_status(o, 120);
    if ((s1 & 0xE0) == 0 && (s2 & 0xE0) == 0xC0 && (s2 & 0x1F) == 0x06) score |= 1;

    /* 2: pitch. F-number 581 at block 4 is 581 * 49716 / 65536 = 440.7
       Hz; over 4096 samples that is 36.3 cycles. */
    st_tone(o, 581, 4, 0, 0);
    opl_render(o, g_stbuf, 4096);
    for (i = 1; i < 4096; i++)
        if (g_stbuf[i - 1] < 0 && g_stbuf[i] >= 0) up++;
    if (up >= 35 && up <= 37) score |= 2;

    /* 3: the full-scale amplitude, which is the exponent table's top
       entry with its implied bit: (1018 | 1024) << 1. */
    pk = st_peak(g_stbuf + 256, 3840, &neg);
    if (pk == 4084) score |= 4;

    /* 4: total level. Eight steps of 0.75 dB is 6 dB, half the amplitude. */
    st_tone(o, 581, 4, 8, 0);
    opl_render(o, g_stbuf, 4096);
    pk8 = st_peak(g_stbuf + 256, 3840, &neg);
    if (pk8 * 2 >= pk - 8 && pk8 * 2 <= pk + 8) score |= 8;

    /* 5: the half sine is never negative. */
    st_tone(o, 581, 4, 0, 1);
    opl_render(o, g_stbuf, 4096);
    st_peak(g_stbuf, 4096, &neg);
    if (neg == 0) score |= 16;

    /* 6: key off with the fastest release is silence soon after. */
    st_tone(o, 581, 4, 0, 0);
    opl_render(o, g_stbuf, 512);
    opl_write(o, 0xB0, (uint8_t)(4 << 2 | 581 >> 8), 0);
    opl_render(o, g_stbuf, 4096);
    if (st_peak(g_stbuf + 2048, 2048, &neg) == 0 && !opl_active(o)) score |= 32;

    if (score == 63)
        kprintf("opl: selftest OK, 63 of 63\n");
    else
        kprintf("opl: selftest WRONG, %d of 63 (%d crossings, peak %d, at TL 8 %d)\n",
                score, up, pk, pk8);
}
#endif
