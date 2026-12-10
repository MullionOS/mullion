#!/usr/bin/env python3
"""
mkfmbank.py - the FM synthesiser's instruments, and its pitch and level
tables, into src/kernel/fmbank_gen.c.

**THE INSTRUMENTS ARE THIS PROJECT'S OWN**, made the way mkcpico.py
makes four icons: computed rather than copied. General MIDI names 128
instruments in sixteen families of eight, and 3.1's own AdLib driver and
every sound card of the era carried a bank of two-operator patches for
them - which are somebody's data. These are a TEMPLATE per family - what
makes a piano a piano on a YM3812 is a fast attack and a decay, what
makes an organ one is a held level and no decay - and a variation per
member, read from a short list. Nothing here was measured from anybody's
bank; the timbres are approximations and "Fidelity: still unverified"
says so.

A patch is the eleven register values a channel needs, in the order
fmsynth.c writes them:

    mod 0x20 0x40 0x60 0x80 0xE0   car 0x20 0x40 0x60 0x80 0xE0   0xC0

where 0x20 is AM, vibrato, sustain (EGT), KSR and the multiplier; 0x40
key scaling and total level; 0x60 attack and decay; 0x80 sustain level
and release; 0xE0 the waveform; 0xC0 feedback and connection.

The percussion keys, 35 to 81 on channel 10, are a patch and a fixed
note each, chosen by what kind of drum the key names.

And two tables that need logarithms, which the kernel does not have: the
F-number and block of every MIDI note with a fine-tuning multiplier for
the pitch wheel, and the attenuation General MIDI gives a velocity or a
volume - 40 log10(127/v) decibels, in the chip's 0.75 dB steps.

    python3 tools/mkfmbank.py src/kernel/fmbank_gen.c
"""

import math
import sys

OPL_RATE = 49716.0


def op(am=0, vib=0, egt=0, ksr=0, mult=1, ksl=0, tl=0, ar=15, dr=4,
       sl=4, rr=6, ws=0):
    return [(am << 7) | (vib << 6) | (egt << 5) | (ksr << 4) | (mult & 15),
            (ksl << 6) | (tl & 63),
            (ar << 4) | dr,
            (sl << 4) | rr,
            ws & 3]


def patch(m, c, fb=0, cnt=0):
    return m + c + [(fb << 1) | cnt]


def fam(base_m, base_c, fb, cnt, variants):
    """Eight patches from a template and eight sets of overrides."""
    out = []
    for v in variants:
        mm = dict(base_m)
        cc = dict(base_c)
        f, n = fb, cnt
        for k, val in v.items():
            if k.startswith('m_'):
                mm[k[2:]] = val
            elif k.startswith('c_'):
                cc[k[2:]] = val
            elif k == 'fb':
                f = val
            elif k == 'cnt':
                n = val
        out.append(patch(op(**mm), op(**cc), f, n))
    return out


BANK = []

# 0 Piano: a hammer - fast attack, a decay that never holds
BANK += fam(dict(mult=1, tl=24, ar=15, dr=4, sl=6, rr=5, ksl=1),
            dict(mult=1, tl=0, ar=15, dr=3, sl=7, rr=5, ksl=1), 3, 0, [
    {}, {'m_tl': 20}, {'m_mult': 2, 'm_tl': 28}, {'m_tl': 18, 'fb': 5},
    {'m_mult': 3, 'm_tl': 30, 'c_dr': 2}, {'m_mult': 2, 'm_tl': 22, 'm_ws': 1},
    {'m_mult': 4, 'm_tl': 26, 'c_dr': 5}, {'m_mult': 2, 'm_tl': 20, 'fb': 6}])

