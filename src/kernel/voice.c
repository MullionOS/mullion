/*
 * voice.c - the SOUND module, which is a queue of notes and not of samples.
 *
 * Milestone 16.14, and the second half of what WINMINE was waiting on. 12.10
 * built a mixer; this is the first thing that uses it the way a 1993
 * program did, which is to say without ever mentioning a sample.
 *
 * **THE SHAPE OF THE INTERFACE IS THE WHOLE POINT.** A program does not
 * hand over audio. It says "voice one, note sixty-four, a thirty-second,
 * at a hundred and twenty quarter-notes a minute" and goes back to its
 * message loop; the driver plays the queue afterwards, on its own time.
 * That is why the same six calls drove a PC speaker, an Adlib and a MIDI
 * card, and it is why none of it looks anything like snd.c underneath.
 *
 * **WHAT WAS MEASURED, AND IT SETTLED MORE THAN THE ARGUMENT LIST.**
 * All 286 NE binaries the distribution ships were asked which SOUND
 * ordinals they import, and between them they name exactly eight:
 *
 *     1 OpenSound  2 CloseSound  3 SetVoiceQueueSize  4 SetVoiceNote
 *     5 SetVoiceAccent  9 StartSound  10 StopSound  17 DoBeep
 *
 * by WINMINE (1, 2, 4, 5, 9, 10), RASMON (1, 2, 3, 4, 9) and USER.EXE
 * itself (17). The other nine - the envelope, the noise generator, the
 * threshold event and the rest - are imported by NOTHING, so they are
 * absent rather than stubbed. A module that wants one is reported by
 * name at load, which is a better answer than a function that returns
 * zero and plays silence.
 *
 * **AND WINMINE'S OWN CALLS WERE DISASSEMBLED**, because what a program
 * passes says more about the interface than a declaration does:
 *
 *     SetVoiceAccent(1, 120, 128, 1, 0)
 *     SetVoiceNote(1, 64, 32, 1)                       uncovering a square
 *     SetVoiceNote(1, 24|26|28|29|31|33|35|36, 16, 1)  winning
 *     SetVoiceNote(1, 36|24|36|24|36, 8, 1)            losing
 *
 * Three things fall out of that and each one checks another:
 *
 * - **THE TEMPO IT SETS AND THE LENGTHS IT USES AGREE WITH EACH OTHER.**
 *   At 120 quarter-notes a minute a whole note is two seconds, so a
 *   thirty-second is 62 milliseconds, a sixteenth is 125 and an eighth
 *   is 250. A click, a scale of eight notes in one second, and five
 *   slow alternating notes: exactly the three sounds a minesweeper
 *   needs. Read the tempo wrong and none of those durations is sensible,
 *   so the two arguments confirm one another.
 * - **THE WINNING SEQUENCE IS A MAJOR SCALE.** 24 26 28 29 31 33 35 36
 *   is two tones, a semitone, three tones and a semitone, which is the
 *   interval pattern of a major scale, and it ends an octave above where
 *   it started. So the note numbering is SEMITONES, twelve to the
 *   octave, and that is measured rather than assumed.
 * - **nCdots IS ONE EVERY TIME.** Thirteen call sites in WINMINE and a
 *   published sample of the era both pass 1 uniformly, and nobody writes
 *   a program in which every note is dotted. So 1 is the plain note here
 *   and each further dot extends it by half - an inference, which is why
 *   any other value is logged the first time it is seen, on the idiom
 *   win87em.c set for exactly this kind of half-known argument.
 *
 * **WHAT IS CHOSEN RATHER THAN MEASURED, AND IT IS ONE NUMBER.** The
 * note numbering is semitones and the scale is equal-tempered with A
 * above middle C at 440 Hz, which is a definition rather than a
 * decision. Where the numbering STARTS is not: the interface allows 1 to
 * 84, which is seven octaves, and the era's documentation says only that
 * note 1 is the lowest C the device can produce. Ours is C1 at 32.703
 * Hz, so the range is C1 to B7 and stops just under four kilohertz -
 * inside what a small speaker reproduces, and with the pleasant property
 * that A440 lands exactly on note 46 rather than between two. Nobody
 * inside this machine can hear whether that is right; it belongs under
 * "Fidelity: still unverified" until a capture settles it.
 *
 * **A SQUARE WAVE, AND THAT IS PERIOD ACCURACY RATHER THAN THRIFT.**
 * The machine this ran on made its noise with a speaker driven by a
 * timer, which is a square wave by construction; a sine would be
 * something somebody in 1993 would notice at once, which is decision
 * 10's test. It is also computed rather than tabulated, because this
 * kernel touches no floating point register anywhere - the same
 * reasoning MessageBeep already carries in win16user.c.
 */

