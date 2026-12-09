/*
 * fmsynth.c - General MIDI on a YM3812. See include/fmsynth.h.
 *
 * Nine voices and sixteen channels. A note takes the free voice that was
 * released longest ago, or failing that the oldest one still sounding -
 * the rule every two-operator card driver of the era used, because a
 * voice still in its release is the one whose loss is least heard.
 *
 * A voice is keyed off before it is reprogrammed: the chip starts a new
 * attack only on a key-on EDGE, so writing a patch and setting the key
 * bit on a voice that was already keyed would continue the old envelope
 * with the new timbre.
 */
#include "fmsynth.h"

/* The modulator's operator for each channel; the carrier is three on. */
static const uint8_t mslot[9] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };

static void w(struct fmsynth *s, uint8_t reg, uint8_t v)
{
    opl_write(&s->opl, reg, v, 0);
}

static int clamp63(int v) { return v < 0 ? 0 : v > 63 ? 63 : v; }

/* The carrier's level for this voice now: the patch, the velocity, the
   channel's volume and expression, and the master level. */
static void set_level(struct fmsynth *s, int i)
{
    struct fms_voice *v = &s->v[i];
    struct fms_chan *c = &s->c[v->chan & 15];
    int m = mslot[i];
    int a = fm_att[v->vel] + fm_att[c->volume] + fm_att[c->expr] + s->master;

    w(s, (uint8_t)(0x43 + m), (uint8_t)((s->opl.reg[0x43 + m] & 0xC0)
                                        | clamp63(v->patch_tl + a)));
    if (v->cnt)
        w(s, (uint8_t)(0x40 + m), (uint8_t)((s->opl.reg[0x40 + m] & 0xC0)
                                            | clamp63(v->mod_tl + a)));
}

/* The F-number and block for this voice's note and its channel's bend. */
static void pitch(struct fmsynth *s, int i, int key)
{
    struct fms_voice *v = &s->v[i];
    int p = v->sounding_note * 64, semi, blk;
    uint32_t fnum;

    if (v->chan != 9) {
        struct fms_chan *c = &s->c[v->chan & 15];
        p += (int)c->bend * c->range * 64 / 8192;
    }
    if (p < 0) p = 0;
    if (p > 127 * 64 + 63) p = 127 * 64 + 63;
    semi = p >> 6;
    fnum = ((uint32_t)fm_note_fnum[semi] * fm_fine[p & 63]) >> 15;
    blk = fm_note_block[semi];
    while (fnum > 1023 && blk < 7) { fnum >>= 1; blk++; }
    if (fnum > 1023) fnum = 1023;
    w(s, (uint8_t)(0xA0 + i), (uint8_t)(fnum & 0xFF));
    w(s, (uint8_t)(0xB0 + i), (uint8_t)((key ? 0x20 : 0) | (blk << 2)
                                        | ((fnum >> 8) & 3)));
}

static void key_off(struct fmsynth *s, int i)
{
    w(s, (uint8_t)(0xB0 + i), (uint8_t)(s->opl.reg[0xB0 + i] & ~0x20));
    s->v[i].on = 0;
    s->v[i].held = 0;
    s->v[i].age = ++s->clock;
}

static int take_voice(struct fmsynth *s)
{
    int i, best = -1;

    for (i = 0; i < FMS_VOICES; i++)
        if (!s->v[i].on && !s->v[i].held
            && (best < 0 || s->v[i].age < s->v[best].age))
            best = i;
    if (best >= 0) return best;
    for (i = 0; i < FMS_VOICES; i++)
        if (best < 0 || s->v[i].age < s->v[best].age) best = i;
    return best;
}

static void note_on(struct fmsynth *s, int ch, int note, int vel)
{
    const uint8_t *p;
    int i, m, played = note;

    if (ch == 9) {
        if (note < 35 || note > 81) return;
        p = fm_drum[note - 35];
        played = fm_drum[note - 35][11];
    } else {
        p = fm_bank[s->c[ch].program & 127];
    }

    i = take_voice(s);
    key_off(s, i);
    m = mslot[i];
    w(s, (uint8_t)(0x20 + m), p[0]);
    w(s, (uint8_t)(0x40 + m), p[1]);
    w(s, (uint8_t)(0x60 + m), p[2]);
    w(s, (uint8_t)(0x80 + m), p[3]);
    w(s, (uint8_t)(0xE0 + m), p[4]);
    w(s, (uint8_t)(0x23 + m), p[5]);
    w(s, (uint8_t)(0x43 + m), p[6]);
    w(s, (uint8_t)(0x63 + m), p[7]);
    w(s, (uint8_t)(0x83 + m), p[8]);
    w(s, (uint8_t)(0xE3 + m), p[9]);
    w(s, (uint8_t)(0xC0 + i), p[10]);

    s->v[i].chan = (uint8_t)ch;
    s->v[i].note = (uint8_t)note;
    s->v[i].sounding_note = (uint8_t)played;
    s->v[i].vel = (uint8_t)vel;
    s->v[i].patch_tl = (uint8_t)(p[6] & 63);
    s->v[i].mod_tl = (uint8_t)(p[1] & 63);
    s->v[i].cnt = (uint8_t)(p[10] & 1);
    set_level(s, i);
    pitch(s, i, 1);
    s->v[i].on = 1;
    s->v[i].age = ++s->clock;
    s->notes++;
}

