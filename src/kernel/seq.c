/*
 * seq.c - MCI's MIDI sequencer. See include/seq.h.
 *
 * **THE FILE IS TURNED INTO MILLISECONDS ONCE, AT OPEN.** A Standard
 * MIDI File stamps its events in ticks, a tick lasts whatever the tempo
 * in force says, and the tempo can change anywhere in track 0. Doing
 * that arithmetic while playing means doing it in the timer; doing it
 * once leaves the timer a comparison per event - and makes a seek, a
 * length and a position plain numbers.
 *
 * The tracks of a format 1 file are merged by time with a STABLE sort,
 * because two events at one tick keep the order the file gave them: a
 * program change written before a note at the same instant has to reach
 * the synthesiser first.
 */
#include "seq.h"
#include "midi.h"
#include "kalloc.h"
#include "timer.h"
#include "serial.h"
#include "io.h"

#define TEMPO_TAG 0xFF000000u

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | p[3];
}
static uint32_t le32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}
static int tag(const uint8_t *p, const char *t)
{
    return p[0] == t[0] && p[1] == t[1] && p[2] == t[2] && p[3] == t[3];
}

/* A variable-length quantity, at most four bytes; -1 past the end. */
static int vlq(const uint8_t *b, uint32_t end, uint32_t *at, uint32_t *out)
{
    uint32_t v = 0;
    int i;

    for (i = 0; i < 4; i++) {
        if (*at >= end) return -1;
        v = (v << 7) | (b[*at] & 0x7F);
        if (!(b[(*at)++] & 0x80)) { *out = v; return 0; }
    }
    return -1;
}

const char *seq_error(int e)
{
    switch (e) {
    case SEQ_OK:        return "a MIDI file";
    case SEQ_NOT_MIDI:  return "not a MIDI file";
    case SEQ_TRUNCATED: return "a MIDI file that ends early";
    case SEQ_FORMAT:    return "a MIDI file in a form this sequencer does not play";
    case SEQ_NOMEM:     return "a MIDI file too large for the memory here";
    }
    return "?";
}

/* One track's events, appended at ev[*n] with their tick in .ms. */
static int track(const uint8_t *b, uint32_t at, uint32_t end,
                 struct seq_ev *ev, uint32_t *n, uint32_t max)
{
    uint32_t tick = 0, d;
    uint8_t run = 0;

    while (at < end) {
        uint8_t st;

        if (vlq(b, end, &at, &d)) return SEQ_TRUNCATED;
        tick += d;
        if (at >= end) return SEQ_TRUNCATED;
        st = b[at];
        if (st & 0x80) at++;
        else if (run) st = run;
        else return SEQ_FORMAT;          /* a data byte with no status */

        if (st < 0xF0) {
            uint32_t d1, d2 = 0;
            int two = (st & 0xE0) != 0xC0;   /* C0 and D0 carry one  */

            run = st;
            if (at + (two ? 2u : 1u) > end) return SEQ_TRUNCATED;
            d1 = b[at++] & 0x7F;
            if (two) d2 = b[at++] & 0x7F;
            if (*n >= max) return SEQ_NOMEM;
            ev[*n].ms = tick;
            ev[*n].msg = st | (d1 << 8) | (d2 << 16);
            (*n)++;
        } else if (st == 0xF0 || st == 0xF7) {
            run = 0;
            if (vlq(b, end, &at, &d) || at + d > end) return SEQ_TRUNCATED;
            at += d;
        } else if (st == 0xFF) {
            uint8_t type;

            run = 0;
            if (at >= end) return SEQ_TRUNCATED;
            type = b[at++];
            if (vlq(b, end, &at, &d) || at + d > end) return SEQ_TRUNCATED;
            if (type == 0x51 && d == 3) {
                if (*n >= max) return SEQ_NOMEM;
                ev[*n].ms = tick;
                ev[*n].msg = TEMPO_TAG | (b[at] << 16) | (b[at + 1] << 8)
                           | b[at + 2];
                (*n)++;
            }
            at += d;
            if (type == 0x2F) return SEQ_OK;
        } else {
            return SEQ_FORMAT;           /* a system real-time byte */
        }
    }
    return SEQ_OK;
}