# 1 Chromatic percussion: bells and bars - a high, inharmonic modulator
BANK += fam(dict(mult=4, tl=28, ar=15, dr=5, sl=8, rr=5),
            dict(mult=1, tl=0, ar=15, dr=4, sl=10, rr=5), 1, 0, [
    {'m_mult': 7}, {'m_mult': 5, 'c_mult': 2}, {'m_mult': 9, 'c_dr': 5},
    {'m_mult': 4, 'c_dr': 2, 'c_sl': 8, 'm_am': 1, 'c_am': 1},
    {'m_mult': 3, 'm_tl': 34, 'c_dr': 6}, {'m_mult': 6, 'c_mult': 3, 'c_dr': 6},
    {'m_mult': 7, 'm_tl': 24, 'c_dr': 2, 'c_sl': 6}, {'m_mult': 3, 'c_dr': 4}])

# 2 Organ: held, no decay, the two operators side by side
BANK += fam(dict(mult=2, tl=16, ar=15, dr=0, sl=0, rr=6, egt=1),
            dict(mult=1, tl=0, ar=15, dr=0, sl=0, rr=6, egt=1), 2, 1, [
    {}, {'m_mult': 4, 'fb': 4}, {'m_mult': 3, 'm_tl': 12},
    {'m_mult': 1, 'cnt': 0, 'm_tl': 30, 'm_vib': 1, 'c_vib': 1},
    {'m_mult': 2, 'm_ws': 1, 'c_ws': 1}, {'m_mult': 4, 'm_tl': 20, 'fb': 3},
    {'cnt': 0, 'm_mult': 1, 'm_tl': 26, 'fb': 4, 'm_vib': 1, 'c_vib': 1},
    {'cnt': 0, 'm_mult': 2, 'm_tl': 28, 'm_am': 1, 'c_am': 1}])

# 3 Guitar: a pluck, brighter at the start than at the end
BANK += fam(dict(mult=1, tl=26, ar=15, dr=5, sl=8, rr=6, ws=1),
            dict(mult=1, tl=0, ar=15, dr=3, sl=8, rr=6), 4, 0, [
    {'m_mult': 1}, {'m_mult': 2, 'm_tl': 28}, {'m_mult': 3, 'm_tl': 30},
    {'m_mult': 1, 'c_dr': 5, 'c_sl': 10}, {'m_mult': 2, 'c_dr': 6},
    {'m_tl': 14, 'fb': 6, 'c_dr': 1, 'c_sl': 2, 'c_egt': 1},
    {'m_tl': 10, 'fb': 7, 'c_dr': 1, 'c_sl': 1, 'c_egt': 1},
    {'m_mult': 4, 'm_tl': 32, 'c_mult': 2}])

# 4 Bass: low, round, a short decay
BANK += fam(dict(mult=0, tl=24, ar=15, dr=4, sl=8, rr=7),
            dict(mult=0, tl=0, ar=15, dr=3, sl=6, rr=7), 4, 0, [
    {'c_mult': 1, 'm_mult': 1, 'c_dr': 2}, {'m_mult': 1, 'c_mult': 1},
    {'m_mult': 1, 'c_mult': 1, 'm_tl': 18, 'c_dr': 5},
    {'m_mult': 1, 'c_mult': 1, 'c_egt': 1, 'c_dr': 1, 'c_sl': 3},
    {'m_mult': 1, 'c_mult': 1, 'fb': 6, 'm_tl': 20},
    {'m_mult': 1, 'c_mult': 1, 'fb': 5, 'm_tl': 16, 'm_ws': 1},
    {'m_mult': 1, 'c_mult': 1, 'fb': 7, 'm_tl': 18, 'c_egt': 1, 'c_sl': 2},
    {'m_mult': 2, 'c_mult': 1, 'fb': 6, 'm_tl': 22}])