#include "voice.h"
#include "snd.h"
#include "thread.h"
#include "serial.h"

/*
 * **THREE VOICES, BECAUSE THE MIXER MAKES THEM FREE AND THE API IS
 * SHAPED FOR THEM.** Each one is a stream of its own and snd.c sums
 * them, which is what a polyphonic card did and what a PC speaker could
 * not. Nothing in the distribution asks for a second - WINMINE and
 * RASMON both use voice one - so this is capacity rather than a claim.
 */
#define VOICES          3

/* Notes queued per voice. The original's queue was measured in BYTES and
   defaulted to 192, which at six bytes a note is thirty-two of them. */
#define QUEUE_MAX       64
#define QUEUE_DEFAULT   32
#define NOTE_BYTES      6

#define NOTE_MIN         1
#define NOTE_MAX        84

/*
 * One octave of equal temperament in millihertz, starting at C1. Every
 * other note is this table shifted up by whole octaves, which is exact
 * in integers because an octave is a doubling - so the arithmetic never
 * drifts however high the note. Note 46 is A1 shifted three octaves:
 * 55000 << 3, which is 440000 millihertz on the nose.
 */
static const uint32_t g_octave1_mhz[12] = {
    32703, 34648, 36708, 38891, 41203, 43654,
    46249, 48999, 51913, 55000, 58270, 61735
};

struct note {
    uint32_t hz_milli;
    uint32_t frames;            /* how long it sounds */
    uint32_t gap;               /* silence after it, so two notes part */
    int32_t  amp;
};

struct voice {
    struct snd_stream *stream;

    struct note q[QUEUE_MAX];
    int         head, tail;     /* head is where the next note goes in */
    int         limit;          /* SetVoiceQueueSize, in notes */

    /* The accent, which is state a note is queued AGAINST rather than
       something that takes effect later: changing the tempo does not
       stretch notes already queued, which is what the original did too. */
    int tempo;
    int volume;
    int mode;
    int pitch;

    /* What is sounding now. */
    int      active;
    uint32_t half;              /* half a period, in frames */
    uint32_t left;              /* frames of tone still to emit */
    uint32_t total;             /* the note's whole length, for the fade */
    uint32_t gap_left;
    uint32_t phase;
    int32_t  amp;
};

static struct voice g_voice[VOICES];
static int g_open;              /* how many times OpenSound has succeeded */
static int g_playing;
static uint32_t g_told;         /* one bit per thing said once */

/*
 * The buffer the tick generates into. STATIC because this runs from the
 * timer interrupt and a kilobyte of stack there is a kilobyte nobody
 * budgeted for.
 *
 * **AND ONE BUFFER NEEDS ONE USER AT A TIME.** The tick runs from the
 * interrupt, which cannot re-enter itself, but StartSound also calls it
 * so that a very short phrase does not wait a whole tick to begin - and
 * that runs at ring 0 inside an API call, where a timer tick can land on
 * top of it. The flag is the same answer the loopback drain in net.c
 * gives to the same shape of problem, and it is cheaper than holding
 * interrupts off for four thousand frames of arithmetic.
 */