/* Stable, by tick: bottom-up merge through a buffer of the same size. */
static void sort_by_tick(struct seq_ev *a, struct seq_ev *t, uint32_t n)
{
    uint32_t w, i;

    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            uint32_t lo = i, mid = i + w < n ? i + w : n,
                     hi = i + 2 * w < n ? i + 2 * w : n,
                     l = lo, r = mid, k = lo;

            while (l < mid && r < hi)
                t[k++] = a[r].ms < a[l].ms ? a[r++] : a[l++];
            while (l < mid) t[k++] = a[l++];
            while (r < hi) t[k++] = a[r++];
        }
        for (i = 0; i < n; i++) a[i] = t[i];
    }
}

int seq_parse(const uint8_t *b, uint32_t len, struct seq *s)
{
    uint32_t at, ntr, i, n = 0, max, hdr;
    int16_t div;
    struct seq_ev *ev, *tmp;
    int err;

    s->ev = 0;
    s->n = 0;
    s->len_ms = 0;

    /* An .RMI is the same bytes in a RIFF 'data' chunk. */
    if (len >= 12 && tag(b, "RIFF") && tag(b + 8, "RMID")) {
        at = 12;
        while (at + 8 <= len) {
            uint32_t sz = le32(b + at + 4);

            if (tag(b + at, "data")) {
                if (at + 8 + sz > len) return SEQ_TRUNCATED;
                b += at + 8;
                len = sz;
                break;
            }
            at += 8 + sz + (sz & 1);
        }
    }
    if (len < 14 || !tag(b, "MThd")) return SEQ_NOT_MIDI;
    hdr = be32(b + 4);
    if (hdr < 6 || 8 + hdr > len) return SEQ_TRUNCATED;
    s->format = (uint16_t)((b[8] << 8) | b[9]);
    ntr = (uint32_t)((b[10] << 8) | b[11]);
    div = (int16_t)((b[12] << 8) | b[13]);
    if (s->format > 1 || !div || !ntr) return SEQ_FORMAT;
    s->tracks = (uint16_t)ntr;
    s->div = div;
    s->tempo = 500000;

    /* Every event is at least two bytes - a delta and a data byte under
       running status - so half the file is a bound that cannot be
       exceeded. */
    max = len / 2 + 1;
    ev = (struct seq_ev *)kalloc(max * sizeof *ev);
    tmp = (struct seq_ev *)kalloc(max * sizeof *tmp);
    if (!ev || !tmp) {
        if (ev) kfree(ev);
        if (tmp) kfree(tmp);
        return SEQ_NOMEM;
    }

    at = 8 + hdr;
    for (i = 0; i < ntr && at + 8 <= len; ) {
        uint32_t sz = be32(b + at + 4);

        /* a file shorter than its own chunks say is cut off, and a
           list of what survived would play as if it were the song */
        if (at + 8 + sz > len) { kfree(ev); kfree(tmp); return SEQ_TRUNCATED; }
        if (tag(b + at, "MTrk")) {
            err = track(b, at + 8, at + 8 + sz, ev, &n, max);
            if (err == SEQ_NOMEM || err == SEQ_FORMAT) {
                kfree(ev); kfree(tmp);
                return err;
            }
            i++;
        }
        at += 8 + sz;
    }
    if (!i) { kfree(ev); kfree(tmp); return SEQ_TRUNCATED; }

    sort_by_tick(ev, tmp, n);
    kfree(tmp);

    /* Ticks to milliseconds, and the tempo events out of the list. */
    {
        uint64_t acc = 0;               /* microseconds times ppq    */
        uint32_t tempo = 500000, last = 0, k = 0;
        uint32_t ppq = div > 0 ? (uint32_t)div : 0;
        uint32_t fps = div < 0 ? (uint32_t)(-(div >> 8)) : 0;
        uint32_t tpf = div < 0 ? (uint32_t)(div & 0xFF) : 0;

        if (div < 0 && (!fps || !tpf)) { kfree(ev); return SEQ_FORMAT; }
        for (i = 0; i < n; i++) {
            uint32_t tick = ev[i].ms, ms;

            if (ppq) {
                acc += (uint64_t)(tick - last) * tempo;
                last = tick;
                ms = (uint32_t)(acc / ((uint64_t)ppq * 1000));
            } else {
                /* 29 is 29.97 drop frame */
                ms = fps == 29
                   ? (uint32_t)((uint64_t)tick * 100000 / (2997u * tpf))
                   : (uint32_t)((uint64_t)tick * 1000 / (fps * tpf));
            }
            if ((ev[i].msg & 0xFF000000u) == TEMPO_TAG) {
                tempo = ev[i].msg & 0xFFFFFF;
                if (!tempo) tempo = 500000;
                if (tick == 0) s->tempo = tempo;
                continue;
            }
            ev[k].ms = ms;
            ev[k].msg = ev[i].msg;
            k++;
        }
        n = k;
    }
    s->ev = ev;
    s->n = n;
    s->len_ms = n ? ev[n - 1].ms : 0;
    return SEQ_OK;
}