# 5 Strings: a bow - a slow attack, held, with vibrato
BANK += fam(dict(mult=1, tl=24, ar=7, dr=2, sl=2, rr=6, egt=1, vib=1),
            dict(mult=1, tl=0, ar=6, dr=1, sl=2, rr=6, egt=1, vib=1), 4, 0, [
    {}, {'m_tl': 26, 'c_ar': 5}, {'m_tl': 28, 'c_ar': 5, 'c_mult': 0, 'm_mult': 0},
    {'m_mult': 0, 'c_mult': 0, 'm_tl': 22},
    {'c_ar': 9, 'm_ar': 10, 'c_rr': 4}, {'c_ar': 15, 'c_dr': 6, 'c_sl': 10, 'c_egt': 0, 'm_ar': 15},
    {'m_mult': 4, 'm_tl': 30, 'c_ar': 15, 'c_dr': 4, 'c_sl': 9, 'c_egt': 0, 'm_ar': 15},
    {'m_mult': 0, 'c_mult': 0, 'c_ar': 15, 'c_dr': 4, 'c_sl': 8, 'c_egt': 0, 'm_ar': 15}])

# 6 Ensemble: strings and voices together - slow, held, softer
BANK += fam(dict(mult=1, tl=28, ar=6, dr=2, sl=3, rr=5, egt=1, vib=1),
            dict(mult=1, tl=0, ar=5, dr=1, sl=2, rr=5, egt=1, vib=1), 3, 0, [
    {}, {'c_ar': 3, 'm_ar': 4}, {'m_ws': 1}, {'m_ws': 1, 'c_ar': 3, 'fb': 5},
    {'m_tl': 34, 'cnt': 1, 'm_mult': 2}, {'m_tl': 32, 'cnt': 1, 'm_mult': 1, 'm_ar': 4},
    {'m_tl': 30, 'm_mult': 2, 'c_ar': 7, 'c_ws': 1},
    {'m_mult': 1, 'c_ar': 15, 'c_dr': 3, 'c_egt': 0, 'c_sl': 6, 'm_ar': 15}])

# 7 Brass: a quick swell, bright, held
BANK += fam(dict(mult=1, tl=18, ar=9, dr=3, sl=2, rr=6, egt=1),
            dict(mult=1, tl=0, ar=9, dr=2, sl=1, rr=6, egt=1), 5, 0, [
    {}, {'m_tl': 16, 'c_ar': 10}, {'m_tl': 24, 'm_vib': 1, 'c_vib': 1},
    {'m_tl': 22, 'fb': 4}, {'m_tl': 14, 'fb': 6}, {'m_tl': 20, 'c_ar': 7, 'm_ar': 7},
    {'m_tl': 12, 'fb': 6, 'm_ws': 1}, {'m_tl': 18, 'fb': 7, 'c_ar': 8}])

# 8 Reed: a buzzing, held tone
BANK += fam(dict(mult=1, tl=22, ar=10, dr=2, sl=2, rr=6, egt=1, ws=1),
            dict(mult=1, tl=0, ar=10, dr=1, sl=1, rr=6, egt=1), 4, 0, [
    {}, {'m_mult': 2}, {'m_tl': 20, 'fb': 5}, {'m_tl': 18, 'fb': 6, 'c_mult': 1},
    {'m_mult': 3, 'm_tl': 26}, {'m_mult': 2, 'm_tl': 24, 'm_vib': 1, 'c_vib': 1},
    {'m_mult': 1, 'm_tl': 26, 'c_mult': 0, 'm_ws': 2}, {'m_mult': 4, 'm_tl': 28}])

# 9 Pipe: a flute is nearly a sine - a quiet modulator, a breath of
#   vibrato
BANK += fam(dict(mult=1, tl=40, ar=9, dr=2, sl=2, rr=6, egt=1, vib=1),
            dict(mult=1, tl=0, ar=8, dr=1, sl=1, rr=6, egt=1, vib=1), 2, 0, [
    {'c_mult': 2, 'm_mult': 2}, {}, {'c_mult': 2, 'm_mult': 4, 'm_tl': 36},
    {'m_tl': 34}, {'m_tl': 38, 'fb': 4}, {'m_tl': 32, 'fb': 6},
    {'m_tl': 44, 'c_ar': 6}, {'c_mult': 2, 'm_mult': 2, 'm_tl': 46}])