#define CHUNK  256
static int16_t g_chunk[CHUNK * 2];
static int g_filling;

static void once(int bit, const char *what, int value)
{
    if (g_told & (1u << bit)) return;
    g_told |= 1u << bit;
    kprintf("snd: %s (%d)\n", what, value);
}

/* ------------------------------------------------------------------ */

/*
 * Note to pitch. 1 is the lowest C; twelve semitones to the octave, so
 * the octave is a shift and the semitone is a table lookup.
 */
static uint32_t note_mhz(int n)
{
    if (n < NOTE_MIN || n > NOTE_MAX) return 0;
    n -= NOTE_MIN;
    return g_octave1_mhz[n % 12] << (n / 12);
}

/*
 * A note's length is the RECIPROCAL of its duration - 1 is a whole note,
 * 4 a quarter, 32 a thirty-second - and the tempo is quarter notes per
 * minute, so a whole note is four of those. Dots beyond the first each
 * add half of what is there, which is what a dot means on paper.
 */
static uint32_t note_ms(int tempo, int length, int cdots)
{
    uint32_t whole, ms, add;
    int i;

    if (tempo <= 0 || length <= 0) return 0;

    whole = (uint32_t)(4 * 60000) / (uint32_t)tempo;
    ms = whole / (uint32_t)length;

    add = ms;
    for (i = 1; i < cdots && i < 8; i++) {
        add /= 2;
        ms += add;
    }
    return ms;
}

/* ------------------------------------------------------------------ */

void voice_init(void)
{
    int v;

    for (v = 0; v < VOICES; v++) {
        struct voice *o = &g_voice[v];

        o->limit  = QUEUE_DEFAULT;
        o->tempo  = 120;        /* the era's default, and what WINMINE sets */
        o->volume = 255;
        o->mode   = 1;
        o->pitch  = 0;
    }
}

static int queued(const struct voice *o)
{
    return (o->head - o->tail + QUEUE_MAX) % QUEUE_MAX;
}

int voice_pending(void)
{
    int v, n = 0;

    for (v = 0; v < VOICES; v++) {
        n += queued(&g_voice[v]);
        if (g_voice[v].active) n++;
    }
    return n;
}

/*
 * Take the next note off a voice's queue and make it the one sounding.
 * A note with no pitch is a rest, which is how a program writes silence
 * and which costs nothing here because the generator emits zeroes.
 */
static int voice_next(struct voice *o)
{
    struct note *n;

    if (o->head == o->tail) { o->active = 0; return 0; }

    n = &o->q[o->tail];
    o->tail = (o->tail + 1) % QUEUE_MAX;

    o->half     = n->hz_milli
                ? (uint32_t)((uint64_t)SND_RATE * 1000u / (2u * n->hz_milli))
                : 0;
    o->left     = n->frames;
    o->total    = n->frames ? n->frames : 1;
    o->gap_left = n->gap;
    o->amp      = n->amp;
    o->phase    = 0;
    o->active   = 1;
    return 1;
}

/*
 * Generate up to `want` frames for one voice. Returns how many it put in
 * the buffer, which is fewer than asked only when the voice runs out of
 * things to play.
 */
static uint32_t voice_gen(struct voice *o, uint32_t want)
{
    uint32_t i;

    for (i = 0; i < want; i++) {
        int32_t v = 0;

        if (!o->active && !voice_next(o)) break;

        if (o->left) {
            /*
             * **THE LAST FEW MILLISECONDS FADE**, because a square wave
             * that stops at full amplitude ends in a click and the
             * discontinuity IS the click. The envelope a 1993 program
             * would have shaped with SetVoiceEnvelope is not implemented
             * and nothing imports it, so this is the whole of the shape
             * a note has here: on, and then off over a few hundred
             * frames.
             */
            int32_t amp = o->amp;
            uint32_t fade = SND_RATE / 250;     /* four milliseconds */

            if (o->left < fade && o->total > fade)
                amp = (int32_t)((uint64_t)amp * o->left / fade);

            if (o->half)
                v = ((o->phase / o->half) & 1) ? amp : -amp;

            o->phase++;
            o->left--;
        } else if (o->gap_left) {
            o->gap_left--;
        }

        if (!o->left && !o->gap_left) o->active = 0;

        g_chunk[i * 2]     = (int16_t)v;
        g_chunk[i * 2 + 1] = (int16_t)v;
    }

    return i;
}