void seq_free(struct seq *s)
{
    seq_stop(s);
    if (s->ev) kfree(s->ev);
    s->ev = 0;
    s->n = 0;
}

/* ------------------------------------------------------------------ */
/* The player                                                          */
/* ------------------------------------------------------------------ */

static struct seq *volatile g_cur;
static volatile uint32_t g_at, g_from, g_to, g_wall0;
static volatile int g_done;
static struct seq *g_last;          /* the one that finished last      */

int seq_play(struct seq *s, uint32_t from, uint32_t to)
{
    uint8_t prog[16], vol[16], expr[16], have[16];
    uint16_t bend[16];
    uint32_t i;
    uint64_t f;

    if (g_cur) seq_stop(g_cur);
    if (!midi_native_open()) return 0;

    /*
     * **A PLAY FROM THE MIDDLE STARTS IN THE RIGHT SOUNDS.** Everything
     * before FROM is not played but it is not ignored either: each
     * channel's last program, volume, expression and bend are sent first,
     * or a seek lands every instrument on a piano at full volume.
     */
    for (i = 0; i < 16; i++) {
        prog[i] = 0; vol[i] = 100; expr[i] = 127; bend[i] = 0x2000;
        have[i] = 0;
    }
    for (i = 0; i < s->n && s->ev[i].ms < from; i++) {
        uint32_t m = s->ev[i].msg;
        int ch = (int)(m & 15), st = (int)(m & 0xF0);

        if (st == 0xC0) { prog[ch] = (uint8_t)(m >> 8); have[ch] = 1; }
        else if (st == 0xB0 && ((m >> 8) & 0x7F) == 7) vol[ch] = (uint8_t)(m >> 16);
        else if (st == 0xB0 && ((m >> 8) & 0x7F) == 11) expr[ch] = (uint8_t)(m >> 16);
        else if (st == 0xE0)
            bend[ch] = (uint16_t)((((m >> 16) & 0x7F) << 7) | ((m >> 8) & 0x7F));
    }
    if (from)
        for (i = 0; i < 16; i++) {
            if (have[i]) midi_native_msg(0xC0 | i | ((uint32_t)prog[i] << 8));
            midi_native_msg(0xB0 | i | (7u << 8) | ((uint32_t)vol[i] << 16));
            midi_native_msg(0xB0 | i | (11u << 8) | ((uint32_t)expr[i] << 16));
            midi_native_msg(0xE0 | i | ((uint32_t)(bend[i] & 0x7F) << 8)
                            | ((uint32_t)(bend[i] >> 7) << 16));
        }

    for (i = 0; i < s->n && s->ev[i].ms < from; i++) { }
    f = irq_save();
    g_at = i;
    g_from = from;
    g_to = to > s->len_ms ? s->len_ms : to;
    g_wall0 = timer_ms();
    g_done = from >= g_to;
    g_cur = s;
    irq_restore(f);
    return 1;
}

void seq_stop(struct seq *s)
{
    uint64_t f;

    if (!s || g_cur != s) return;
    f = irq_save();
    g_cur = 0;
    irq_restore(f);
    midi_native_close();
}

void seq_tick(void)
{
    struct seq *s = g_cur;
    uint32_t now;

    if (!s || g_done) return;
    now = g_from + (timer_ms() - g_wall0);
    while (g_at < s->n && s->ev[g_at].ms <= now && s->ev[g_at].ms <= g_to) {
        midi_native_msg(s->ev[g_at].msg);
        g_at++;
    }
    if (g_at >= s->n || now >= g_to) { g_done = 1; g_last = s; }
}

uint32_t seq_position(struct seq *s)
{
    uint32_t now;

    if (g_cur != s) return 0;
    if (g_done) return g_to;
    now = g_from + (timer_ms() - g_wall0);
    return now > g_to ? g_to : now;
}

int seq_playing(struct seq *s)
{
    return g_cur == s && !g_done;
}

int seq_finished(struct seq *s)
{
    return g_cur == s && g_done;
}

/* ------------------------------------------------------------------ */
/* The self-check                                                      */
/* ------------------------------------------------------------------ */