# 10 Synth lead: square and saw - heavy feedback, held, bright
BANK += fam(dict(mult=1, tl=14, ar=15, dr=1, sl=1, rr=6, egt=1),
            dict(mult=1, tl=0, ar=15, dr=1, sl=1, rr=6, egt=1), 7, 0, [
    {'m_ws': 2}, {'fb': 6}, {'m_tl': 24, 'm_ws': 1, 'c_ws': 1},
    {'m_tl': 30, 'cnt': 1, 'm_mult': 2}, {'m_tl': 18, 'fb': 5, 'm_mult': 2},
    {'m_tl': 26, 'm_vib': 1, 'c_vib': 1}, {'m_tl': 20, 'cnt': 1, 'm_mult': 1, 'm_ws': 1},
    {'m_tl': 10, 'fb': 7, 'c_dr': 3, 'c_sl': 4}])

# 11 Synth pad: slow, warm, wide vibrato
BANK += fam(dict(mult=1, tl=30, ar=4, dr=2, sl=2, rr=4, egt=1, vib=1),
            dict(mult=1, tl=0, ar=4, dr=1, sl=1, rr=4, egt=1, vib=1), 3, 1, [
    {}, {'m_mult': 2, 'c_ar': 3}, {'cnt': 0, 'm_tl': 28, 'm_mult': 1},
    {'m_mult': 4, 'm_tl': 36}, {'cnt': 0, 'm_tl': 32, 'm_am': 1, 'c_am': 1},
    {'m_mult': 3, 'm_tl': 34, 'c_ar': 2, 'm_ar': 2}, {'cnt': 0, 'fb': 5, 'm_tl': 26, 'c_ar': 5},
    {'m_mult': 2, 'm_tl': 30, 'c_ar': 3, 'c_rr': 3}])

# 12 Synth effects: odd ratios and slow changes
BANK += fam(dict(mult=3, tl=26, ar=6, dr=3, sl=4, rr=4, egt=1, am=1),
            dict(mult=1, tl=0, ar=5, dr=2, sl=3, rr=4, egt=1), 4, 0, [
    {}, {'m_mult': 7, 'c_ar': 15, 'c_dr': 3, 'c_egt': 0}, {'m_mult': 5, 'm_tl': 30},
    {'m_mult': 9, 'fb': 6}, {'m_mult': 2, 'cnt': 1}, {'m_mult': 6, 'c_mult': 2},
    {'m_mult': 1, 'fb': 7, 'm_tl': 20}, {'m_mult': 11, 'm_tl': 32, 'c_ar': 3}])

# 13 Ethnic: plucked and struck strings, a bagpipe and a shanai
BANK += fam(dict(mult=2, tl=24, ar=15, dr=5, sl=8, rr=6, ws=1),
            dict(mult=1, tl=0, ar=15, dr=4, sl=8, rr=6), 5, 0, [
    {'m_mult': 3}, {'m_mult': 2, 'c_dr': 5}, {'m_mult': 1, 'c_dr': 6, 'c_sl': 11},
    {'m_mult': 5, 'm_tl': 30, 'c_dr': 4}, {'m_mult': 4, 'c_dr': 3},
    {'m_mult': 6, 'm_tl': 28, 'c_dr': 5},
    {'m_mult': 1, 'm_tl': 18, 'c_ar': 12, 'c_dr': 1, 'c_sl': 1, 'c_egt': 1, 'fb': 6},
    {'m_mult': 2, 'm_tl': 20, 'c_ar': 11, 'c_dr': 1, 'c_sl': 1, 'c_egt': 1}])

# 14 Percussive: struck things that ring a little or not at all
BANK += fam(dict(mult=5, tl=26, ar=15, dr=7, sl=12, rr=7),
            dict(mult=1, tl=0, ar=15, dr=6, sl=12, rr=7), 3, 0, [
    {'m_mult': 9, 'c_dr': 4}, {'m_mult': 6, 'c_dr': 6}, {'m_mult': 3, 'c_dr': 4, 'c_sl': 9},
    {'m_mult': 7, 'c_dr': 8}, {'m_mult': 0, 'c_mult': 0, 'fb': 6, 'm_tl': 14},
    {'m_mult': 1, 'm_tl': 20, 'c_dr': 5}, {'m_mult': 1, 'fb': 7, 'm_tl': 16, 'c_dr': 6},
    {'m_mult': 15, 'fb': 7, 'm_tl': 10, 'c_ar': 4, 'c_dr': 2, 'c_mult': 4}])