/*
 * **THE QUEUE IS FED FROM THE TIMER INTERRUPT, WHICH IS WHERE THE
 * ORIGINAL FED IT FROM TOO.** That is not nostalgia: a Win16 task is
 * never preempted here - see "Current state" - so a kernel thread would
 * only be scheduled when the program asked for a message, and a program
 * busy between two GetMessage calls would stutter. The interrupt does
 * not care what ring 3 is doing.
 *
 * A tick is ten milliseconds and a stream holds about eighty-five, so
 * there is room for eight missed ticks before anything is heard.
 */
void voice_tick(void)
{
    int v;

    if (!g_playing || g_filling) return;
    g_filling = 1;

    for (v = 0; v < VOICES; v++) {
        struct voice *o = &g_voice[v];
        uint32_t room;

        if (!o->stream) continue;

        /*
         * **ASK BEFORE GENERATING RATHER THAN UNWINDING AFTERWARDS.**
         * snd_write takes what it can and reports the rest refused, and
         * a generator that has already advanced its phase past those
         * frames would have to put itself back - which is a second copy
         * of the state machine, in the error path, where nothing would
         * ever exercise it. snd_room is three lines and removes it.
         */
        room = snd_room(o->stream);

        while (room) {
            uint32_t want = room > CHUNK ? CHUNK : room;
            uint32_t made = voice_gen(o, want);

            if (!made) break;
            snd_write(o->stream, g_chunk, made);
            room -= made;
            if (made < want) break;
        }
    }

    g_filling = 0;
}

/* ------------------------------------------------------------------ */

/*
 * OpenSound claims the device, and the number it returns is the number
 * of voices the caller may use: WINMINE compares it against one and
 * gives up quietly if it is smaller, which is exactly what a program on
 * a machine with no sound card did.
 *
 * **A SECOND OPEN IS REFUSED**, which is the whole of what this call is
 * for. 3.x had no mixer and one application owned the sound device;
 * there IS a mixer here, but reproducing the refusal costs nothing and a
 * program that checks it is asking a real question.
 */
int OpenSound(void)
{
    int v;

    if (g_open) return -1;
    if (!snd_available()) {
        once(0, "OpenSound with no sound device", 0);
        return -1;
    }

    for (v = 0; v < VOICES; v++) {
        struct voice *o = &g_voice[v];

        if (!o->stream) o->stream = snd_open(SND_RATE, 2);
        o->head = o->tail = 0;
        o->active = 0;
    }

    g_open = 1;
    return VOICES;
}

int CloseSound(void)
{
    int v;

    StopSound();
    for (v = 0; v < VOICES; v++) {
        /*
         * The stream is kept rather than closed, for the reason 16.10 had
         * to learn about MessageBeep: snd_close frees the ring at once,
         * so anything still in it is thrown away before the card reaches
         * it. A program that opens the device, plays a note and closes
         * immediately would be silent.
         */
        g_voice[v].head = g_voice[v].tail = 0;
        g_voice[v].active = 0;
    }
    g_open = 0;
    return 0;
}

/*
 * The queue size is given in BYTES, because the original's queue was a
 * byte buffer and a note in it was six of them. Converted here rather
 * than exposed, and clamped: a caller asking for more than there is gets
 * what there is, which is what it would have got on a machine with less
 * memory than it hoped for.
 */