/*
 * A file fabricated here, against arithmetic: format 1, two tracks, 96
 * ticks a quarter. Track 0 holds the tempo - 500000 us a quarter at the
 * start and 250000 from tick 192 - and track 1 a program change and two
 * notes, the second under running status. Tick 96 is 500 ms, tick 192
 * 1000 ms, and tick 288 is 1000 + 96 ticks at the faster tempo: 1250.
 */
static const uint8_t t_smf[] = {
    'M','T','h','d', 0,0,0,6, 0,1, 0,2, 0,96,
    'M','T','r','k', 0,0,0,19,
      0x00, 0xFF,0x51,3, 0x07,0xA1,0x20,         /* 500000            */
      0x81,0x40, 0xFF,0x51,3, 0x03,0xD0,0x90,    /* +192: 250000      */
      0x00, 0xFF,0x2F,0,
    'M','T','r','k', 0,0,0,22,
      0x00, 0xC0, 40,                             /* program 40        */
      0x00, 0x90, 60, 100,                        /* on                */
      0x60, 0x80, 60, 0,                          /* +96 off           */
      0x60, 0x90, 64, 90,                         /* +96 on            */
      0x60, 64, 0,                                /* +96 running: off  */
      0x00, 0xFF,0x2F,0,
};

void seq_selftest(void)
{
    static uint8_t rmi[sizeof t_smf + 20];
    struct seq s;
    uint32_t ok = 0, full = 0, i;
    int e;

#define BIT(c) do { full = (full << 1) | 1; ok = (ok << 1) | ((c) ? 1 : 0); } while (0)

    e = seq_parse(t_smf, sizeof t_smf, &s);
    BIT(e == SEQ_OK && s.tracks == 2 && s.format == 1);
    /* 2. five channel events, the tempo events gone */
    BIT(e == SEQ_OK && s.n == 5);
    /* 3. the times: 0, 0, 500, 1000, 1250 */
    BIT(e == SEQ_OK && s.n == 5 && s.ev[0].ms == 0 && s.ev[1].ms == 0
        && s.ev[2].ms == 500 && s.ev[3].ms == 1000 && s.ev[4].ms == 1250
        && s.len_ms == 1250);
    /* 4. the program change before the note at the same tick */
    BIT(e == SEQ_OK && s.n == 5 && s.ev[0].msg == 0x28C0
        && s.ev[1].msg == 0x643C90);
    /* 5. running status: the last event is a note on of 64 at velocity
          0, carried by the 0x90 before it */
    BIT(e == SEQ_OK && s.n == 5 && s.ev[4].msg == 0x004090
        && s.ev[3].msg == 0x5A4090);
    if (e == SEQ_OK) seq_free(&s);

    /* 6. the same bytes in an RMI's RIFF give the same list */
    rmi[0] = 'R'; rmi[1] = 'I'; rmi[2] = 'F'; rmi[3] = 'F';
    i = sizeof t_smf + 12;
    rmi[4] = (uint8_t)i; rmi[5] = (uint8_t)(i >> 8); rmi[6] = 0; rmi[7] = 0;
    rmi[8] = 'R'; rmi[9] = 'M'; rmi[10] = 'I'; rmi[11] = 'D';
    rmi[12] = 'd'; rmi[13] = 'a'; rmi[14] = 't'; rmi[15] = 'a';
    i = sizeof t_smf;
    rmi[16] = (uint8_t)i; rmi[17] = (uint8_t)(i >> 8); rmi[18] = 0; rmi[19] = 0;
    for (i = 0; i < sizeof t_smf; i++) rmi[20 + i] = t_smf[i];
    e = seq_parse(rmi, sizeof rmi, &s);
    BIT(e == SEQ_OK && s.n == 5 && s.len_ms == 1250);
    if (e == SEQ_OK) seq_free(&s);

    /* 7. a file cut short in its second track is refused as truncated,
          not read past */
    e = seq_parse(t_smf, sizeof t_smf - 12, &s);
    BIT(e == SEQ_TRUNCATED);
    if (e == SEQ_OK) seq_free(&s);

    /* 8. not MIDI at all */
    e = seq_parse((const uint8_t *)"RIFF\0\0\0\0WAVEfmt ", 16, &s);
    BIT(e == SEQ_NOT_MIDI);

#undef BIT
    if (ok == full) kprintf("seq: selftest OK, %u of %u\n", ok, full);
    else            kprintf("seq: selftest WRONG, %u of %u\n", ok, full);
}