# 15 Sound effects: noise from a modulator fed back on itself
BANK += fam(dict(mult=15, tl=8, ar=15, dr=3, sl=4, rr=5),
            dict(mult=1, tl=0, ar=15, dr=3, sl=4, rr=5), 7, 0, [
    {'c_dr': 6}, {'m_mult': 9, 'c_ar': 12}, {'c_ar': 6, 'c_egt': 1, 'c_dr': 1},
    {'m_mult': 4, 'c_ar': 10, 'c_egt': 1}, {'c_mult': 4, 'c_dr': 5},
    {'m_mult': 7, 'c_mult': 2, 'c_ar': 5, 'c_egt': 1}, {'c_ar': 3, 'c_egt': 1, 'c_rr': 3},
    {'m_mult': 12, 'c_mult': 3, 'c_dr': 7}])

assert len(BANK) == 128

# ---- percussion: key -> (kind, note) ---------------------------------

KINDS = {
    'kick':  patch(op(mult=0, tl=12, ar=15, dr=8, sl=15, rr=8), op(mult=0, tl=0, ar=15, dr=5, sl=15, rr=8), 6, 0),
    'snare': patch(op(mult=15, tl=0, ar=15, dr=7, sl=15, rr=8), op(mult=2, tl=0, ar=15, dr=6, sl=15, rr=8), 7, 0),
    'stick': patch(op(mult=9, tl=10, ar=15, dr=10, sl=15, rr=10), op(mult=3, tl=2, ar=15, dr=9, sl=15, rr=10), 6, 0),
    'clap':  patch(op(mult=13, tl=2, ar=15, dr=8, sl=15, rr=8), op(mult=4, tl=2, ar=15, dr=7, sl=15, rr=8), 7, 0),
    'tom':   patch(op(mult=0, tl=20, ar=15, dr=6, sl=15, rr=7), op(mult=1, tl=0, ar=15, dr=5, sl=15, rr=7), 3, 0),
    'hatc':  patch(op(mult=15, tl=0, ar=15, dr=10, sl=15, rr=10), op(mult=12, tl=4, ar=15, dr=9, sl=15, rr=10), 7, 0),
    'hato':  patch(op(mult=15, tl=0, ar=15, dr=6, sl=15, rr=6), op(mult=12, tl=4, ar=15, dr=5, sl=15, rr=6), 7, 0),
    'cym':   patch(op(mult=15, tl=0, ar=15, dr=4, sl=15, rr=4), op(mult=9, tl=2, ar=15, dr=3, sl=15, rr=4), 7, 0),
    'bell':  patch(op(mult=7, tl=26, ar=15, dr=5, sl=12, rr=6), op(mult=3, tl=0, ar=15, dr=4, sl=12, rr=6), 2, 0),
    'block': patch(op(mult=5, tl=22, ar=15, dr=9, sl=15, rr=9), op(mult=2, tl=0, ar=15, dr=8, sl=15, rr=9), 2, 0),
    'shake': patch(op(mult=15, tl=4, ar=13, dr=8, sl=15, rr=8), op(mult=10, tl=6, ar=12, dr=7, sl=15, rr=8), 7, 0),
    'whis':  patch(op(mult=1, tl=40, ar=12, dr=2, sl=4, rr=7), op(mult=4, tl=0, ar=12, dr=3, sl=6, rr=7), 1, 0),
}