int SetVoiceQueueSize(int voice, int bytes)
{
    struct voice *o;
    int notes;

    if (!g_open) return -1;
    if (voice < 1 || voice > VOICES) return -1;
    o = &g_voice[voice - 1];

    notes = bytes / NOTE_BYTES;
    if (notes < 1) notes = 1;
    if (notes > QUEUE_MAX - 1) notes = QUEUE_MAX - 1;
    o->limit = notes;
    return 0;
}

int SetVoiceNote(int voice, int value, int length, int cdots)
{
    struct voice *o;
    struct note *n;
    uint32_t ms;
    int next;

    if (!g_open) return -1;
    if (voice < 1 || voice > VOICES) return -1;
    o = &g_voice[voice - 1];

    if (cdots != 1) once(1, "SetVoiceNote with a dot count that is not "
                         "one, which nothing measured passes", cdots);

    /*
     * The note is checked against the range the interface defines rather
     * than against whatever the table happens to hold, so a program
     * asking for note 200 is told no rather than reading past the end of
     * an array - which is the same rule the font's glyph lookup keeps.
     */
    value += o->pitch;
    if (value < NOTE_MIN || value > NOTE_MAX) {
        once(2, "SetVoiceNote outside the seven octaves", value);
        return -1;
    }

    ms = note_ms(o->tempo, length, cdots);
    if (!ms) return -1;

    next = (o->head + 1) % QUEUE_MAX;
    if (next == o->tail || queued(o) >= o->limit) return -1;   /* full */

    n = &o->q[o->head];
    n->hz_milli = note_mhz(value);
    n->frames   = (uint32_t)SND_RATE * ms / 1000u;

    /*
     * **MODE IS WHAT DECIDES WHETHER TWO NOTES RUN TOGETHER**, and it is
     * the one accent field whose values are inferred rather than
     * measured: WINMINE passes 1 and nothing else in the distribution
     * calls this at all. So 1 is taken as the ordinary articulation, a
     * note sounding for seven eighths of its length; anything else is
     * logged and treated the same. Without a gap at all, eight notes of
     * one scale are one long tone with the pitch stepping inside it.
     */
    n->gap    = n->frames / 8;
    n->frames -= n->gap;
    n->amp    = 8000 * (o->volume > 255 ? 255 : o->volume) / 255;
    o->head   = next;
    return 0;
}

/*
 * The accent is tempo, volume, articulation and a transposition. Two of
 * the four do real work here and the other two are recorded and said
 * out loud, which is the honest split rather than a tidy one: a tempo
 * decides every duration after it, a volume decides the amplitude, and
 * the other two have no observed value but 1 and 0 to be checked
 * against.
 */
int SetVoiceAccent(int voice, int tempo, int volume, int mode, int pitch)
{
    struct voice *o;

    if (!g_open) return -1;
    if (voice < 1 || voice > VOICES) return -1;
    if (tempo <= 0 || tempo > 1000) return -1;

    o = &g_voice[voice - 1];
    o->tempo  = tempo;
    o->volume = volume < 0 ? 0 : (volume > 255 ? 255 : volume);
    o->mode   = mode;
    o->pitch  = pitch;

    if (mode != 1) once(3, "SetVoiceAccent with an articulation nothing "
                        "measured uses", mode);
    if (pitch) once(4, "SetVoiceAccent transposing", pitch);
    return 0;
}

int StartSound(void)
{
    if (!g_open) return -1;
    g_playing = 1;

    /* Get the first frames in before returning, so that a very short
       phrase does not wait a whole tick to begin. */
    voice_tick();
    return 0;
}

