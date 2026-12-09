/*
 * midi.c - MMSYSTEM's MIDI output, milestone 29. See include/midi.h.
 *
 * **ONE DEVICE, AND IT IS A SYNTHESISER OF THIS PROJECT'S OWN.** 3.1
 * found its MIDI devices through [drivers] in SYSTEM.INI - MSADLIB.DRV
 * for an AdLib, a card's own driver for anything else - and those files
 * are Microsoft's and the card makers'. What a program asks of a MIDI
 * device is small and fixed: open it, send it short messages and system
 * exclusive blocks, reset it, close it. So the device is fmsynth.c on a
 * YM3812 of its own, separate from the one adlib.c gives a DOS program,
 * in a stream of its own into the mixer.
 *
 * **IT IS RENDERED UP TO THE MESSAGE**, as adlib.c renders up to the
 * register write: a note is heard at the moment it was sent rather than
 * at the next mixer period, which is what keeps a sequencer's rhythm.
 * The timer renders too, so that a held note goes on sounding while
 * nobody sends anything; both do so with interrupts off, because the
 * chip and the stream are shared between a task and the timer.
 *
 * A long message is a system exclusive block. The General MIDI reset is
 * honoured and the rest is accepted and ignored, which is what a
 * synthesiser with nothing to configure does with them; the header is
 * done the moment it is written, so it is handed back at once.
 */
#include "midi.h"
#include "fmsynth.h"
#include "mmsys.h"
#include "snd.h"
#include "timer.h"
#include "serial.h"
#include "io.h"
#include "task.h"
#include "win16seg.h"
#include "user.h"

static struct fmsynth g_fm;
static struct snd_stream *g_snd;
static int      g_open;             /* 1 a program's, 2 MCI's own        */
static int      g_owner;
static DWORD    g_callback, g_flags, g_instance;
static DWORD    g_volume = 0xFFFFFFFFu;

static uint64_t g_t0, g_done;       /* microseconds, chip samples        */
static int16_t  g_last;
static uint32_t g_pos;
static uint32_t g_msgs;

#define STEP    ((uint32_t)(((uint64_t)OPL_RATE << 16) / SND_RATE))
#define CHUNK   512
#define CUSHION (3 * SND_PERIOD)
#define GAIN    2

static uint64_t now_us(void) { return (uint64_t)timer_ms() * 1000; }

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
    if (k && g_snd) snd_write(g_snd, out, k);
}

/* Interrupts off. */
static void render_to(uint64_t us)
{
    static int16_t nat[CHUNK];
    uint64_t want = (us - g_t0) * OPL_RATE / 1000000, n;

    if (want <= g_done) return;
    n = want - g_done;
    if (n > OPL_RATE / 2) { g_done = want - CHUNK; n = CHUNK; }
    g_done = want;
    while (n) {
        uint32_t k = n > CHUNK ? CHUNK : (uint32_t)n, i;

        if (fms_active(&g_fm)) fms_render(&g_fm, nat, k);
        else for (i = 0; i < k; i++) nat[i] = 0;
        emit(nat, k);
        n -= k;
    }
}

static int start(int how)
{
    if (g_open) return MMSYSERR_ALLOCATED;
    if (!snd_available()) return MMSYSERR_NODRIVER;
    g_snd = snd_open(SND_RATE, 1);
    if (!g_snd) return MMSYSERR_ALLOCATED;
    snd_cushion(g_snd, CUSHION);
    {
        static const int16_t z[256];
        int i;
        for (i = 0; i < CUSHION / 256; i++) snd_write(g_snd, z, 256);
    }
    fms_reset(&g_fm);
    fms_set_volume(&g_fm, (uint16_t)g_volume);
    g_t0 = now_us();
    g_done = 0;
    g_last = 0;
    g_pos = 0;
    g_msgs = 0;
    g_open = how;
    return MMSYSERR_NOERROR;
}

static void stop(void)
{
    uint64_t f = irq_save();

    fms_all_off(&g_fm);
    g_open = 0;
    irq_restore(f);
    snd_close(g_snd);
    g_snd = 0;
    kprintf("midi: closed after %u messages, %u notes\n", g_msgs, g_fm.notes);
}

static void send(uint32_t msg)
{
    uint64_t f = irq_save();

    render_to(now_us());
    fms_msg(&g_fm, msg);
    g_msgs++;
    irq_restore(f);
}

void midi_tick(void)
{
    if (g_open) render_to(now_us());
}

static void notify(WORD msg, DWORD p)
{
    if ((g_flags & CALLBACK_TYPEMASK) == CALLBACK_WINDOW && g_callback)
        PostMessage((HWND)(WORD)g_callback, msg, 1, (LPARAM)p);
}