DRUMS = {
    35: ('kick', 30), 36: ('kick', 33), 37: ('stick', 72), 38: ('snare', 60),
    39: ('clap', 62), 40: ('snare', 64), 41: ('tom', 41), 42: ('hatc', 90),
    43: ('tom', 45), 44: ('hatc', 86), 45: ('tom', 48), 46: ('hato', 90),
    47: ('tom', 52), 48: ('tom', 55), 49: ('cym', 84), 50: ('tom', 59),
    51: ('cym', 92), 52: ('cym', 80), 53: ('bell', 84), 54: ('shake', 96),
    55: ('cym', 88), 56: ('bell', 76), 57: ('cym', 82), 58: ('shake', 70),
    59: ('cym', 94), 60: ('block', 74), 61: ('block', 68), 62: ('tom', 66),
    63: ('tom', 70), 64: ('tom', 62), 65: ('tom', 60), 66: ('tom', 56),
    67: ('block', 82), 68: ('block', 78), 69: ('shake', 100), 70: ('shake', 104),
    71: ('whis', 84), 72: ('whis', 80), 73: ('block', 88), 74: ('block', 84),
    75: ('block', 92), 76: ('block', 86), 77: ('block', 80), 78: ('whis', 76),
    79: ('whis', 72), 80: ('bell', 96), 81: ('bell', 100),
}

# ---- pitch and level -------------------------------------------------


def note_fb(n):
    f = 440.0 * 2 ** ((n - 69) / 12.0)
    for blk in range(8):
        fnum = f * (1 << (20 - blk)) / OPL_RATE
        if fnum < 1024:
            if fnum >= 512 or blk == 0:
                return int(round(fnum)), blk
    return 1023, 7


FINE = [int(round(2 ** (i / 768.0) * 32768)) for i in range(64)]


def att(v):
    if v <= 0:
        return 63
    db = 40.0 * math.log10(127.0 / v)
    return min(63, int(round(db / 0.75)))


def main(out):
    w = []
    w.append('/* GENERATED by tools/mkfmbank.py - do not hand-edit. The')
    w.append('   instruments are this project\'s own; see the generator. */')
    w.append('#include "fmsynth.h"')
    w.append('')
    w.append('const uint8_t fm_bank[128][11] = {')
    for i, p in enumerate(BANK):
        w.append('    { ' + ', '.join('0x%02X' % b for b in p) + ' },  /* %d */' % i)
    w.append('};')
    w.append('')
    w.append('/* Keys 35 to 81 on channel 10: a patch and the note it sounds. */')
    w.append('const uint8_t fm_drum[47][12] = {')
    for k in range(35, 82):
        kind, note = DRUMS[k]
        p = KINDS[kind]
        w.append('    { ' + ', '.join('0x%02X' % b for b in p) + ', %d },  /* %d %s */' % (note, k, kind))
    w.append('};')
    w.append('')
    w.append('const uint16_t fm_note_fnum[128] = {')
    fb = [note_fb(n) for n in range(128)]
    for i in range(0, 128, 8):
        w.append('    ' + ', '.join('%d' % fb[j][0] for j in range(i, i + 8)) + ',')
    w.append('};')
    w.append('const uint8_t fm_note_block[128] = {')
    for i in range(0, 128, 16):
        w.append('    ' + ', '.join('%d' % fb[j][1] for j in range(i, i + 16)) + ',')
    w.append('};')
    w.append('/* 2^(i/768) in 1.15: a sixty-fourth of a semitone each. */')
    w.append('const uint16_t fm_fine[64] = {')
    for i in range(0, 64, 8):
        w.append('    ' + ', '.join('%d' % FINE[j] for j in range(i, i + 8)) + ',')
    w.append('};')
    w.append('/* 40 log10(127/v) dB in 0.75 dB steps, at most 63. */')
    w.append('const uint8_t fm_att[128] = {')
    for i in range(0, 128, 16):
        w.append('    ' + ', '.join('%d' % att(j) for j in range(i, i + 16)) + ',')
    w.append('};')
    open(out, 'w', newline='\n').write('\n'.join(w) + '\n')
    print('mkfmbank: %d instruments, %d percussion keys into %s'
          % (len(BANK), len(DRUMS), out))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'src/kernel/fmbank_gen.c')