int StopSound(void)
{
    int v;

    g_playing = 0;
    for (v = 0; v < VOICES; v++) {
        g_voice[v].head = g_voice[v].tail = 0;
        g_voice[v].active = 0;
        g_voice[v].left = g_voice[v].gap_left = 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * **NOBODY INSIDE THE MACHINE CAN HEAR THIS**, which 12.10 settled: a
 * sound check has to ask the card whether it moved. So the check is in
 * two halves and they ask different questions.
 *
 * The arithmetic half is exact and does not need a card at all. An
 * octave is a doubling, which is what says the numbering is semitones;
 * A above middle C is 440 Hz, which is what pins the scale; and a
 * thirty-second note at a hundred and twenty quarter-notes a minute is
 * sixty-two milliseconds, which is what says the tempo is read as the
 * original meant it. Every one of those is a number that WINMINE's own
 * arguments depend on.
 *
 * The audible half asks whether the queue drains: notes are pushed, the
 * sound is started, and the pending count has to fall. That cannot
 * happen unless the timer is calling the tick and the mixer is taking
 * the frames.
 */
void voice_selftest(void)
{
    int pass = 0, total = 0;
    int before, v;

#define CHECK(c) do { total++; if (c) pass++; \
    else kprintf("snd: voice check failed: %s\n", #c); } while (0)

    CHECK(note_mhz(46) == 440000);              /* A above middle C */
    CHECK(note_mhz(36) == 2 * note_mhz(24));    /* WINMINE's octave */
    CHECK(note_mhz(13) == 2 * note_mhz(1));
    CHECK(note_mhz(84) == 16 * note_mhz(36));
    CHECK(note_mhz(0) == 0 && note_mhz(85) == 0);

    CHECK(note_ms(120, 1, 1) == 2000);          /* a whole note */
    CHECK(note_ms(120, 32, 1) == 62);           /* WINMINE's tick */
    CHECK(note_ms(120, 16, 1) == 125);          /* its winning scale */
    CHECK(note_ms(120, 8, 1) == 250);           /* its losing stumble */
    CHECK(note_ms(240, 4, 1) == note_ms(120, 8, 1));
    CHECK(note_ms(120, 4, 2) == 750);           /* a dotted quarter */
    CHECK(note_ms(0, 4, 1) == 0 && note_ms(120, 0, 1) == 0);

    /* The refusals, which are the half an interface that only answers
       the questions it likes would pass anyway. */
    CHECK(SetVoiceNote(1, 64, 32, 1) == -1);    /* before OpenSound */

    if (OpenSound() >= 1) {
        CHECK(OpenSound() == -1);               /* a second open */
        CHECK(SetVoiceNote(0, 64, 32, 1) == -1);
        CHECK(SetVoiceNote(VOICES + 1, 64, 32, 1) == -1);
        CHECK(SetVoiceNote(1, 200, 32, 1) == -1);
        CHECK(SetVoiceAccent(1, 120, 128, 1, 0) == 0);

        /* WINMINE's own winning scale, note for note. */
        CHECK(SetVoiceNote(1, 24, 16, 1) == 0);
        CHECK(SetVoiceNote(1, 26, 16, 1) == 0);
        CHECK(SetVoiceNote(1, 28, 16, 1) == 0);
        CHECK(SetVoiceNote(1, 29, 16, 1) == 0);
        CHECK(voice_pending() == 4);

        before = voice_pending();
        CHECK(StartSound() == 0);

        /* A sixteenth is 125 ms, so a quarter of a second is two notes
           gone and not the whole phrase - which is what makes this a
           check that the queue DRAINS rather than one that it emptied
           itself when StopSound was called. */
        for (v = 0; v < 25 && voice_pending() >= before; v++)
            thread_sleep(10);

        CHECK(voice_pending() < before);
        CHECK(StopSound() == 0);
        CHECK(voice_pending() == 0);
        CHECK(CloseSound() == 0);
    } else {
        kprintf("snd: no sound device, the voice queue is checked by "
                "arithmetic only\n");
    }

    kprintf("snd: voice %d of %d\n", pass, total);
#undef CHECK
}