/* ------------------------------------------------------------------ */
/* The census and the device's description                             */
/* ------------------------------------------------------------------ */

WORD W16MidiOutGetNumDevs(void)
{
    return snd_available() ? 1 : 0;
}

WORD W16MidiOutGetDevCaps(WORD id, DWORD lpcaps, WORD size)
{
    struct midioutcaps16 *c;
    static const char name[] = "Mullion FM Synthesizer";
    int i;

    if (id != 0 && id != MIDI_MAPPER) return MMSYSERR_BADDEVICEID;
    if (!snd_available()) return MMSYSERR_NODRIVER;
    c = (struct midioutcaps16 *)w16_ptr(lpcaps);
    if (!c || size < sizeof *c) return MMSYSERR_INVALPARAM;

    c->wMid = 0;
    c->wPid = 0;
    c->vDriverVersion = 0x0100;
    for (i = 0; i < 32; i++) c->szPname[i] = i < (int)sizeof name ? name[i] : 0;
    c->wTechnology = MOD_FMSYNTH;
    c->wVoices = FMS_VOICES;
    c->wNotes = FMS_VOICES;
    c->wChannelMask = 0xFFFF;
    c->dwSupport = MIDICAPS_VOLUME;
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutGetErrorText(WORD err, DWORD lptext, WORD size)
{
    static const char *const merr[] = {
        "The buffer was not prepared before it was used.",
        "That cannot be done while the device is still playing.",
        "There is no MIDI map to play through.",
        "The device is busy just now; try again.",
        "The MIDI device is not there.",
        "The MIDI setup in SYSTEM.INI is not one this device can use.",
    };
    char *out;
    const char *s;
    int i;

    if (err < MIDIERR_UNPREPARED) return W16WaveOutGetErrorText(err, lptext, size);
    if (err > MIDIERR_INVALIDSETUP) return MMSYSERR_BADERRNUM;
    s = merr[err - MIDIERR_UNPREPARED];
    out = (char *)w16_ptr(lptext);
    if (!out || !size) return MMSYSERR_INVALPARAM;
    for (i = 0; i < size - 1 && s[i]; i++) out[i] = s[i];
    out[i] = 0;
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ */
/* Opening and playing                                                 */
/* ------------------------------------------------------------------ */

WORD W16MidiOutOpen(DWORD lphmo, WORD id, DWORD callback, DWORD instance,
                    DWORD flags)
{
    WORD r;

    if (id != 0 && id != MIDI_MAPPER) return MMSYSERR_BADDEVICEID;
    r = (WORD)start(1);
    if (r) return r;
    g_owner = task_cur();
    g_callback = callback;
    g_flags = flags;
    g_instance = instance;
    if ((flags & CALLBACK_TYPEMASK) == CALLBACK_FUNCTION ||
        (flags & CALLBACK_TYPEMASK) == CALLBACK_TASK)
        kprintf("midi: callback kind 0x%x is not delivered, only a window "
                "is\n", (uint32_t)((flags & CALLBACK_TYPEMASK) >> 16));
    if (lphmo) {
        WORD *out = (WORD *)w16_ptr(lphmo);
        if (out) *out = 1;
    }
    kprintf("midi: device open\n");
    notify(MM_MOM_OPEN, 0);
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutClose(WORD h)
{
    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    notify(MM_MOM_CLOSE, 0);
    stop();
    return MMSYSERR_NOERROR;
}

static struct midihdr16 *hdr_of(DWORD lphdr, WORD size)
{
    if (size < sizeof(struct midihdr16)) return 0;
    return (struct midihdr16 *)w16_ptr(lphdr);
}

/* A flag, for wave.c's reason: nothing here moves, so a lock over the
   buffer has already succeeded, and what is left of the promise is that
   a buffer must be prepared before it is sent. */
WORD W16MidiOutPrepareHeader(WORD h, DWORD lphdr, WORD size)
{
    struct midihdr16 *m = hdr_of(lphdr, size);

    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    if (!m) return MMSYSERR_INVALPARAM;
    m->dwFlags |= MHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutUnprepareHeader(WORD h, DWORD lphdr, WORD size)
{
    struct midihdr16 *m = hdr_of(lphdr, size);

    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    if (!m) return MMSYSERR_INVALPARAM;
    if (m->dwFlags & MHDR_INQUEUE) return MIDIERR_STILLPLAYING;
    m->dwFlags &= ~(DWORD)MHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutShortMsg(WORD h, DWORD msg)
{
    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    if (!(msg & 0x80)) return MMSYSERR_INVALPARAM;  /* no running status */
    send(msg);
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutLongMsg(WORD h, DWORD lphdr, WORD size)
{
    struct midihdr16 *m = hdr_of(lphdr, size);
    const uint8_t *b;
    uint32_t n;

    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    if (!m) return MMSYSERR_INVALPARAM;
    if (!(m->dwFlags & MHDR_PREPARED)) return MIDIERR_UNPREPARED;
    n = m->dwBufferLength;
    b = n ? (const uint8_t *)w16_ptr(m->lpData) : 0;

    /* F0 7E xx 09 01 F7, General MIDI on: everything back to its start */
    if (b && n >= 6 && b[0] == 0xF0 && b[1] == 0x7E && b[3] == 0x09
        && b[4] == 0x01) {
        uint64_t f = irq_save();
        render_to(now_us());
        fms_all_off(&g_fm);
        irq_restore(f);
    }
    m->dwFlags = (m->dwFlags & ~(DWORD)MHDR_INQUEUE) | MHDR_DONE;
    notify(MM_MOM_DONE, lphdr);
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutReset(WORD h)
{
    uint64_t f;

    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    f = irq_save();
    render_to(now_us());
    fms_all_off(&g_fm);
    irq_restore(f);
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutGetVolume(WORD id, DWORD lpvol)
{
    DWORD *v = (DWORD *)w16_ptr(lpvol);

    if (id != 0 && id != 1 && id != MIDI_MAPPER) return MMSYSERR_BADDEVICEID;
    if (!v) return MMSYSERR_INVALPARAM;
    *v = g_volume;
    return MMSYSERR_NOERROR;
}

WORD W16MidiOutSetVolume(WORD id, DWORD vol)
{
    uint64_t f;

    if (id != 0 && id != 1 && id != MIDI_MAPPER) return MMSYSERR_BADDEVICEID;
    g_volume = vol;
    f = irq_save();
    fms_set_volume(&g_fm, (uint16_t)vol);
    irq_restore(f);
    return MMSYSERR_NOERROR;
}

/* Every instrument is always loaded, which is a true answer: a
   synthesiser with a bank in ROM has nothing to cache. */
WORD W16MidiOutCachePatches(WORD h, WORD bank, DWORD lppatch, WORD flags)
{
    (void)bank; (void)lppatch; (void)flags;
    return h == 1 && g_open == 1 ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE;
}

WORD W16MidiOutCacheDrumPatches(WORD h, WORD patch, DWORD lpkey, WORD flags)
{
    (void)patch; (void)lpkey; (void)flags;
    return h == 1 && g_open == 1 ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE;
}

WORD W16MidiOutGetID(WORD h, DWORD lpid)
{
    WORD *id = (WORD *)w16_ptr(lpid);

    if (h != 1 || g_open != 1) return MMSYSERR_INVALHANDLE;
    if (!id) return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

DWORD W16MidiOutMessage(WORD h, WORD msg, DWORD p1, DWORD p2)
{
    (void)h; (void)msg; (void)p1; (void)p2;
    return MMSYSERR_NOTSUPPORTED;
}

/* There is no MIDI input here: nothing to plug a keyboard into. */
WORD W16MidiInGetDevCaps(WORD id, DWORD lpcaps, WORD size)
{
    (void)id; (void)lpcaps; (void)size;
    return MMSYSERR_BADDEVICEID;
}

WORD W16MidiInOpen(DWORD lphmi, WORD id, DWORD callback, DWORD instance,
                   DWORD flags)
{
    (void)lphmi; (void)id; (void)callback; (void)instance; (void)flags;
    return MMSYSERR_BADDEVICEID;
}

/* ------------------------------------------------------------------ */
/* MCI's own sequencer                                                 */
/* ------------------------------------------------------------------ */

int midi_native_open(void)
{
    return start(2) == MMSYSERR_NOERROR;
}

void midi_native_msg(uint32_t msg)
{
    if (g_open == 2) send(msg);
}

void midi_native_close(void)
{
    if (g_open == 2) stop();
}

uint32_t midi_notes(void)
{
    return g_fm.notes;
}

void midi_task_ended(int task)
{
    if (g_open == 1 && task && g_owner == task) {
        kprintf("midi: device closed with the task\n");
        stop();
    }
}

void midi_init(void)
{
    fms_reset(&g_fm);
}

/* ------------------------------------------------------------------ */
/* The self-check                                                      */
/* ------------------------------------------------------------------ */

/*
 * Against arithmetic, on a synthesiser of its own with no device: a
 * note's pitch counted in zero crossings, a velocity's level, a note
 * off's silence, the pedal holding it, the bend moving it, voice
 * stealing at the tenth note, and a drum key sounding where a key out
 * of the drum range does not.
 */
static struct fmsynth t_fm;
static int16_t t_buf[OPL_RATE / 4];

static uint32_t t_rms(int16_t *b, uint32_t n)
{
    uint64_t s = 0, r = 0;
    uint32_t i;

    for (i = 0; i < n; i++) s += (uint64_t)((int)b[i] * b[i]);
    s /= n;
    while ((r + 1) * (r + 1) <= s) r++;
    return (uint32_t)r;
}

static uint32_t t_crossings(int16_t *b, uint32_t n)
{
    uint32_t i, c = 0;

    for (i = 1; i < n; i++) if (b[i - 1] < 0 && b[i] >= 0) c++;
    return c;
}

void midi_selftest(void)
{
    uint32_t n = OPL_RATE / 4, ok = 0, full = 0, a, b, c;
    int i, stolen;

#define BIT(cond) do { full = (full << 1) | 1; ok = (ok << 1) | ((cond) ? 1 : 0); } while (0)

    /* 1. A4 on a flute-like patch: 440 Hz is 110 rising crossings in a
          quarter of a second, within two */
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x0049C0);           /* program 73, flute          */
    fms_msg(&t_fm, 0x7F4590);           /* A4, velocity 127           */
    fms_render(&t_fm, t_buf, n);        /* the attack                 */
    fms_render(&t_fm, t_buf, n);
    a = t_crossings(t_buf, n);
    BIT(a >= 108 && a <= 112);

    /* 2. an octave up is twice the crossings */
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x0049C0);
    fms_msg(&t_fm, 0x7F5190);           /* A5                         */
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    b = t_crossings(t_buf, n);
    BIT(b >= 216 && b <= 224);

    /* 3. velocity 32 is quieter than 127 - by 24 dB on GM's curve,
          40 log10(127/32), a sixteenth of the level, give or take */
    fms_render(&t_fm, t_buf, n);
    a = t_rms(t_buf, n);
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x0049C0);
    fms_msg(&t_fm, 0x205190);
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    b = t_rms(t_buf, n);
    BIT(a > 0 && b > 0 && b * 8 < a && b * 32 > a);

    /* 4. note off: a quarter of a second later it is near silence */
    fms_msg(&t_fm, 0x005180);
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    c = t_rms(t_buf, n);
    BIT(c * 20 < b);

    /* 5. the pedal holds a released note; letting it go ends it */
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x0049C0);
    fms_msg(&t_fm, 0x7F40B0);           /* sustain on                 */
    fms_msg(&t_fm, 0x7F4590);
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    c = t_rms(t_buf, n);                /* the level while keyed      */
    fms_msg(&t_fm, 0x004580);           /* note off, pedal down       */
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    a = t_rms(t_buf, n);
    fms_msg(&t_fm, 0x0040B0);           /* sustain off                */
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    b = t_rms(t_buf, n);
    /* held means still at the keyed level, not merely still audible:
       a release that has not finished is audible too */
    BIT(c > 0 && a * 2 > c && b * 20 < a);

    /* 6. a whole tone of bend up (the default range is two semitones)
          moves A4 to B4: 493.9 Hz, 123 crossings */
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x0049C0);
    fms_msg(&t_fm, 0x7F7FE0);           /* bend all the way up        */
    fms_msg(&t_fm, 0x7F4590);
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    a = t_crossings(t_buf, n);
    BIT(a >= 121 && a <= 126);

    /* 7. the tenth note steals: nine voices, then the oldest goes */
    fms_reset(&t_fm);
    for (i = 0; i < 10; i++)
        fms_msg(&t_fm, (uint32_t)(0x7F0090 | ((40 + i) << 8)));
    stolen = 1;
    for (i = 0; i < FMS_VOICES; i++) if (t_fm.v[i].note == 40) stolen = 0;
    BIT(stolen && t_fm.notes == 10);

    /* 8. a drum key sounds, a key outside the kit does not */
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x7F2499);           /* key 36, bass drum          */
    fms_render(&t_fm, t_buf, n / 4);
    a = t_rms(t_buf, n / 4);
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x7F1099);           /* key 16, nothing            */
    fms_render(&t_fm, t_buf, n / 4);
    b = t_rms(t_buf, n / 4);
    BIT(a > 0 && b == 0);

    /* 9. volume 0 on the channel silences it */
    fms_reset(&t_fm);
    fms_msg(&t_fm, 0x0049C0);
    fms_msg(&t_fm, 0x0007B0);
    fms_msg(&t_fm, 0x7F4590);
    fms_render(&t_fm, t_buf, n);
    fms_render(&t_fm, t_buf, n);
    a = t_rms(t_buf, n);
    BIT(a < 40);

#undef BIT
    if (ok == full)
        kprintf("midi: selftest OK, %u of %u\n", ok, full);
    else
        kprintf("midi: selftest WRONG, %u of %u\n", ok, full);
}