static void note_off(struct fmsynth *s, int ch, int note)
{
    int i;

    for (i = 0; i < FMS_VOICES; i++) {
        struct fms_voice *v = &s->v[i];

        if (!v->on || v->chan != ch || v->note != note) continue;
        if (s->c[ch].pedal) { v->held = 1; v->on = 0; continue; }
        key_off(s, i);
    }
}

static void chan_defaults(struct fms_chan *c)
{
    c->expr = 127;
    c->pedal = 0;
    c->bend = 0;
    c->rpn_lsb = c->rpn_msb = 127;
}

static void controller(struct fmsynth *s, int ch, int n, int val)
{
    struct fms_chan *c = &s->c[ch];
    int i;

    switch (n) {
    case 7:  c->volume = (uint8_t)val; break;
    case 11: c->expr = (uint8_t)val; break;
    case 64:
        c->pedal = val >= 64;
        if (!c->pedal)
            for (i = 0; i < FMS_VOICES; i++)
                if (s->v[i].held && s->v[i].chan == ch) key_off(s, i);
        return;
    case 100: c->rpn_lsb = (uint8_t)val; return;
    case 101: c->rpn_msb = (uint8_t)val; return;
    case 6:
        if (c->rpn_msb == 0 && c->rpn_lsb == 0)
            c->range = (uint8_t)(val > 24 ? 24 : val);
        return;
    case 121:
        chan_defaults(c);
        for (i = 0; i < FMS_VOICES; i++)
            if (s->v[i].chan == ch && (s->v[i].on || s->v[i].held)) {
                if (s->v[i].held) key_off(s, i);
                else { set_level(s, i); pitch(s, i, 1); }
            }
        return;
    case 120: case 123:
        for (i = 0; i < FMS_VOICES; i++)
            if (s->v[i].chan == ch && (s->v[i].on || s->v[i].held))
                key_off(s, i);
        return;
    default:
        return;
    }
    /* volume or expression: every voice the channel is sounding */
    for (i = 0; i < FMS_VOICES; i++)
        if (s->v[i].chan == ch && (s->v[i].on || s->v[i].held))
            set_level(s, i);
}

void fms_msg(struct fmsynth *s, uint32_t msg)
{
    int st = (int)(msg & 0xFF), d1 = (int)((msg >> 8) & 0x7F),
        d2 = (int)((msg >> 16) & 0x7F), ch = st & 15, i;

    switch (st & 0xF0) {
    case 0x80: note_off(s, ch, d1); break;
    case 0x90: if (d2) note_on(s, ch, d1, d2); else note_off(s, ch, d1); break;
    case 0xB0: controller(s, ch, d1, d2); break;
    case 0xC0: s->c[ch].program = (uint8_t)d1; break;
    case 0xE0:
        s->c[ch].bend = (int16_t)(((d2 << 7) | d1) - 8192);
        for (i = 0; i < FMS_VOICES; i++)
            if (s->v[i].chan == ch && s->v[i].on) pitch(s, i, 1);
        break;
    default:
        break;                  /* aftertouch and system messages */
    }
}

void fms_all_off(struct fmsynth *s)
{
    int i;

    for (i = 0; i < FMS_VOICES; i++)
        if (s->v[i].on || s->v[i].held) key_off(s, i);
    for (i = 0; i < 16; i++) chan_defaults(&s->c[i]);
}

void fms_reset(struct fmsynth *s)
{
    int i;

    opl_reset(&s->opl);
    w(s, 0x01, 0x20);           /* waveform select on */
    w(s, 0xBD, 0x00);           /* melodic mode       */
    for (i = 0; i < FMS_VOICES; i++) {
        s->v[i].on = s->v[i].held = 0;
        s->v[i].chan = 0xFF;
        s->v[i].age = 0;
    }
    for (i = 0; i < 16; i++) {
        s->c[i].program = 0;
        s->c[i].volume = 100;
        s->c[i].range = 2;
        chan_defaults(&s->c[i]);
    }
    s->clock = 0;
    s->notes = 0;
}

void fms_set_volume(struct fmsynth *s, uint16_t v)
{
    int i;

    /* the top seven bits as a MIDI volume, on the same curve */
    s->master = fm_att[v >> 9];
    for (i = 0; i < FMS_VOICES; i++)
        if (s->v[i].on || s->v[i].held) set_level(s, i);
}

void fms_render(struct fmsynth *s, int16_t *out, uint32_t n)
{
    opl_render(&s->opl, out, n);
}

int fms_active(const struct fmsynth *s)
{
    return opl_active(&s->opl);
}
